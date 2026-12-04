/** @file task_execution_test.cpp
 *  @brief 通过真实公开执行接口与外部假串口验证单项任务边界。
 */

#include "hardware_guide/task_execution.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QTemporaryDir>
#include <QThread>
#include <algorithm>
#include <cstdio>

#include "cli/cli.hpp"

namespace {
void require(bool condition, const char* message) {
  if (!condition) {
    bench::fail(message);
  }
}

class Board : public bench::Console {
 public:
  QStringList calls;
  QString uid = "00112233445566778899aabb";
  bool active = false;
  QString lose;
  QString attempt;
  bool staleAfterLoss = false;
  bool plannedBeforeSend = false;
  bool rejectStop = false;
  bool mismatchSet = false;
  bool floatReadback = false;
  double mismatchOffset = .1;
  bool zeroActive = false;
  bool lateCleanupStatus = false;
  int delayMs = 0;
  int calibrationFailure = 0;
  QList<int> timeouts;
  std::atomic_bool* cancelOnActive = nullptr;
  bench::Row parameters{{"bus_voltage_v", 24},
                        {"current_limit_a", 2},
                        {"trip_current_a", 4},
                        {"phase_resistance_ohm", .1},
                        {"pole_pairs", 7},
                        {"calibration_voltage_v", 1},
                        {"calibration_current_a", 1},
                        {"calibration_resistance_target_a", 0},
                        {"calibration_resistance_max_beta_ratio", .15},
                        {"calibration_settle_s", .1},
                        {"calibration_speed_turns_s", .5},
                        {"torque_constant_nm_per_a", .1},
                        {"torque_limit_nm", .1},
                        {"velocity_limit_turns_s", .5},
                        {"position_kp", 1},
                        {"command_timeout_ms", 200}};
  void open(const QString&) override { calls << "open"; }
  bench::Row exchange(const QString& command, int timeout) override {
    calls.append(command);
    timeouts << timeout;
    if (delayMs) {
      QThread::msleep(delayMs);
    }
    if (command == "info") {
      return {{"ok", true},
              {"board_uid", uid},
              {"fw", 4},
              {"build_revision", "fixture-build"},
              {"build_type", "Debug"},
              {"tick_hz", 170000000}};
    }
    if (command == "status") {
      if ((active || zeroActive) && cancelOnActive) {
        cancelOnActive->store(true);
      }
      return {{"ok", true},
              {"state", active ? "calibration" : "idle"},
              {"pwm", active},
              {"armed", active},
              {"zero_active", zeroActive},
              {"fresh", true},
              {"fault", 0},
              {"board_fault", 0},
              {"zero", QJsonArray{!zeroActive, !zeroActive, !zeroActive}},
              {"cal_failure", calibrationFailure},
              {"config_error", false}};
    }
    if (command.startsWith("get ")) {
      const auto key = command.mid(4);
      return parameters.contains(key)
                 ? bench::Row{{"ok", true},
                              {"value",
                               floatReadback
                                   ? double(float(parameters[key].toDouble()))
                                   : parameters[key].toDouble()}}
                 : bench::Row{{"ok", false}, {"error", "unsupported"}};
    }
    if (command == "ready r") {
      return {{"ok", true}, {"ready", true}, {"reason", "ready"}};
    }
    if (command.startsWith("set ")) {
      const auto key = command.section(' ', 1, 1);
      parameters[key] = command.section(' ', 2).toDouble() +
                        (mismatchSet ? mismatchOffset : 0);
      return {{"ok", true}};
    }
    if (command == "cal r") {
      active = true;
      calibrationFailure = 0;
      if (!attempt.isEmpty()) {
        const auto operations = bench::loadJson(QDir(attempt).filePath(
            "execution.json"))["operations"]
                                    .toArray();
        plannedBeforeSend = !operations.isEmpty() &&
                            operations.last()["command"] == command &&
                            operations.last()["state"] == "planned";
      }
      if (lose == command) {
        if (staleAfterLoss) {
          active = false;
        }
        bench::fail("cal reply lost");
      }
      return {{"ok", true}};
    }
    if (command == "zero") {
      zeroActive = true;
      return {{"ok", true}};
    }
    if (command == "stop") {
      if (active) calibrationFailure = 2;
      active = false;
      zeroActive = false;
      if (lateCleanupStatus) {
        delayMs = 300;
      }
      if (lose == command) {
        bench::fail("stop reply lost");
      }
      return {{"ok", !rejectStop}};
    }
    bench::fail("unexpected command: " + command);
  }
  bool emergencyStop() override {
    calls << "estop";
    return true;
  }
};

// 外部流式板卡实现 begin/take，执行器不能把录波留在包装器自身的 Console 中。
class StreamingBoard : public Board {
 public:
  int begins = 0, takes = 0, sampleCount = 8;
  bool collecting = false, current = false;
  double target = 0;
  std::atomic_bool* cancelOnArm = nullptr;

  void beginTraceStream() override {
    ++begins;
    collecting = true;
  }
  bench::Rows takeTraceStream() override {
    ++takes;
    collecting = false;
    bench::Rows rows;
    for (int i = 0; i < sampleCount; ++i) {
      rows.append({{"tick", i * 136000},
                   {"cycle", i * 16},
                   {"state", 2},
                   {"iq", i ? target : 0},
                   {"iq_ref", target},
                   {"id", 0},
                   {"da", .5},
                   {"db", .5},
                   {"dc", .5}});
    }
    return rows;
  }
  bench::Row exchange(const QString& command, int timeout) override {
    if (command == "info") {
      auto info = Board::exchange(command, timeout);
      info["trace_stream"] = 1;
      return info;
    }
    if (command == "status") {
      auto row = Board::exchange(command, timeout);
      row["state"] = current ? "current" : "idle";
      row["pwm"] = current;
      row["encoder_valid"] = true;
      row["position_valid"] = true;
      row["iq"] = current ? target : 0;
      row["iq_ref"] = current ? target : 0;
      row["id"] = 0;
      row["deadline_margin"] = 10;
      return row;
    }
    if (command == "stop") {
      current = false;
      return Board::exchange(command, timeout);
    }
    calls << command;
    timeouts << timeout;
    if (command == "ready current") {
      return {{"ok", true}, {"ready", true}, {"reason", "ready"}};
    }
    if (command == "start current") {
      current = true;
      target = 0;
      return {{"ok", true}};
    }
    if (command == "ping") {
      return {{"ok", true}};
    }
    if (command.startsWith("iq ")) {
      target = command.mid(3).toDouble();
      if (lose == command) {
        bench::fail("Iq reply lost");
      }
      return {{"ok", true}};
    }
    if (command.startsWith("trace arm ")) {
      if (cancelOnArm) {
        cancelOnArm->store(true);
      }
      return {{"ok", true},
              {"trace", "arm"},
              {"decimation", 16},
              {"tick_hz", 170000000}};
    }
    if (command == "trace stop") {
      return {{"ok", true}, {"trace", "stop"}};
    }
    calls.removeLast();
    timeouts.removeLast();
    return Board::exchange(command, timeout);
  }
};

guide::ExecutionRequest controlled(const QString& root, const QString& name,
                                   Board& board) {
  guide::ExecutionRequest request;
  request.task = name;
  request.trial = "cal-cancel";
  request.directory = QDir(root).filePath(name);
  request.board_uid = board.uid;
  request.firmware = "fixture-build/Debug";
  request.assembly = "manual-assembly";
  request.parameters = board.parameters;
  request.confirmed = true;
  board.attempt = request.directory;
  return request;
}

void identify(const QString& root) {
  guide::ExecutionRequest request;
  request.task = "board-identify";
  request.trial = "identify";
  request.directory = QDir(root).filePath("identify");
  Board board;
  std::atomic_bool cancel{false};
  const auto result = guide::run(request, board, cancel);
  require(result.success && result.stop_confirmed && !result.output_unknown,
          "identify failed");
  require(result.board_uid == board.uid &&
              board.calls == QStringList{"info", "status"},
          "identify ran a subsequent action");
  require(bench::loadJson(
              QDir(request.directory).filePath("execution.json"))["source"] ==
              "device",
          "device execution record missing");
}
void calibrationCancel(const QString& root) {
  guide::ExecutionRequest request;
  request.task = "cancel-calibration";
  request.trial = "cal-cancel";
  request.directory = QDir(root).filePath("cal-cancel");
  Board board;
  request.board_uid = board.uid;
  request.firmware = "fixture-build/Debug";
  request.assembly = "manual-assembly";
  request.parameters = board.parameters;
  request.confirmed = true;
  std::atomic_bool cancel{false};
  const auto result = guide::run(request, board, cancel);
  require(result.success && result.stop_confirmed && !result.output_unknown,
          "cal-cancel failed");
  require(board.calls.count("cal r") == 1 && board.calls.count("stop") == 1 &&
              !board.active,
          "cal-cancel repeated or did not stop");
  const auto record =
      bench::loadJson(QDir(request.directory).filePath("execution.json"));
  require(!record["operations"].toArray().isEmpty(),
          "side effects were not recorded");
  require(
      bench::loadJson(request.directory + "/result.json")["result"] == "pass",
      "actual cancellation, not only shutdown, must pass");
}
void float32Readback(const QString& root) {
  Board board;
  board.floatReadback = true;
  auto request = controlled(root, "float32-readback", board);
  request.trial = "parameters";
  request.options["values"] = bench::Row{{"position_kp", .123456789}};
  std::atomic_bool cancel{false};
  const auto result = guide::run(request, board, cancel);
  require(result.success && result.stop_confirmed && !result.output_unknown,
          "float32 RAM readback was not accepted");
  const QString write = "set position_kp 0.123456789";
  require(board.calls.count(write) == 1 && !board.calls.contains("save"),
          "RAM write was repeated or saved");
  const auto afterWrite = board.calls.mid(board.calls.indexOf(write) + 1);
  require(afterWrite.count("get position_kp") == 2,
          "expected one immediate RAM readback and one final snapshot read");
  const auto operations = result.execution["operations"].toArray();
  require(std::any_of(operations.begin(), operations.end(),
                      [](const QJsonValue& operation) {
                        return operation["before"] == 1 &&
                               operation["requested"] == .123456789 &&
                               float(operation["readback"].toDouble()) ==
                                   float(.123456789);
                      }),
          "float32 write/readback record missing");
}
void smallValueMismatch(const QString& root) {
  Board board;
  board.mismatchSet = true;
  board.mismatchOffset = 1e-9;
  auto request = controlled(root, "small-value-mismatch", board);
  request.trial = "parameters";
  request.options["values"] = bench::Row{{"torque_limit_nm", 1e-9}};
  std::atomic_bool cancel{false};
  const auto result = guide::run(request, board, cancel);
  require(!result.success && result.stop_confirmed && !result.output_unknown,
          "small RAM mismatch passed as numerical tolerance");
  require(board.calls.count("set torque_limit_nm 1e-09") == 1 &&
              !board.calls.contains("save"),
          "mismatched write was retried or saved");
}
void lostAcknowledgements(const QString& root) {
  Board board;
  board.lose = "cal r";
  board.staleAfterLoss = true;
  auto request = controlled(root, "lost-cal-ack", board);
  std::atomic_bool cancel{false};
  const auto result = guide::run(request, board, cancel);
  require(!result.success && result.output_unknown && !result.stop_confirmed &&
              !result.cancelled,
          "lost acknowledgement accepted a late stopped state");
  const auto afterLoss = board.calls.mid(board.calls.indexOf("cal r") + 1);
  require(
      afterLoss == QStringList{"estop"} && board.plannedBeforeSend,
      "desynchronized transport was queried or command plan was not durable");

  Board stopBoard;
  std::atomic_bool stopCancel{false};
  stopBoard.cancelOnActive = &stopCancel;
  stopBoard.lose = "stop";
  auto stopRequest = controlled(root, "lost-stop-ack", stopBoard);
  const auto stopped = guide::run(stopRequest, stopBoard, stopCancel);
  require(
      stopped.cancelled && stopped.output_unknown && !stopped.stop_confirmed,
      "lost stop acknowledgement counted as safe cancellation");
  require(stopBoard.calls.mid(stopBoard.calls.indexOf("stop") + 1) ==
              QStringList{"estop"},
          "stop loss consumed a late status as confirmation");
}
void zeroCancellation(const QString& root) {
  Board board;
  std::atomic_bool cancel{false};
  board.cancelOnActive = &cancel;
  auto request = controlled(root, "zero-cancel", board);
  request.trial = "zero-noise";
  request.options = {{"max_zero_noise_a", .01}, {"noise_s", 1}};
  const auto result = guide::run(request, board, cancel);
  require(result.cancelled && result.stop_confirmed && !result.output_unknown &&
              !board.zeroActive,
          "zero cancellation did not confirm zero_active=0");
  require(board.calls.count("zero") == 1 && board.calls.count("stop") == 1,
          "zero cancellation retried or did not stop");
}
void permissionsAndAttempt(const QString& root) {
  Board board;
  auto request = controlled(root, "forbidden-profile-values", board);
  request.trial = "parameters";
  request.profile["trial"] =
      bench::Row{{"values", bench::Row{{"pwm_hz", 40000}}}};
  std::atomic_bool cancel{false};
  const auto rejected = guide::run(request, board, cancel);
  require(!rejected.success && board.calls.isEmpty(),
          "profile bypassed GUI parameter boundary");

  // 验证 GUI 放开后的电流环与位置外环参数均可通过核对并写入 RAM。
  Board tunedBoard;
  const bench::Row expandedValues{
      {"current_bandwidth_hz", 320},
      {"iq_slew_a_s", 45},
      {"deadtime_comp_v", .12},
      {"resistance_feedforward_enabled", 1},
      {"position_ki", 0.25},
      {"position_kd", 0.04},
      {"position_integral_limit_nm", 0.3},
      {"trajectory_velocity_turns_s", 12},
      {"trajectory_accel_turns_s2", 30},
  };
  for (auto it = expandedValues.begin(); it != expandedValues.end(); ++it) {
    tunedBoard.parameters[it.key()] = 0;
  }
  auto tuned = controlled(root, "gui-expanded-tuning-values", tunedBoard);
  tuned.trial = "parameters";
  tuned.options["values"] = expandedValues;
  const auto expanded = guide::run(tuned, tunedBoard, cancel);
  require(expanded.success && expanded.stop_confirmed &&
              !expanded.output_unknown &&
              guide::guiAllowsParameter("current_bandwidth_hz") &&
              guide::guiAllowsParameter("position_ki") &&
              !guide::guiAllowsParameter("pwm_hz"),
          "expanded GUI tuning keys must pass whitelist and read back cleanly");

  request.trial = "rate-step";
  request.directory = QDir(root).filePath("forbidden-rate");
  require(!guide::run(request, board, cancel).success && board.calls.isEmpty(),
          "GUI rate-step bypassed parameter permissions");
  request = controlled(root, "existing-attempt", board);
  require(QDir().mkpath(request.directory), "existing attempt fixture failed");
  const auto marker = QDir(request.directory).filePath("execution.json");
  bench::writeJson(marker, {{"owner", "session"}});
  const auto existing = guide::run(request, board, cancel);
  require(!existing.success && existing.artifacts.isEmpty() &&
              bench::loadJson(marker)["owner"] == "session",
          "executor overwrote an existing attempt sidecar");
}
void compensationCaptureBudget(const QString& root) {
  Board board;
  auto request = controlled(root, "oversized-compensation", board);
  request.trial = "compensation";
  request.origin = guide::ExecutionOrigin::Cli;
  request.options = {{"key", "deadtime_comp_v"},
                     {"comparison_speed_turns_s", .1},
                     {"comparison_s", 8}};
  std::atomic_bool cancel{false};
  const auto result = guide::run(request, board, cancel);
  require(!result.success && result.message.contains("总时限") &&
              board.calls.isEmpty(),
          "four captures exceeding the deadline must be rejected before "
          "changing compensation");
}
void confirmationAndFirmwareReady(const QString& root) {
  {
    Board board;
    auto request = controlled(root, "unconfirmed-cal", board);
    request.confirmed = false;
    std::atomic_bool cancel{false};
    const auto result = guide::run(request, board, cancel);
    require(!result.success && result.message.contains("确认") &&
                board.calls.isEmpty(),
            "unconfirmed controlled execution must fail before opening port");
  }
  {
    struct NotReadyBoard : public Board {
      bench::Row exchange(const QString& command, int timeout) override {
        if (command == "ready r") {
          calls << command;
          return {{"ok", true}, {"ready", false}, {"reason", "trip_current"}};
        }
        return Board::exchange(command, timeout);
      }
    } board;
    auto request = controlled(root, "not-ready-cal", board);
    std::atomic_bool cancel{false};
    const auto result = guide::run(request, board, cancel);
    require(!result.success && result.message.contains("trip_current") &&
                !board.calls.contains("cal r"),
            "firmware readiness refusal must block output command");
  }
  {
    Board board;
    const auto request = controlled(root, "single-info-cal", board);
    std::atomic_bool cancel{false};
    const auto result = guide::run(request, board, cancel);
    require(result.success && board.calls.count("info") == 1 &&
                board.calls.count("ready r") == 1 &&
                !board.calls.contains("get bus_voltage_v") &&
                !board.calls.contains("get position_kp"),
            "execution must query info/ready once without per-command verify");
  }
  {
    StreamingBoard board;
    auto request = controlled(root, "single-info-iq-step", board);
    request.trial = "iq-step";
    request.options = {{"amps", .25},
                       {"hold_s", .2},
                       {"timeout_s", 1},
                       {"trace_decimation", 16},
                       {"max_iq_error_a", .02},
                       {"max_id_a", .02},
                       {"required_sample_interval_s", .001}};
    std::atomic_bool cancel{false};
    const auto result = guide::run(request, board, cancel);
    const int startIndex = board.calls.indexOf("start current");
    require(result.success && board.calls.count("info") == 1 &&
                startIndex >= 0 && board.calls.count("ready current") == 2 &&
                !board.calls.mid(startIndex + 1).contains("ready current"),
            "iq-step must query info once and must not resend ready/verify "
            "before iq");
  }
}
void cascadeParameterOrderingAndWrite(const QString& root) {
  Board board;
  board.parameters["outer_loop_mode"] = 0;
  board.parameters["cascade_position_kp"] = 0;
  board.parameters["velocity_kp"] = 0;
  board.parameters["velocity_ki"] = 0;
  auto request = controlled(root, "cascade-parameter-write", board);
  request.trial = "parameters";
  request.parameters = board.parameters;
  request.options["values"] =
      bench::Row{{"trip_current_a", 6},  {"current_limit_a", 3},
                 {"outer_loop_mode", 1}, {"cascade_position_kp", 8},
                 {"velocity_kp", 0.05},  {"velocity_ki", 0.5}};
  std::atomic_bool cancel{false};
  const auto result = guide::run(request, board, cancel);
  require(result.success && result.stop_confirmed && !result.output_unknown,
          "cascade outer-loop parameters must be writable without unit table "
          "drift");
  int trip = -1, current = -1, velKp = -1, mode = -1;
  for (int i = 0; i < board.calls.size(); ++i) {
    if (board.calls[i].startsWith("set trip_current_a ")) trip = i;
    if (board.calls[i].startsWith("set current_limit_a ")) current = i;
    if (board.calls[i].startsWith("set velocity_kp ")) velKp = i;
    if (board.calls[i].startsWith("set outer_loop_mode ")) mode = i;
  }
  require(trip >= 0 && current > trip && velKp > current && mode > velKp,
          "parameter write ordering must raise limits before gains and switch "
          "outer_loop_mode last");
}
void invalidCalibration(const QString& root) {
  Board board;
  auto request = controlled(root, "invalid-cal-kind", board);
  request.trial = "cal";
  request.options = {{"kind", "r\nset pwm_hz 40000"}, {"timeout_s", 1}};
  std::atomic_bool cancel{false};
  const auto result = guide::run(request, board, cancel);
  require(!result.success && board.calls.isEmpty(),
          "unbounded calibration kind reached transport");
}
void lateResponseBudget(const QString& root) {
  Board board;
  board.delayMs = 100;
  guide::ExecutionRequest request;
  request.task = "late-identify";
  request.trial = "identify";
  request.directory = QDir(root).filePath(request.task);
  request.max_duration_s = .05;
  std::atomic_bool cancel{false};
  const auto result = guide::run(request, board, cancel);
  require(!result.success && result.output_unknown && !result.stop_confirmed,
          "reply beyond absolute request budget was treated as synchronized");
  require(board.calls == QStringList{"info"} && board.timeouts.first() <= 50,
          "budget expiry sent a subsequent request or exceeded the transport "
          "timeout");
}
void streamedCleanup(const QString& root) {
  StreamingBoard board;
  std::atomic_bool cancel{false};
  board.cancelOnArm = &cancel;
  auto request = controlled(root, "stream-cancel", board);
  request.trial = "iq-step";
  request.options = {{"amps", .25},
                     {"hold_s", .2},
                     {"timeout_s", 1},
                     {"trace_decimation", 16},
                     {"max_iq_error_a", .02},
                     {"max_id_a", .02},
                     {"required_sample_interval_s", .001}};
  const auto result = guide::run(request, board, cancel);
  require(result.cancelled && result.stop_confirmed && !result.output_unknown &&
              !board.current,
          "stream cancellation was not stopped safely");
  require(board.begins == 1 && board.takes == 1 && !board.collecting &&
              board.calls.count("trace stop") == 1,
          "cancelled stream was not delegated and cleaned up");
  require(!board.calls.mid(board.calls.indexOf("stop") + 1).contains("ping"),
          "cleanup resumed heartbeats");
}
void successfulAndLostStreams(const QString& root) {
  StreamingBoard board;
  auto request = controlled(root, "stream-success", board);
  request.trial = "iq-step";
  request.options = {{"amps", .25},
                     {"hold_s", .2},
                     {"timeout_s", 1},
                     {"trace_decimation", 16},
                     {"max_iq_error_a", .02},
                     {"max_id_a", .02},
                     {"required_sample_interval_s", .001}};
  std::atomic_bool cancel{false};
  const auto result = guide::run(request, board, cancel);
  require(result.success && result.stop_confirmed && !result.output_unknown &&
              board.begins == 1 && board.takes == 1 && !board.collecting &&
              board.calls.count("trace stop") == 1,
          "successful stream did not delegate begin/take exactly once");
  require(
      bench::loadCsv(QDir(request.directory).filePath("trace.csv")).size() == 8,
      "stream samples were not saved");

  StreamingBoard lostBoard;
  lostBoard.lose = "iq 0.25";
  request.directory = QDir(root).filePath("stream-lost");
  lostBoard.attempt = request.directory;
  const auto lost = guide::run(request, lostBoard, cancel);
  require(!lost.success && lost.output_unknown && !lost.stop_confirmed &&
              lostBoard.begins == 1 && lostBoard.takes == 1 &&
              lostBoard.calls.count("trace stop") == 0,
          "lost stream queried a desynchronized transport or did not transfer "
          "samples");
  require(lostBoard.calls.mid(lostBoard.calls.indexOf("iq 0.25") + 1) ==
              QStringList{"estop"},
          "lost stream sent subsequent commands");
}
void lateCleanupConfirmation(const QString& root) {
  Board board;
  board.lateCleanupStatus = true;
  std::atomic_bool cancel{false};
  board.cancelOnActive = &cancel;
  const auto request = controlled(root, "late-cleanup-confirmation", board);
  const auto result = guide::run(request, board, cancel);
  require(result.cancelled && result.output_unknown && !result.stop_confirmed,
          "late cleanup status became stop confirmation");
  require(board.calls.last() == "estop",
          "late cleanup did not request independent cutoff");
}
void boundedCliTrial(const QString& root) {
  Board board;
  const auto unpoweredOut = QDir(root).filePath("cli-unconfirmed");
  const auto unpowered = QStringList{"trial", "cal-cancel", "--port",
                                     "mock",  "--out",      unpoweredOut};
  require(bench::runCli(unpowered, board) != 0 &&
              board.calls == QStringList{"open"},
          "CLI trial without --power must reject before sending commands");

  const auto out = QDir(root).filePath("cli-bounded-trial");
  board.attempt = out;
  const auto powered = QStringList{"trial", "cal-cancel", "--port", "mock",
                                   "--out", out,          "--power"};
  require(bench::runCli(powered, board) == 0 &&
              board.calls.count("cal r") == 1 && board.calls.count("stop") == 1,
          "CLI trial with --power executes directly without approval JSON");
  const auto record = bench::loadJson(QDir(out).filePath("execution.json"));
  require(!record.contains("approval_conditions"),
          "execution record must not include removed approval_conditions");

  board.calls.clear();
  for (const auto& removed : {"--approval-source", "--approval-file"}) {
    auto deprecated = powered;
    deprecated << removed << "legacy";
    require(bench::runCli(deprecated, board) == 2 && board.calls.isEmpty(),
            "removed approval CLI option must fail option parsing");
  }
}
void timedStopAndSimulation(const QString& root) {
  Board board;
  auto request = controlled(root, "bounded-calibration", board);
  request.trial = "cal";
  request.options = {{"kind", "r"}, {"timeout_s", 5}};
  request.max_duration_s = .15;
  std::atomic_bool cancel{false};
  QElapsedTimer clock;
  clock.start();
  bool delayed = false;
  const auto result =
      guide::run(request, board, cancel, [&](const QJsonObject& status) {
        if (!delayed && status["state"] == "idle") {
          delayed = true;
          QThread::msleep(180);
        }
      });
  require(!result.success && !result.cancelled && result.stop_confirmed &&
              !result.output_unknown && clock.elapsed() < 1500 &&
              board.calls.count("cal r") == 0 && board.calls.count("stop") == 0,
          "budget exhausted after idle observation must not start any output");

  Board activeBoard;
  auto activeRequest = controlled(root, "budget-after-start", activeBoard);
  activeRequest.trial = "cal";
  activeRequest.options = {{"kind", "r"}, {"timeout_s", 5}};
  activeRequest.max_duration_s = 1;
  bool activeDelayed = false;
  clock.restart();
  // 先观测已开始，再耗尽预算；不要求 CI 主机在 150 ms 内完成全部预检。
  const auto activeResult = guide::run(
      activeRequest, activeBoard, cancel, [&](const QJsonObject& status) {
        if (!activeDelayed && status["state"] == "calibration") {
          activeDelayed = true;
          QThread::msleep(1010);
        }
      });
  require(activeDelayed && !activeResult.success &&
              activeResult.stop_confirmed && !activeResult.output_unknown &&
              !activeBoard.active && clock.elapsed() < 3000 &&
              activeBoard.calls.count("cal r") == 1 &&
              activeBoard.calls.count("stop") == 1,
          "deadline after activation must still stop and confirm safely");

  request = controlled(root, "simulation-only", board);
  const auto simulated = guide::simulate(request, cancel);
  require(simulated.success && simulated.source == "simulation" &&
              !simulated.output_unknown &&
              simulated.execution["hardware_pass"] == false,
          "simulation was presented as hardware pass");
  const auto artifact =
      bench::loadJson(QDir(request.directory).filePath("result.json"));
  require(artifact["source"] == "simulation" &&
              artifact["result"] == "pending" &&
              artifact["hardware_pass"] == false,
          "simulation artifact could satisfy hardware admission");
  request.source = "simulation";
  request.directory = QDir(root).filePath("reject-simulation-run");
  const auto count = board.calls.size();
  require(!guide::run(request, board, cancel).success &&
              board.calls.size() == count,
          "simulation source executed against hardware transport");
}
void insufficientTraceEvidence(const QString& root) {
  for (int count : {0, 1}) {
    StreamingBoard board;
    board.sampleCount = count;
    auto request =
        controlled(root, "insufficient-trace-" + QString::number(count), board);
    request.trial = "iq-step";
    request.options = {{"amps", .25},
                       {"hold_s", .2},
                       {"timeout_s", 1},
                       {"trace_decimation", 16},
                       {"max_iq_error_a", .02},
                       {"max_id_a", .02},
                       {"required_sample_interval_s", .001}};
    std::atomic_bool cancel{false};
    const auto result = guide::run(request, board, cancel);
    const auto raw =
        bench::loadJson(QDir(request.directory).filePath("result.json"));
    require(result.success && result.stop_confirmed && !result.output_unknown &&
                raw["result"] == "pending",
            "insufficient samples were hardware fail/pass instead of pending "
            "evidence");
    require(
        board.calls.count("start current") == 1 &&
            board.calls.count("stop") == 1 && board.takes == 1,
        "insufficient evidence started a subsequent action or skipped cleanup");
  }
}
void cancelledStopRecord(const QString& root) {
  Board board;
  std::atomic_bool cancel{false};
  board.cancelOnActive = &cancel;
  const auto request = controlled(root, "cancelled", board);
  const auto result = guide::run(request, board, cancel);
  require(!result.success && result.cancelled && result.stop_confirmed &&
              !result.output_unknown,
          "healthy cancellation was not safe");
  require(board.plannedBeforeSend, "output command sent before durable plan");
  const auto operations = result.execution["operations"].toArray();
  require(std::any_of(operations.begin(), operations.end(),
                      [](const QJsonValue& value) {
                        return value["command"] == "stop" &&
                               value["state"] == "confirmed" &&
                               value["status"]["zero_active"] == false;
                      }),
          "cleanup stop confirmation not recorded");
}
}  // namespace

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  try {
    QTemporaryDir root;
    require(root.isValid(), "temporary directory failed");
    identify(root.path());
    calibrationCancel(root.path());
    cancelledStopRecord(root.path());
    float32Readback(root.path());
    smallValueMismatch(root.path());
    lostAcknowledgements(root.path());
    zeroCancellation(root.path());
    permissionsAndAttempt(root.path());
    compensationCaptureBudget(root.path());
    confirmationAndFirmwareReady(root.path());
    cascadeParameterOrderingAndWrite(root.path());
    invalidCalibration(root.path());
    lateResponseBudget(root.path());
    streamedCleanup(root.path());
    successfulAndLostStreams(root.path());
    lateCleanupConfirmation(root.path());
    boundedCliTrial(root.path());
    timedStopAndSimulation(root.path());
    insufficientTraceEvidence(root.path());
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
  }
}
