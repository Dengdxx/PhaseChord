/** @file hardware_guide_confirmation_test.cpp
 *  @brief 通过公开页面和外部模拟证据验证独立确认确实传入共用执行器。
 */
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>
#include <atomic>
#include <cstdio>

#include "cli/cli.hpp"
#include "commissioning/commissioning.hpp"
#include "guide_configuration_fixture.hpp"
#include "hardware_guide/guide_calibration_panel.hpp"
#include "hardware_guide/guide_spin_session.hpp"
#include "hardware_guide/hardware_guide_page.hpp"

namespace {
void require(bool ok, const char* text) {
  if (!ok) bench::fail(text);
}
// 通过正常配置传输读写夹具，覆盖实板入口；不创建验收会话或打开物理端口。
class CalibrationBoard final : public ConfigurationBoard {
 public:
  bool refuse = false, loseReply = false, energized = false;
  bool motionFault = false;
  bench::Row motionDiagnostics{{"samples", 17},
                               {"position_span_counts", 6},
                               {"position_limit_counts", 4},
                               {"peak_abs_velocity_turns_s", .02}};
  double progress = 1.0;
  std::atomic_bool* cancelOnMotion = nullptr;
  bench::Row exchange(const QString& command, int timeout) override {
    if (command == "cal status") {
      calls << command;
      return {{"ok", true}, {"motion", motionDiagnostics}};
    }
    if (command == "clear") {
      calls << command;
      state = "idle";
      return {{"ok", true}};
    }
    if (command == "zero" || command.startsWith("cal ")) {
      calls << command;
      if (loseReply) bench::fail("link lost after sending calibration");
      energized = command != "zero";
      if (command == "zero") config.current_zero_valid_mask = 7;
      if (command == "cal r") config.phase_resistance_ohm = .8f;
      if (command == "cal l") config.phase_inductance_h = .001f;
      if (command == "cal encoder" || command == "cal commutation") {
        config.commutation_calibrated = 1;
        config.encoder_correction_enabled = command == "cal encoder";
        config.cogging_enabled = 0;
      }
      if (command == "cal cogging") config.cogging_enabled = 1;
      return {{"ok", true}};
    }
    if (command == "stop") {
      calls << command;
      energized = false;
      return {{"ok", true}};
    }
    auto reply = ConfigurationBoard::exchange(command, timeout);
    if (command == "info") reply["fw"] = 4;
    if (command.startsWith("ready ") && refuse) reply["ready"] = false;
    if (command == "status") {
      reply["cal_progress"] = progress;
      reply["cal_failure"] = 0;
      reply["zero"] = QJsonArray{1, 1, 1};
      if (energized) {
        if (motionFault) {
          energized = false;
          reply["state"] = "fault";
          reply["fault"] = 8;
          reply["cal_failure"] = 6;
          return reply;
        }
        reply["state"] = "calibration";
        reply["pwm"] = 1;
        if (cancelOnMotion)
          cancelOnMotion->store(true);
        else
          energized = false;
      }
    }
    return reply;
  }
  bool emergencyStop() override {
    calls << "estop";
    return true;
  }
};
void checkDirectCalibration() {
  CalibrationBoard board;
  std::atomic_bool cancel{false};
  auto ram = bench::readConfigurationSnapshot(board, board.uid, {});
  HardwareGuidePage page;
  page.setConnection(true, false);
  page.setDeviceReadback(board.exchange("info", 500),
                         board.exchange("status", 500),
                         {{"r", board.exchange("ready r", 500)}});
  page.findChild<QButtonGroup*>("guideSections")->button(4)->click();
  auto* panel = page.calibrationPanel();
  // 故障时无法读取完整 RAM，仍须能通过实际状态和板卡 UID 恢复。
  auto faultState = board.exchange("status", 500);
  faultState["state"] = "fault";
  faultState["fault"] = 8;
  faultState["cal_failure"] = 6;
  page.setDeviceReadback(board.exchange("info", 500), faultState, {});
  auto* clear = panel->findChild<QPushButton*>("calibrationClearFault");
  require(clear && clear->isVisibleTo(panel) && clear->isEnabled(),
          "latched fault must offer clearing without a RAM snapshot");
  auto* banner = panel->findChild<QLabel*>("calibrationFaultText");
  require(banner && banner->text().contains("cal_failure=6") &&
              banner->text().contains(QStringLiteral("意外移动")),
          "calibration failure must be decoded");
  require(!panel->findChild<QPushButton*>("calibrationStart")->isEnabled(),
          "fault must prevent starting");
  faultState["pwm"] = 1;
  page.setDeviceReadback(board.exchange("info", 500), faultState, {});
  require(!clear->isEnabled(), "do not clear until the bridge is off");
  auto idleAfterClear = board.exchange("status", 500);
  idleAfterClear["cal_failure"] = 6;
  page.setDeviceReadback(board.exchange("info", 500), idleAfterClear,
                         {{"r", board.exchange("ready r", 500)}});
  require(!clear->isVisibleTo(panel), "clear action disappears when healthy");
  guide::SpinController recovery;
  recovery.setSimulatedMode(false, true);
  QEventLoop loop;
  QJsonObject restored;
  QObject::connect(&recovery, &guide::SpinController::faultCleared,
                   [&](const QString&, const QJsonObject& snapshot) {
                     restored = snapshot;
                   });
  QObject::connect(&recovery, &guide::SpinController::activeChanged,
                   [&](bool active) {
                     if (!active) loop.quit();
                   });
  recovery.clearFault(
      [] {
        auto console = std::make_unique<CalibrationBoard>();
        console->state = "fault";
        return console;
      },
      board.uid);
  QTimer::singleShot(3000, &loop, &QEventLoop::quit);
  loop.exec();
  require(restored["board_uid"] == board.uid &&
              restored["tables"].toObject()["cogging"].toArray().size() == 256,
          "calibration recovery reads the full RAM on the same board");
  panel->setSnapshot(ram);
  panel->selectTask("cal.r");
  bool requested = false;
  QObject::connect(panel, &GuideCalibrationPanel::actionRequested, &page,
                   [&](const QString& task, const QString& action,
                       const bench::Row& expected) {
                     requested =
                         task == "cal.rl" && action == "rl" && expected == ram;
                   });
  QTimer::singleShot(0, [] {
    auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
    require(box && box->button(QMessageBox::Ok),
            "real calibration confirms only the action");
    box->button(QMessageBox::Ok)->click();
  });
  panel->findChild<QPushButton*>("calibrationStart")->click();
  require(requested && !page.session() && !QApplication::activeModalWidget(),
          "real calibration must not open session intake");
  for (const auto& action : QStringList{"zero", "r", "l", "rl", "commutation",
                                        "encoder", "cogging"}) {
    const int rBefore = board.calls.count("cal r");
    const int lBefore = board.calls.count("cal l");
    const auto result =
        commissioning::runCalibration(action, ram, board, cancel);
    require(result.success && !result.output_unknown && !result.ram.isEmpty(),
            "direct calibration without session");
    if (action == "rl") {
      require(board.calls.count("cal r") == rBefore + 1 &&
                  board.calls.count("cal l") == lBefore + 1,
              "merged rl calibration must execute cal r then cal l");
    }
    ram = result.ram;
  }
  auto save = commissioning::runCalibration("save", ram, board, cancel);
  require(save.success && save.save_sent && !save.saved.isEmpty() &&
              board.calls.count("save") == 1,
          "one confirmed Flash write");
  {
    QEventLoop saveLoop;
    QJsonObject spinSaved;
    QObject::connect(&recovery, &guide::SpinController::flashSaved,
                     [&](const QString&, const QJsonObject& snapshot) {
                       spinSaved = snapshot;
                     });
    QObject::connect(&recovery, &guide::SpinController::activeChanged,
                     [&](bool active) {
                       if (!active) saveLoop.quit();
                     });
    recovery.saveToFlash([] { return std::make_unique<CalibrationBoard>(); },
                         board.uid);
    QTimer::singleShot(3000, &saveLoop, &QEventLoop::quit);
    saveLoop.exec();
    require(
        spinSaved["board_uid"] == board.uid &&
            spinSaved["tables"].toObject()["cogging"].toArray().size() == 256,
        "spin saveToFlash captures full pre-save snapshot on the board");
  }
  require(commissioning::runCalibration("verify", save.saved, board, cancel)
              .success,
          "read-only reboot verification");
  board.config.current_limit_a = 1.5f;
  require(!commissioning::runCalibration("verify", save.saved, board, cancel)
                  .success &&
              board.calls.count("save") == 1,
          "verify detects mismatch without writing");
  const int sends = board.calls.count("cal r");
  auto changed = commissioning::runCalibration("r", ram, board, cancel);
  require(!changed.success && !changed.ram.isEmpty() &&
              board.calls.count("cal r") == sends,
          "changed settings require fresh confirmation");
  auto otherBoard = changed.ram;
  otherBoard["board_uid"] = "ffeeddccbbaa998877665544";
  require(
      !commissioning::runCalibration("r", otherBoard, board, cancel).success &&
          board.calls.count("cal r") == sends,
      "a different board cannot receive the confirmed operation");
  board.refuse = true;
  require(
      !commissioning::runCalibration("r", changed.ram, board, cancel).success &&
          board.calls.count("cal r") == sends,
      "firmware refusal prevents motion");
  board.refuse = false;
  board.motionFault = true;
  const auto failed =
      commissioning::runCalibration("r", changed.ram, board, cancel);
  require(
      !failed.success && failed.message.contains("fault=8") &&
          failed.message.contains("cal_failure=6") &&
          failed.message.contains(
              QStringLiteral("轴位置变化 6 码，门限 4 码")) &&
          !failed.message.contains("rev/s") && !board.calls.contains("clear"),
      "retain the first R/L fault reason and show the encoder span and limit");
  {
    const int lCallsBefore = board.calls.count("cal l");
    const auto rlFailed =
        commissioning::runCalibration("rl", changed.ram, board, cancel);
    require(!rlFailed.success && rlFailed.message.contains("cal_failure=6") &&
                board.calls.count("cal l") == lCallsBefore,
            "merged rl calibration stops after R fault without sending cal l");
  }
  board.motionDiagnostics = {{"samples", 17},
                             {"peak_abs_velocity_turns_s", .02}};
  const auto older =
      commissioning::runCalibration("l", changed.ram, board, cancel);
  require(!older.success && older.message.contains("cal_failure=6") &&
              older.message.contains("0.02 rev/s"),
          "older firmware must still report the measured peak");
  board.motionDiagnostics = {};
  const auto noDiagnostics =
      commissioning::runCalibration("r", changed.ram, board, cancel);
  require(!noDiagnostics.success &&
              noDiagnostics.message.contains("cal_failure=6") &&
              !noDiagnostics.message.contains(QStringLiteral("轴位置变化")) &&
              !noDiagnostics.message.contains("rev/s"),
          "missing motion diagnostics must preserve the original fault");
  board.motionFault = false;
  board.progress = .4;
  require(
      !commissioning::runCalibration("r", changed.ram, board, cancel).success,
      "idle alone cannot mark calibration complete");
  board.progress = 1;
  board.cancelOnMotion = &cancel;
  auto stopped = commissioning::runCalibration("r", changed.ram, board, cancel);
  require(!stopped.success && !stopped.output_unknown &&
              board.calls.contains("stop"),
          "cancel stops and confirms bridge off");
  cancel = false;
  board.loseReply = true;
  auto unknown = commissioning::runCalibration("r", changed.ram, board, cancel);
  require(!unknown.success && unknown.output_unknown &&
              board.calls.last() == "estop",
          "lost start reply must attempt estop and report unknown");
}
}  // namespace
int main(int argc, char** argv) {
  QApplication app(argc, argv);
  try {
    checkDirectCalibration();
    guide::Catalog catalog;
    require(catalog.loadBuiltIn(), "confirmation catalog");
    ConfigurationBoard board;
    guide::Context initial;
    initial.board_id = "confirmation-fixture";
    initial.pcb_revision = "PCB1_1";
    initial.assembly = {{"motor", "simulation-only"},
                        {"encoder", "simulation-only"}};
    initial.supply = {{"fixture", "simulation-only"}};
    initial.mechanical = {{"fixture", "simulation-only"}};
    const auto inspected = guide::inspectTask(guide::Task{}, initial, board);
    require(inspected.success, "external fixture readback");
    auto context = inspected.context;
    context.simulation = true;
    QTemporaryDir directory;
    const auto attachment = directory.path() + "/model-evidence.json";
    bench::writeJson(attachment, {{"source", "simulation"}});
    const QJsonObject approval{{"approved", true},
                               {"source", "simulation"},
                               {"version", "fixture-v1"},
                               {"evidence", QJsonArray{attachment}},
                               {"minimum", 0},
                               {"maximum", 100},
                               {"max_interval_s", 1},
                               {"max_dropped_samples", 0},
                               {"events", QJsonArray{"edge"}},
                               {"pcb_revision", context.pcb_revision},
                               {"pcb_uuid", catalog.pcb()["pcb_uuid"]}};
    for (const auto& task : catalog.tasks()) {
      for (const auto& key : task.prepare["approval"].toArray())
        context.approvals[key.toString()] = approval;
      for (const auto& m : task.measurements)
        context.approvals
            [task.criteria[m.criterion].toObject()["approval_key"].toString()] =
            approval;
    }
    guide::Session session(catalog);
    QString error;
    require(session.create(directory.path(), context, &error),
            "confirmation session");
    // 外部模型文件只用于模拟会话的前置，绝不作为实板通过证据。
    for (const auto& id :
         {"board.unpowered", "power.first-dcbus", "link.identify"}) {
      const auto* task = catalog.task(id);
      const auto attempt = session.startAttempt(id, {}, &error);
      require(!attempt.isEmpty(), "model prerequisite start");
      guide::ExecutionRecord terminal;
      terminal.success = true;
      terminal.stop_confirmed = true;
      terminal.boundary = {
          {"state", "idle"}, {"pwm", 0}, {"armed", 0}, {"zero_active", 0}};
      if (!task->action.isEmpty()) {
        const auto run = session.attemptDirectory(attempt) + "/run";
        QDir().mkpath(run);
        const auto path = run + "/result.json";
        bench::writeJson(
            path,
            {{"stage", "trial"},
             {"source", "simulation"},
             {"result", "pass"},
             {"profile",
              QJsonObject{
                  {"trial", QJsonObject{{"strict_execution", true},
                                        {"action", task->action["trial"]}}}}},
             {"checks", QJsonArray{QJsonObject{{"name", "model-flow"},
                                               {"status", "pass"}}}}});
        terminal.artifacts = {path};
      }
      require(session.finishAttempt(attempt, terminal, &error),
              "model prerequisite terminal");
      for (const auto& m : task->measurements) {
        guide::EvidenceRecord r;
        r.task_id = id;
        r.measurement_id = m.id;
        r.attempt_id = attempt;
        r.utc = QDateTime::currentDateTimeUtc();
        r.source = "simulation";
        r.context = context;
        r.reading = 1;
        r.unit = m.unit;
        r.approval_key =
            task->criteria[m.criterion].toObject()["approval_key"].toString();
        r.approval_source = "simulation";
        r.approval_version = "fixture-v1";
        r.attachments = {attachment};
        r.actual_interval_s = .001;
        r.dropped_samples = 0;
        r.events = {"edge"};
        r.stop_confirmed = true;
        r.verdict = "pass";
        require(session.appendEvidence(r, &error),
                "model prerequisite evidence");
      }
      require(session.evaluate(id).state == guide::State::Pass,
              qPrintable(error));
    }
    HardwareGuidePage page;
    require(page.openSession(directory.path(), &error),
            "open model GUI session");
    page.setConnection(true, true);
    require(page.selectTask("config.bench-params"),
            "select GUI parameter leaf");
    QObject::connect(
        &page, &HardwareGuidePage::preparationRequested, &page,
        [&](const guide::Task& task, const guide::Context& current) {
          auto model = inspected;
          model.context = current;
          model.readback["source"] = "simulation";
          page.applyPreparation(task.id, model);
        });
    int sent = 0;
    QJsonObject last_values;
    QObject::connect(
        &page, &HardwareGuidePage::executionRequested, &page,
        [&](const guide::ExecutionRequest& request, const QString& attempt) {
          ++sent;
          last_values = request.options.value("values").toObject();
          require(request.confirmed, "GUI dropped independent confirmation");
          std::atomic_bool cancel{false};
          const auto result = guide::simulate(request, cancel);
          require(result.success && result.stop_confirmed &&
                      result.source == "simulation",
                  "GUI request rejected by common executor");
          require(page.completeExecution(attempt, result, &error),
                  qPrintable(error));
        });
    require(page.requestPreparation(true, &error), qPrintable(error));
    require(
        page.requestExecution(
            {{"values", QJsonObject{{"current_limit_a",
                                     context.parameters["current_limit_a"]}}}},
            true, &error),
        qPrintable(error));
    require(
        sent == 1 && !page.session()->conclusion("acceptance").hardware_pass,
        "GUI must emit one task and never upgrade simulation to hardware");
    auto* purpose = page.findChild<QComboBox*>("guidePurpose");
    purpose->setCurrentIndex(purpose->findData("swap"));
    require(
        page.selectTask("config.bench-params") &&
            page.requestPreparation(true, &error) &&
            page.session()->evaluate("config.bench-params").action_permitted,
        "simulation has otherwise valid preparation for a new parameter task");
    const auto beforeSwap = page.session()->attempts().size();
    require(
        !page.requestExecution(
            {{"values", QJsonObject{{"current_limit_a",
                                     context.parameters["current_limit_a"]}}}},
            true, &error) &&
            page.session()->attempts().size() == beforeSwap && sent == 1 &&
            !page.findChild<QPushButton*>("guideExecute")->isEnabled(),
        "simulation swap admission blocks before creating any attempt");
    purpose->setCurrentIndex(purpose->findData("bringup"));
    for (const auto& taskId : {"algorithm.rate", "algorithm.deadtime"}) {
      require(page.selectTask(taskId), "select CLI-only task");
      require(page.requestPreparation(true, &error),
              "prepare CLI-only task readback");
      const auto attempts = page.session()->attempts().size();
      error.clear();
      require(
          !page.requestExecution({}, true, &error) && error.contains("CLI") &&
              page.session()->attempts().size() == attempts &&
              !page.session()->outputUnknown(),
          "CLI-only GUI actions must be rejected before creating an attempt");
      require(!page.findChild<QPushButton*>("guideExecute")->isEnabled() &&
                  page.findChild<QLabel*>("guideEvaluation")
                      ->text()
                      .contains("CLI"),
              "CLI-only task controls stay disabled with an explicit CLI hint");
    }
    auto* position_kp = page.findChild<QLineEdit*>("guideRam-position_kp");
    auto* current_limit = page.findChild<QLineEdit*>("guideRam-current_limit_a");
    auto* action_confirm =
        page.findChild<QCheckBox*>("guideActionConfirmation");
    auto* execute_btn = page.findChild<QPushButton*>("guideExecute");
    require(position_kp && current_limit && action_confirm && execute_btn,
            "missing RAM parameter or confirmation controls");
    require(page.selectTask("config.position-params"),
            "select position parameter task");
    position_kp->setText("2.5");
    require(page.selectTask("config.bench-params") &&
                !position_kp->isEnabled() && position_kp->text() == "2.5" &&
                current_limit->isEnabled(),
            "switching back to bench params must disable position draft while retaining text");
    current_limit->setText(
        QString::number(context.parameters["current_limit_a"].toDouble()));
    require(page.requestPreparation(true, &error), qPrintable(error));
    action_confirm->setChecked(true);
    require(execute_btn->isEnabled(),
            "execute button must be enabled after bench parameter preparation");
    execute_btn->click();
    require(sent == 2 && last_values.contains("current_limit_a") &&
                !last_values.contains("position_kp"),
            "parameter execution must exclude disabled drafts from other tasks");
    require(page.selectTask("config.position-params") &&
                position_kp->text() == "2.5",
            "position parameter draft must remain intact after bench execution");
    return 0;
  } catch (const std::exception& failure) {
    std::fprintf(stderr, "%s\n", failure.what());
    return 1;
  }
}
