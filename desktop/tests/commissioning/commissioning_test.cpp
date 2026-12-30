/** @file commissioning_test.cpp
 *  @brief 用模拟结果和假串口验证调试任务的前置条件与收尾。
 */

#include "commissioning/commissioning.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QStringList>
#include <QTemporaryDir>
#include <atomic>
#include <cstdio>

#include "cli/cli.hpp"
#include "config/config_transfer.hpp"

namespace {
using bench::Row;
using commissioning::Request;
using commissioning::Result;
using commissioning::Step;

void require(bool ok, const char* message) {
  if (!ok) {
    bench::fail(message);
  }
}

// 只通过重写命令交换测试控制流，绝不打开串口。
class TestBoard : public bench::Console {
 public:
  enum class ResistanceReply { Complete, Reject, Disconnect };

  const QString uid = "00112233445566778899aabb";
  Row parameters{{"bus_voltage_v", 24},
                 {"current_limit_a", 2},
                 {"trip_current_a", 4},
                 {"pole_pairs", 7},
                 {"calibration_voltage_v", 1},
                 {"calibration_current_a", 1},
                 {"calibration_speed_turns_s", 0.5},
                 {"calibration_settle_s", 0.1},
                 {"calibration_resistance_target_a", 0},
                 {"calibration_resistance_max_beta_ratio", 0.15}};
  QStringList calls;
  ResistanceReply resistance_reply = ResistanceReply::Complete;
  std::atomic_bool* cancel_when_active = nullptr;
  bool fresh = true;
  bool zero_valid = true;
  bool change_limits_after_ready = false;
  bool fail_config_apply = false;

  void open(const QString&) override {
    bench::fail("unexpected hardware open");
  }

  Row exchange(const QString& command, int) override {
    calls.append(command);
    if (disconnected_) {
      bench::fail("test cable disconnected");
    }
    if (command == "info") {
      return {{"ok", true},           {"fw", 5},
              {"board_uid", uid},     {"device_id", 0x468},
              {"tick_hz", 170000000}, {"sysclk_hz", 170000000}};
    }
    if (command == "status") {
      const bool moving = calibration_active_;
      const bool zero_busy = zero_active_;
      const int zero = zero_valid && !zero_busy ? 1 : 0;
      const bool config_error = fail_config_apply && !moving && !zero_busy &&
                                (calibrated_ || calls.contains("zero"));
      if (moving && cancel_when_active) {
        cancel_when_active->store(true);
      }
      if (moving && !cancel_when_active) {
        calibration_active_ = false;
      }
      zero_active_ = false;
      return {{"ok", true},
              {"state", moving ? "calibration" : "idle"},
              {"pwm", moving},
              {"armed", moving},
              {"fault", 0},
              {"board_fault", 0},
              {"config_error", config_error},
              {"fresh", fresh},
              {"zero_active", zero_busy},
              {"zero", QJsonArray{zero, zero, zero}},
              {"cal_progress", moving        ? 0.5
                               : calibrated_ ? 1.0
                                             : 0.0},
              {"cal_failure", 0}};
    }
    if (command.startsWith("get ")) {
      const auto key = command.mid(4);
      if (key == "phase_resistance_ohm") {
        return {{"ok", true}, {"value", 0.31}};
      }
      if (parameters.contains(key)) {
        return {{"ok", true}, {"value", parameters.value(key)}};
      }
      return {{"ok", false}, {"error", "unsupported"}};
    }
    if (command == "ready r") {
      if (change_limits_after_ready) {
        parameters["trip_current_a"] = 5;
      }
      return {{"ok", true}, {"ready", true}, {"reason", "ready"}};
    }
    if (command == "zero") {
      zero_active_ = true;
      zero_valid = true;
      return {{"ok", true}};
    }
    if (command == "cal r") {
      if (resistance_reply == ResistanceReply::Reject) {
        return {{"ok", false}, {"error", "test firmware rejected calibration"}};
      }
      calibration_active_ = true;
      calibrated_ = true;
      if (resistance_reply == ResistanceReply::Disconnect) {
        disconnected_ = true;
        bench::fail("test calibration reply lost");
      }
      return {{"ok", true}};
    }
    if (command == "cal status") {
      const Row low{
          {"valid", 1}, {"alpha_a", 0.25}, {"beta_a", 0.0}, {"alpha_v", 0.078}};
      const Row high{
          {"valid", 1}, {"alpha_a", 0.5}, {"beta_a", 0.0}, {"alpha_v", 0.156}};
      return {{"ok", true}, {"low", low}, {"high", high}};
    }
    if (command == "stop") {
      calibration_active_ = false;
      zero_active_ = false;
      return {{"ok", true}};
    }
    bench::fail("unexpected commissioning command: " + command);
  }

  bool emergencyStop() override {
    calls.append("estop");
    return !disconnected_;
  }

 private:
  bool zero_active_ = false;
  bool calibration_active_ = false;
  bool calibrated_ = false;
  bool disconnected_ = false;
};

Request requestFor(Step step, const QString& directory,
                   const QString& uid = {}) {
  Request request{};
  request.step = step;
  request.directory = directory;
  request.board_uid = uid;
  request.assembly = QStringLiteral("测试装配");
  request.timeout_s = 2;
  return request;
}

Row readArtifact(const Result& result) {
  require(!result.artifact.isEmpty(), "artifact path missing");
  const QFileInfo path(result.artifact);
  return bench::loadJson(path.isDir()
                             ? QDir(result.artifact).filePath("result.json")
                             : result.artifact);
}

void simulatedSequence(const QString& directory) {
  std::atomic_bool cancel{false};
  auto request = requestFor(Step::Identify, directory);
  const auto identified = commissioning::simulate(request, cancel);
  require(
      identified.success && identified.board_uid == "002900343147501832373433",
      "simulated identity not verified");
  request.board_uid = identified.board_uid;
  request.step = Step::Backup;
  const auto backup = commissioning::simulate(request, cancel);
  require(backup.success && readArtifact(backup)["source"] == "simulation",
          "unmarked simulated backup");
  request.step = Step::Parameters;
  const auto parameters = commissioning::simulate(request, cancel);
  require(parameters.success && !parameters.parameters.isEmpty(),
          "simulated parameter readback failed");
  request.parameters = parameters.parameters;
  request.step = Step::Zero;
  request.confirmed = true;
  require(commissioning::simulate(request, cancel).success,
          "simulated zero failed");
  request.step = Step::Resistance;
  const auto resistance = commissioning::simulate(request, cancel);
  require(resistance.success && !resistance.output_unknown &&
              bench::value(resistance.parameters, "phase_resistance_ohm") > 0 &&
              readArtifact(resistance)["source"] == "simulation",
          "simulated resistance evidence incomplete");
}

void rejectsUnsafeStart(const QString& directory) {
  std::atomic_bool cancel{false};
  for (const auto step : {Step::Zero, Step::Resistance}) {
    TestBoard board;
    auto request = requestFor(step, directory, board.uid);
    request.parameters = board.parameters;
    const auto unconfirmed = commissioning::run(request, board, cancel);
    require(!unconfirmed.success && !unconfirmed.output_unknown &&
                board.calls.isEmpty(),
            "unconfirmed step accessed the device");

    request.confirmed = true;
    request.board_uid = "deadbeef0011223344556677";
    const auto other = commissioning::run(request, board, cancel);
    require(!other.success && !other.output_unknown &&
                board.calls == QStringList{"info"},
            "operation continued after board identity changed");

    board.calls.clear();
    request.board_uid = board.uid;
    cancel.store(true);
    require(!commissioning::run(request, board, cancel).success &&
                board.calls.isEmpty(),
            "operation reached the device after cancellation");
    cancel.store(false);
  }

  TestBoard board;
  auto request = requestFor(Step::Resistance, directory, board.uid);
  request.confirmed = true;
  request.parameters = board.parameters;
  request.parameters["bus_voltage_v"] = 21;
  const auto drift = commissioning::run(request, board, cancel);
  require(!drift.success && !drift.output_unknown &&
              board.calls.contains("get bus_voltage_v") &&
              !board.calls.contains("cal r"),
          "changed parameter readback did not block calibration");

  TestBoard changing;
  changing.change_limits_after_ready = true;
  request.parameters = changing.parameters;
  const auto late_drift = commissioning::run(request, changing, cancel);
  require(
      !late_drift.success && !late_drift.output_unknown &&
          changing.calls.contains("ready r") &&
          !changing.calls.contains("cal r"),
      "calibration used a readiness result obtained before the limits changed");

  TestBoard stale;
  stale.fresh = false;
  request.parameters = stale.parameters;
  const auto old_sample = commissioning::run(request, stale, cancel);
  require(!old_sample.success && !old_sample.output_unknown &&
              !stale.calls.contains("cal r"),
          "stale samples were allowed to start calibration");
}

void verifiesZero(const QString& directory) {
  std::atomic_bool cancel{false};
  TestBoard board;
  board.zero_valid = false;
  auto request = requestFor(Step::Zero, directory, board.uid);
  request.confirmed = true;
  request.parameters = board.parameters;
  const auto result = commissioning::run(request, board, cancel);
  const auto zero = board.calls.indexOf("zero");
  require(result.success && !result.output_unknown && zero >= 0 &&
              board.calls.lastIndexOf("status") > zero,
          "zero task did not wait for a verified result");
}

void resistanceOutcomes(const QString& directory) {
  std::atomic_bool cancel{false};
  for (const auto reply : {TestBoard::ResistanceReply::Complete,
                           TestBoard::ResistanceReply::Reject,
                           TestBoard::ResistanceReply::Disconnect}) {
    TestBoard board;
    board.resistance_reply = reply;
    auto request = requestFor(Step::Resistance, directory, board.uid);
    request.confirmed = true;
    request.parameters = board.parameters;
    const auto result = commissioning::run(request, board, cancel);
    require(board.calls.count("cal r") == 1,
            "resistance command not sent exactly once");
    if (reply == TestBoard::ResistanceReply::Complete) {
      require(
          result.success && !result.output_unknown &&
              bench::value(result.parameters, "phase_resistance_ohm") == 0.31 &&
              readArtifact(result)["result"] == "pass",
          "successful resistance readback lost");
    } else if (reply == TestBoard::ResistanceReply::Reject) {
      require(!result.success, "firmware rejection was marked as completed");
    } else {
      require(
          !result.success && result.output_unknown &&
              board.calls.contains("estop"),
          "lost calibration reply incorrectly implied confirmed output state");
    }
  }

  TestBoard board;
  board.cancel_when_active = &cancel;
  auto request = requestFor(Step::Resistance, directory, board.uid);
  request.confirmed = true;
  request.parameters = board.parameters;
  const auto result = commissioning::run(request, board, cancel);
  const auto stop = board.calls.indexOf("stop");
  require(cancel.load() && !result.success && !result.output_unknown &&
              stop > board.calls.indexOf("cal r") &&
              board.calls.lastIndexOf("status") > stop,
          "cancellation did not stop and verify the active axis");
}
void rejectsFailedApply(const QString& directory) {
  std::atomic_bool cancel{false};
  for (const auto step : {Step::Zero, Step::Resistance}) {
    TestBoard board;
    board.fail_config_apply = true;
    auto request = requestFor(step, directory, board.uid);
    request.confirmed = true;
    request.parameters = board.parameters;
    const auto result = commissioning::run(request, board, cancel);
    require(board.calls.contains(step == Step::Zero ? "zero" : "cal r") &&
                !result.success && !result.output_unknown,
            "hardware configuration failure was marked as completed");
  }
}
void calibrationCancelPreservesRam() {
  class CalibrationBoard final : public bench::Console {
   public:
    const QString uid = "00200059534b500920323932";
    phasechord::AxisConfig config;
    phasechord::ConfigTransfer transfer;
    QStringList calls;
    std::atomic_bool* cancelWhenActive = nullptr;
    bool failTransport = false;
    bool rejectSave = false;
    bool calibrationActive = false;

    CalibrationBoard() {
      config.pole_pairs = 7;
      config.phase_resistance_ohm = 3.06f;
      config.phase_inductance_h = 0.00043f;
      config.commutation_calibrated = 1;
      config.encoder_correction_enabled = 1;
      config.cogging_enabled = 0;
    }

    void open(const QString&) override {}
    Row exchange(const QString& command, int timeoutMs) override {
      calls.append(command);
      if (command == "info") {
        return {{"ok", true},           {"fw", 5},
                {"board_uid", uid},     {"device_id", 0x468},
                {"tick_hz", 170000000}, {"sysclk_hz", 170000000}};
      }
      if (command == "status") {
        const bool moving = calibrationActive;
        if (moving && cancelWhenActive) {
          cancelWhenActive->store(true);
        }
        return {{"ok", true},
                {"state", moving ? "calibration" : "idle"},
                {"pwm", moving ? 1 : 0},
                {"armed", moving ? 1 : 0},
                {"config_error", 0},
                {"fault", 0},
                {"board_fault", 0},
                {"cal_progress", 0.0},
                {"cal_failure", 0},
                {"zero_active", 0},
                {"zero", QJsonArray{1, 1, 1}},
                {"fresh", 1},
                {"current_valid", QJsonArray{1, 1, 1}},
                {"encoder_valid", 1},
                {"position_valid", 1}};
      }
      if (command == "ready cogging") {
        return {{"ok", true}, {"ready", true}, {"reason", "ready"}};
      }
      if (command == "save") {
        // 擦写 Flash 比普通命令久得多。
        if (timeoutMs < 2000) bench::fail("reply timeout");
        return {{"ok", !rejectSave}, {"error", rejectSave ? "busy" : ""}};
      }
      if (command == "cal cogging") {
        if (failTransport) {
          bench::fail("serial link dropped");
        }
        calibrationActive = true;
        return {{"ok", true}};
      }
      if (command == "stop") {
        calibrationActive = false;
        return {{"ok", true}};
      }
      char reply[256];
      if (transfer.Handle(
              command.toLatin1().constData(), reply, sizeof(reply), config,
              [] { return true; }, [] { return true; })) {
        return QJsonValue::fromJson(reply).toObject();
      }
      bench::fail("unexpected calibration command: " + command);
    }

    bool emergencyStop() override {
      calls.append("estop");
      return !failTransport;
    }
  };

  CalibrationBoard board;
  const auto expected = bench::readConfigurationSnapshot(board, board.uid, {});
  board.calls.clear();

  // 用例 1：取消运行中的齿槽标定后停机并自动重读 RAM，保留既有标定快照。
  std::atomic_bool cancel{false};
  board.cancelWhenActive = &cancel;
  const auto cancelled = commissioning::runCalibration(
      QStringLiteral("cogging"), expected, board, cancel);
  const int stopIdx = board.calls.indexOf("stop");
  const int snapshotIdx = board.calls.lastIndexOf("cfg snapshot");
  require(cancel.load() && !cancelled.success && !cancelled.output_unknown &&
              cancelled.ram_may_have_changed && cancelled.ram == expected &&
              stopIdx > board.calls.indexOf("cal cogging") &&
              snapshotIdx > stopIdx,
          "cancelled calibration must stop safely and re-read RAM");

  // 用例 2：通信中断时保持输出未知且不伪造保留旧快照。
  CalibrationBoard dropped;
  dropped.failTransport = true;
  std::atomic_bool notCancelled{false};
  const auto lost = commissioning::runCalibration(
      QStringLiteral("cogging"), expected, dropped, notCancelled);
  require(!lost.success && lost.output_unknown && lost.ram.isEmpty() &&
              dropped.calls.contains("estop"),
          "transport drop during calibration must keep RAM empty");

  // 用例 3：新增的 deadtime/identify/identify_no_loop 动作须通过入口白名单。
  for (const auto& action :
       {QStringLiteral("deadtime"), QStringLiteral("identify"),
        QStringLiteral("identify_no_loop")}) {
    CalibrationBoard freshBoard;
    const auto res = commissioning::runCalibration(action, bench::Row{},
                                                   freshBoard, notCancelled);
    require(!res.success && res.message != QStringLiteral("未知标定动作。"),
            "new calibration actions must pass the action whitelist");
  }

  // 用例 4：保存前核对身份、关桥和整份 RAM，任何一项不符都不发送 save。
  const auto save = [&](CalibrationBoard& target, const Row& confirmed) {
    target.calls.clear();
    return commissioning::runCalibration(QStringLiteral("save"), confirmed,
                                         target, notCancelled);
  };
  CalibrationBoard storage;
  const auto stored = save(storage, expected);
  require(stored.success && stored.save_sent && stored.saved == expected &&
              storage.calls.count("save") == 1,
          "confirmed configuration must be saved exactly once");

  storage.rejectSave = true;
  const auto rejected = save(storage, expected);
  require(!rejected.success && rejected.saved.isEmpty() &&
              storage.calls.count("save") == 1,
          "rejected save must not be recorded or repeated");
  storage.rejectSave = false;

  storage.calibrationActive = true;
  require(!save(storage, expected).success && !storage.calls.contains("save"),
          "powered bridge must not receive save");
  storage.calibrationActive = false;

  auto other = expected;
  other["board_uid"] = "aabbccdd0011223344556677";
  require(!save(storage, other).success && !storage.calls.contains("save"),
          "another board must not receive save");

  storage.config.pole_pairs = 11;
  require(!save(storage, expected).success && !storage.calls.contains("save"),
          "RAM changed since confirmation must not be saved");
}
}  // namespace

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  try {
    QTemporaryDir directory;
    require(directory.isValid(), "cannot create test directory");
    simulatedSequence(directory.path());
    rejectsUnsafeStart(directory.path());
    verifiesZero(directory.path());
    resistanceOutcomes(directory.path());
    rejectsFailedApply(directory.path());
    calibrationCancelPreservesRam();
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
  }
}
