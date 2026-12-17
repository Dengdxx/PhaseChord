/** @file hardware_guide_recovery_test.cpp
 *  @brief 通过实际主窗口验证标定流程、标定参数弹窗、状态详情路由及代理急停。
 */
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QThread>
#include <QToolButton>
#include <cstdio>
#include <cstdlib>
#ifdef Q_OS_LINUX
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#endif

#include "config/config_transfer.hpp"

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

void CheckDeviceRefresh(QApplication& app, Workbench& window) {
  auto* dialog = window.findChild<QDialog*>("deviceStatusDialog");
  auto* disclosure = dialog->findChild<QToolButton*>("disclosure");
  auto* sections = window.findChild<QButtonGroup*>("guideSections");
  auto* run = window.findChild<QPushButton*>("calibrationStart");
  auto* clear = window.findChild<QPushButton*>("calibrationClearFault");
  auto* estop = window.findChild<QPushButton*>("spinEstopButton");
  const auto* summary = window.findChild<QLabel*>("deviceStatusSummary");
  const auto* feedback = window.findChild<QLabel*>("deviceFeedback");
  QPlainTextEdit* raw = nullptr;
  for (auto* edit : dialog->findChildren<QPlainTextEdit*>()) {
    if (edit->objectName() != "deviceRamReadback") raw = edit;
  }
  RequireRecovery(disclosure && sections && run && clear && estop && raw &&
                      summary && feedback,
                  "device refresh probes exist");
  int rawUpdates = 0;
  int faultReplies = 0;
  QObject counter;
  QObject::connect(raw, &QPlainTextEdit::textChanged, &counter,
                   [&] { ++rawUpdates; });
  QObject::connect(
      &window.session(), &SerialSession::reply, &counter,
      [&](const QString& action, const QJsonObject& reply) {
        if (action != "status" || reply["state"] != "fault") return;
        RequireRecovery(window.session().busy() && clear->isVisible() &&
                            !clear->isEnabled(),
                        "fault is visible and locked before readiness replies");
        ++faultReplies;
      });
  QElapsedTimer timer;
  timer.start();
  for (int i = 0; i < 4; ++i) {
    window.session().setSimulatedEmergencyStop(i % 2 == 0);
    const auto previous_summary = summary->text();
    window.session().refresh();
    RequireRecovery(window.session().busy() && !run->isEnabled() &&
                        estop->isEnabled() &&
                        !sections->checkedButton()->isEnabled(),
                    "device refresh locks calibration and section navigation");
    RequireRecovery(
        feedback->isHidden() && summary->text() == previous_summary,
        "device read keeps routine progress out of the footer and identity");
    if (i % 2 == 1) {
      RequireRecovery(clear->isVisible() && !clear->isEnabled() &&
                          summary->text().contains(u"故障"_s) &&
                          !summary->text().contains(u"故障未读"_s),
                      "same-device refresh retains and locks confirmed fault");
    }
    AwaitWorkbenchIdle(app, window);
    RequireRecovery(
        sections->checkedButton()->isEnabled() && feedback->isHidden(),
        "device refresh restores section navigation");
    RequireRecovery(clear->isVisible() == (i % 2 == 0),
                    "calibration sees the current fault on refresh completion");
  }
  std::fprintf(stderr, "device refresh collapsed: 4 cycles, raw=%d, %lld ms\n",
               rawUpdates, static_cast<long long>(timer.elapsed()));
  RequireRecovery(rawUpdates == 0, "collapsed raw readback stays untouched");
  RequireRecovery(faultReplies == 2, "refresh processes both fault replies");

  window.findChild<QPushButton*>("deviceStatusDetails")->click();
  disclosure->click();
  const auto contents = [&] {
    return QJsonDocument::fromJson(raw->toPlainText().toUtf8()).object();
  };
  RequireRecovery(
      raw->isVisible() && contents()["ready"].toObject().size() == 9 &&
          contents()["ready"].toObject().contains("tone"),
      "opening raw readback exposes all nine readiness replies including tone");
  rawUpdates = 0;
  timer.restart();
  window.session().setSimulatedEmergencyStop(true);
  window.session().refresh();
  AwaitWorkbenchIdle(app, window);
  std::fprintf(stderr, "device refresh expanded: 1 cycle, raw=%d, %lld ms\n",
               rawUpdates, static_cast<long long>(timer.elapsed()));
  RequireRecovery(rawUpdates <= 2 &&
                      contents()["ready"].toObject().size() == 9 &&
                      contents()["status"].toObject()["state"] == "fault",
                  "expanded raw readback publishes the complete refresh");

  dialog->close();
  rawUpdates = 0;
  window.session().setSimulatedEmergencyStop(false);
  window.session().refresh();
  AwaitWorkbenchIdle(app, window);
  RequireRecovery(rawUpdates == 0,
                  "closed status dialog skips expanded raw readback");
  window.findChild<QPushButton*>("deviceStatusDetails")->click();
  RequireRecovery(contents()["status"].toObject()["state"] == "idle",
                  "reopening status details displays the latest refresh");
  dialog->close();
  auto& session = window.session();
  const auto healthy = session.simulatedReply("status");
  auto fault = healthy;
  fault["board_fault"] = 4;
  auto partial = healthy;
  partial.remove("board_fault");
  auto no_state = healthy;
  no_state["state"] = "";
  auto unknown_state = healthy;
  unknown_state["state"] = "unrecognized";
  auto no_ok = healthy;
  no_ok.remove("ok");
  auto invalid_ok = healthy;
  invalid_ok["ok"] = 1;
  auto partial_bridge = healthy;
  partial_bridge.remove("armed");
  // 注入截断状态和新 UID，只验证主窗口的快照处理，无需真实串口。
  emit session.reply("status", fault);
  for (const auto& incomplete :
       {partial, no_state, unknown_state, no_ok, invalid_ok, partial_bridge}) {
    emit session.reply("status", incomplete);
    RequireRecovery(summary->text().contains(u"板级故障"_s) &&
                        summary->text().contains(u"桥状态未读"_s) &&
                        clear->isVisible() && !run->isEnabled(),
                    "incomplete reply retains fault and blocks actions");
  }
  emit session.reply("status", healthy);
  RequireRecovery(
      !clear->isVisible() && summary->text().contains(u"无固件故障"_s),
      "complete healthy status clears the confirmed fault");

  emit session.reply("status", fault);
  auto replacement = session.simulatedReply("info");
  auto no_uid = replacement;
  no_uid.remove("board_uid");
  emit session.reply("info", no_uid);
  RequireRecovery(summary->text().contains(u"板级故障"_s),
                  "partial identity cannot discard confirmed fault");
  replacement["board_uid"] = "aabbccdd0011223344556677";
  emit session.reply("info", replacement);
  RequireRecovery(!clear->isVisible() && !run->isEnabled() &&
                      summary->text().contains("556677") &&
                      !summary->text().contains(u"板级故障"_s),
                  "new UID clears old fault, snapshot and readiness");
}

void CheckParameterHandoffIdentity(QApplication& app) {
  class ParameterConsole final : public bench::Console {
   public:
    explicit ParameterConsole(QStringList& commands) : commands_(commands) {}

    QJsonObject exchange(const QString& command, int) override {
      commands_ << command;
      return {{"ok", true}, {"board_uid", "aabbccdd0011223344556677"}};
    }

   private:
    QStringList& commands_;
  };

  guide::SpinController controller;
  controller.setSimulatedMode(false, false);
  QStringList commands;
  const auto factory = [&] {
    return std::make_unique<ParameterConsole>(commands);
  };
  int identity_changes = 0;
  int failures = 0;
  int loads = 0;
  QObject::connect(&controller, &guide::SpinController::parameterDeviceChanged,
                   [&] { ++identity_changes; });
  QObject::connect(&controller, &guide::SpinController::operationFailed,
                   [&](const QString&) { ++failures; });
  QObject::connect(&controller, &guide::SpinController::parametersLoaded,
                   [&](const QJsonObject&) { ++loads; });
  const auto await = [&] {
    QElapsedTimer timer;
    timer.start();
    while (controller.isBusy() && timer.elapsed() < 2000) app.processEvents();
    RequireRecovery(!controller.isBusy(),
                    "parameter handoff identity check completes");
  };

  const auto expected = u"00112233445566778899aabb"_s;
  controller.readParameters(factory, {u"position_kp"_s}, expected);
  await();
  controller.writeParameters(factory, {{u"position_kp"_s, 1.5}}, expected);
  await();
  RequireRecovery(
      commands == QStringList{u"info"_s, u"info"_s} && identity_changes == 2 &&
          failures == 2 && loads == 0,
      "a replacement board rejects both parameter operations before get/set");
}

#ifdef Q_OS_LINUX
// 使用伪终端运行真实 GUI、标定 worker 和串口协议，验证 IPC 成功对应实际 estop
// 写出。
void CheckProxyWorkerEmergencyStop(QApplication& app, const QString& root,
                                   bool stall = false) {
  const int master = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
  RequireRecovery(master >= 0 && grantpt(master) == 0 && unlockpt(master) == 0,
                  "create serial board pseudo-terminal");
  const QString port = QString::fromLocal8Bit(ptsname(master));
  std::atomic_bool running{true}, active{false}, estop{false}, stop{false};
  std::atomic_bool waiting{false};
  std::atomic_bool test_fault{false};
  std::atomic_bool partial_status{false};
  std::atomic_bool replacement{false};
  std::atomic_bool reject_config{false};
  phasechord::AxisConfig cfg;
  cfg.bus_voltage_v = 24;
  cfg.current_limit_a = 2;
  cfg.trip_current_a = 4;
  cfg.pole_pairs = 7;
  cfg.calibration_voltage_v = 1;
  cfg.calibration_current_a = 1;
  phasechord::ConfigTransfer transfer;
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
          reply = {
              {"ok", true},
              {"device_id", 1},
              {"fw", 5},
              {"board_uid", replacement.load() ? "aabbccdd0011223344556677"
                                               : "00112233445566778899aabb"}};
        } else if (command == "status") {
          if (stall && active.load()) {
            waiting.store(true);
            continue;
          }
          reply = {{"ok", true},
                   {"state", active.load() ? "cal_r" : "idle"},
                   {"cycle", 1},
                   {"pwm", active.load()},
                   {"armed", active.load()},
                   {"zero_active", false},
                   {"fresh", true},
                   {"fault", 0},
                   {"board_fault", test_fault.load() ? 4 : 0},
                   {"config_error", false}};
          if (partial_status.load()) reply.remove("board_fault");
        } else if (command.startsWith("ready ")) {
          reply["ready"] = true;
          reply["reason"] = "ready";
        } else if (command.startsWith("get ")) {
          reply["value"] = 1;
        } else if (command.startsWith("cfg ") && reject_config.load()) {
          reply = {{"ok", false}, {"error", "test read error"}};
        } else if (command.startsWith("cfg ")) {
          char cfgReply[256];
          if (transfer.Handle(
                  command.constData(), cfgReply, sizeof(cfgReply), cfg,
                  [] { return true; }, [] { return true; })) {
            reply = QJsonDocument::fromJson(cfgReply).object();
          }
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
    window.session().refresh();
    AwaitWorkbenchIdle(app, window);
    auto* readRam = window.findChild<QPushButton*>("deviceReadRam");
    auto* ramText = window.findChild<QPlainTextEdit*>("deviceRamReadback");
    RequireRecovery(readRam && ramText && readRam->isEnabled(),
                    "read RAM enabled after initial serial refresh");
    readRam->click();
    QElapsedTimer readTimer;
    readTimer.start();
    while ((!readRam->isEnabled() || ramText->isHidden()) &&
           readTimer.elapsed() < 2000) {
      app.processEvents();
    }
    const auto expected =
        QJsonDocument::fromJson(ramText->toPlainText().toUtf8()).object();
    RequireRecovery(expected["board_uid"] == "00112233445566778899aabb",
                    "RAM readback populates expected snapshot");
    if (!stall) {
      const auto* summary = window.findChild<QLabel*>("deviceStatusSummary");
      test_fault.store(true);
      window.session().refresh();
      AwaitWorkbenchIdle(app, window);
      RequireRecovery(summary->text().contains(u"板级故障"_s),
                      "serial status reports a new board fault");
      test_fault.store(false);
      partial_status.store(true);
      reject_config.store(true);
      const auto full_snapshot = ramText->toPlainText();
      readRam->click();
      RequireRecovery(
          !window.session().connected() &&
              summary->text().contains(u"已连接"_s) &&
              summary->text().contains(u"板级故障"_s) &&
              ramText->toPlainText().contains("00112233445566778899aabb"),
          "exclusive RAM read retains same-device state");
      AwaitWorkbenchIdle(app, window);
      RequireRecovery(summary->text().contains(u"板级故障"_s) &&
                          ramText->toPlainText().contains(full_snapshot),
                      "failed RAM read retains the snapshot and incomplete "
                      "status retains the confirmed board fault");
      reject_config.store(false);
      replacement.store(true);
      window.session().refresh();
      AwaitWorkbenchIdle(app, window);
      RequireRecovery(summary->text().contains("556677") &&
                          !summary->text().contains(u"板级故障"_s) &&
                          ramText->toPlainText().isEmpty(),
                      "UID change clears the previous device fault and RAM");
      replacement.store(false);
      partial_status.store(false);
      window.session().refresh();
      AwaitWorkbenchIdle(app, window);
    }
    const QString name = "phasechord-worker-estop-" +
                         QString::number(QCoreApplication::applicationPid());
    RequireRecovery(window.startGuiProxy(name), "start real workbench proxy");
    emit window.findChild<GuideCalibrationPanel*>()->actionRequested(
        "cal.r", "r", expected);
    RequireRecovery(!window.session().connected() &&
                        window.findChild<QLabel*>("deviceStatusSummary")
                            ->text()
                            .contains("99aabb"),
                    "calibration handoff keeps the confirmed board identity");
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

void CheckCalibrationPage(QApplication& app, Workbench& window,
                          const QString& screenshot) {
  auto* sections = window.findChild<QButtonGroup*>("guideSections");
  RequireRecovery(
      sections && sections->buttons().size() == 3 && sections->checkedId() == 0,
      "device workbench opens on Calibration with 3 tabs");
  sections->button(0)->click();
  auto* panel = window.findChild<GuideCalibrationPanel*>();
  RequireRecovery(panel && panel->isVisibleTo(&window),
                  "calibration page opens in the workbench");

  auto params = [&] {
    return window.session().simulatedSnapshot()["parameters"].toObject();
  };

  // 测试「标定参数…」弹窗写入 RAM 与恢复默认。
  auto* paramsBtn = panel->findChild<QPushButton*>("calibrationParams");
  RequireRecovery(paramsBtn && paramsBtn->isEnabled(),
                  "calibration parameters trigger enabled");
  paramsBtn->click();
  app.processEvents();
  auto* calDlg = panel->findChild<QDialog*>("calibrationParamsDialog");
  RequireRecovery(calDlg && calDlg->isVisible(),
                  "calibration parameters modal opens");
  auto* voltSpin = calDlg->findChild<QDoubleSpinBox*>(
      "calibrationParam-calibration_voltage_v");
  auto* curSpin = calDlg->findChild<QDoubleSpinBox*>(
      "calibrationParam-calibration_current_a");
  auto* resTargetSpin = calDlg->findChild<QDoubleSpinBox*>(
      "calibrationParam-calibration_resistance_target_a");
  auto* spdSpin = calDlg->findChild<QDoubleSpinBox*>(
      "calibrationParam-calibration_speed_turns_s");
  RequireRecovery(voltSpin && curSpin && resTargetSpin && spdSpin,
                  "calibration dialog parameters must exist");
  const int vY = voltSpin->mapTo(calDlg, QPoint{}).y();
  const int cY = curSpin->mapTo(calDlg, QPoint{}).y();
  const int rY = resTargetSpin->mapTo(calDlg, QPoint{}).y();
  RequireRecovery(std::abs(vY - cY) <= 2 && std::abs(vY - rY) <= 2 &&
                      voltSpin->mapTo(calDlg, QPoint{}).x() <
                          curSpin->mapTo(calDlg, QPoint{}).x() &&
                      curSpin->mapTo(calDlg, QPoint{}).x() <
                          resTargetSpin->mapTo(calDlg, QPoint{}).x(),
                  "calibration parameter dialog must use 3 columns in row 0");
  auto* applyBtn = calDlg->findChild<QPushButton*>("calibrationParamsApply");
  auto* resetBtn = calDlg->findChild<QPushButton*>("calibrationParamsReset");
  auto* note = calDlg->findChild<QLabel*>("muted");
  const auto normalNote = note->toolTip();
  RequireRecovery(
      curSpin && spdSpin && applyBtn && resetBtn &&
          std::abs(curSpin->value() -
                   params()["calibration_current_a"].toDouble()) < 1e-4 &&
          std::abs(spdSpin->value() -
                   params()["calibration_speed_turns_s"].toDouble()) < 1e-4 &&
          !applyBtn->isEnabled(),
      "calibration dialog starts clean matching current RAM");
  curSpin->setValue(0.8);
  spdSpin->setValue(0.35);
  app.processEvents();
  RequireRecovery(applyBtn->isEnabled(),
                  "editing calibration params enables Write RAM button");
  const auto actionGeometry = applyBtn->geometry();
  auto* runBtn = panel->findChild<QPushButton*>("calibrationStart");
  const auto runGeometry = runBtn->geometry();
  const auto uncertain =
      QStringLiteral("标定参数读回失败，设备可能已更新 RAM。\n").repeated(20);
  panel->setParameterWritePending();
  panel->notifyParameterWriteFailed(uncertain, true);
  app.processEvents();
  RequireRecovery(applyBtn->geometry() == actionGeometry &&
                      runBtn->geometry() == runGeometry &&
                      note->toolTip() == uncertain &&
                      note->accessibleDescription() == uncertain,
                  "long calibration feedback preserves the action row");
  applyBtn->click();
  AwaitWorkbenchIdle(app, window);
  RequireRecovery(
      calDlg->isVisible() && note->toolTip() == normalNote &&
          calDlg->findChild<QLabel*>("spinParamsSync")->text() ==
              QStringLiteral("已写入 RAM") &&
          std::abs(params()["calibration_current_a"].toDouble() - 0.8) < 1e-4 &&
          std::abs(params()["calibration_speed_turns_s"].toDouble() - 0.35) <
              1e-4,
      "confirmed calibration RAM stays visible in the dialog");

  resetBtn->click();
  app.processEvents();
  RequireRecovery(applyBtn->isEnabled(),
                  "resetting calibration params to defaults marks dirty");
  applyBtn->click();
  AwaitWorkbenchIdle(app, window);
  RequireRecovery(
      std::abs(params()["calibration_current_a"].toDouble() - 0.5) < 1e-4 &&
          std::abs(params()["calibration_speed_turns_s"].toDouble() - 0.2) <
              1e-4,
      "reset defaults apply back to simulated RAM");
  calDlg->accept();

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
      auto* curve = panel->findChild<QWidget*>("calibrationCurve");
      RequireRecovery(table.size() == 256 && table[12].toInt() != 0 &&
                          p[key + "_enabled"] == 1 && curve &&
                          curve->isVisible(),
                      "enabled table uses actual readback nodes");
      const QPointF center(curve->width() * 0.5, curve->height() * 0.5);
      QMouseEvent hover(QEvent::MouseMove, center, curve->mapToGlobal(center),
                        Qt::NoButton, Qt::NoButton, Qt::NoModifier);
      QApplication::sendEvent(curve, &hover);
      app.processEvents();
      RequireRecovery(!curve->grab().isNull(),
                      "hovering 256-point curve renders readout cleanly");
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
  sections->button(0)->click();
  AwaitWorkbenchIdle(app, window);
  auto* feedback = window.findChild<QLabel*>("deviceFeedback");
  auto* spin = window.findChild<GuideSpinPanel*>();
  auto* clear = panel->findChild<QPushButton*>("calibrationClearFault");
  RequireRecovery(feedback && spin && clear->isVisible() && clear->isEnabled(),
                  "same simulated fault is visible on calibration page");
  emit spin->setPositionReferenceRequested(qQNaN());
  QApplication::processEvents();
  RequireRecovery(
      feedback->isVisible() && feedback->text().contains(u"机械参考值无效"_s),
      "operation failure shows in deviceFeedback footer");
  clear->click();
  AwaitWorkbenchIdle(app, window);
  RequireRecovery(
      !clear->isVisible() && feedback->isHidden() &&
          feedback->text().isEmpty() &&
          panel->findChild<QPushButton*>("calibrationStart")->isEnabled() &&
          saved == window.session().simulatedSnapshot(),
      "calibration clear restores readiness, clears footer, without changing "
      "RAM or rerunning the action");
  emit spin->setPositionReferenceRequested(qQNaN());
  QApplication::processEvents();
  RequireRecovery(
      feedback->isVisible() && feedback->text().contains(u"机械参考值无效"_s),
      "idle operation failure shows in deviceFeedback footer");
  window.findChild<QPushButton*>("deviceRefresh")->click();
  AwaitWorkbenchIdle(app, window);
  RequireRecovery(feedback->isHidden() && feedback->text().isEmpty(),
                  "manual refresh clears stale deviceFeedback footer error");
  auto* source = window.findChild<QComboBox*>("deviceSource");
  source->setCurrentIndex(source->findData(int(SerialSession::Source::Serial)));
  RequireRecovery(
      !panel->findChild<QPushButton*>("calibrationStart")->isEnabled() &&
          !panel->findChild<QWidget*>("calibrationCurve")->isVisible(),
      "disconnect discards calibration readbacks");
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
  if (argc >= 2 && QByteArray(argv[1]) == "device-refresh") {
    CheckDeviceRefresh(app, window);
    CheckParameterHandoffIdentity(app);
    return 0;
  }
  if (argc >= 2 && QByteArray(argv[1]) == "calibration") {
    CheckCalibrationPage(
        app, window, argc == 3 ? QString::fromLocal8Bit(argv[2]) : QString{});
    return 0;
  }

  auto* navigation = window.findChild<QTabBar*>("pageNav");
  auto* page = window.findChild<HardwareGuidePage*>();
  auto* sections = window.findChild<QButtonGroup*>("guideSections");
  auto* details = window.findChild<QDialog*>("deviceStatusDialog");
  auto* start = window.findChild<QPushButton*>("deviceReadRam");
  const auto* summary = window.findChild<QLabel*>("deviceStatusSummary");
  RequireRecovery(
      navigation && navigation->count() == 5 &&
          navigation->tabText(0) == u"设备调试"_s &&
          navigation->tabText(kToneTab) == u"电机音频"_s &&
          navigation->tabText(kMotorsTab) == u"电机档案"_s && sections &&
          sections->buttons().size() == 3 && sections->checkedId() == 0 &&
          window.findChild<QPushButton*>("deviceSource") == nullptr && page &&
          details && start && start->isEnabled() &&
          summary->text().contains("373433"),
      "device page unifies 3 tabs and status readback");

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
                      parameters.size() == 70 && parameters["can_fd"] == 1 &&
                      parameters["outer_loop_mode"] == 1 &&
                      parameters.contains("cascade_position_kp") &&
                      parameters.contains("velocity_kp") &&
                      parameters.contains("velocity_ki") &&
                      parameters.contains("velocity_integral_limit_nm") &&
                      snapshot["tables"]
                              .toObject()["encoder_correction"]
                              .toArray()
                              .size() == 256,
                  "read-only RAM inspection returns the complete model");
  const auto* spin = page->spinPanel();
  RequireRecovery(
      spin->findChild<QLabel*>("spinParamsSync")->text() == "RAM 已读回" &&
          spin->currentTarget().parameters["torque_constant_nm_per_a"] ==
              snapshot["parameters"].toObject()["torque_constant_nm_per_a"],
      "the full RAM inspection must synchronize the spin baseline and marker");

  // 状态详情第 0 行是 current（已就绪）：跳转应直达「电机试转」页签。
  details->findChild<QPushButton*>("guideReasonNavigation")->click();
  RequireRecovery(!details->isVisible() && sections->checkedId() == 1,
                  "inspecting a ready current action routes directly to Spin");

  // 点击「查看工程板图」应打开只读 PCB 触点定位页，点返回回到状态详情。
  window.findChild<QPushButton*>("deviceStatusDetails")->click();
  details->findChild<QPushButton*>("deviceBoardMap")->click();
  RequireRecovery(!details->isVisible() &&
                      page->selectedTask() == "power.first-dcbus" &&
                      page->findChild<QWidget*>("guideDetail")->isVisible(),
                  "board map button opens read-only PCB guide");
  page->findChild<QPushButton*>("guideBack")->click();
  AwaitWorkbenchIdle(app, window);
  RequireRecovery(details->isVisible(),
                  "back from status-opened PCB guide reopens status details");
  details->close();

  auto* source_combo = window.findChild<QComboBox*>("deviceSource");
  auto* can_node = window.findChild<QSpinBox*>("deviceCanNode");
  auto* can_mode = window.findChild<QComboBox*>("deviceCanMode");
  auto* can_backend = window.findChild<QComboBox*>("deviceCanBackend");
  auto* can_channel = window.findChild<QComboBox*>("deviceCanChannel");
  auto* scan_can = window.findChild<QPushButton*>("deviceScanCan");
  auto* can_telemetry = window.findChild<QCheckBox*>("deviceCanTelemetry");
  RequireRecovery(source_combo && source_combo->count() == 3 &&
                      source_combo->itemText(0) == u"串口"_s &&
                      source_combo->itemText(1) == u"CAN"_s &&
                      source_combo->itemText(2) == u"模拟"_s && can_node &&
                      can_mode && can_mode->count() == 2 &&
                      can_mode->currentData().toBool() && can_backend &&
                      can_channel && scan_can && can_telemetry,
                  "device CAN connection and converged source widgets exist");
  RequireRecovery(!can_telemetry->isChecked(),
                  "CAN periodic telemetry toggle defaults to off");
  RequireRecovery(can_node->parentWidget()->isHidden() &&
                      can_mode->parentWidget()->isHidden(),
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
  RequireRecovery(!can_node->parentWidget()->isHidden() &&
                      !can_mode->parentWidget()->isHidden(),
                  "selecting real CAN reveals CAN adapter controls");
  source_combo->setCurrentIndex(prev_source_index);
  app.processEvents();
  RequireRecovery(can_node->parentWidget()->isHidden() &&
                      can_mode->parentWidget()->isHidden(),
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
