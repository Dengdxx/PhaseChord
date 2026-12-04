/** @file hardware_guide_recovery_test.cpp
 *  @brief 通过实际主窗口验证准备交接、确认作废与未知输出恢复，不连接实板。
 */
#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFontDatabase>
#include <QJsonDocument>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QTemporaryDir>
#include <QThread>
#include <cstdio>
#include <cstdlib>
#include <exception>
#ifdef Q_OS_LINUX
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#endif

// 主窗口尚未独立成可链接模块；复用实际实现并重命名入口，不增加生产测试接口。
#define main phasechord_application_entry
#include "../../src/main.cpp"
#undef main

namespace {
void RequireRecovery(bool value, const char* message) {
  if (!value) {
    std::fprintf(stderr, "%s\n", message);
    std::exit(1);
  }
}
void AwaitWorkbenchIdle(QApplication& app, Workbench& window);
#ifdef Q_OS_LINUX
// 使用伪终端运行真实 GUI、worker 和串口协议，验证 IPC 成功对应实际 estop 写出。
void CheckProxyWorkerEmergencyStop(QApplication& app, const QString& root,
                                   bool stall = false) {
  const int master = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
  RequireRecovery(master >= 0 && grantpt(master) == 0 && unlockpt(master) == 0,
                  "create serial board pseudo-terminal");
  const QString port = QString::fromLocal8Bit(ptsname(master));
  std::atomic_bool running{true}, active{false}, estop{false}, stop{false};
  std::atomic_bool waiting{false};
  auto* board = QThread::create([&] {
    QByteArray buffer;
    while (running.load()) {
      pollfd descriptor{master, POLLIN, 0};
      if (poll(&descriptor, 1, 10) <= 0) continue;
      char bytes[512];
      const auto count = read(master, bytes, sizeof(bytes));
      if (count <= 0) continue;
      buffer.append(bytes, int(count));
      while (buffer.contains('\n')) {
        const auto end = buffer.indexOf('\n');
        const auto command = buffer.left(end).trimmed();
        buffer.remove(0, end + 1);
        if (command.isEmpty()) continue;
        QJsonObject reply{{"ok", true}};
        if (command == "info") {
          reply = {{"ok", true},
                   {"fw", 4},
                   {"board_uid", "00112233445566778899aabb"}};
        } else if (command == "status") {
          if (stall && active.load()) {
            waiting.store(true);
            continue;
          }
          reply = {{"ok", true},
                   {"state", active.load() ? "cal_r" : "idle"},
                   {"pwm", active.load()},
                   {"armed", active.load()},
                   {"zero_active", false},
                   {"fresh", true},
                   {"fault", 0},
                   {"board_fault", 0},
                   {"config_error", false}};
        } else if (command.startsWith("ready ")) {
          reply["ready"] = true;
          reply["reason"] = "ready";
        } else if (command.startsWith("get ")) {
          reply["value"] = 1;
        } else if (command == "cal r") {
          active.store(true);
        } else if (command == "stop" || command == "estop") {
          (command == "estop" ? estop : stop).store(true);
          active.store(false);
        }
        const auto packet =
            QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n';
        (void)write(master, packet.constData(), size_t(packet.size()));
      }
    }
  });
  board->start();
  {
    QSettings settings(root + "/proxy-settings.ini", QSettings::IniFormat);
    Workbench window(SerialSession::Source::Serial, settings);
    auto* ports = window.findChild<QWidget*>("deviceSerialControls")
                      ->findChild<QComboBox*>();
    ports->addItem(port, port);
    ports->setCurrentIndex(ports->count() - 1);
    RequireRecovery(window.session().open(port), "open GUI serial connection");
    AwaitWorkbenchIdle(app, window);
    const QString name = "phasechord-worker-estop-" +
                         QString::number(QCoreApplication::applicationPid());
    RequireRecovery(window.startGuiProxy(name), "start real workbench proxy");
    guide::ExecutionRequest request;
    request.task = "calibration.r";
    request.trial = "cal";
    request.options = {{"kind", "r"}, {"timeout_s", 10}};
    request.directory = root + "/proxy-task";
    request.confirmed = true;
    window.findChild<HardwareGuidePage*>()->executionRequested(request,
                                                               "fixture");
    QElapsedTimer timer;
    timer.start();
    while ((!active.load() || (stall && !waiting.load())) &&
           timer.elapsed() < 3000)
      app.processEvents();
    RequireRecovery(active.load(), "actual task worker starts calibration");
    bool sent = false;
    auto* client = QThread::create([&] {
      device::GuiProxyClient proxy;
      proxy.connectToGui(name);
      sent = proxy.emergencyStop();
    });
    client->start();
    timer.restart();
    while (!client->isFinished() && timer.elapsed() < 3000) app.processEvents();
    RequireRecovery(client->wait(100), "IPC emergency-stop client completes");
    if (stall)
      RequireRecovery(timer.elapsed() < 400,
                      "worker must send estop before the outstanding UART "
                      "request times out");
    delete client;
    AwaitWorkbenchIdle(app, window);
    RequireRecovery(
        sent && estop.load() && !stop.load(),
        "IPC emergency stop reported success without sending estop to worker");
  }
  running.store(false);
  board->wait();
  delete board;
  close(master);
}
#endif
QJsonObject ResourceRecovery(const QString& name) {
  QFile file(":/guide-data/" + name);
  RequireRecovery(file.open(QIODevice::ReadOnly), "open recovery catalog");
  return QJsonDocument::fromJson(file.readAll()).object();
}

void AwaitWorkbenchIdle(QApplication& app, Workbench& window) {
  const auto* source = window.findChild<QComboBox*>("deviceSource");
  QElapsedTimer timer;
  timer.start();
  do {
    app.processEvents();
  } while ((!source->isEnabled() || window.session().busy()) &&
           timer.elapsed() < 2000);
  RequireRecovery(source->isEnabled() && !window.session().busy(),
                  "workbench worker and automatic diagnosis finish");
}

void CheckCalibrationPage(QApplication& app, Workbench& window,
                          const QString& screenshot) {
  auto* sections = window.findChild<QButtonGroup*>("guideSections");
  sections->button(4)->click();
  auto* panel = window.findChild<GuideCalibrationPanel*>();
  RequireRecovery(panel && panel->isVisibleTo(&window),
                  "calibration page opens in the workbench");
  auto confirm = [&](const char* name,
                     QMessageBox::StandardButton answer = QMessageBox::Ok) {
    auto* button = panel->findChild<QPushButton*>(name);
    RequireRecovery(button && button->isEnabled(),
                    "calibration control must be usable");
    QTimer::singleShot(0, [answer] {
      auto* dialog =
          qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
      RequireRecovery(dialog && dialog->button(answer),
                      "confirmation must precede the operation");
      dialog->button(answer)->click();
    });
    button->click();
    AwaitWorkbenchIdle(app, window);
  };
  auto params = [&] {
    return window.session().simulatedSnapshot()["parameters"].toObject();
  };
  const auto before = window.session().simulatedSnapshot();
  confirm("calibrationStart", QMessageBox::Cancel);
  RequireRecovery(window.session().simulatedSnapshot() == before,
                  "cancel must preserve simulated RAM");
  for (const char* action : {"zero", "rl", "sweep", "cogging"}) {
    panel->findChild<QPushButton*>("calibration-" + QByteArray(action))
        ->click();
    confirm("calibrationStart");
    const auto p = params();
    if (QString(action) == "zero")
      RequireRecovery(
          p["offset_a"] == 2047.9 && p["current_zero_valid_mask"] == 7,
          "zero readback");
    if (QString(action) == "rl")
      RequireRecovery(p["phase_resistance_ohm"] == .806 &&
                          p["phase_inductance_h"] == .000982,
                      "merged resistance and inductance readback");
    if (QString(action) == "sweep" || QString(action) == "cogging") {
      const bool encoder = QString(action) == "sweep";
      if (encoder) {
        RequireRecovery(
            p["direction"] == -1 && p["commutation_calibrated"] == 1,
            "commutation readback from sweep");
      }
      const QString key = encoder ? "encoder_correction" : "cogging";
      const auto table = window.session()
                             .simulatedSnapshot()["tables"]
                             .toObject()[key]
                             .toArray();
      RequireRecovery(
          table.size() == 256 && table[12].toInt() != 0 &&
              p[key + "_enabled"] == 1 &&
              panel->findChild<QWidget*>("calibrationCurve")->isVisible(),
          "enabled table uses actual readback nodes");
      if (encoder && !screenshot.isEmpty())
        RequireRecovery(window.grab().save(screenshot),
                        "save native Qt screenshot");
    }
  }
  confirm("calibrationSave");
  const auto saved = window.session().simulatedSnapshot();
  panel->findChild<QPushButton*>("calibration-sweep")->click();
  auto* encoderCheck = panel->findChild<QCheckBox*>("calibrationEncoderTable");
  RequireRecovery(encoderCheck && encoderCheck->isChecked(),
                  "sweep defaults to generating the encoder correction table");
  encoderCheck->setChecked(false);
  confirm("calibrationStart");
  RequireRecovery(params()["cogging_enabled"] == 0 &&
                      params()["encoder_correction_enabled"] == 0,
                  "new angle basis disables both old tables");
  confirm("calibrationVerify", QMessageBox::Yes);
  RequireRecovery(saved == window.session().simulatedSnapshot(),
                  "simulated reboot restores the entire saved snapshot");
  sections->button(1)->click();
  {
    auto* spinSave = window.findChild<QPushButton*>("spinSaveFlash");
    RequireRecovery(spinSave && spinSave->isEnabled(),
                    "clean spin page allows saving to Flash");
    QTimer::singleShot(0, [] {
      auto* dialog =
          qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
      RequireRecovery(dialog && dialog->button(QMessageBox::Ok),
                      "spin Flash save must require confirmation");
      dialog->button(QMessageBox::Ok)->click();
    });
    spinSave->click();
    AwaitWorkbenchIdle(app, window);
    RequireRecovery(window.session().simulatedSavedSnapshot() ==
                        window.session().simulatedSnapshot(),
                    "spin save-to-Flash updates simulated saved snapshot");
  }
  window.findChild<QPushButton*>("spinEstopButton")->click();
  AwaitWorkbenchIdle(app, window);
  sections->button(4)->click();
  AwaitWorkbenchIdle(app, window);
  auto* clear = panel->findChild<QPushButton*>("calibrationClearFault");
  RequireRecovery(clear->isVisible() && clear->isEnabled(),
                  "same simulated fault is visible on calibration page");
  clear->click();
  AwaitWorkbenchIdle(app, window);
  RequireRecovery(
      !clear->isVisible() &&
          panel->findChild<QPushButton*>("calibrationStart")->isEnabled() &&
          saved == window.session().simulatedSnapshot(),
      "calibration clear restores readiness without changing RAM or rerunning "
      "the action");
  auto* source = window.findChild<QComboBox*>("deviceSource");
  source->setCurrentIndex(source->findData(int(SerialSession::Source::Serial)));
  RequireRecovery(
      !panel->findChild<QPushButton*>("calibrationStart")->isEnabled() &&
          !panel->findChild<QWidget*>("calibrationCurve")->isVisible(),
      "disconnect discards calibration readbacks");
}

void CheckDailyPreparation(QApplication& app, Workbench& window,
                           const QString& directory) {
  auto* page = window.findChild<HardwareGuidePage*>();
  auto data = ResourceRecovery("tasks.json");
  auto tasks = data["tasks"].toArray();
  for (int i = 0; i < tasks.size(); ++i) {
    auto task = tasks[i].toObject();
    if (task["id"] != "current.step") continue;
    task["requires"] = QJsonArray{};
    task["requires_any"] = QJsonArray{};
    tasks[i] = task;
  }
  data["tasks"] = tasks;
  // 主窗口固定使用内置目录；仅在测试中剔除外部台架前置，保留真实交接与执行器。
  auto& catalog = const_cast<guide::Catalog&>(page->catalog());
  RequireRecovery(catalog.load(ResourceRecovery("guide.json"),
                               ResourceRecovery("components.json"), data),
                  "load daily handoff fixture");
  guide::Context context;
  context.simulation = true;
  context.board_id = "daily-handoff-fixture";
  const auto info = window.session().simulatedReply("info");
  context.uid = info["board_uid"].toString();
  context.firmware = guide::firmwareIdentity(info);
  context.assembly = {{"motor", "simulation-only"}};
  context.parameters =
      window.session().simulatedSnapshot()["parameters"].toObject();
  const QJsonObject approval{{"approved", true},
                             {"source", "simulation"},
                             {"version", "handoff-fixture"},
                             {"evidence", QJsonArray{"simulation-only"}},
                             {"max_interval_s", .001}};
  context.approvals = {{"power.entry", approval},
                       {"protection.entry", approval},
                       {"current.step.result", approval}};
  QString error;
  RequireRecovery(page->createSession(directory, context, &error),
                  "create daily handoff session");
  page->findChild<QButtonGroup*>("guideSections")->button(0)->click();
  auto* manual = page->findChild<QCheckBox*>("dailyManualConfirmation");
  auto* prepare = page->findChild<QPushButton*>("dailyPrepare");
  auto* confirm = page->findChild<QCheckBox*>("dailyExecutionConfirmation");
  auto* execute = page->findChild<QPushButton*>("dailyExecute");
  auto* source = window.findChild<QComboBox*>("deviceSource");
  page->findChild<QLineEdit*>("dailyOption-amps")->setText(".03");
  page->findChild<QLineEdit*>("dailyOption-timeout")->setText("2");
  page->findChild<QLineEdit*>("dailyOption-max_iq_error_a")->setText(".01");
  page->findChild<QLineEdit*>("dailyOption-max_id_a")->setText(".02");
  manual->setChecked(true);
  RequireRecovery(prepare->isEnabled() && prepare->isVisible(),
                  "daily preparation is available");
  prepare->click();
  AwaitWorkbenchIdle(app, window);
  RequireRecovery(
      page->session()->evaluate("current.step").action_permitted &&
          manual->isChecked() && confirm->isEnabled() &&
          !confirm->isChecked() && !execute->isEnabled(),
      "automatic diagnosis preserves completed preparation and still "
      "requires this action's confirmation");
  confirm->setChecked(true);
  RequireRecovery(execute->isEnabled(),
                  "the prepared positive action can be confirmed");
  page->findChild<QPushButton*>("dailyStepChip")
      ->menu()
      ->actions()
      .at(1)
      ->trigger();
  RequireRecovery(!manual->isChecked() && prepare->isVisible() &&
                      !confirm->isChecked() && !confirm->isEnabled() &&
                      !execute->isEnabled(),
                  "changing current direction requires new preparation");
  manual->setChecked(true);
  prepare->click();
  AwaitWorkbenchIdle(app, window);
  RequireRecovery(manual->isChecked() && confirm->isEnabled() &&
                      !confirm->isChecked() && !execute->isEnabled(),
                  "new direction preparation may replace the old task and "
                  "survives automatic diagnosis");
  int executions = 0;
  const auto executionConnection = QObject::connect(
      page, &HardwareGuidePage::executionRequested, &window,
      [&](const guide::ExecutionRequest& request, const QString&) {
        ++executions;
        RequireRecovery(request.task == "current.step" &&
                            request.options["amps"] == -.03 &&
                            request.options["measurement_id"] == "negative" &&
                            request.confirmed,
                        "daily action reaches the actual workbench executor");
      });
  confirm->setChecked(true);
  execute->click();
  AwaitWorkbenchIdle(app, window);
  RequireRecovery(
      executions == 1 && page->session()->attempts().size() == 1 &&
          page->session()->attempts().last().terminal &&
          page->session()->attempts().last().execution.stop_confirmed &&
          !page->session()->attempts().last().execution.output_unknown &&
          !confirm->isChecked() && !execute->isEnabled() &&
          !page->session()->conclusion("current").hardware_pass,
      "one confirmed action finishes through the common simulated executor "
      "without retaining permission or asserting a hardware pass");
  manual->setChecked(true);
  prepare->click();
  AwaitWorkbenchIdle(app, window);
  RequireRecovery(manual->isChecked() && confirm->isEnabled() &&
                      !confirm->isChecked() && !execute->isEnabled(),
                  "a subsequent action is independently prepared through "
                  "automatic diagnosis");
  confirm->setChecked(true);
  // 模拟后续固件回包，经主窗口的真实诊断信号路径更新当前动作就绪。
  window.session().reply(
      "current", {{"ok", true}, {"ready", false}, {"reason", "current_zero"}});
  RequireRecovery(!confirm->isChecked() && !confirm->isEnabled() &&
                      !execute->isEnabled() &&
                      page->findChild<QLabel*>("dailyStageTitle")
                          ->text()
                          .contains("current_zero"),
                  "fresh blocked readiness overrides the preparation snapshot");
  window.session().reply("current",
                         {{"ok", true}, {"ready", true}, {"reason", "ready"}});
  RequireRecovery(confirm->isEnabled() && !confirm->isChecked() &&
                      !execute->isEnabled() && executions == 1,
                  "restored readiness still requires a new confirmation");
  confirm->setChecked(true);
  auto* spin = page->spinPanel();
  spin->applyLoadedParameters(
      window.session().simulatedSnapshot()["parameters"].toObject());
  auto* spin_readback = spin->findChild<QLabel*>("spinParamsSync");
  RequireRecovery(spin_readback && spin_readback->text() == "RAM 已读回",
                  "refresh fixture starts with an acknowledged RAM baseline");
  window.findChild<QPushButton*>("deviceRefresh")->click();
  RequireRecovery(spin_readback->text() == "RAM 已读回",
                  "starting a read-only refresh must preserve RAM readback "
                  "while invalidating action preparation");
  AwaitWorkbenchIdle(app, window);
  RequireRecovery(
      !manual->isChecked() && !confirm->isEnabled() && !execute->isEnabled(),
      "a separate user refresh invalidates prior preparation");
  manual->setChecked(true);
  prepare->click();
  AwaitWorkbenchIdle(app, window);
  confirm->setChecked(true);
  source->setCurrentIndex(source->findData(int(SerialSession::Source::Serial)));
  AwaitWorkbenchIdle(app, window);
  source->setCurrentIndex(
      source->findData(int(SerialSession::Source::Calibrated)));
  AwaitWorkbenchIdle(app, window);
  RequireRecovery(!manual->isChecked() && !confirm->isChecked() &&
                      !confirm->isEnabled() && !execute->isEnabled() &&
                      executions == 1,
                  "changing the connection source requires new preparation");
  QObject::disconnect(executionConnection);
}
}  // namespace
int main(int argc, char** argv) {
  QApplication app(argc, argv);
#ifdef Q_OS_WIN
  if (argc >= 2 && QByteArray(argv[1]) == "calibration") {
    for (const auto& name :
         {"msyh.ttc", "msyhbd.ttc", "segoeui.ttf", "consola.ttf"})
      QFontDatabase::addApplicationFont(qEnvironmentVariable("WINDIR") +
                                        "/Fonts/" + name);
    app.setFont(QFont(u"Microsoft YaHei UI"_s, 10));
  }
#endif
  QTemporaryDir root;
#ifdef Q_OS_LINUX
  if (argc >= 2 && QByteArray(argv[1]) == "proxy") {
    CheckProxyWorkerEmergencyStop(app, root.path());
    QDir(root.path()).mkdir("stalled");
    CheckProxyWorkerEmergencyStop(app, root.path() + "/stalled", true);
    return 0;
  }
#endif
  QSettings settings(root.path() + "/settings.ini", QSettings::IniFormat);
  Workbench window(SerialSession::Source::Calibrated, settings);
  window.resize(1280, 800);
  window.show();
  window.session().refresh();
  QElapsedTimer timer;
  timer.start();
  do {
    app.processEvents();
  } while (window.session().busy() && timer.elapsed() < 2000);
  RequireRecovery(!window.session().busy(),
                  "initial simulated diagnosis completes");
  if (argc >= 2 && QByteArray(argv[1]) == "calibration") {
    CheckCalibrationPage(
        app, window, argc == 3 ? QString::fromLocal8Bit(argv[2]) : QString{});
    return 0;
  }
  auto* navigation = window.findChild<QTabBar*>("pageNav");
  auto* page = window.findChild<HardwareGuidePage*>();
  auto* details = window.findChild<QDialog*>("deviceStatusDialog");
  auto* start = window.findChild<QPushButton*>("deviceReadRam");
  const auto* summary = window.findChild<QLabel*>("deviceStatusSummary");
  const auto* body = window.findChild<QFrame*>("dailyBody");
  const auto* equipment = window.findChild<QFrame*>("dailyEquipment");
  const auto* currentGoal = window.findChild<QPushButton*>("dailyGoalCurrent");
  const auto* positionGoal = window.findChild<QPushButton*>("dailyGoalPosition");
  const auto* execute = window.findChild<QPushButton*>("dailyExecute");
  RequireRecovery(body && equipment && currentGoal && positionGoal && execute && execute->isVisible() &&
                      std::abs(currentGoal->width() - positionGoal->width()) <= 1 &&
                      std::abs(3 * equipment->width() - body->width()) < 8 &&
                      window.rect().contains(execute->mapTo(&window, execute->rect().bottomRight())),
                  "equal goal cards, 2:1 task layout and execution control must fit the desktop home page");
  RequireRecovery(
      navigation && navigation->count() == 4 &&
          navigation->tabText(0) == QStringLiteral("设备调试") &&
          navigation->tabText(2) == QStringLiteral("电机档案") &&
          window.findChild<QPushButton*>("deviceSource") == nullptr && page &&
          details && start && start->isEnabled() &&
          summary->text().contains("373433"),
      "device page unifies current readback and guide");
  window.findChild<QPushButton*>("deviceStatusDetails")->click();
  RequireRecovery(details->isVisible() &&
                      details->findChild<QTableWidget*>()->rowCount() == 7,
                  "status details expose the seven firmware actions");
  start->click();
  timer.restart();
  auto* ram = details->findChild<QPlainTextEdit*>("deviceRamReadback");
  while ((!start->isEnabled() || ram->isHidden()) && timer.elapsed() < 2000)
    app.processEvents();
  const auto snapshot =
      QJsonDocument::fromJson(ram->toPlainText().toUtf8()).object();
  const auto parameters = snapshot["parameters"].toObject();
  RequireRecovery(snapshot["source"] == "simulation" &&
                      parameters.size() == 69 &&
                      parameters["outer_loop_mode"] == 1 &&
                      parameters.contains("cascade_position_kp") &&
                      parameters.contains("velocity_kp") &&
                      parameters.contains("velocity_ki") &&
                      parameters.contains("velocity_integral_limit_nm") &&
                      snapshot["tables"]
                              .toObject()["encoder_correction"]
                              .toArray()
                              .size() == 256 &&
                      !page->session(),
                  "read-only RAM inspection returns the complete model without "
                  "starting a trial");
  const auto* spin = page->spinPanel();
  RequireRecovery(
      spin->findChild<QLabel*>("spinParamsSync")->text() == "RAM 已读回" &&
          spin->currentTarget().parameters["torque_constant_nm_per_a"] ==
              snapshot["parameters"].toObject()["torque_constant_nm_per_a"],
      "the full RAM inspection must synchronize the spin baseline and marker");
  details->findChild<QPushButton*>("guideReasonNavigation")->click();
  RequireRecovery(!details->isVisible() &&
                      page->selectedTask() == "current.step" &&
                      !page->session(),
                  "inspecting a ready action opens the same task without "
                  "creating evidence");

  guide::Context context;
  context.simulation = true;
  context.board_id = "external-recovery-fixture";
  context.uid = "002900343147501832373433";
  context.firmware = "simulation-only";
  context.pcb_revision = "fixture-pcb";
  context.assembly = {{"motor", "fixture"}};
  context.supply = {{"source", "fixture"}};
  context.mechanical = {{"fixture", "phases-open"}};
  context.parameters =
      window.session().simulatedSnapshot()["parameters"].toObject();
  const QJsonObject approval{{"approved", true},
                             {"source", "external-fixture"},
                             {"version", "test-only"},
                             {"evidence", QJsonArray{"fixture"}}};
  context.approvals = {{"power.entry", approval},
                       {"protection.entry", approval}};
  auto data = ResourceRecovery("tasks.json");
  QJsonArray tasks;
  for (const auto& value : data["tasks"].toArray()) {
    auto task = value.toObject();
    if (task["id"] != "pwm.single-duty") continue;
    // 夹具只构造已发生的中断，不伪造板卡前置或发送输出命令。
    task["requires"] = QJsonArray{};
    tasks.append(task);
  }
  data["tasks"] = tasks;
  guide::Catalog catalog;
  RequireRecovery(catalog.load(ResourceRecovery("guide.json"),
                               ResourceRecovery("components.json"), data),
                  "load interrupted execution fixture");
  guide::Session session(catalog);
  QString error;
  const auto directory = root.path() + "/session";
  RequireRecovery(session.create(directory, context, &error),
                  "create interrupted session");
  session.setReadback({{"uid", context.uid},
                       {"firmware", context.firmware},
                       {"parameters", context.parameters},
                       {"state", "idle"},
                       {"pwm", 0},
                       {"armed", 0},
                       {"zero_active", 0},
                       {"healthy", true},
                       {"ready", true},
                       {"source", "simulation"}});
  QStringList manual;
  for (const auto& value :
       catalog.task("pwm.single-duty")->prepare["manual"].toArray())
    manual << value.toString();
  session.confirmPreparation(
      "pwm.single-duty", manual,
      {"identity", "parameters", "ready", "stopped", "healthy"});
  const auto attempt = session.startAttempt("pwm.single-duty", {}, &error);
  RequireRecovery(!attempt.isEmpty(), "plan interrupted PWM attempt");
  guide::ExecutionRecord interrupted;
  interrupted.output_unknown = true;
  RequireRecovery(session.finishAttempt(attempt, interrupted, &error),
                  "persist unknown output");
  RequireRecovery(page->openSession(directory, &error),
                  "open actual unknown execution in GUI");
  window.showHardwareGuide(false);
  RequireRecovery(!start->isEnabled(),
                  "unknown output disables unrelated RAM inspection");
  guide::Session alternative(catalog);
  const auto alternativeDirectory = root.path() + "/same-board-alternative";
  RequireRecovery(alternative.create(alternativeDirectory, context, &error),
                  "create a separate session for the same device");
  RequireRecovery(
      !page->openSession(alternativeDirectory, &error),
      "switching sessions must not discard the active recovery lock");
  const auto replacementDirectory = root.path() + "/same-board-new";
  RequireRecovery(
      !page->createSession(replacementDirectory, context, &error) &&
          !QFile::exists(replacementDirectory + "/session.json"),
      "creating a session must not discard the active recovery lock");
  RequireRecovery(
      page->session()->outputUnknown() &&
          page->session()->attempts().last().id == attempt &&
          !start->isEnabled(),
      "rejected replacement preserves unknown history and arbitration");
  RequireRecovery(page->selectTask("board.unpowered"),
                  "select read-only recovery");
  RequireRecovery(page->requestPreparation(true, &error),
                  "request actual workbench preparation");
  auto* recover = page->findChild<QPushButton*>("guideRecover");
  RequireRecovery(recover, "public recovery control exists");
  // 恢复按钮要等准备线程和随后的自动诊断都结束才可用。
  timer.restart();
  do {
    app.processEvents();
  } while (!recover->isEnabled() && timer.elapsed() < 5000);
  RequireRecovery(recover->isEnabled(),
                  "actual workbench preparation completes");
  RequireRecovery(page->acknowledgeRecovery(&error),
                  error.toUtf8().constData());
  RequireRecovery(page->session()->attempts().last().execution.output_unknown &&
                      page->session()->evaluate("pwm.single-duty").state ==
                          guide::State::Unknown,
                  "recovery preserves the unknown historical verdict");
  timer.restart();
  while (window.session().busy() && timer.elapsed() < 2000) app.processEvents();
  RequireRecovery(
      start->isEnabled(),
      "successful recovery restores RAM inspection without rerunning PWM");
  window.findChild<QTabBar*>("pageNav")->setCurrentIndex(0);
  RequireRecovery(start->isEnabled(),
                  "returning to device page retains recovered controls");
  RequireRecovery(page->createSession(replacementDirectory, context, &error) &&
                      page->openSession(alternativeDirectory, &error),
                  "explicit recovery permits deliberate session replacement");
  CheckDailyPreparation(app, window, root.path() + "/daily-handoff");
  auto* source_combo = window.findChild<QComboBox*>("deviceSource");
  auto* can_node = window.findChild<QSpinBox*>("deviceCanNode");
  auto* can_backend = window.findChild<QComboBox*>("deviceCanBackend");
  auto* can_channel = window.findChild<QComboBox*>("deviceCanChannel");
  auto* scan_can = window.findChild<QPushButton*>("deviceScanCan");
  auto* can_telemetry = window.findChild<QCheckBox*>("deviceCanTelemetry");
  RequireRecovery(source_combo && source_combo->count() == 3 &&
                      source_combo->itemText(0) == u"串口"_s &&
                      source_combo->itemText(1) == u"CAN"_s &&
                      source_combo->itemText(2) == u"模拟"_s && can_node &&
                      can_backend && can_channel && scan_can && can_telemetry,
                  "device CAN connection and converged source widgets exist");
  RequireRecovery(!can_telemetry->isChecked(),
                  "CAN periodic telemetry toggle defaults to off");
  RequireRecovery(can_node->parentWidget()->isHidden(),
                  "CAN controls stay hidden when simulated source is active");
  RequireRecovery(can_node->value() == 1 && can_node->minimum() == 1 &&
                      can_node->maximum() == 127,
                  "CAN node selector defaults to 1 with valid 1..127 range");
  const int can_source_index =
      source_combo->findData(static_cast<int>(SerialSession::Source::Can));
  const int prev_source_index = source_combo->currentIndex();
  RequireRecovery(can_source_index >= 0, "device source lists real CAN option");
  source_combo->setCurrentIndex(can_source_index);
  app.processEvents();
  RequireRecovery(!can_node->parentWidget()->isHidden(),
                  "selecting real CAN reveals CAN adapter controls");
  source_combo->setCurrentIndex(prev_source_index);
  app.processEvents();
  RequireRecovery(can_node->parentWidget()->isHidden(),
                  "returning to simulated source hides CAN controls again");

  // 模拟模式下开启代理时，仅用于校验 --via-gui
  // 客户端会被明确拒绝而不会误写实板。
  const QString proxyName = u"phasechord-recovery-test-"_s +
                            QString::number(QCoreApplication::applicationPid());
  RequireRecovery(window.startGuiProxy(proxyName),
                  "start workbench GUI proxy on unique test socket");
  bool rejectedSimulatedProxy = false;
  auto* probeThread = QThread::create([&] {
    try {
      device::GuiProxyClient client;
      client.connectToGui(proxyName);
    } catch (const std::exception&) {
      rejectedSimulatedProxy = true;
    }
  });
  timer.restart();
  probeThread->start();
  while (!probeThread->isFinished() && timer.elapsed() < 2000) {
    app.processEvents(QEventLoop::AllEvents, 10);
  }
  RequireRecovery(probeThread->wait(100) && rejectedSimulatedProxy,
                  "simulated Workbench rejects --via-gui client connection");
  probeThread->deleteLater();
  return 0;
}
