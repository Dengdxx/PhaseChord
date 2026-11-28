/** @file experiment.cpp
 *  @brief 台架试验的命令调度、采集和结果输出。
 */

#include "experiment.hpp"

#include <QDateTime>
#include <QDir>
#include <QThread>
#include <algorithm>
#include <cmath>

#include "communication/can_protocol.h"
#include "hardware_guide/task_execution.hpp"

namespace bench {
Experiment::Experiment(QString name, Row p, Console& uart)
    : stage(name), profile(p), settings(p[name.toLower()].toObject()), port(uart) {
  clock.start();
}
bool isIdle(const Row& s) {
  return s["state"] == "idle" && !flag(s, "pwm") && !flag(s, "armed");
}
double Experiment::setting(QString key, double fallback, double min, double max) const {
  return number(settings.contains(key) ? settings.value(key) : QJsonValue(fallback), stage + "." + key, min,
                max);
}
void Experiment::note(QString msg) {
  print(msg);
  events.append({{"t_s", seconds()}, {"message", msg}});
}
void Experiment::check(QString key, bool yes, QJsonValue v) {
  checks.append({{"name", key}, {"status", yes ? "pass" : "fail"}, {"value", v}});
}
void Experiment::pending(QString key, QString why) {
  checks.append({{"name", key}, {"status", "pending"}, {"reason", why}});
}
void Experiment::ping() {
  const auto start = seconds();
  // 心跳间隔按发送起点计算，取看门狗时限的 1/4（至多 100 ms）。
  if (!port.exchange("ping", std::max(1, int(std::min(.25, watchdog / 3) * 1000)))["ok"].toBool()) {
    fail("UART heartbeat rejected");
  }
  nextPing = start + std::min(.1, watchdog / 4);
}
Row Experiment::call(QString cmd, bool allowRejected) {
  if (nextPing >= 0 && seconds() >= nextPing) {
    ping();
  }
  // 心跳维持期及 CAN 负载期，UART 请求用看门狗时限的 1/3（限于 1..500 ms）。
  const double timeout = nextPing >= 0 ? watchdog : canTimeout;
  // 高频查询另有状态、录波或表格记录；其他命令在发送前留计划，丢失回复仍可追溯。
  const bool recorded = cmd != "status" && !cmd.startsWith("trace get ") &&
                        !cmd.startsWith("table ");
  const int index = events.size();
  if (recorded) {
    events.append({{"t_s", seconds()}, {"command", cmd}, {"state", "planned"}});
  }
  auto r = port.exchange(cmd, timeout > 0 ? std::max(1, int(std::min(.5, timeout / 3) * 1000)) : 500);
  if (recorded) {
    events[index]["reply"] = r;
    events[index]["state"] =
        r.value("ok") == false ? "rejected" : "acknowledged";
  }
  if (!allowRejected && r.value("ok") == false) {
    fail(cmd + ": " + r.value("error").toString("rejected"));
  }
  return r;
}
Row Experiment::status(QString label) {
  auto r = call("status");
  auto log = r;
  log["label"] = label;
  log["t_s"] = seconds();
  statusRows.append(log);
  return r;
}
double Experiment::config(QString key) {
  return value(call("get " + key), "value");
}
void Experiment::set(QString key, double n) {
  const double before = config(key);
  const int index = events.size();
  events.append({{"t_s", seconds()},
                 {"parameter", key},
                 {"before", before},
                 {"requested", n},
                 {"state", "planned"}});
  const auto reply = call("set " + key + " " + decimal(n));
  events[index]["reply"] = reply;
  const double readback = config(key);
  events[index]["readback"] = readback;
  const bool matched = sameRamValue(readback, decimal(n).toDouble());
  events[index]["state"] = matched ? "verified" : "mismatch";
  if (!matched) {
    fail("RAM readback mismatch: " + key);
  }
}
void Experiment::recordParameters(const QStringList& keys) {
  // 允许被旧固件拒绝：缺失的键记 null，仍保留可用的运行记录。
  for (const auto& key : keys) {
    auto v = call("get " + key, true).value("value");
    parameters[key] = v.isUndefined() ? QJsonValue::Null : v;
  }
}
void Experiment::power(QString cmd) {
  powered = true;
  call(cmd);
}
// 相邻设备周期跨过的分频点记入 CSV 序号，导入时保留断点。
static qint64 appendStreamTrace(Rows& destination, const Rows& rows, const QString& label, int decimation) {
  qint64 sequence = 0, gaps = 0;
  quint32 previous = 0;
  for (auto row : rows) {
    const auto cycle = quint32(row["cycle"].toInteger());
    const quint32 delta = cycle - previous;
    if (sequence && decimation > 0 && delta != quint32(decimation)) {
      const auto missing = delta ? std::max(1u, (delta - 1) / quint32(decimation)) : 1u;
      sequence += missing;
      gaps += missing;
    }
    row["label"] = label;
    row["sample"] = sequence++;
    destination.append(row);
    previous = cycle;
  }
  return gaps;
}
void Experiment::abort() {
  if (powered) {
    // 先停本机心跳；急停只尽力写出，不代表固件已执行。
    nextPing = -1;
    if (can) {
      try {
        can->send(CAN_ESTOP);
      } catch (const std::exception& e) {
        note(QString("CAN estop: ") + e.what());
      }
    }
    note(port.emergencyStop() ? "Sent UART estop after abort. Verify bridge outputs are off."
                              : "UART estop write failed. Use the bench cutoff.");
  }
  if (!streamLabel_.isEmpty()) {
    try {
      // 急停先写出。其应答可能仍在接收队列，停止录波只尽力执行。
      port.exchange("trace stop", 100);
    } catch (const std::exception& e) {
      note(QString("Trace stop: ") + e.what());
    }
    const auto rows = port.takeTraceStream();
    if (!rows.isEmpty()) {
      const auto gaps = appendStreamTrace(traceRows, rows, streamLabel_, streamDecimation_);
      actions[streamLabel_] = Row{{"source", "uart_stream"}, {"aborted", true},
                                  {"decimation", streamDecimation_}, {"requested_decimation", requestedDecimation_},
                                  {"sample_gaps", gaps}};
    }
    streamLabel_.clear();
  }
}
Row Experiment::wait(QString label, Predicate done, double timeout, bool allowFault) {
  auto deadline = seconds() + timeout;
  while (seconds() < deadline) {
    auto r = status(label);
    if (done(r)) {
      return r;
    }
    if (!allowFault && r["state"] == "fault") {
      fail(label + ": axis fault");
    }
    // 轮询休眠最多约 50 ms，临近截止时按剩余时间缩短并向上取整到毫秒。
    QThread::msleep(static_cast<unsigned long>(std::ceil(1000 * std::clamp(deadline - seconds(), 0., .05))));
  }
  fail(label + ": timed out");
}
Rows Experiment::capture(QString label, double duration, double gap, bool healthy, Predicate bounds) {
  const int first = statusRows.size();
  const double started = seconds();
  const double deadline = started + duration;
  Rows rows;
  do {
    auto r = status(label);
    if (healthy && (r["state"] == "fault" || !flag(r, "fresh"))) {
      fail(label + ": stale sample or fault");
    }
    if (bounds && !bounds(r)) {
      fail(label + ": exceeded motion bounds or lost position control");
    }
    rows.append(r);
    // do-while 保证即使时长为零也至少取一个样本。
    QThread::msleep(static_cast<unsigned long>(std::ceil(1000 * std::clamp(deadline - seconds(), 0., gap))));
  } while (seconds() < deadline);
  double maximumGap = gap;
  for (int i = first + 1; i < statusRows.size(); ++i)
    maximumGap = std::max(maximumGap, value(statusRows[i], "t_s") -
                                          value(statusRows[i - 1], "t_s"));
  // 窗口按实际返回时间核对，首个应答迟到不能伪造起始覆盖。
  const bool begin = value(statusRows[first], "t_s") - started <= maximumGap;
  const bool end = deadline - value(statusRows.last(), "t_s") <= maximumGap;
  statusActions[label] =
      Row{{"source", "status_poll"},
          {"complete", true},
          {"first_index", first},
          {"last_index", statusRows.size() - 1},
          {"samples", rows.size()},
          {"duration_s", duration},
          {"window_start_s", started},
          {"window_end_s", deadline},
          {"sample_gaps", 0},
          {"event_coverage", Row{{"begin", begin}, {"end", end}}}};
  return rows;
}
Row Experiment::idle(QString label, double timeout) {
  auto r = wait(label, isIdle, timeout);
  powered = false;
  nextPing = -1;
  canTimeout = 0;
  return r;
}
void Experiment::stop(double timeout) {
  call("stop");
  // 受控停机期间只轮询 status，不再发 ping。
  nextPing = -1;
  idle("controlled_stop", timeout);
}
void Experiment::start(QString mode) {
  watchdog = config("command_timeout_ms") / 1000;
  if (!(watchdog > 0)) {
    fail("Invalid command watchdog");
  }
  // 先在主机侧检查新鲜反馈；固件仍会独立判定是否允许进入闭环。
  wait(
      "closed_loop_ready",
      [](const Row& r) {
        return isIdle(r) && flag(r, "fresh") && flag(r, "encoder_valid") && flag(r, "position_valid");
      },
      1);
  power("start " + mode);
  // 尽早发首个心跳；若启动往返已经耗尽看门狗时限，后面的状态确认仍会失败。
  ping();
  wait("start_" + mode, [&](const Row& r) { return r["state"] == mode && flag(r, "pwm"); }, 1);
}
void Experiment::armTrace(const QString& label, int decimation) {
  if (traceMode() == device::TraceMode::None) return;
  const auto command = "trace arm " + QString::number(decimation);
  if (!streamsTrace()) {
    call(command);
    return;
  }
  streamLabel_ = label;
  requestedDecimation_ = decimation;
  streamDecimation_ = 0;
  port.beginTraceStream();
  const auto reply = call(command);
  if (reply["trace"] != "arm" || value(reply, "tick_hz") != value(info, "tick_hz")) {
    fail(label + ": unexpected trace acknowledgement or timer frequency");
  }
  const double actual = number(reply["decimation"], "trace decimation", decimation, 10000);
  if (std::floor(actual) != actual) {
    fail(label + ": invalid trace decimation");
  }
  streamDecimation_ = int(actual);
}

// 流持续到主机停发请求，试验指标只使用触发动作的状态和保持窗口。
static Rows streamActionRows(const Rows& raw, const Row& action, double hz) {
  const auto command = action["command"].toString();
  const bool stop = command == "stop";
  // 数值为串口样本中的 AxisState。
  const int state = command.startsWith("pwm ") ? 1 : command.startsWith("iq ") ? 2 :
                    command.startsWith("move ") ? 3 : stop ? 5 : -1;
  const double duration = action["hold_s"].toDouble(infinity);
  Rows rows;
  quint64 elapsed = 0;
  quint32 previous = 0;
  for (qsizetype i = 0; i < raw.size(); ++i) {
    const auto& row = raw[i];
    const auto tick = quint32(row["tick"].toInteger());
    if (i) { elapsed += quint32(tick - previous); }
    previous = tick;
    if (elapsed / hz > duration) { break; }
    const int observed = row["state"].toInt(-1);
    if (stop && observed == 0) {
      rows.append(row);
      break;
    }
    if (state < 0 || observed == state) { rows.append(row); }
  }
  return rows;
}

// 记录真实间隔、丢样与动作事件覆盖；批准间隔缺失时严格路径不生成瞬态通过。
static void traceEvidence(Experiment& b, const Rows& rows, const QString& label,
                          Row& action) {
  const double hz = value(b.info, "tick_hz");
  double maximum = 0, duration = 0;
  for (int i = 1; i < rows.size(); ++i) {
    const double gap = quint32(quint32(value(rows[i], "tick")) -
                               quint32(value(rows[i - 1], "tick"))) /
                       hz;
    maximum = std::max(maximum, gap);
    duration += gap;
  }
  action["max_sample_interval_s"] =
      rows.size() >= 2 ? QJsonValue(maximum) : QJsonValue::Null;
  action["observed_duration_s"] = duration;
  const bool strict = b.settings["strict_execution"].toBool();
  const bool intervalRequired =
      b.settings.contains("required_sample_interval_s");
  bool enough = rows.size() >= 2 && !action["resolution_limited"].toBool();
  if (intervalRequired) {
    enough = rows.size() >= 2 && maximum > 0 &&
             maximum <= b.setting("required_sample_interval_s", 0, .000000001);
  } else if (strict) {
    enough = false;
  }
  const double permittedGaps = b.setting("max_sample_gaps", 0, 0);
  if (std::floor(permittedGaps) != permittedGaps) {
    fail("max_sample_gaps must be integral");
  }
  enough &= action["sample_gaps"].toDouble() <= permittedGaps;
  action["sampling_sufficient"] = enough;
  Row coverage;
  const auto command = action["command"].toString();
  if (!rows.isEmpty() && command.startsWith("iq ")) {
    const double target = command.mid(3).toDouble();
    coverage["begin"] = target != 0 && value(rows.first(), "iq") / target < .1;
    coverage["end"] = target != 0 && value(rows.last(), "iq") / target >= .9;
  } else if (!rows.isEmpty() && command == "stop") {
    coverage["begin"] = std::abs(value(rows.first(), "iq_ref")) > 0;
    coverage["end"] = std::abs(value(rows.last(), "iq_ref")) == 0 ||
                      rows.last()["state"] == 0;
  } else if (!rows.isEmpty() && command.startsWith("pwm ")) {
    const auto words = command.split(' ');
    bool active = false, off = false;
    for (const auto& row : rows) {
      bool duty = row["state"] == 1;
      bool zero = row["state"] == 0;
      for (int phase = 0; phase < 3; ++phase) {
        const auto key = QStringList{"da", "db", "dc"}[phase];
        duty &=
            row[key].isDouble() && words.size() == 5 &&
            std::abs(row[key].toDouble() - words[phase + 1].toDouble()) <= .002;
        zero &= row[key].isDouble() && row[key].toDouble() == 0;
      }
      active |= duty;
      off |= active && zero;
    }
    // 关桥可由同一次执行的状态读回确认，但不能据此推断实际门极边沿。
    for (const auto& row : b.statusRows)
      if (row["label"] == label + "_auto_off" && isIdle(row)) off = true;
    coverage["begin"] = active;
    coverage["end"] = active && off;
    action["event_coverage_basis"] =
        Row{{"begin", "trace_pwm"}, {"end", "trace_or_auto_off_status"}};
  } else if (!rows.isEmpty() && command.startsWith("move ")) {
    const double target = command.mid(5).toDouble();
    bool moving = false;
    for (const auto& row : rows) {
      moving |= row["state"] == 3 && target != 0 &&
                (row["velocity_ref"].toDouble() * target > 0 ||
                 row["acceleration_ref"].toDouble() * target > 0);
    }
    const auto& last = rows.last();
    coverage["begin"] = moving;
    coverage["end"] = moving && (last["state"] == 3 || last["state"] == 0) &&
                      last["velocity_ref"].isDouble() &&
                      last["acceleration_ref"].isDouble() &&
                      last["position_error"].isDouble() &&
                      last["velocity_ref"].toDouble() == 0 &&
                      last["acceleration_ref"].toDouble() == 0 &&
                      std::abs(last["position_error"].toDouble()) <=
                          b.setting("max_position_error_turns");
    action["event_coverage_basis"] =
        Row{{"begin", "trace_motion"}, {"end", "trace_reference_stopped"}};
  }
  action["event_coverage"] = coverage;
  auto requiredEvents = b.settings["required_event_coverage"].toArray();
  if (strict &&
      (command.startsWith("iq ") || command == "stop" ||
       command.startsWith("pwm ") || command.startsWith("move ")) &&
      requiredEvents.isEmpty()) {
    requiredEvents = {"begin", "end"};
  }
  bool covered = true;
  for (const auto& event : requiredEvents) {
    covered &= event.isString() && coverage[event.toString()].toBool();
  }
  action["event_coverage_sufficient"] = covered;
  action["evidence_sufficient"] = enough && covered;
}
Rows Experiment::trace(QString label, Row action) {
  if (traceMode() == device::TraceMode::None) {
    action["source"] = "unavailable";
    action["evidence_sufficient"] = false;
    actions[label] = action;
    pending(label + "_trace_resolution",
            "Firmware provides no trace. Use an external oscilloscope for "
            "transient evidence.");
    return {};
  }
  if (streamsTrace()) {
    if (streamLabel_ != label) { fail(label + ": trace was not armed"); }
    if (call("trace stop")["trace"] != "stop") { fail(label + ": unexpected trace stop acknowledgement"); }
    const auto rows = streamActionRows(port.takeTraceStream(), action, value(info, "tick_hz"));
    streamLabel_.clear();
    const auto gaps = appendStreamTrace(traceRows, rows, label, streamDecimation_);
    const bool limited = streamDecimation_ > requestedDecimation_ || gaps != 0;
    action["source"] = "uart_stream";
    action["decimation"] = streamDecimation_;
    action["requested_decimation"] = requestedDecimation_;
    action["sample_gaps"] = gaps;
    action["resolution_limited"] = limited;
    traceEvidence(*this, rows, label, action);
    actions[label] = action;
    if (rows.isEmpty()) {
      if (settings["strict_execution"].toBool()) {
        pending(label + "_trace_resolution",
                "No trace samples in the action window");
        throw PendingEvidence(
            (label + ": no trace samples in the action window").toStdString());
      }
      fail(label + ": no trace samples in the action window");
    }
    if (rows.size() < 2 && settings["strict_execution"].toBool()) {
      pending(label + "_trace_samples",
              "At least two samples are needed for transient evidence");
    } else {
      check(label + "_trace_samples", rows.size() >= 2, rows.size());
    }
    if (limited || !action["evidence_sufficient"].toBool()) {
      pending(label + "_trace_resolution",
              "Actual interval, sample gaps or event coverage limit transient "
              "evidence");
    }
    metrics[label] = traceMetrics(rows, value(info, "tick_hz"));
    return rows;
  }
  const auto s = wait(label, [](const Row& r) { return flag(r, "trace_ready"); }, 2);
  int count = int(number(s.value("trace_count"), "trace_count", 0, 64));
  Rows rows;
  for (int i = 0; i < count; ++i) {
    auto r = call("trace get " + QString::number(i));
    r.remove("ok");
    rows << r;
    r["label"] = label;
    r["sample"] = i;
    traceRows << r;
  }
  // 64 点是固件记录深度；不足仍保存已读点，但检查项会失败。
  if (count < 64 && settings["strict_execution"].toBool()) {
    pending(label + "_trace_length",
            "Incomplete cached trace; retain observed samples only");
    if (rows.isEmpty()) {
      throw PendingEvidence(
          (label + ": no cached trace samples").toStdString());
    }
  } else {
    check(label + "_trace_length", count == 64, count);
  }
  metrics[label] = traceMetrics(rows, value(info, "tick_hz"));
  if (!action.isEmpty()) {
    action["sample_gaps"] = 0;
    traceEvidence(*this, rows, label, action);
    actions[label] = action;
    if (!action["evidence_sufficient"].toBool()) {
      pending(label + "_trace_resolution",
              "Actual interval or event coverage limits transient evidence");
    }
  }
  return rows;
}
static QJsonArray jsonRows(const Rows& rows) {
  QJsonArray a;
  for (const auto& r : rows) {
    a.append(r);
  }
  return a;
}
int Experiment::save(QString path, QString error) {
  // 检查项优先级 fail > pending > pass；error 非空时强制 fail。
  QString result = "pass";
  for (const auto& c : checks) {
    if (c["status"] == "fail") {
      result = "fail";
      break;
    }
    if (c["status"] == "pending") {
      result = "pending";
    }
  }
  if (!error.isEmpty()) {
    result = "fail";
  }
  QDir dir(path);
  writeCsv(dir.filePath("status.csv"), statusRows);
  writeCsv(dir.filePath("trace.csv"), traceRows);
  writeCsv(dir.filePath("tables.csv"), tableRows);
  writeCsv(dir.filePath("can.csv"), canRows);
  writeJson(dir.filePath("result.json"),
            {{"stage", stage},
             {"timestamp", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
             {"result", result},
             {"error", error.isEmpty() ? QJsonValue::Null : QJsonValue(error)},
             {"info", info},
             {"profile", profile},
             {"checks", jsonRows(checks)},
             {"metrics", metrics},
             {"events", jsonRows(events)},
             {"runtime_parameters", parameters},
             {"trace_actions", actions},
             {"status_actions", statusActions}});
  print(result.toUpper() + " " + stage + " -> " + path + (error.isEmpty() ? QString() : " (" + error + ")"));
  return result == "fail";
}
namespace {
// 新单项入口用严格执行器；旧 cal/iq-step 与 P0–P6 保留旧固件适配语义。
int runSingleTrial(const Arguments& args, Console& port) {
  guide::ExecutionRequest request;
  request.task = args.action;
  request.trial = args.action;
  request.origin = guide::ExecutionOrigin::Cli;
  if (args.has("profile")) {
    request.profile = loadJson(args.require("profile"));
  }
  const bool allowDualCan =
      args.action == "can-load" || args.action == "can-watchdog";
  const auto target = resolveDeviceTarget(args, allowDualCan);
  const QStringList strings{"fault", "key", "can-interface", "can-channel"};
  const QStringList metadata{
      "port",          "can-node", "profile",    "out",
      "uid",           "assembly", "firmware",   "approval-source",
      "approval-file", "supply",   "mechanical", "parameters",
      "values",        "dry-run",  "power",      "max-duration-s"};
  for (auto it = args.options.begin(); it != args.options.end(); ++it) {
    if (metadata.contains(it.key())) {
      continue;
    }
    if ((it.key() == "can-interface" || it.key() == "can-channel") &&
        !args.action.startsWith("can-")) {
      continue;
    }
    auto key = it.key();
    key.replace('-', '_');
    request.options[key] =
        strings.contains(it.key())
            ? QJsonValue(it.value())
            : QJsonValue(args.numeric(it.key(), -infinity, infinity));
  }
  if (args.has("duty-a") || args.has("duty-b") || args.has("duty-c")) {
    request.options["duty"] =
        QJsonArray{args.numeric("duty-a", 0, 1), args.numeric("duty-b", 0, 1),
                   args.numeric("duty-c", 0, 1)};
  }
  if (args.has("values")) {
    request.options["values"] = loadJson(args.require("values"));
  }
  if (args.has("max-duration-s")) {
    request.max_duration_s = args.numeric(
        "max-duration-s", std::numeric_limits<double>::min(), 1800);
  }
  if (args.has("dry-run") || !target.isSet()) {
    print("Trial: " + args.action + "\nNo transport opened.");
    printJson({{"trial", request.trial},
               {"profile", request.profile},
               {"options", request.options},
               {"max_duration_s", request.max_duration_s}});
    return 0;
  }
  request.directory = args.get("out");
  request.board_uid = args.get("uid");
  request.firmware = args.get("firmware");
  request.assembly = args.get("assembly");
  request.confirmed = args.has("power");
  if (args.has("parameters")) {
    request.parameters = loadJson(args.require("parameters"));
  }
  if (args.has("supply")) request.supply = loadJson(args.require("supply"));
  if (args.has("mechanical"))
    request.mechanical = loadJson(args.require("mechanical"));
  if (args.has("approval-file")) {
    const auto approvals =
        loadJson(args.require("approval-file"))["approvals"].toObject();
    for (auto it = approvals.begin(); it != approvals.end(); ++it) {
      auto approval = it.value().toObject();
      if (approval["approved"] != true) continue;
      approval["id"] = it.key();
      request.approval_conditions.append(approval);
    }
  }
  if (args.has("approval-source")) {
    // 专家针对本次执行声明已核对引用；字符串本身不能证明目录准入或任何实板依赖通过。
    request.approval_conditions.append(
        Row{{"id", "cli-expert-declaration"},
            {"approved", true},
            {"source", args.require("approval-source")},
            {"source_kind", "expert-declaration"},
            {"software_verified", false}});
    print(
        "--approval-source "
        "是专家声明；此入口未软件核验目录型批准或实板依赖，不构成板型验收通过"
        "。");
  }
  openDevice(args, port, allowDualCan);
  // 显式端口但无新目录仅做只读准备，不会发送下一项或任何输出命令。
  if (request.directory.isEmpty()) {
    printJson(
        {{"info", port.exchange("info")},
         {"status", port.exchange("status")},
         {"message",
          "只读准备；实际执行需新 --out、当前身份/参数及适用批准来源。"}});
    return 0;
  }
  std::atomic_bool cancel{false};
  const auto result = guide::run(request, port, cancel);
  printJson(result.execution);
  if (!result.message.isEmpty()) {
    print(result.message);
  }
  return result.success ? 0 : 1;
}
}  // namespace
// 离线演练不创建输出目录，也不打开串口或 CAN。
int runExperiment(const Arguments& a, Console& port) {
  if (a.command == "trial" && a.action != "cal" && a.action != "iq-step") {
    return runSingleTrial(a, port);
  }
  Row profile;
  QString stage = a.command;
  double captureSeconds = 0;
  if (stage == "capture") {
    // 上限 600 s，避免无人值守时长时间占用通信链路。
    captureSeconds = a.numeric("seconds", std::numeric_limits<double>::min(), 600);
    requireDeviceTarget(a);
  } else if (stage == "trial") {
    // 标定试验的超时约束标定等待窗口，电流阶跃的超时约束受控停机窗口。
    Row settings{
        {"action", a.action},
        {"timeout_s", a.numeric("timeout-s", a.action == "cal" ? .5 : .1, a.action == "cal" ? 1800 : 30)}};
    if (a.action == "cal") {
      auto kind = a.positional.first();
      if (!QStringList{"r", "l", "commutation", "encoder", "cogging"}.contains(kind)) {
        throw UsageError("Unknown calibration");
      }
      settings["kind"] = kind;
    } else {
      auto amps = a.numeric("amps", -100, 100);
      if (!amps) {
        throw UsageError("Expected nonzero --amps");
      }
      auto d = a.has("trace-decimation") ? a.numeric("trace-decimation", 1, 500) : 16;
      auto hold = a.numeric("hold-s", .2, 5);
      // 是否要求固定点数取决于实机录波协议，连接后再核对保持窗口。
      if (std::floor(d) != d) {
        throw UsageError("Trace decimation must be integral");
      }
      settings["trace_decimation"] = d;
      settings["amps"] = amps;
      settings["hold_s"] = hold;
      settings["max_iq_error_a"] = a.numeric("max-iq-error-a", std::numeric_limits<double>::min(), 100);
      settings["max_id_a"] = a.numeric("max-id-a", std::numeric_limits<double>::min(), 100);
    }
    profile["trial"] = settings;
    const auto target = resolveDeviceTarget(a);
    if (a.has("dry-run") || !target.isSet()) {
      print("Trial: " + a.action + "\nNo transport opened.");
      printJson(settings);
      return 0;
    }
    if (!a.has("power")) {
      throw UsageError("Live trials require --power");
    }
  } else {
    stage = a.positional.first();
    if (!stageDescriptions().contains(stage)) {
      throw UsageError("Expected stage P0-P6");
    }
    const auto target = resolveDeviceTarget(a, stage == "P6");
    if (a.has("dry-run") || !target.isSet()) {
      print(stage + " " + stageDescriptions()[stage].join("\n") + "\nNo transport opened.");
      return 0;
    }
    if (stage > "P1" && !a.has("power")) {
      // P0/P1 不使能输出（P1 会校零）；已校验阶段名，可以直接按字符串比较。
      throw UsageError("Powered stages require --power");
    }
    // 默认台架配置编入 EXE 资源。
    profile = loadJson(a.get("profile", ":/bench-profile.example.json"));
  }
  const bool allowDualCan = stage == "P6";
  requireDeviceTarget(a, allowDualCan);
  const auto path = a.require("out");
  QFileInfo out(path);
  // 输出目录必须新建，避免本次结果与旧记录混在一起。
  if (!QDir().mkpath(out.absolutePath()) || !out.dir().mkdir(out.fileName())) {
    fail("Expected a new output directory: " + path);
  }
  Experiment b(stage, profile, port);
  // 阶段描述的首项是标题，其余是本流程无法代测的台架证据。
  for (const auto& item : stageDescriptions().value(stage).mid(1)) {
    b.pending(item, "record bench measurements and supporting evidence");
  }
  QString error;
  try {
    openDevice(a, port, allowDualCan);
    b.info = b.call("info");
    const auto initial = b.status("initial");
    // trial 由后续就绪查询和启动流程判断能否运行；其他实机入口在此要求关桥且未 armed。
    if (stage != "trial" && !isIdle(initial)) {
      fail("Begin with axis idle and PWM off");
    }
    if (stage == "P6" && (port.isCan() || a.has("can-interface"))) {
      // 节点地址由固件配置决定，须为 1–127 的整数。
      const double node = b.config("can_node_id");
      if (node < 1 || node > 127 || std::floor(node) != node) {
        fail("Invalid firmware CAN node ID");
      }
      b.can = port.borrowCanLink(int(node));
      if (!b.can) {
        b.can = CanLink::open(a.require("can-interface"),
                              a.require("can-channel"), int(node));
      }
    }
    if (stage == "capture") {
      b.capture("passive", captureSeconds, .1, false);
    } else if (stage == "trial") {
      runTrial(b);
    } else {
      runStage(b);
    }
  } catch (const std::exception& e) {
    error = QString::fromUtf8(e.what());
  }
  // 即使正常返回，只要本轮曾尝试使能输出且尚未确认 IDLE，也要先尝试急停再存记录。
  b.abort();
  return b.save(path, error);
}
}  // namespace bench
