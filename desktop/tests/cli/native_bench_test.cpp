/** @file native_bench_test.cpp
 *  @brief 台架流程与采集记录的模拟测试。
 */

// 覆盖原生台架路径：v2 配置记录往返、串口与 CAN 试验、P0–P6 阶段、超时急停及 dry-run 不访问板卡。
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QtEndian>
#include <cmath>
#include <cstdio>

#include "../hardware_guide/guide_approval_fixture.hpp"
#include "cli/experiment.hpp"
#include "hardware_guide/guide_workflow.hpp"
#include "wave/wave_data.hpp"

using namespace bench;
namespace {
void require(bool ok, const QString& what) {
  if (!ok) {
    fail(what);
  }
}

// 夹具是固件配置传输测试导出的 v2 线格式快照。
class ConfigBoard : public Console {
 public:
  QByteArray record, staging;
  bool corruptReadback = false, applied = false;
  int revision = 12;
  void open(const QString&) override {}
  Row exchange(const QString& cmd, int) override {
    Row r{{"ok", true}};
    auto words = cmd.split(' ');
    if (cmd == "info") {
      r["board_uid"] = "00112233445566778899aabb";
    } else if (cmd == "cfg snapshot" || cmd == "cfg defaults") {
      r["version"] = 2;
      r["size"] = record.size();
      r["chunk"] = 48;
      r["revision"] = revision;
    } else if (cmd.startsWith("cfg read ")) {
      int offset = words[2].toInt();
      auto part = record.mid(offset, 48);
      if (applied && corruptReadback && offset == 0) {
        part[0] = 'x';
      }
      r["offset"] = offset;
      r["data"] = QString::fromLatin1(part.toHex());
    } else if (cmd.startsWith("cfg begin ")) {
      require(words[2].toInt() == revision, "wrong revision");
      staging.clear();
    } else if (cmd.startsWith("cfg write ")) {
      require(words[2].toInt() == staging.size(), "wrong chunk offset");
      staging.append(QByteArray::fromHex(words[3].toLatin1()));
    } else if (cmd == "cfg apply") {
      require(staging.size() == record.size(), "incomplete write");
      record = staging;
      ++revision;
      applied = true;
    } else {
      fail("Unexpected configuration/Flash command: " + cmd);
    }
    return r;
  }
};

void configRoundTrip(QString fixture, QTemporaryDir& tmp) {
  QFile f(fixture);
  require(f.open(QIODevice::ReadOnly), "cannot read firmware record");
  ConfigBoard board;
  board.record = QByteArray::fromHex(f.readAll());
  const auto original = board.record;
  Arguments a{"config", "backup", {tmp.filePath("motor.json")}, {{"port", "mock"}, {"motor", "test"}}};
  require(runConfig(a, board) == 0, "backup");
  const auto snap = loadJson(a.positional.first());
  // 从夹具解出的电机、板级、编码器修正末项与齿槽首项，用于证明线格式解码正确。
  require(snap["parameters"]["motor"]["pole_pairs"] == 7 &&
              snap["parameters"]["board"]["can_node_id"] == 23 &&
              snap["tables"]["encoder_correction"][255] == -17 && snap["tables"]["cogging"][0] == -27000,
          "wire decoding");
  a.action = "restore";
  require(runConfig(a, board) == 0 && !board.applied, "preview wrote to board");
  a.options.insert("apply", {});
  // 配置未改动，重编码必须与原始线格式逐字节一致，证明编解码互逆。
  require(runConfig(a, board) == 0 && board.applied && board.record == original, "wire re-encoding");
  // 本轮写入前的快照仍应有效，只破坏本轮 apply 后回读的首字节。
  board.applied = false;
  board.corruptReadback = true;
  QString readbackError;
  try {
    runConfig(a, board);
  } catch (const std::runtime_error& error) {
    readbackError = QString::fromUtf8(error.what());
  }
  require(board.applied && readbackError.contains("RAM readback mismatch"),
          "expected verification failure after applying a corrupt readback");

  // V2 固件没有串联字段存储空间，恢复 V3 备份时应在上传之前拒绝。
  auto v3 = snap;
  auto parameters = v3["parameters"].toObject();
  auto assembly = parameters["assembly"].toObject();
  assembly["outer_loop_mode"] = 1;
  assembly["cascade_position_kp"] = 2;
  assembly["velocity_kp"] = .04;
  assembly["velocity_ki"] = .1;
  parameters["assembly"] = assembly;
  v3["parameters"] = parameters;
  v3["config_version"] = 3;
  const auto v3Path = tmp.filePath("config-v3.json");
  writeJson(v3Path, v3);
  a.positional = {v3Path};
  board.applied = false;
  board.staging.clear();
  QString downgradeError;
  try {
    runConfig(a, board);
  } catch (const std::runtime_error& error) {
    downgradeError = QString::fromUtf8(error.what());
  }
  require(!board.applied && board.staging.isEmpty() &&
              downgradeError.contains("v3 backup"),
          "v3 backup must not be uploaded to v2 firmware");
}

// 假串口板：20 kHz、170 MHz 时间戳；状态、限值、录波与故障由测试按键值注入。
class MotorBoard : public Console {
 public:
  bool current = false, loseStartReply = false, estopped = false;
  int starts = 0, stops = 0, pings = 0, frequency = 20000;
  double target = 0;
  void open(const QString&) override {}
  bool emergencyStop() override {
    estopped = true;
    current = false;
    return true;
  }
  Row exchange(const QString& cmd, int) override {
    Row ok{{"ok", true}};
    if (cmd == "info") {
      return {{"ok", true}, {"tick_hz", 170000000}, {"fw", 3}};
    }
    if (cmd == "ready current") {
      return {{"ok", true}, {"ready", true}, {"reason", "ready"}};
    }
    if (cmd == "status") {
      return {{"state", current ? "current" : "idle"},
              {"pwm", current},
              {"armed", 0},
              {"fresh", 1},
              {"position_valid", 1},
              {"encoder_valid", 1},
              {"pwm_dt", 1. / frequency},
              {"pwm_hz", frequency},
              {"iq", target},
              {"iq_ref", target},
              {"id", 0},
              {"trace_ready", 1},
              {"trace_count", 64},
              {"deadline_margin", 10},
              {"min_deadline_margin", 8},
              {"max_isr_cycles", 123},
              {"adc_errors", 0},
              {"spi_errors", 0},
              {"timing_errors", 0},
              {"overruns", 0}};
    }
    if (cmd == "get current_limit_a") {
      return {{"value", 2}};
    }
    if (cmd == "get pwm_hz") {
      return {{"value", frequency}};
    }
    if (cmd == "get command_timeout_ms") {
      return {{"value", 200}};
    }
    if (cmd.startsWith("get ")) {
      return {{"ok", false}};
    }
    if (cmd.startsWith("set pwm_hz ")) {
      frequency = cmd.section(' ', -1).toInt();
      return ok;
    }
    if (cmd == "start current") {
      current = true;
      target = 0;
      ++starts;
      if (loseStartReply) {
        fail("lost start reply");
      }
      return ok;
    }
    if (cmd == "stop") {
      current = false;
      ++stops;
      return ok;
    }
    if (cmd == "ping") {
      ++pings;
      return ok;
    }
    if (cmd.startsWith("iq ")) {
      target = cmd.section(' ', -1).toDouble();
      return ok;
    }
    if (cmd.startsWith("trace arm ")) {
      return ok;
    }
    if (cmd.startsWith("trace get ")) {
      int sample = cmd.section(' ', -1).toInt();
      return {{"tick", sample * 17000},
              {"cycle", sample},
              {"iq", sample ? target : 0},
              {"id", 0},
              {"iq_ref", target},
              {"da", .5},
              {"db", .5},
              {"dc", .5},
              {"state", 2}};
    }
    fail("Unexpected command: " + cmd);
  }
};

class NoTraceMotorBoard : public MotorBoard {
 public:
  Row exchange(const QString& cmd, int timeout) override {
    require(!cmd.startsWith("trace "),
            "board without trace received a trace command: " + cmd);
    auto reply = MotorBoard::exchange(cmd, timeout);
    if (cmd == "info") {
      reply["fw"] = 4;
      reply["trace_stream"] = 0;
      reply["trace_adc"] = 0;
    } else if (cmd == "status") {
      reply.remove("trace_ready");
      reply.remove("trace_count");
    }
    return reply;
  }
};

// 模拟新固件，以主机已收流式样本代替固定长度缓存。
class StreamingMotorBoard : public MotorBoard {
 public:
  bool ended = false;
  QList<int> traceCycles{0, 400, 1200, 1600, 2000};
  Row exchange(const QString& cmd, int timeout) override {
    if (cmd == "info") {
      auto reply = MotorBoard::exchange(cmd, timeout);
      reply["trace_stream"] = 1;
      return reply;
    }
    if (cmd.startsWith("trace arm ")) {
      return {{"ok", true}, {"trace", "arm"}, {"decimation", 400}, {"tick_hz", 170000000}};
    }
    if (cmd == "trace stop") {
      ended = true;
      return {{"ok", true}, {"trace", "stop"}};
    }
    require(!cmd.startsWith("trace get "), "streaming board was queried for cached samples");
    return MotorBoard::exchange(cmd, timeout);
  }
  Rows takeTraceStream() override {
    require(ended, "host consumed trace before stopping the stream");
    Rows rows;
    // 800 周期样点丢失。停机点用明显不同的电流，防止混入阶跃指标。
    for (int cycle : traceCycles) {
      rows.append({{"cycle", cycle}, {"tick", cycle * 8500}, {"state", cycle == 2000 ? 5 : 2},
                   {"iq", cycle == 2000 ? 99. : cycle ? target : 0.}, {"iq_ref", target},
                   {"id", 0}, {"da", .4}, {"db", .5}, {"dc", .6}});
    }
    return rows;
  }
};
// 完整轴状态机替身：维护模式、位置、速度、故障与录波触发，只响应台架实际会发送的命令。
class StageBoard : public MotorBoard {
 public:
  QStringList calls;
  void open(const QString&) override { calls << "open"; }
  QString failure, mode = "idle";
  Row readiness{{"ok", true}, {"ready", true}, {"reason", "ready"}};
  Row parameters{{"min_duty", .15},
                 {"bus_voltage_v", 12},
                 {"velocity_limit_turns_s", .5},
                 {"torque_limit_nm", .1},
                 {"torque_constant_nm_per_a", .2},
                 {"phase_resistance_ohm", .8},
                 {"phase_inductance_h", .001},
                 {"direction", 1},
                 {"electrical_offset_rad", .1},
                 {"commutation_calibrated", 1},
                 {"encoder_correction_scale_turns", .001},
                 {"cogging_scale_a", .02},
                 {"deadtime_comp_v", .01}};
  bool invalidC = false, armedTrace = false, rejectFirstBreakClear = false;
  bool hideMotionBegin = false, hideMotionEnd = false, leadingIdlePwm = false;
  int polls = 0, fw = 3, fault = 0;
  double position = 0, velocity = 0, escaped = 0, zeroBias = 0;
  QJsonArray duty{.5, .5, .5};
  Row recorded;
  QElapsedTimer clock, canHeartbeat;
  StageBoard() { clock.start(); }
  void trigger(double move = 0) {
    if (!armedTrace) {
      return;
    }
    // 在受控停止或新目标写入时锁存一行录波模板，模拟固件在动作提交点冻结波形。
    armedTrace = false;
    recorded = {{"state", mode == "pwm_test"   ? 1
                          : mode == "position" ? 3
                          : mode == "current"  ? 2
                                               : 0},
                {"iq", target},
                {"iq_ref", target},
                {"id", 0},
                {"da", duty[0]},
                {"db", duty[1]},
                {"dc", duty[2]},
                {"voltage_limited", target > .3},
                {"velocity_ref", move},
                {"acceleration_ref", 2 * move},
                {"position_error", -move / 2}};
  }
  Row exchange(const QString& cmd, int timeout) override {
    const Row ok{{"ok", true}};
    calls << cmd;
    if (cmd == failure) {
      fail("simulated transport timeout");
    }
    auto parts = cmd.split(' ');
    auto op = parts.first();
    auto arg = parts.value(1);
    double n = arg.toDouble();
    if (cmd == "info") {
      return {{"ok", true},
              {"fw", fw},
              {"device_id", 0x10000468},
              {"build_revision", "manual-test-build"},
              {"sysclk_hz", 170000000},
              {"tick_hz", 170000000}};
    }
    if (op == "ready") {
      return readiness;
    }
    if (cmd == "status") {
      if ((mode == "calibration" || mode == "pwm_test") && polls++ > 0) {
        mode = "idle";
      }
      if (canHeartbeat.isValid() && canHeartbeat.elapsed() >= 200) {
        mode = "fault";
      }
      auto r = MotorBoard::exchange(cmd, timeout);
      const qint64 cycle = clock.elapsed() * frequency / 1000;
      r["cycle"] = cycle;
      r["tick"] = qint64(quint32(0xffffff00u + cycle * (170000000 / frequency)));
      r["state"] = mode;
      r["pwm"] = mode != "idle" && mode != "fault";
      r["board_fault"] = fault;
      r["fault"] = mode == "fault" ? (canHeartbeat.isValid() ? 6 : 1) : 0;
      r["can_errors"] = 0;
      r["magnet_errors"] = 0;
      r["parity_errors"] = 0;
      r["started"] = 1;
      r["config_error"] = 0;
      r["position_whole"] = 0;
      r["position_turn"] = position;
      r["velocity"] = velocity;
      r["cal_progress"] = mode == "idle" ? 1 : 0;
      r["cal_failure"] = 0;
      r["voltage_limited"] = target > .3;
      r["zero"] = QJsonArray{1, 1, 1};
      r["zero_active"] = 0;
      r["amps"] = QJsonArray{0, 0, 0};
      r["raw"] = QJsonArray{2048, 2048, 2048};
      r["current_valid"] = QJsonArray{1, 1, invalidC ? 0 : 1};
      if (current && target == 0) {
        r["iq"] = zeroBias;
      }
      return r;
    }
    if (op == "get" && parameters.contains(arg)) {
      return {{"ok", true}, {"value", parameters[arg]}};
    }
    if (op == "set" && parameters.contains(arg)) {
      parameters[arg] = parts[2].toDouble();
      return ok;
    }
    if (op == "start") {
      mode = arg;
      if (arg == "position") {
        return ok;
      }
    }
    if (cmd == "stop") {
      trigger();
      mode = "idle";
      velocity = 0;
    }
    if (cmd == "ping") {
      require(timeout <= 67, "heartbeat timeout exceeded watchdog budget");
    }
    if (op == "iq") {
      target = n;
      trigger();
    }
    if (op == "move") {
      position += n;
      trigger(n);
      return ok;
    }
    if (op == "velocity") {
      velocity = n;
      return ok;
    }
    if (cmd == "motion") {
      return {{"ok", true}, {"reference_velocity_turns_s", velocity}};
    }
    if (op == "torque_ff") {
      if (n) {
        position += escaped;
      }
      return ok;
    }
    if (op == "pwm") {
      mode = "pwm_test";
      polls = 0;
      duty = {n, parts[2].toDouble(), parts[3].toDouble()};
      trigger();
      return ok;
    }
    if (op == "inject") {
      mode = "fault";
      fault = QMap<QString, int>{{"adc", 1}, {"spi", 2}, {"overrun", 4}, {"break", 5}}[arg];
      return ok;
    }
    if (op == "clear") {
      if (fault == 5 && rejectFirstBreakClear) {
        rejectFirstBreakClear = false;
        return {{"ok", false}, {"error", "break still active"}};
      }
      mode = "idle";
      fault = 0;
      return ok;
    }
    if (cmd == "cal status") {
      return {{"ok", true}, {"high", Row{{"beta_a", .021}}}};
    }
    if (op == "cal") {
      mode = "calibration";
      polls = 0;
      return ok;
    }
    if (op == "table") {
      return {{"ok", true}, {"value", -3}, {"scale", .01}};
    }
    if (op == "zero") {
      return ok;
    }
    if (cmd.startsWith("trace arm")) {
      armedTrace = true;
    }
    if (cmd.startsWith("trace get") && !recorded.isEmpty()) {
      Row row = recorded;
      row["tick"] = parts.last().toInt() * 8500;
      row["cycle"] = parts.last().toInt();
      if (recorded["state"] == 3 && hideMotionBegin) {
        row["velocity_ref"] = 0;
        row["acceleration_ref"] = 0;
      }
      if (recorded["state"] == 1 && leadingIdlePwm &&
          parts.last().toInt() == 0) {
        row["state"] = 0;
        row["da"] = row["db"] = row["dc"] = 0;
      }
      if (recorded["state"] == 3 && !hideMotionEnd &&
          parts.last().toInt() == 63) {
        row["velocity_ref"] = 0;
        row["acceleration_ref"] = 0;
        row["position_error"] = 0;
      }
      return row;
    }
    return MotorBoard::exchange(cmd, timeout);
  }
};

void stageChecks(QTemporaryDir& tmp) {
  StageBoard board;
  int invocation = 0;
  QString dir;
  // 每个阶段使用独立输出目录，profile 只提供当前阶段的设置。
  auto run = [&](QString stage, Row settings, int expected = 0) {
    dir = tmp.filePath("stage" + QString::number(++invocation));
    auto profile = tmp.filePath("profile.json");
    writeJson(profile, {{stage.toLower(), settings}});
    Arguments a{"run", {}, {stage}, {{"port", "mock"}, {"out", dir}, {"profile", profile}, {"power", {}}}};
    board.calls.clear();
    require(runExperiment(a, board) == expected, "unexpected " + stage + " exit");
    return loadJson(dir + "/result.json");
  };
  auto result = run("P0", {{"sample_s", 1}});
  // 没有硬件证据的阶段必须标记 pending，但仍要写出检查项。
  require(result["result"] == "pending" && !result["checks"].toArray().isEmpty(), "P0 scope evidence");
  board.invalidC = true;
  // C 相原始值无效时不得输出零偏指标，并以失败退出。
  result = run("P1", {{"noise_s", 1}, {"max_zero_noise_a", .01}}, 1);
  require(!result["metrics"].toObject().contains("zero"), "invalid C phase reported zero metrics");
  board.invalidC = false;
  Row pwm{{"duties", QJsonArray{QJsonArray{.5, .5, .5}, QJsonArray{.45, .5, .55}, QJsonArray{.55, .5, .45}}}};
  board.rejectFirstBreakClear = true;
  result = run("P2", pwm);
  // 三组占空比各读取一次 64 点录波，并通过注入 break 验证关桥响应。
  require(board.calls.count("trace get 63") == 3 && board.calls.contains("inject break") && !board.estopped,
          "P2 traces/fault injection");
  // 已关桥且采样恢复时，固件仍可能暂时拒绝清除 break；本轮应在超时内继续检查。
  require(board.calls.count("clear") == 5 && board.mode == "idle", "P2 recovered from transient clear rejection");
  board.failure = "inject spi";
  result = run("P2", pwm, 1);
  // 注入 SPI 故障导致传输中断时仍须急停，并保留已经采集的 trace.csv。
  require(board.estopped && QFile::exists(dir + "/trace.csv"), "P2 lost partial trace/estop");
  board.estopped = false;
  board.failure.clear();
  board.mode = "idle";
  result = run("P3", {{"step_a", .1},
                      {"saturation_a", .4},
                      {"stop_timeout_s", 1},
                      {"hold_s", .2},
                      {"max_iq_error_a", .01},
                      {"max_id_a", .01},
                      {"max_recovery_error_a", .01}});
  // 正负两个方向的 Iq 阶跃；运行时参数记录母线电压，动作记录写入实际命令。
  require(result.value("runtime_parameters")["bus_voltage_v"] == 12 &&
              result.value("trace_actions")["iq_negative"]["command"] == "iq -0.1" &&
              result.value("metrics")["iq_negative"]["iq_peak_a"] == .1 && board.calls.contains("ping") &&
              board.mode == "idle",
          "P3 results");
  Row motion{{"move_turns", .02},
             {"speed_turns_s", .03},
             {"hold_s", .5},
             {"stop_timeout_s", 1},
             {"max_position_error_turns", .002},
             {"max_velocity_error_turns_s", .002},
             {"max_switch_iq_a", .01}};
  run("P4", motion);
  // 默认不启用录波分频，反向动作使用负的命令幅值。
  require(board.calls.contains("move -0.02") && board.calls.contains("velocity -0.03") &&
              !board.calls.contains("trace arm 16"),
          "P4 default motion");
  motion["torque_ff_nm"] = -.004;
  motion["torque_ff_max_travel_turns"] = .005;
  motion["move_trace_decimation"] = 16;
  result = run("P4", motion);
  // 带前馈的往返：录波记录带符号命令，动作结束后发送 torque_ff 0。
  require(result.value("metrics")["position_forward"]["acceleration_ref_max_turns_s2"] == .04 &&
              result.value("trace_actions")["position_reverse"]["command"] == "move -0.02" &&
              board.calls.contains("torque_ff 0"),
          "P4 signed traces and torque clear");
  board.escaped = .02;
  run("P4", motion, 1);
  require(board.estopped, "P4 travel guard");
  board.escaped = 0;
  board.estopped = false;
  board.mode = "idle";
  motion["torque_ff_nm"] = -.2;
  run("P4", motion, 1);
  // 前馈力矩超过限值时在起动前拒绝，既不 arm 也不触发急停。
  require(!board.calls.contains("start position") && !board.estopped, "P4 torque bound before arming");
  const auto legacyParameters = board.parameters;
  board.parameters["outer_loop_mode"] = 1;
  board.parameters["cascade_position_kp"] = 2;
  board.parameters["trajectory_velocity_turns_s"] = 0;
  motion["torque_ff_nm"] = 0;
  result = run("P4", motion, 1);
  require(result["error"].toString().contains("trajectory_velocity_turns_s") &&
              !board.calls.contains("start position") && !board.estopped,
          "P4 cascade move cap required before arming");
  const auto hard = board.parameters.value("velocity_limit_turns_s");
  board.parameters["trajectory_velocity_turns_s"] = hard.toDouble() / 2;
  motion["speed_turns_s"] = hard;
  result = run("P4", motion, 1);
  require(result["error"].toString().contains("speed_turns_s") &&
              !board.calls.contains("start position") && !board.estopped,
          "P4 cascade speed at hard limit refused before arming");
  board.parameters = legacyParameters;
  Row cal{{"compare_compensation", false}, {"cancel_resistance_calibration", true}};
  for (QString k : {"r", "l", "commutation", "encoder", "cogging"}) {
    cal[k + "_timeout_s"] = 2;
  }
  result = run("P5", cal);
  // 先启动再取消一次电阻标定，随后执行正常标定。通过 table 读取补偿表，流程不执行 save。
  require(result.value("metrics")["r_windows"]["high"]["beta_a"] == .021 &&
              board.calls.indexOf("stop") < board.calls.indexOf("cal l") &&
              board.calls.contains("table encoder 255") && board.calls.contains("table cogging 255") &&
              !board.calls.contains("save"),
          "P5 tables and cancellation");
  auto trial = [&](QString action, QStringList args, int expected) {
    QString out = tmp.filePath("trial" + QString::number(++invocation));
    // 单动作 trial 使用独立输出目录，并重置急停、模式与电流状态。
    board.calls.clear();
    board.estopped = false;
    board.mode = "idle";
    board.current = false;
    require(runCli(QStringList{"trial", action} + args +
                       QStringList{"--timeout-s", "1", "--out", out, "--port", "mock", "--power"},
                   board) == expected,
            "trial " + action);
    return loadJson(out + "/result.json");
  };
  QStringList iq{"--amps", "-.1", "--hold-s", ".2", "--max-iq-error-a", ".01", "--max-id-a", ".02"};
  result = trial("cal", {"l"}, 0);
  // 单动作标定先查询 ready l，再执行 cal l。
  require(board.calls.indexOf("ready l") < board.calls.indexOf("cal l") &&
              result.value("metrics")["cal_l"]["phase_inductance_h"] == .001,
          "single calibration");
  board.readiness = {{"ok", true}, {"ready", false}, {"reason", "missing_rl"}};
  result = trial("iq-step", iq, 1);
  // 就绪检查失败时不得启动电流，错误信息需带固件给出的原因。
  require(!board.calls.contains("start current") && result["error"].toString().contains("missing_rl"),
          "readiness failure");
  board.readiness = {{"ok", false}};
  trial("cal", {"l"}, 1);
  // 旧固件拒绝 ready 查询时不得标定。
  require(!board.calls.contains("cal l"), "legacy firmware armed");
  board.readiness = {{"ok", true}, {"ready", true}, {"reason", "ready"}};
  board.zeroBias = .05;
  trial("iq-step", iq, 1);
  // 静止时零电流偏置超限，trial 必须拒绝目标并急停。
  require(!board.calls.contains("iq -0.1") && board.estopped, "zero-current precondition");
  board.zeroBias = 0;
  board.failure = "iq -0.1";
  trial("iq-step", iq, 1);
  require(board.estopped, "failed target did not stop");
  board.failure.clear();
  board.calls.clear();
  // 超时 0 与非有限幅值都是用法错误；合法 dry-run 仍须返回 0。
  require(runCli({"trial", "cal", "l", "--timeout-s", "0", "--dry-run"}, board) != 0,
          "invalid calibration timeout");
  require(
      runCli(QStringList{"trial", "iq-step"} + iq + QStringList{"--timeout-s", "1", "--dry-run"}, board) == 0,
      "valid dry run");
  iq[1] = "nan";
  require(
      runCli(QStringList{"trial", "iq-step"} + iq + QStringList{"--timeout-s", "1", "--dry-run"}, board) != 0,
      "nonfinite dry run");
  for (int i = 0; i < 7; ++i) {
    require(runCli({"run", "P" + QString::number(i), "--dry-run"}, board) == 0, "stage dry run");
  }
  // 所有阶段 dry-run 都不允许访问板卡。
  require(board.calls.isEmpty(), "dry run accessed board");
}
// 经典 CAN 假设备：校验 500 kbit/s，收到命令后回显 opcode 并构造 0x280+节点号的反馈帧。
class CanBoard : public QCanBusDevice {
 public:
  bool reject = false;
  StageBoard* axis = nullptr;
  QCanBusFrame request;
  bool open() override {
    require(configurationParameter(BitRateKey).toInt() == 500000, "CAN bitrate");
    setState(ConnectedState);
    return true;
  }
  void close() override {
    setState(UnconnectedState);
  }
  QString interpretErrorFrame(const QCanBusFrame&) override {
    return {};
  }
  bool writeFrame(const QCanBusFrame& frame) override {
    request = frame;
    auto reply = frame.payload();
    if (axis) {
      if (reply[0] == 7) {
        axis->mode = "idle";
        axis->current = false;
        axis->canHeartbeat.invalidate();
      } else {
        axis->mode = "current";
        axis->current = true;
        axis->canHeartbeat.start();
      }
    }
    reply[2] = reply[0];
    reply[0] = 2;
    reply[3] = reject ? 0 : 1;
    enqueueReceivedFrames({QCanBusFrame(0x282, QByteArray(8, '\0')), QCanBusFrame(0x281, reply)});
    return true;
  }
};
void canExchange() {
  auto device = std::make_unique<CanBoard>();
  auto* board = device.get();
  CanLink link(std::move(device), 1);
  const auto feedback = link.exchange(3, -.25f);
  // 节点 1 的请求帧 ID 为 0x201；opcode 在负载 [0]，float 小端在 [4..7]，不使用 CAN FD 或扩展帧。
  require(board->request.frameId() == 0x201 && board->request.payload().toHex() == "03000000000080be" &&
              !board->request.hasFlexibleDataRateFormat() && !board->request.hasExtendedFrameFormat(),
          "classic CAN command format");
  require(feedback["iq"] == -.25 && feedback["state"] == 2 && feedback["accepted"] == true,
          "CAN reply decoding");
  board->reject = true;
  bool rejected = false;
  // 拒绝应答（accepted=0）必须抛错，不能返回无效反馈。
  try {
    link.exchange(3, 0);
  } catch (const std::runtime_error&) {
    rejected = true;
  }
  require(rejected, "negative CAN acknowledgement accepted");
}
void actualSamplingEvidence() {
  StreamingMotorBoard board;
  board.traceCycles = {0, 400, 800, 1200, 1600};
  Experiment b("trial",
               {{"trial", Row{{"action", "iq-step"},
                              {"amps", -.25},
                              {"hold_s", .2},
                              {"timeout_s", 1},
                              {"trace_decimation", 400},
                              {"max_iq_error_a", .02},
                              {"max_id_a", .02},
                              {"required_sample_interval_s", .001}}}},
               board);
  b.info = board.exchange("info", 500);
  runTrial(b);
  const auto evidence = b.actions["iq_negative"].toObject();
  require(
      evidence["resolution_limited"] == false && evidence["sample_gaps"] == 0 &&
          std::abs(evidence["max_sample_interval_s"].toDouble() - .02) < 1e-9 &&
          evidence["evidence_sufficient"] == false,
      "actual interval was not checked");
  require(std::any_of(b.checks.begin(), b.checks.end(),
                      [](const Row& check) {
                        return check["name"] == "iq_negative_id_peak" &&
                               check["status"] == "pending";
                      }),
          "undersampled Id peak passed without resolution_limited");
  require(b.metrics["iq_negative"].toObject()["iq_rise_10_90_s"].isNull(),
          "undersampled rise time reported");
}

void noTraceCurrentSteps(QTemporaryDir& tmp) {
  for (const bool positive : {true, false}) {
    NoTraceMotorBoard board;
    const QString label = positive ? "iq_positive" : "iq_negative";
    const auto out = tmp.filePath("no-trace-" + label);
    Arguments trial{"trial",
                    "iq-step",
                    {},
                    {{"port", "mock"},
                     {"amps", positive ? ".25" : "-.25"},
                     {"hold-s", ".2"},
                     {"trace-decimation", "500"},
                     {"max-iq-error-a", ".02"},
                     {"max-id-a", ".02"},
                     {"timeout-s", "1"},
                     {"out", out},
                     {"power", {}}}};
    require(runExperiment(trial, board) == 0 && board.starts == 1 &&
                board.stops == 1 && board.pings >= 1 && !board.current &&
                !board.estopped && board.target == (positive ? .25 : -.25),
            "status-only signed step must finish with a confirmed stop");
    const auto result = loadJson(out + "/result.json");
    const auto action = result["trace_actions"][label].toObject();
    const auto metrics = result["metrics"][label].toObject();
    const auto checks = result["checks"].toArray();
    require(result["result"] == "pending" &&
                QFileInfo::exists(out + "/status.csv") &&
                !QFileInfo::exists(out + "/trace.csv") &&
                action["source"] == "unavailable" &&
                action["evidence_sufficient"] == false,
            "step without firmware trace leaves transient evidence pending");
    require(metrics["iq_rise_10_90_s"].isNull() &&
                metrics["iq_settled_in_capture_s"].isNull() &&
                metrics["iq_overshoot_a"].isNull(),
            "step without firmware trace must not invent transient metrics");
    require(std::any_of(checks.begin(), checks.end(),
                        [&](const QJsonValue& check) {
                          const auto row = check.toObject();
                          return row["name"] == label + "_id_peak" &&
                                 row["status"] == "pending";
                        }),
            "state polling cannot pass the Id peak check");
  }
}

// 速度试验使用真实执行器，替身分别延迟规划速度与实测速度的归零。
class VelocityStopBoard : public StageBoard {
 public:
  bool decelerating = false, referenceStuck = false, speedStuck = false,
       rejectStop = false;
  int decelerationPolls = 0;
  std::atomic_bool* cancelDuringVelocity = nullptr;

  VelocityStopBoard() {
    for (const auto& key : QStringList{
             "current_limit_a", "trip_current_a", "pole_pairs",
             "calibration_voltage_v", "calibration_current_a",
             "calibration_resistance_target_a",
             "calibration_resistance_max_beta_ratio", "calibration_settle_s",
             "calibration_speed_turns_s", "position_kp"}) {
      parameters[key] = 1;
    }
  }
  Row exchange(const QString& command, int timeout) override {
    if (command == "motion" && decelerating) {
      calls << command;
      return {{"ok", true},
              {"reference_velocity_turns_s",
               referenceStuck || decelerationPolls <= 2 ? .1 : 0}};
    }
    if (command == "stop" && rejectStop) {
      calls << command;
      return {{"ok", false}};
    }
    auto reply = StageBoard::exchange(command, timeout);
    if (command == "info") {
      reply["board_uid"] = "00112233445566778899aabb";
    } else if (command.startsWith("get ") && reply.contains("value")) {
      reply["ok"] = true;
    } else if (command == "status") {
      reply["ok"] = true;
      if (decelerating && mode == "position") {
        ++decelerationPolls;
        reply["velocity"] = speedStuck || decelerationPolls <= 4 ? .1 : 0;
      }
      if (cancelDuringVelocity && mode == "position" && velocity != 0)
        cancelDuringVelocity->store(true);
    } else if (command == "velocity 0") {
      decelerating = true;
    }
    return reply;
  }
  bool emergencyStop() override {
    calls << "estop";
    mode = "fault";
    return MotorBoard::emergencyStop();
  }
};

guide::ExecutionRequest velocityRequest(QTemporaryDir& tmp, const QString& name,
                                        const VelocityStopBoard& board,
                                        double hold = .5) {
  guide::ExecutionRequest request;
  request.task = request.trial = "velocity";
  request.origin = guide::ExecutionOrigin::Cli;
  request.board_uid = "00112233445566778899aabb";
  request.firmware = "manual-test-build";
  request.assembly = "velocity-test-only";
  request.directory = tmp.filePath(name);
  request.parameters = board.parameters;
  request.options = {{"speed_turns_s", .1},
                     {"hold_s", hold},
                     {"stop_timeout_s", 1},
                     {"max_velocity_error_turns_s", .02}};
  request.max_duration_s = 90;
  request.confirmed = true;
  guide_fixture::approveExecution(request);
  return request;
}

void boundedVelocityStops(QTemporaryDir& tmp) {
  {
    VelocityStopBoard board;
    auto request = velocityRequest(tmp, "velocity-deceleration", board);
    std::atomic_bool cancel{false};
    const auto result = guide::run(request, board, cancel);
    const int zero = board.calls.indexOf("velocity 0"),
              stop = board.calls.indexOf("stop");
    require(result.success && result.stop_confirmed && !result.output_unknown &&
                board.mode == "idle" && zero >= 0 && stop > zero &&
                board.decelerationPolls >= 7,
            "velocity must finish reference and observed deceleration before "
            "stopping");
    const auto saved = loadJson(request.directory + "/result.json");
    require(
        saved["metrics"]["velocity_deceleration"]["consecutive_samples"] == 3 &&
            saved["metrics"]["velocity_deceleration"]
                 ["reference_velocity_turns_s"] == 0,
        "deceleration evidence missing");
  }
  {
    VelocityStopBoard board;
    auto request = velocityRequest(tmp, "velocity-too-long", board, 61);
    std::atomic_bool cancel{false};
    const auto result = guide::run(request, board, cancel);
    require(!result.success && result.stop_confirmed &&
                result.message.contains("hold_s") &&
                !board.calls.contains("start position"),
            "velocity window above sixty seconds must be rejected before "
            "enabling outputs");
  }
  {
    VelocityStopBoard board;
    auto request =
        velocityRequest(tmp, "velocity-sixty-second-window", board, 60);
    // 在首个速度采样后取消，验证一分钟窗口确实开始且仍能有界收尾，无需实等一分钟。
    std::atomic_bool cancel{false};
    board.cancelDuringVelocity = &cancel;
    const auto result = guide::run(request, board, cancel);
    require(result.cancelled && !result.success && result.stop_confirmed &&
                !result.output_unknown &&
                board.calls.contains("velocity 0.1") &&
                board.calls.contains("stop") && board.mode == "idle",
            "sixty-second velocity window was rejected or cancellation failed "
            "to stop");
  }
  for (const bool referenceStuck : {true, false}) {
    VelocityStopBoard board;
    board.referenceStuck = referenceStuck;
    board.speedStuck = !referenceStuck;
    board.rejectStop = !referenceStuck;
    auto request = velocityRequest(tmp,
                                   referenceStuck ? "velocity-reference-timeout"
                                                  : "velocity-speed-timeout",
                                   board);
    request.options["stop_timeout_s"] = .2;
    std::atomic_bool cancel{false};
    const auto result = guide::run(request, board, cancel);
    require(!result.success &&
                result.message.contains("velocity_decelerated: timed out") &&
                board.calls.contains("velocity 0"),
            "unfinished reference or actual deceleration passed");
    if (referenceStuck) {
      require(result.stop_confirmed && !result.output_unknown &&
                  board.mode == "idle",
              "deceleration timeout did not confirm fallback bridge shutdown");
    } else {
      require(result.output_unknown && !result.stop_confirmed &&
                  board.calls.contains("estop"),
              "rejected fallback stop must request estop without inventing "
              "confirmation");
    }
  }
}

void benchRuns(QTemporaryDir& tmp) {
  MotorBoard board;
  // 有界 Iq 阶跃：只启动/停止一次、发送心跳、不触发急停，结果写入 64 点记录。
  Arguments trial{"trial",
                  "iq-step",
                  {},
                  {{"port", "mock"},
                   {"amps", "-.25"},
                   {"hold-s", ".2"},
                   {"max-iq-error-a", ".02"},
                   {"max-id-a", ".02"},
                   {"timeout-s", "1"},
                   {"out", tmp.filePath("trial")},
                   {"power", {}}}};
  require(runExperiment(trial, board) == 0 && board.starts == 1 && board.stops == 1 && board.pings >= 1 &&
              !board.estopped,
          "bounded step");
  const auto result = loadJson(tmp.filePath("trial/result.json"));
  require(result["result"] == "pass" && result["metrics"]["iq_negative"]["samples"] == 64, "trial metrics");
  QString error;
  auto trace = wave::load(tmp.filePath("trial"), error);
  // 同一目录的 result.json 与 trace.csv 必须能被 GUI 波形读取。
  require(trace && trace->captures.size() == 1 && trace->captures.first().times.size() == 64,
          "GUI cannot read native recording: " + error);
  const auto comparison =
      compareRuns(tmp.filePath("trial"), tmp.filePath("trial/result.json"), "iq_negative");
  // compare 接受目录或 result.json 两种写法，同一次试验的差值为 0。
  require(comparison["stage"] == "trial" && comparison["metrics"]["iq_peak_a"]["delta"] == 0,
          "cannot compare native trial artifacts");
  board.loseStartReply = true;
  trial.options["out"] = tmp.filePath("lost");
  // 上电启动的应答丢失时无法确认输出状态，必须急停并记录失败。
  require(runExperiment(trial, board) == 1 && board.estopped && !board.current,
          "lost powered acknowledgement did not estop");
  require(loadJson(tmp.filePath("lost/result.json"))["result"] == "fail", "aborted result");
  StreamingMotorBoard stream;
  const auto streamDir = tmp.filePath("stream-trial");
  trial.options["out"] = streamDir;
  require(runExperiment(trial, stream) == 0 && stream.ended && !stream.estopped, "UART stream trial");
  const auto streamed = loadJson(QDir(streamDir).filePath("result.json"));
  const auto info = streamed["trace_actions"]["iq_negative"].toObject();
  const auto streamedStats = streamed["metrics"]["iq_negative"].toObject();
  require(streamed["result"] == "pending" && info["source"] == "uart_stream" && info["decimation"] == 400 &&
              info["requested_decimation"] == 16 && info["sample_gaps"] == 1 &&
              streamedStats["samples"] == 4 && streamedStats["iq_peak_a"] == .25 &&
              streamedStats["iq_rise_10_90_s"].isNull(),
          "stream trial lost resolution metadata or included stop data");
  const auto streamRows = loadCsv(QDir(streamDir).filePath("trace.csv"));
  require(streamRows.size() == 4 && streamRows.back()["sample"] == 4, "CSV dropped the stream discontinuity");
  const auto streamedRun = wave::load(streamDir, error);
  require(streamedRun && streamedRun->captures.size() == 1, "cannot import streamed wave: " + error);
  const auto iq = streamedRun->captures.front().series(wave::Signal::Iq);
  require(iq.size() == 5 && std::isnan(iq[2].y()),
          "wave import lost the stream gap: " + error);
  MotorBoard uart;
  QString profile = tmp.filePath("bench.json");
  writeJson(profile,
            {{"p6", Row{{"step_a", .25}, {"hold_s", .2}, {"stop_timeout_s", 1}, {"trace_decimation", 16}}}});
  Arguments run{"run",
                {},
                {"P6"},
                {{"profile", profile}, {"out", tmp.filePath("rates")}, {"port", "mock"}, {"power", {}}}};
  // 无 CAN 时 P6 只做 20/30/40 kHz 频率检查，CAN 项记 pending；结束后恢复原频率。
  require(runExperiment(run, uart) == 0 && uart.starts == 3 && uart.stops == 3 && uart.frequency == 20000,
          "serial-only P6");
  const auto rates = loadJson(tmp.filePath("rates/result.json"));
  require(rates["result"] == "pending" && rates["metrics"]["rate_40000"]["observed_pwm_hz"] == 40000,
          "P6 status");
  const auto parameterEvents = rates["events"].toArray();
  require(std::any_of(parameterEvents.begin(), parameterEvents.end(),
                      [](const QJsonValue& event) {
                        return event["parameter"] == "pwm_hz" &&
                               event["before"] == 20000 &&
                               event["requested"] == 30000 &&
                               event["readback"] == 30000;
                      }),
          "temporary rate parameter change lacks readback record");
  run.options.remove("power");
  bool refused = false;
  // 未提供 --power 时拒绝运行，且不额外启动轴。
  try {
    runExperiment(run, uart);
  } catch (const UsageError&) {
    refused = true;
  }
  require(refused && uart.starts == 3, "missing power flag accepted");
}
void watchdogCheck(QTemporaryDir& tmp) {
  StageBoard axis;
  axis.frequency = 30000;
  // 30 kHz 板、CAN 负载 0.5 s：CAN 心跳停止后应在命令超时内关桥并报告故障 6。
  Experiment b("P6", {{"p6", Row{{"step_a", .1}, {"stop_timeout_s", 1}, {"can_load_s", .5}, {"hold_s", .2}}}},
               axis);
  b.info = axis.exchange("info", 500);
  auto device = std::make_unique<CanBoard>();
  device->axis = &axis;
  b.can = std::make_unique<CanLink>(std::move(device), 1);
  runStage(b);
  // 结束后恢复原 PWM 频率，不能把 40 kHz 留在板上。
  require(b.save(tmp.path(), {}) == 0 && axis.frequency == 30000,
          "CAN watchdog or frequency restoration failed");
  // 保留 CAN 应答日志。CAN 心跳停止后应报命令超时（fault 6）并关桥。
  require(QFile::exists(tmp.filePath("can.csv")) && b.metrics.contains("rate_40000") &&
              std::any_of(
                  b.checks.begin(), b.checks.end(),
                  [](const Row& r) { return r["name"] == "can_watchdog_irq_off" && r["status"] == "pass"; }),
          "missing CAN watchdog evidence");
  const int rateChange = axis.calls.indexOf("set pwm_hz 20000");
  // 进入扫频前不得发送 UART 心跳，否则会刷新同一个命令看门狗，掩盖 CAN 心跳丢失。
  require(rateChange > 0 && !axis.calls.first(rateChange).contains("ping"),
          "UART heartbeat masked CAN timeout");
}
void externalVelocityEvidence() {
  class ExternalBoard : public StageBoard {
   public:
    Row exchange(const QString& command, int timeout) override {
      auto row = StageBoard::exchange(command, timeout);
      if (command == "info") row["board_uid"] = "00112233445566778899aabb";
      if (command == "status" ||
          (command.startsWith("get ") && row.contains("value")))
        row["ok"] = true;
      return row;
    }
  } board;
  for (const auto& key : QStringList{
           "current_limit_a", "trip_current_a", "pole_pairs",
           "calibration_voltage_v", "calibration_current_a",
           "calibration_resistance_target_a",
           "calibration_resistance_max_beta_ratio", "calibration_settle_s",
           "calibration_speed_turns_s", "position_kp"})
    board.parameters[key] = 1;
  const auto resource = [](const QString& name) {
    QFile file(":/guide-data/" + name);
    require(file.open(QIODevice::ReadOnly), "velocity fixture resource");
    return QJsonDocument::fromJson(file.readAll()).object();
  };
  auto root = resource("tasks.json");
  QJsonArray tasks;
  for (const auto& value : root["tasks"].toArray()) {
    auto task = value.toObject();
    if (task["id"] != "algorithm.velocity" && task["id"] != "motion.velocity")
      continue;
    task["requires"] = QJsonArray{};
    task["requires_any"] = QJsonArray{};
    if (task["id"] == "motion.velocity") {
      auto measurements = task["measurements"].toArray();
      measurements.removeLast();
      task["measurements"] = measurements;
    }
    tasks.append(task);
  }
  root["tasks"] = tasks;
  guide::Catalog catalog;
  require(
      catalog.load(resource("guide.json"), resource("components.json"), root),
      "velocity evidence catalog");
  for (const auto& key : catalog.task("algorithm.velocity")->parameter_keys)
    if (!board.parameters.contains(key))
      board.parameters[key] = key.startsWith("trajectory_") ? 1 : 0;
  QTemporaryDir directory;
  const auto instrument = directory.path() + "/instrument.json";
  writeJson(
      instrument,
      {{"notice", "external model instrument, not hardware verification"}});
  guide::Context current;
  current.board_id = "velocity-fixture";
  current.uid = "00112233445566778899aabb";
  current.firmware = "manual-test-build";
  current.pcb_revision = "test-only";
  current.assembly = {{"motor", "fixture"}};
  current.supply = {{"fixture", "test-only"}};
  current.mechanical = {{"bench_id", "travel"},
                        {"fixture", "velocity-fixture"}};
  current.parameters = board.parameters;
  const Row approval{{"approved", true},
                     {"source", "external-test-fixture"},
                     {"version", "v1"},
                     {"evidence", QJsonArray{instrument}},
                     {"max_interval_s", .2},
                     {"max_dropped_samples", 0},
                     {"events", QJsonArray{"begin", "end"}}};
  for (const auto& task : catalog.tasks()) {
    for (const auto& key : task.prepare["approval"].toArray())
      current.approvals[key.toString()] = approval;
    for (const auto& m : task.measurements)
      current.approvals
          [task.criteria[m.criterion].toObject()["approval_key"].toString()] =
          approval;
  }
  const auto prepared =
      guide::inspectTask(*catalog.task("algorithm.velocity"), current, board);
  require(prepared.success, prepared.message);
  current = prepared.context;
  guide_fixture::approveExecution(current);
  guide::Session session(catalog);
  QString error;
  require(session.create(directory.path() + "/session", current, &error),
          "velocity session");
  const auto execute = [&](double speed) {
    const auto* task = catalog.task("algorithm.velocity");
    const auto p = guide::inspectTask(*task, current, board);
    require(p.success, p.message);
    session.setReadback(p.readback);
    QStringList manual;
    for (const auto& v : task->prepare["manual"].toArray())
      manual << v.toString();
    session.confirmPreparation(task->id, manual, p.device_conditions);
    const auto attempt = session.startAttempt(task->id, {}, &error);
    require(!attempt.isEmpty(), error);
    auto request = guide::makeExecutionRequest(
        *task, current, session.attemptDirectory(attempt) + "/run",
        {{"speed_turns_s", speed},
         {"hold_s", .5},
         {"stop_timeout_s", 1},
         {"max_velocity_error_turns_s", .02}},
        guide::ExecutionOrigin::Cli);
    request.confirmed = true;
    std::atomic_bool cancel{false};
    const auto result = guide::run(request, board, cancel);
    require(result.success &&
                guide::attachExecution(session, *task, attempt, result, &error),
            result.message);
    require(session.evaluate(task->id).state == guide::State::Pass,
            "velocity leaf supplies valid actual evidence");
    return attempt;
  };
  const auto record = [&](const QString& measurement, const QString& leaf) {
    const auto* task = catalog.task("motion.velocity");
    const auto attempt = session.startAttempt(task->id, measurement, &error);
    guide::EvidenceRecord r;
    r.task_id = task->id;
    r.measurement_id = measurement;
    r.attempt_id = attempt;
    r.utc = QDateTime::currentDateTimeUtc();
    r.context = current;
    r.source = "manual-hardware";
    r.instrument = "model-instrument";
    r.probe = "model-probe";
    r.point = "model-point";
    r.reference = "model-reference";
    r.actual_interval_s = .01;
    r.dropped_samples = 0;
    r.events = {"begin", "end"};
    r.attachments = {instrument};
    r.related_attempts = {leaf};
    r.stop_confirmed = true;
    r.verdict = "pass";
    r.approval_key = "motion.velocity." + measurement;
    r.approval_source = "external-test-fixture";
    r.approval_version = "v1";
    require(session.appendEvidence(r, &error), error);
    guide::ExecutionRecord done;
    done.success = true;
    done.stop_confirmed = true;
    require(session.finishAttempt(attempt, done, &error), error);
  };
  record("positive", execute(.1));
  require(session.evaluateMeasurement("motion.velocity", "positive").state ==
              guide::State::Pass,
          "matching forward execution qualifies");
  record("negative", execute(.1));
  require(
      session.evaluateMeasurement("motion.velocity", "negative").state !=
          guide::State::Pass,
      "a second forward leaf must not qualify reverse-direction acceptance");
  record("negative", execute(-.1));
  require(session.evaluate("motion.velocity").state == guide::State::Pass,
          "distinct matching forward and reverse executions qualify");
}
void externalTraceEvidence() {
  class ExternalBoard : public StageBoard {
   public:
    Row exchange(const QString& command, int timeout) override {
      auto row = StageBoard::exchange(command, timeout);
      if (command == "info") row["board_uid"] = "00112233445566778899aabb";
      if (command == "status" || command.startsWith("trace get "))
        row["ok"] = true;
      return row;
    }
  } board;
  for (const auto& key : QStringList{
           "current_limit_a", "trip_current_a", "pole_pairs",
           "calibration_voltage_v", "calibration_current_a",
           "calibration_resistance_target_a",
           "calibration_resistance_max_beta_ratio", "calibration_settle_s",
           "calibration_speed_turns_s", "position_kp"})
    board.parameters[key] = 1;
  QTemporaryDir directory;
  const auto attachment = directory.path() + "/scope-evidence.json";
  writeJson(attachment,
            {{"notice", "external fixture, not hardware approval"}});
  guide::Context context;
  context.board_id = "external-sampling-fixture";
  context.uid = "00112233445566778899aabb";
  context.firmware = "manual-test-build";
  context.pcb_revision = "test-only";
  context.assembly = {{"motor", "fixture"}};
  context.supply = {{"source", "fixture"}};
  context.mechanical = {{"fixture", "phases-open"}};
  context.parameters = board.parameters;
  const Row base{{"approved", true},
                 {"source", "external-test-fixture"},
                 {"version", "v1"},
                 {"evidence", QJsonArray{attachment}}};
  auto software = base;
  software["max_interval_s"] = .001;
  software["max_dropped_samples"] = 0;
  software["events"] = QJsonArray{"begin", "end"};
  auto instrument = base;
  instrument["max_interval_s"] = .000001;
  instrument["max_dropped_samples"] = 0;
  instrument["events"] = QJsonArray{"scope-edge"};
  context.approvals = {{"power.entry", base},
                       {"protection.entry", base},
                       {"pwm.single-duty.result", software},
                       {"pwm.sample-timing.result", instrument}};
  const auto resource = [](const QString& name) {
    QFile file(":/guide-data/" + name);
    require(file.open(QIODevice::ReadOnly),
            "external sampling catalog resource");
    return QJsonDocument::fromJson(file.readAll()).object();
  };
  auto root = resource("tasks.json");
  QJsonArray tasks;
  for (const auto& value : root["tasks"].toArray()) {
    auto task = value.toObject();
    if (task["id"] != "pwm.sample-timing") continue;
    task["requires"] = QJsonArray{};
    tasks.append(task);
  }
  root["tasks"] = tasks;
  guide::Catalog catalog;
  require(
      catalog.load(resource("guide.json"), resource("components.json"), root),
      "public external sampling leaf catalog");
  const auto* task = catalog.task("pwm.sample-timing");
  const auto preparation = guide::inspectTask(*task, context, board);
  require(preparation.success, preparation.message);
  context = preparation.context;
  guide_fixture::approveExecution(context);
  guide::Session session(catalog);
  QString error;
  require(session.create(directory.path() + "/session", context, &error),
          "external sampling session");
  session.setReadback(preparation.readback);
  QStringList manual;
  for (const auto& value : task->prepare["manual"].toArray())
    manual << value.toString();
  session.confirmPreparation(task->id, manual, preparation.device_conditions);
  const auto id = session.startAttempt(task->id, "result", &error);
  require(!id.isEmpty(), error);
  auto request = guide::makeExecutionRequest(
      *task, context, session.attemptDirectory(id) + "/run",
      {{"pwm_duration_ms", 250}}, guide::ExecutionOrigin::Cli);
  request.confirmed = true;
  require(
      request.options["required_sample_interval_s"] == .001 &&
          request.options["required_event_coverage"].toArray() ==
              QJsonArray{"begin", "end"},
      "external scope sampling must not become the software trace requirement");
  std::atomic_bool cancel{false};
  const auto result = guide::run(request, board, cancel);
  require(result.success && result.stop_confirmed, result.message);
  require(loadJson(request.directory + "/result.json")["result"] == "pass",
          "approved software trace produces complete original checks");
  require(guide::attachExecution(session, *task, id, result, &error), error);
  guide::EvidenceRecord record;
  record.task_id = task->id;
  record.measurement_id = "result";
  record.attempt_id = id;
  record.utc = QDateTime::currentDateTimeUtc();
  record.context = context;
  record.source = "manual-hardware";
  record.instrument = "external-scope-fixture";
  record.probe = "隔离探头";
  record.point = "external-adc-trigger";
  record.reference = "GND";
  record.actual_interval_s = .000001;
  record.dropped_samples = 0;
  record.events = {"scope-edge"};
  record.stop_confirmed = true;
  record.verdict = "pass";
  record.approval_key = "pwm.sample-timing.result";
  record.approval_source = "external-test-fixture";
  record.approval_version = "v1";
  record.attachments = {attachment};
  require(
      session.appendEvidence(record, &error) &&
          session.evaluate(task->id).state == guide::State::Pass,
      "valid instrument evidence can complete a successful software execution");
  auto revoked = context;
  auto invalidSoftware = software;
  invalidSoftware["approved"] = false;
  revoked.approvals["pwm.single-duty.result"] = invalidSoftware;
  require(session.updateContext(revoked, &error) &&
              !session.evaluate(task->id).action_permitted &&
              session.startAttempt(task->id, "result", &error).isEmpty() &&
              !session.outputUnknown(),
          "missing software sampling admission blocks before a new attempt");
  require(
      session.evaluate(task->id).state != guide::State::Pass,
      "revoked software sampling approval invalidates the combined evidence");
  guide::Catalog builtIn;
  require(builtIn.loadBuiltIn(), "current probe built-in catalog");
  auto currentProbe = context;
  currentProbe.approvals["current.step.result"] = software;
  currentProbe.approvals["current.step-probe.result"] = instrument;
  const auto currentRequest = guide::makeExecutionRequest(
      *builtIn.task("current.step-probe"), currentProbe,
      directory.path() + "/current-probe", {{"amps", .1}, {"hold_s", .5}},
      guide::ExecutionOrigin::Cli);
  require(currentRequest.options["required_sample_interval_s"] == .001 &&
              currentRequest.options["required_event_coverage"].toArray() ==
                  QJsonArray{"begin", "end"},
          "current-probe software trace uses its separate approved sampling");
}
void singleLeaf(const QString& action, bool events = false) {
  StageBoard board;
  Row settings{{"action", action},
               {"max_zero_noise_a", .01},
               {"noise_s", 1},
               {"handturn_s", 3},
               {"step_a", .1},
               {"hold_s", .5},
               {"stop_timeout_s", 1},
               {"trace_decimation", 16},
               {"saturation_a", .4},
               {"max_recovery_error_a", .02},
               {"max_iq_error_a", .02},
               {"max_id_a", .02},
               {"move_turns", .1},
               {"speed_turns_s", .1},
               {"max_position_error_turns", .01},
               {"max_velocity_error_turns_s", .01},
               {"max_switch_iq_a", .01},
               {"torque_ff_nm", .01},
               {"torque_ff_max_travel_turns", .01},
               {"fault", "spi"},
               {"pwm_hz", 30000},
               {"key", "deadtime_comp_v"},
               {"comparison_speed_turns_s", .1},
               {"comparison_s", 1}};
  if (events) {
    settings["strict_execution"] = true;
    settings["required_sample_interval_s"] = .01;
    settings["required_event_coverage"] = QJsonArray{"begin", "end"};
    settings["move_trace_decimation"] = 16;
  }
  Experiment b("trial", {{"trial", settings}}, board);
  b.info = board.exchange("info", 500);
  if (action.startsWith("can-")) {
    auto device = std::make_unique<CanBoard>();
    device->axis = &board;
    b.can = std::make_unique<CanLink>(std::move(device), 1);
    b.settings["can_load_s"] = .5;
  }
  runTrial(b);
  require(!b.checks.isEmpty() || !b.metrics.isEmpty(),
          "single leaf left no checks or metrics: " + action);
  if (action.startsWith("can-")) {
    require(!board.calls.contains("clear"),
            "CAN trial automatically recovered fault");
    if (action == "can-load") {
      require(board.mode == "idle", "CAN load ran watchdog test");
    } else {
      require(board.mode == "fault", "CAN watchdog did not retain fault");
    }
  }
  if (action == "zero-noise") {
    require(board.calls.count("zero") == 1 && !b.metrics.contains("handturn"),
            "zero-noise ran handturn");
  }
  if (action == "fault") {
    require(
        board.calls.count("inject spi") == 1 && !board.calls.contains("clear"),
        "fault automatically recovered");
  }
  if (action == "pwm") {
    require(board.calls.filter("pwm ").size() == 1 &&
                board.calls.filter("inject ").isEmpty(),
            "PWM ran batch");
  }
  if (events) {
    const auto label = action == "pwm" ? "pwm_0" : "position_forward";
    const auto trace = b.actions[label].toObject();
    require(trace["event_coverage"].toObject()["begin"] == true &&
                trace["event_coverage"].toObject()["end"] == true &&
                trace["evidence_sufficient"] == true,
            "actual PWM/motion traces must provide requested event coverage");
    require(
        std::all_of(b.checks.begin(), b.checks.end(),
                    [](const Row& check) { return check["status"] == "pass"; }),
        "covered PWM/motion traces leave no pending automatic checks");
    if (action == "position-move") {
      for (const bool missingBegin : {true, false}) {
        StageBoard incomplete;
        incomplete.hideMotionBegin = missingBegin;
        incomplete.hideMotionEnd = !missingBegin;
        Experiment partial("trial", {{"trial", settings}}, incomplete);
        partial.info = incomplete.exchange("info", 500);
        runTrial(partial);
        const auto observed = partial.actions[label].toObject();
        require(
            observed["event_coverage"]
                        .toObject()[missingBegin ? "begin" : "end"] == false &&
                observed["evidence_sufficient"] == false,
            "missing motion start/end remains pending, never fabricated");
        require(
            std::any_of(
                partial.checks.begin(), partial.checks.end(),
                [](const Row& check) { return check["status"] == "pending"; }),
            "incomplete motion evidence remains an explicit pending result");
      }
    } else {
      StageBoard incomplete;
      incomplete.leadingIdlePwm = true;
      Experiment partial("trial", {{"trial", settings}}, incomplete);
      partial.info = incomplete.exchange("info", 500);
      partial.armTrace("pwm_0", 1);
      partial.power("pwm 0.5 0.5 0.5 700");
      partial.trace("pwm_0", {{"command", "pwm 0.5 0.5 0.5 700"}});
      const auto observed = partial.actions["pwm_0"].toObject();
      require(observed["event_coverage"].toObject()["begin"] == true &&
                  observed["event_coverage"].toObject()["end"] == false &&
                  observed["evidence_sufficient"] == false,
              "idle before PWM is not shutdown after the active output");
      require(std::any_of(partial.checks.begin(), partial.checks.end(),
                          [](const Row& check) {
                            return check["status"] == "pending";
                          }),
              "unconfirmed PWM off remains an explicit pending result");
      partial.stop(1);
    }
  }
  if (action == "torque-ff") {
    require(!b.checks.isEmpty() &&
                std::all_of(
                    b.checks.begin(), b.checks.end(),
                    [](const Row& check) { return check["status"] == "pass"; }),
            "torque-feedforward must record verified software checks");
  }
  if (action == "rate-step") {
    require(board.calls.contains("set pwm_hz 30000") &&
                !board.calls.contains("set pwm_hz 40000") &&
                board.frequency == 20000,
            "rate-step swept or did not restore");
    QTemporaryDir rateResult;
    require(
        b.save(rateResult.path(), {}) == 0 &&
            loadJson(rateResult.path() + "/result.json")["runtime_parameters"]
                    .toObject()["pwm_hz"] == 30000,
        "rate-step runtime snapshot must record experimental rate, not "
        "restored rate");
  }
  if (action == "compensation") {
    require(!b.checks.isEmpty() &&
                std::all_of(
                    b.checks.begin(), b.checks.end(),
                    [](const Row& check) { return check["status"] == "pass"; }),
            "compensation must record verified software checks");
    require(board.calls.filter("set encoder_correction_enabled").isEmpty(),
            "comparison changed unrelated algorithm");
    StageBoard unconfigured;
    unconfigured.parameters["deadtime_comp_v"] = 0;
    Experiment unavailable("trial", {{"trial", settings}}, unconfigured);
    unavailable.info = unconfigured.exchange("info", 500);
    runTrial(unavailable);
    require(std::any_of(unavailable.checks.begin(), unavailable.checks.end(),
                        [](const Row& check) {
                          return check["status"] == "pending";
                        }) &&
                unconfigured.calls.filter("start ").isEmpty(),
            "missing compensation scale stays pending without a fabricated "
            "passing execution");
  }
}
}  // namespace
int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  try {
    QTemporaryDir tmp;
    require(tmp.isValid() && (argc == 2 || argc == 3), "expected test fixture");
    if (app.arguments().at(1) == "--velocity-evidence") {
      externalVelocityEvidence();
      return 0;
    }
    if (app.arguments().at(1) == "--external-trace") {
      externalTraceEvidence();
      return 0;
    }
    if (app.arguments().at(1) == "--events") {
      require(argc == 3, "expected event coverage action");
      singleLeaf(app.arguments().at(2), true);
      return 0;
    }
    if (app.arguments().at(1) == "--single") {
      require(argc == 3, "expected trial action");
      singleLeaf(app.arguments().at(2));
      return 0;
    }
    if (app.arguments().at(1) == "--stages") {
      // --stages 运行阶段与看门狗检查；否则参数是 v2 配置夹具路径。
      stageChecks(tmp);
      watchdogCheck(tmp);
      return 0;
    }
    configRoundTrip(QString::fromLocal8Bit(argv[1]), tmp);
    canExchange();
    benchRuns(tmp);
    actualSamplingEvidence();
    noTraceCurrentSteps(tmp);
    boundedVelocityStops(tmp);
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
  }
}
