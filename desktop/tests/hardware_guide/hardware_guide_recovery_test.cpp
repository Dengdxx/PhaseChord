/** @file hardware_guide_recovery_test.cpp
 *  @brief 通过实际主窗口验证标定流程、本步限值、状态详情路由及代理急停。
 */
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMouseEvent>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#ifdef Q_OS_LINUX
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#endif

#include "../common/test_support.hpp"
#include "../device/fake_can_board.hpp"
#include "config/config_transfer.hpp"
#include "device/gui_proxy.hpp"
#include "hardware_guide/guide_calibration_view_model.hpp"
#include "hardware_guide/guide_spin_view_model.hpp"
#include "hardware_guide/hardware_guide_view_model.hpp"
#include "shell/win_frameless_helper.hpp"
#include "shell/workbench_app.hpp"

using namespace Qt::StringLiterals;

namespace {
using test_support::CollectVisualItems;
using test_support::FindVisualItem;
using test_support::SettleEvents;
using test_support::WaitUntil;

void RequireRecovery(bool value, const char* message) {
  test_support::Require(value, message);
}

QQuickItem* Item(QQuickWindow& win, const QString& name) {
  auto* item = FindVisualItem(win.contentItem(), name);
  if (!item && win.contentItem()) {
    item = win.contentItem()->findChild<QQuickItem*>(name);
  }
  RequireRecovery(item != nullptr,
                  qPrintable(u"missing QML item: %1"_s.arg(name)));
  return item;
}

void ClickItem(QQuickWindow& win, QQuickItem* item) {
  RequireRecovery(item != nullptr && item->isVisible() && item->isEnabled(),
                  "clickable recovery QML item must be visible and enabled");
  // 刚显示或换字的控件到下一帧才排版，先出一帧再取坐标，避免点中旧位置上的
  // 其他按钮。
  Q_UNUSED(win.grabWindow());
  for (QQuickItem* p = item->parentItem(); p != nullptr; p = p->parentItem()) {
    if (p->inherits("QQuickFlickable")) {
      const double ch = p->property("contentHeight").toDouble();
      const double h = p->height();
      if (ch > h + 1.0 && h > 1.0) {
        auto* content = p->property("contentItem").value<QQuickItem*>();
        if (content) {
          const double target_y =
              item->mapToItem(content, QPointF(0.0, item->height() * 0.5)).y();
          p->setProperty("contentY",
                         std::clamp(target_y - h * 0.5, 0.0, ch - h));
          SettleEvents(2);
        }
      }
    }
  }
  const QPointF scene_pos =
      item->mapToScene(QPointF(item->width() * 0.5, item->height() * 0.5));
  const QPointF global_pos = win.mapToGlobal(scene_pos);
  QMouseEvent press(QEvent::MouseButtonPress, scene_pos, global_pos,
                    Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
  QMouseEvent release(QEvent::MouseButtonRelease, scene_pos, global_pos,
                      Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
  QCoreApplication::sendEvent(&win, &press);
  QCoreApplication::sendEvent(&win, &release);
  SettleEvents();
}

void AwaitWorkbenchIdle(WorkbenchApp& workbench) {
  QElapsedTimer timer;
  timer.start();
  do {
    QCoreApplication::processEvents();
  } while ((!workbench.sourceEnabled() || workbench.session().busy()) &&
           timer.elapsed() < 2000);
  RequireRecovery(workbench.sourceEnabled() && !workbench.session().busy(),
                  "workbench worker and automatic diagnosis finish");
}

void CheckDeviceRefresh(WorkbenchApp& workbench, QQuickWindow& window) {
  auto* guide = workbench.guide();
  auto* cal = guide->calibration();
  auto* disclosure = Item(window, u"disclosure"_s);
  auto* estop = Item(window, u"emergencyStop"_s);
  auto* raw = Item(window, u"deviceRawReadback"_s);
  int rawUpdates = 0;
  int faultReplies = 0;
  QObject counter;
  QObject::connect(&workbench, &WorkbenchApp::rawReadbackChanged, &counter,
                   [&] { ++rawUpdates; });
  QObject::connect(
      &workbench.session(), &SerialSession::reply, &counter,
      [&](const QString& action, const QJsonObject& reply) {
        if (action != "status" || reply["state"] != "fault") return;
        RequireRecovery(workbench.session().busy() &&
                            cal->faultStripVisible() && !cal->canClearFault(),
                        "fault is visible and locked before readiness replies");
        ++faultReplies;
      });
  QElapsedTimer timer;
  timer.start();
  for (int i = 0; i < 4; ++i) {
    workbench.session().setSimulatedEmergencyStop(i % 2 == 0);
    const auto previous_protection = workbench.protectionText();
    workbench.session().refresh();
    RequireRecovery(workbench.session().busy() && !cal->canStartCalibration() &&
                        estop->isEnabled(),
                    "device refresh locks calibration but never estop");
    RequireRecovery(
        !workbench.feedbackVisible() &&
            workbench.protectionText() == previous_protection,
        "device read keeps routine progress out of the notice strip");
    if (i % 2 == 1) {
      RequireRecovery(cal->faultStripVisible() && !cal->canClearFault() &&
                          previous_protection == u"故障锁存"_s,
                      "same-device refresh retains and locks confirmed fault");
    }
    AwaitWorkbenchIdle(workbench);
    SettleEvents(2);
    RequireRecovery(!workbench.feedbackVisible(),
                    "device refresh leaves no notice behind");
    RequireRecovery(cal->faultStripVisible() == (i % 2 == 0),
                    "calibration sees the current fault on refresh completion");
  }
  std::fprintf(stderr, "device refresh collapsed: 4 cycles, raw=%d, %lld ms\n",
               rawUpdates, static_cast<long long>(timer.elapsed()));
  RequireRecovery(rawUpdates == 0, "collapsed raw readback stays untouched");
  RequireRecovery(faultReplies == 2, "refresh processes both fault replies");

  ClickItem(window, Item(window, u"deviceStatusDetails"_s));
  ClickItem(window, disclosure);
  const auto contents = [&] {
    return QJsonDocument::fromJson(workbench.rawReadbackText().toUtf8())
        .object();
  };
  RequireRecovery(raw->isVisible() &&
                      contents()["ready"].toObject().size() == 10 &&
                      contents()["ready"].toObject().contains("tone") &&
                      contents()["ready"].toObject().contains("encoder_refine"),
                  "opening raw readback exposes all ten readiness replies "
                  "including tone and encoder_refine");
  {
    auto* header = Item(window, u"readinessStatusHeader"_s);
    const auto aligned = [&] {
      QList<QQuickItem*> cells;
      CollectVisualItems(window.contentItem(), u"readinessStatusCell"_s, cells);
      const qreal headerX = header->mapToScene(QPointF()).x();
      bool result = cells.size() >= 2;
      for (auto* cell : cells)
        result =
            result && std::abs(cell->mapToScene(QPointF()).x() - headerX) < 0.5;
      return result;
    };
    // 弹窗内的就绪表要到下一帧才完成布局。
    RequireRecovery(
        WaitUntil(aligned),
        "readiness status column aligns with its header in every row");
  }
  {
    QList<QQuickItem*> cells;
    CollectVisualItems(window.contentItem(), u"deviceSummaryCell"_s, cells);
    bool equal = cells.size() == 4;
    if (equal) {
      const qreal refW = cells.first()->width();
      for (auto* cell : cells)
        equal = equal && std::abs(cell->width() - refW) < 1.5;
    }
    RequireRecovery(equal,
                    "device status summary columns share the strip equally");
  }
  rawUpdates = 0;
  timer.restart();
  workbench.session().setSimulatedEmergencyStop(true);
  workbench.session().refresh();
  AwaitWorkbenchIdle(workbench);
  std::fprintf(stderr, "device refresh expanded: 1 cycle, raw=%d, %lld ms\n",
               rawUpdates, static_cast<long long>(timer.elapsed()));
  RequireRecovery(rawUpdates <= 2 &&
                      contents()["ready"].toObject().size() == 10 &&
                      contents()["status"].toObject()["state"] == "fault",
                  "expanded raw readback publishes the complete refresh");

  workbench.setStatusDialogOpen(false);
  SettleEvents();
  rawUpdates = 0;
  workbench.session().setSimulatedEmergencyStop(false);
  workbench.session().refresh();
  AwaitWorkbenchIdle(workbench);
  RequireRecovery(rawUpdates == 0,
                  "closed status dialog skips expanded raw readback");
  ClickItem(window, Item(window, u"deviceStatusDetails"_s));
  RequireRecovery(contents()["status"].toObject()["state"] == "idle",
                  "reopening status details displays the latest refresh");
  workbench.setStatusDialogOpen(false);
  SettleEvents();

  auto& session = workbench.session();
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
    // 空闲状态却读不到 armed，等于关桥没有得到确认，“输出未知”优先于故障。
    const bool latched = incomplete.contains("armed");
    RequireRecovery(
        workbench.protectionText() == (latched ? u"故障锁存"_s : u"未知"_s) &&
            workbench.outputText() == (latched ? u"未读回"_s : u"未知"_s) &&
            workbench.noticeTone() == u"danger"_s &&
            (!latched ||
             workbench.noticeText().contains(u"还没有确认关桥"_s)) &&
            cal->faultStripVisible() && !cal->canStartCalibration(),
        "incomplete reply retains fault and blocks actions");
  }
  emit session.reply("status", healthy);
  RequireRecovery(
      !cal->faultStripVisible() && workbench.protectionText() == u"正常"_s,
      "complete healthy status clears the confirmed fault");

  emit session.reply("status", fault);
  auto replacement = session.simulatedReply("info");
  auto no_uid = replacement;
  no_uid.remove("board_uid");
  emit session.reply("info", no_uid);
  RequireRecovery(workbench.protectionText() == u"故障锁存"_s,
                  "partial identity cannot discard confirmed fault");
  replacement["board_uid"] = "aabbccdd0011223344556677";
  emit session.reply("info", replacement);
  RequireRecovery(!cal->faultStripVisible() && !cal->canStartCalibration() &&
                      workbench.deviceUid().endsWith("556677") &&
                      workbench.protectionText() == u"未读回"_s,
                  "new UID clears old fault, snapshot and readiness");
}

void CheckParameterHandoffIdentity() {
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
    while (controller.isBusy() && timer.elapsed() < 2000)
      QCoreApplication::processEvents();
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
// 使用伪终端运行真实 GUI 模型、标定 worker 和串口协议，验证 IPC 成功对应实际
// estop 写出。
void CheckProxyWorkerEmergencyStop(const QString& root, bool stall = false) {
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
  std::atomic_bool tone_active{false};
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
          if (tone_active.load()) {
            reply["state"] = "tone";
            reply["tone"] = reply["pwm"] = reply["armed"] = true;
          }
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
    WorkbenchApp workbench(SerialSession::Source::Serial, settings);
    workbench.selectCustomPort({}, port);
    RequireRecovery(workbench.session().open(port),
                    "open GUI serial connection");
    workbench.session().refresh();
    AwaitWorkbenchIdle(workbench);
    RequireRecovery(workbench.canReadRam(),
                    "read RAM enabled after initial serial refresh");
    workbench.requestReadRam();
    QElapsedTimer readTimer;
    readTimer.start();
    while ((!workbench.canReadRam() || !workbench.ramDetailVisible()) &&
           readTimer.elapsed() < 2000) {
      QCoreApplication::processEvents();
    }
    const auto expected =
        QJsonDocument::fromJson(workbench.ramDetailText().toUtf8()).object();
    RequireRecovery(expected["board_uid"] == "00112233445566778899aabb",
                    "RAM readback populates expected snapshot");
    if (!stall) {
      test_fault.store(true);
      workbench.session().refresh();
      AwaitWorkbenchIdle(workbench);
      RequireRecovery(workbench.protectionText() == u"故障锁存"_s,
                      "serial status reports a new board fault");
      test_fault.store(false);
      partial_status.store(true);
      reject_config.store(true);
      const auto full_snapshot = workbench.ramDetailText();
      workbench.requestReadRam();
      RequireRecovery(
          !workbench.session().connected() && workbench.linkAvailable() &&
              workbench.protectionText() == u"故障锁存"_s &&
              workbench.ramDetailText().contains("00112233445566778899aabb"),
          "exclusive RAM read retains same-device state");
      AwaitWorkbenchIdle(workbench);
      RequireRecovery(workbench.protectionText() == u"故障锁存"_s &&
                          workbench.ramDetailText().contains(full_snapshot),
                      "failed RAM read retains the snapshot and incomplete "
                      "status retains the confirmed board fault");
      reject_config.store(false);
      replacement.store(true);
      workbench.session().refresh();
      AwaitWorkbenchIdle(workbench);
      RequireRecovery(workbench.deviceUid().endsWith("556677") &&
                          workbench.protectionText() != u"故障锁存"_s &&
                          workbench.ramDetailText().isEmpty(),
                      "UID change clears the previous device fault and RAM");
      replacement.store(false);
      partial_status.store(false);
      workbench.session().refresh();
      AwaitWorkbenchIdle(workbench);
    }
    const QString name = "phasechord-worker-estop-" +
                         QString::number(QCoreApplication::applicationPid());
    RequireRecovery(workbench.startGuiProxy(name),
                    "start real workbench proxy");
    emit workbench.guide()->calibration()->actionRequested("cal.r", "r",
                                                           expected);
    RequireRecovery(!workbench.session().connected() &&
                        workbench.deviceUid().endsWith("99aabb"),
                    "calibration handoff keeps the confirmed board identity");
    QElapsedTimer timer;
    timer.start();
    while ((!active.load() || (stall && !waiting.load())) &&
           timer.elapsed() < 3000)
      QCoreApplication::processEvents();
    RequireRecovery(active.load(), "actual task worker starts calibration");
    bool sent = false;
    auto* client = QThread::create([&] {
      device::GuiProxyClient proxy;
      proxy.connectToGui(name);
      sent = proxy.emergencyStop();
    });
    client->start();
    timer.restart();
    while (!client->isFinished() && timer.elapsed() < 3000)
      QCoreApplication::processEvents();
    RequireRecovery(client->wait(100), "IPC emergency-stop client completes");
    if (stall)
      RequireRecovery(timer.elapsed() < 400,
                      "worker must send estop before the outstanding UART "
                      "request times out");
    delete client;
    AwaitWorkbenchIdle(workbench);
    RequireRecovery(
        sent && estop.load() && !stop.load(),
        "IPC emergency stop reported success without sending estop to worker");
    // 急停写出后没有等到关桥确认：先断电，再由重新连接后的只读核对解除“输出
    // 未知”。
    const auto next_action = [&] {
      const auto actions = workbench.noticeActions();
      return actions.isEmpty() ? QString{}
                               : actions.first().toMap()["id"].toString();
    };
    RequireRecovery(!workbench.linkAvailable() &&
                        workbench.noticeTitle() == u"输出状态未知"_s &&
                        workbench.outputText() == u"未知"_s &&
                        next_action() == u"powered-off"_s,
                    "unconfirmed stop asks to cut power before anything else");
    workbench.runShellAction(u"powered-off"_s);
    RequireRecovery(
        workbench.outputText() == u"未知"_s && next_action() == u"reconnect"_s,
        "cutting power alone does not confirm the bridge is off");
    workbench.runShellAction(u"reconnect"_s);
    RequireRecovery(
        WaitUntil([&] { return workbench.noticeTone().isEmpty(); }) &&
            workbench.linkAvailable() && workbench.outputText() == u"已关桥"_s,
        "a read-only check after reconnecting clears the unknown output");
    AwaitWorkbenchIdle(workbench);

    // 板卡一直报告在发声：连着时每次关窗都先问，断开后不能把窗口锁死。
    tone_active.store(true);
    workbench.session().refresh();
    RequireRecovery(WaitUntil([&] {
                      return workbench.toneController()->snapshot().unknown;
                    }),
                    "unexplained tone output is reported as unknown");
    for (int attempt = 0; attempt < 2; ++attempt) {
      RequireRecovery(!workbench.canCloseWindow() &&
                          workbench.closeStage() == u"output"_s,
                      "an unconfirmed tone stop asks on every close");
      workbench.confirmClose();
    }
    workbench.session().close();
    RequireRecovery(WaitUntil([&] { return !workbench.linkAvailable(); }) &&
                        workbench.outputText() == u"未知"_s &&
                        workbench.canCloseWindow(),
                    "a lost board must not keep the window open forever");
  }
  running.store(false);
  board->wait();
  delete board;
  close(master);
}
#endif

// 跨平台验证 WorkbenchApp + SerialSession(CAN) 下，空闲时的代理急停和音频页急停
// 均真实写出并如实回报。
void CheckWorkbenchCanProxyEmergencyStop(const QString& root) {
  auto runCase = [&](bool reject_estop, bool fd) {
    auto board = std::make_shared<test_device::LoopbackCanBoard>(1, fd);
    board->emit_async_signals = true;
    board->status_state_idle = true;
    board->reject_estop = reject_estop;
    QSettings settings(root + (reject_estop ? u"/can-proxy-fail.ini"_s
                                            : u"/can-proxy-ok.ini"_s),
                       QSettings::IniFormat);
    WorkbenchApp workbench(SerialSession::Source::Can, settings);
    RequireRecovery(workbench.session().openCanTransport(board, 1),
                    "open loopback CAN session for proxy estop test");
    workbench.session().refresh();
    AwaitWorkbenchIdle(workbench);
    const QString name = (reject_estop ? u"phasechord-can-estop-fail-"_s
                                       : u"phasechord-can-estop-ok-"_s) +
                         QString::number(QCoreApplication::applicationPid());
    RequireRecovery(workbench.startGuiProxy(name),
                    "start CAN workbench GUI proxy");
    bool sent = !reject_estop;
    bool completed = false;
    QString client_error;
    auto* client = QThread::create([&] {
      try {
        device::GuiProxyClient proxy;
        proxy.connectToGui(name);
        sent = proxy.emergencyStop();
        completed = true;
      } catch (const std::exception& error) {
        client_error = QString::fromUtf8(error.what());
      }
    });
    client->start();
    QElapsedTimer timer;
    timer.start();
    while (!client->isFinished() && timer.elapsed() < 5000) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    RequireRecovery(
        client->wait(100) && completed,
        qPrintable(
            u"CAN proxy emergency-stop client failed: %1"_s.arg(client_error)));
    delete client;
    if (reject_estop) {
      RequireRecovery(!sent && !board->estop_seen,
                      "CAN proxy must not fake success when estop write fails");
    } else {
      RequireRecovery(sent && board->estop_seen,
                      "CAN proxy emergency-stop must deliver CAN_ESTOP frame");
    }
    board->estop_seen = false;
    RequireRecovery(
        workbench.toneController()->emergencyStop() == !reject_estop &&
            board->estop_seen == !reject_estop,
        "tone page emergency-stop must report whether CAN_ESTOP was written");
  };
  runCase(false, true);
  runCase(true, true);
  runCase(false, false);

  // 验证真实 WorkbenchApp 通过 GUI 代理导出试转内存遥测 CSV。
  {
    QSettings settings(root + u"/export-scope-proxy.ini"_s,
                       QSettings::IniFormat);
    WorkbenchApp workbench(SerialSession::Source::Calibrated, settings);
    auto* spin = workbench.guide()->spinViewModel();
    spin->setConnectionState(true, true, false, false, u"模拟"_s);
    spin->setMode(1);
    spin->setSpinPhase(guide::SpinPhase::Running);
    guide::SpinTelemetry sample;
    sample.timeSec = 0.5;
    sample.iqA = 0.42;
    sample.iqRefA = 0.5;
    sample.idA = 0.01;
    sample.vqV = 0.9;
    sample.encoderValid = true;
    spin->appendTelemetry(sample);
    spin->setSpinPhase(guide::SpinPhase::Idle);

    const QString name = u"phasechord-export-e2e-"_s +
                         QString::number(QCoreApplication::applicationPid());
    RequireRecovery(workbench.startGuiProxy(name),
                    "start workbench proxy for export-scope test");
    const QString outCsv = root + u"/proxy-scope.csv"_s;
    QJsonObject meta;
    QString client_error;
    auto* client = QThread::create([&] {
      try {
        device::GuiProxyClient proxy;
        meta = proxy.exportScope(outCsv, name);
      } catch (const std::exception& error) {
        client_error = QString::fromUtf8(error.what());
      }
    });
    client->start();
    QElapsedTimer timer;
    timer.start();
    while (!client->isFinished() && timer.elapsed() < 5000) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    RequireRecovery(client->wait(100) && client_error.isEmpty(),
                    qPrintable(u"workbench proxy exportScope failed: %1"_s.arg(
                        client_error)));
    delete client;
    QFile file(outCsv);
    RequireRecovery(
        meta.value(u"ok"_s).toBool() && meta.value(u"samples"_s).toInt() == 1 &&
            file.open(QIODevice::ReadOnly) &&
            QString::fromUtf8(file.readAll())
                .contains(u",0.42,0.5,0.01,0.9,"_s),
        "workbench proxy exportScope must write CSV matching memory telemetry");
  }
}

void CheckCalibrationPage(WorkbenchApp& workbench, QQuickWindow& window,
                          const QString& screenshot) {
  auto* guide = workbench.guide();
  auto* cal = guide->calibration();
  auto* spin = guide->spin();
  workbench.selectTab(WorkbenchApp::CalibrationTab);
  SettleEvents();
  auto* panel = Item(window, u"guideCalibrationPanel"_s);
  RequireRecovery(panel && panel->isVisible(),
                  "calibration page opens in the workbench");

  auto params = [&] {
    return workbench.session().simulatedSnapshot()["parameters"].toObject();
  };

  // 本步限值先改成新值，再写入 RAM；没写入之前不能开始测量。
  cal->selectItem(3);
  SettleEvents();
  auto* voltSpin = Item(window, u"calibrationParam-calibration_voltage_v"_s);
  auto* curSpin = Item(window, u"calibrationParam-calibration_current_a"_s);
  RequireRecovery(voltSpin->isVisible() && curSpin->isVisible(),
                  "step limits show beside the step they bound");
  auto* applyBtn = Item(window, u"calibrationParamsApply"_s);
  auto* startBtn = Item(window, u"calibrationStart"_s);
  auto* error = Item(window, u"calibrationParamsError"_s);
  RequireRecovery(
      std::abs(cal->paramDraftValue(u"calibration_current_a"_s) -
               params()["calibration_current_a"].toDouble()) < 1e-4 &&
          !applyBtn->isVisible(),
      "step limits start clean matching current RAM");
  cal->setParamDraftValue(u"calibration_current_a"_s, 0.8);
  cal->setParamDraftValue(u"calibration_speed_turns_s"_s, 0.35);
  SettleEvents();
  RequireRecovery(
      applyBtn->isVisible() && applyBtn->isEnabled() && !startBtn->isVisible(),
      "unwritten limits replace start with write-to-RAM");
  const auto uncertain = u"标定参数读回失败，设备可能已更新 RAM。"_s;
  cal->setParameterWritePending();
  cal->notifyParameterWriteFailed(uncertain, true);
  SettleEvents();
  RequireRecovery(error->isVisible() &&
                      error->property("text").toString() == uncertain &&
                      applyBtn->isVisible(),
                  "uncertain RAM write stays visible beside the limits");
  ClickItem(window, applyBtn);
  AwaitWorkbenchIdle(workbench);
  SettleEvents();
  RequireRecovery(
      !error->isVisible() && cal->paramsSyncText() == u"已写入 RAM"_s &&
          !applyBtn->isVisible() &&
          std::abs(params()["calibration_current_a"].toDouble() - 0.8) < 1e-4 &&
          std::abs(params()["calibration_speed_turns_s"].toDouble() - 0.35) <
              1e-4,
      "confirmed limits reach RAM and hide the write button");

  ClickItem(window, Item(window, u"calibrationParamsReset"_s));
  RequireRecovery(applyBtn->isVisible() && applyBtn->isEnabled(),
                  "resetting limits to defaults marks them unwritten");
  ClickItem(window, applyBtn);
  AwaitWorkbenchIdle(workbench);
  RequireRecovery(
      std::abs(params()["calibration_current_a"].toDouble() - 0.5) < 1e-4 &&
          std::abs(params()["calibration_speed_turns_s"].toDouble() - 0.2) <
              1e-4,
      "reset defaults apply back to simulated RAM");

  // 勾选现场条件后才能开始；做过的步骤先点「重跑本步」。
  const auto measure = [&] {
    auto* redo = Item(window, u"calibrationRedo"_s);
    if (redo->isVisible()) ClickItem(window, redo);
    RequireRecovery(startBtn->isVisible() && !startBtn->isEnabled(),
                    "start waits for the site condition to be confirmed");
    ClickItem(window, Item(window, u"calibrationSetupConfirm"_s));
    ClickItem(window, startBtn);
    AwaitWorkbenchIdle(workbench);
    SettleEvents();
  };
  for (const char* action :
       {"zero", "rl", "deadtime", "sweep", "identify", "cogging"}) {
    ClickItem(window,
              Item(window, u"calibration-"_s + QString::fromLatin1(action)));
    measure();
    const auto p = params();
    if (QString::fromLatin1(action) == "zero")
      RequireRecovery(
          p["offset_a"] == 2047.9 && p["current_zero_valid_mask"] == 7,
          "zero readback");
    if (QString::fromLatin1(action) == "rl")
      RequireRecovery(p["phase_resistance_ohm"] == .806 &&
                          p["phase_inductance_h"] == .000982,
                      "merged resistance and inductance readback");
    if (QString::fromLatin1(action) == "deadtime")
      RequireRecovery(p["deadtime_comp_v"].toDouble() > 0, "deadtime readback");
    if (QString::fromLatin1(action) == "identify")
      RequireRecovery(p["torque_constant_nm_per_a"].toDouble() > 0 &&
                          p["inertia_kg_m2"].toDouble() > 0,
                      "identify Kt and inertia readback");
    if (QString::fromLatin1(action) == "sweep" ||
        QString::fromLatin1(action) == "cogging") {
      const bool encoder = QString::fromLatin1(action) == "sweep";
      if (encoder) {
        RequireRecovery(
            p["direction"] == -1 && p["commutation_calibrated"] == 1,
            "commutation readback from sweep");
      }
      const QString key = encoder ? "encoder_correction" : "cogging";
      const auto table = workbench.session()
                             .simulatedSnapshot()["tables"]
                             .toObject()[key]
                             .toArray();
      auto* curve = Item(window, u"calibrationCurve"_s);
      RequireRecovery(table.size() == 256 && table[12].toInt() != 0 &&
                          p[key + "_enabled"] == 1 && curve &&
                          curve->isVisible(),
                      "enabled table uses actual readback nodes");
      RequireRecovery(
          curve->parentItem() &&
              curve->width() >= curve->parentItem()->width() - 60.0,
          "256-point curve fills the row beside the 46px scale column");
      const QPointF center = curve->mapToScene(
          QPointF(curve->width() * 0.5, curve->height() * 0.5));
      QMouseEvent hover(QEvent::MouseMove, center, window.mapToGlobal(center),
                        Qt::NoButton, Qt::NoButton, Qt::NoModifier);
      QCoreApplication::sendEvent(&window, &hover);
      SettleEvents();
      RequireRecovery(!window.grabWindow().isNull(),
                      "hovering 256-point curve renders readout cleanly");
      if (encoder && !screenshot.isEmpty())
        RequireRecovery(window.grabWindow().save(screenshot),
                        "save native Qt screenshot");
    }
  }
  // RAM 读过之后仍能从标定页再读一次，用来核对其他客户端改过的值。
  int read_requests = 0;
  QObject read_counter;
  QObject::connect(cal, &GuideCalibrationViewModel::readRequested,
                   &read_counter, [&] { ++read_requests; });
  ClickItem(window, Item(window, u"calibrationRead"_s));
  RequireRecovery(read_requests == 1,
                  "the calibration page can read RAM again");
  AwaitWorkbenchIdle(workbench);
  SettleEvents();
  cal->selectTailStep(GuideCalibrationViewModel::SaveStep);
  SettleEvents();
  const auto previously_saved = workbench.session().simulatedSavedSnapshot();
  const auto save = [&](const QString& answer) {
    ClickItem(window, Item(window, u"calibrationSave"_s));
    RequireRecovery(workbench.saveStage() == u"confirm"_s,
                    "save asks before writing Flash");
    ClickItem(window, Item(window, answer));
    AwaitWorkbenchIdle(workbench);
  };
  save(u"saveCancel"_s);
  RequireRecovery(
      workbench.session().simulatedSavedSnapshot() == previously_saved,
      "canceled save leaves Flash untouched");
  save(u"saveConfirm"_s);
  const auto saved = workbench.session().simulatedSnapshot();
  RequireRecovery(workbench.session().simulatedSavedSnapshot() == saved,
                  "confirmed save stores the whole RAM snapshot");
  ClickItem(window, Item(window, u"calibration-sweep"_s));
  auto* encoderCheck = Item(window, u"calibrationEncoderTable"_s);
  RequireRecovery(encoderCheck && cal->encoderTableChecked(),
                  "sweep defaults to generating the encoder correction table");
  ClickItem(window, Item(window, u"calibrationRedo"_s));
  ClickItem(window, encoderCheck);
  RequireRecovery(!cal->encoderTableChecked(),
                  "encoder correction table can be opted out of");
  ClickItem(window, Item(window, u"calibrationSetupConfirm"_s));
  ClickItem(window, startBtn);
  AwaitWorkbenchIdle(workbench);
  RequireRecovery(params()["cogging_enabled"] == 0 &&
                      params()["encoder_correction_enabled"] == 0,
                  "new angle basis disables both old tables");
  ClickItem(window, Item(window, u"calibration-encoder_refine"_s));
  const QJsonValue savedDir = params().value(u"direction"_s);
  const QJsonValue savedOffset = params().value(u"electrical_offset_rad"_s);
  measure();
  RequireRecovery(
      params()["encoder_correction_enabled"] == 1 &&
          params()["cogging_enabled"] == 0 &&
          params()["direction"] == savedDir &&
          params()["electrical_offset_rad"] == savedOffset,
      "encoder refine enables table, disables cogging, keeps angle basis");
  {
    const auto refinedSnap = workbench.session().simulatedSnapshot();
    const auto makeDevice = [](const QJsonObject& snap) {
      return QJsonObject{
          {u"info"_s,
           QJsonObject{{u"board_uid"_s, snap[u"board_uid"_s].toString()}}},
          {u"status"_s, QJsonObject{{u"ok"_s, true},
                                    {u"state"_s, u"idle"_s},
                                    {u"pwm"_s, 0},
                                    {u"armed"_s, 0},
                                    {u"fault"_s, 0},
                                    {u"board_fault"_s, 0}}},
          {u"readiness"_s,
           QJsonObject{{u"cogging"_s,
                        QJsonObject{{u"ok"_s, true}, {u"ready"_s, true}}}}},
      };
    };
    const auto makeBasicSnap = [](QJsonObject snap) {
      QJsonArray basicNodes;
      for (int i = 0; i < 256; ++i) {
        const double angle = 2.0 * std::acos(-1.0) * i / 256.0;
        basicNodes.append(
            int(std::round(32767.0 * (.82 * std::sin(2 * angle - .5) +
                                      .12 * std::sin(angle + .8) +
                                      .06 * std::sin(4 * angle + .2)))));
      }
      QJsonObject tables = snap[u"tables"_s].toObject();
      tables[u"encoder_correction"_s] = basicNodes;
      snap[u"tables"_s] = tables;
      return snap;
    };
    const auto metricValue = [](const QVariantList& metrics,
                                const QString& name) -> QString {
      for (const auto& entry : metrics) {
        const auto m = entry.toMap();
        if (m.value(u"name"_s).toString() == name) {
          return m.value(u"value"_s).toString();
        }
      }
      return {};
    };

    const QJsonObject basicSnap = makeBasicSnap(refinedSnap);
    GuideCalibrationViewModel basicVm;
    basicVm.setState(makeDevice(basicSnap), true, false, false);
    basicVm.setSnapshot(basicSnap);
    const auto basicItems = basicVm.itemsModel();
    RequireRecovery(
        basicItems[3].toMap()[u"summary"_s].toString() == u"1–4× 表"_s &&
            basicItems[5].toMap()[u"summary"_s].toString() == u"待精修"_s &&
            basicItems[5].toMap()[u"dotTone"_s].toString() == u"idle"_s,
        "reconnect with pure 1-4x table stays pending refine");

    GuideCalibrationViewModel reconnectVm;
    reconnectVm.setState(makeDevice(refinedSnap), true, false, false);
    reconnectVm.setSnapshot(refinedSnap);
    const auto refinedItems = reconnectVm.itemsModel();
    reconnectVm.selectItem(5);
    const QString step6Status =
        metricValue(reconnectVm.metrics(), u"精修状态"_s);
    const bool step6Done = reconnectVm.readyText() == u"已完成"_s;
    reconnectVm.selectItem(6);
    const QString step7Frame =
        metricValue(reconnectVm.metrics(), u"索引坐标系"_s);
    const bool step7NoHint = reconnectVm.statusBannerText().isEmpty();
    RequireRecovery(
        refinedItems[3].toMap()[u"summary"_s].toString() == u"256 点精修表"_s &&
            refinedItems[5].toMap()[u"summary"_s].toString() ==
                u"256 点已精修"_s &&
            refinedItems[5].toMap()[u"dotTone"_s].toString() == u"done"_s &&
            step6Status == u"256 点已精修"_s && step6Done &&
            step7Frame == u"256 点精修"_s && step7NoHint,
        "reconnect with 5-40x refined table restores refined state");

    reconnectVm.selectItem(3);
    reconnectVm.setSnapshot(basicSnap, u"cal.encoder"_s);
    const auto afterBasic = reconnectVm.itemsModel();
    RequireRecovery(
        afterBasic[3].toMap()[u"summary"_s].toString() == u"1–4× 表"_s &&
            afterBasic[5].toMap()[u"dotTone"_s].toString() ==
                u"invalidated"_s &&
            reconnectVm.feedbackText().contains(u"256 点精修表 → 1–4× 表"_s),
        "rerunning step 4 invalidates restored refined state");
  }
  cal->selectTailStep(GuideCalibrationViewModel::VerifyStep);
  SettleEvents();
  auto* verify = Item(window, u"calibrationVerify"_s);
  RequireRecovery(!verify->isEnabled(),
                  "verify waits for the restart to be confirmed");
  ClickItem(window, Item(window, u"calibrationRestartConfirm"_s));
  ClickItem(window, verify);
  AwaitWorkbenchIdle(workbench);
  RequireRecovery(saved == workbench.session().simulatedSnapshot(),
                  "simulated reboot restores the entire saved snapshot");
  workbench.selectTab(WorkbenchApp::SpinTab);
  {
    SettleEvents();
    QList<QQuickItem*> cards;
    CollectVisualItems(window.contentItem(), u"spinKpiCard"_s, cards);
    bool equal = cards.size() == 4;
    if (equal) {
      const qreal refW = cards.first()->width();
      for (auto* card : cards)
        equal = equal && std::abs(card->width() - refW) < 1.5;
    }
    RequireRecovery(equal, "spin KPI cards share the bar equally");
    auto* iqMeter = Item(window, u"spinIqMeter"_s);
    auto* auxMeter = Item(window, u"spinAuxMeter"_s);
    RequireRecovery(iqMeter->isVisible() && auxMeter->isVisible() &&
                        std::abs(iqMeter->width() - auxMeter->width()) < 1.5,
                    "spin margin meters share the row equally");
  }
  ClickItem(window, Item(window, u"emergencyStop"_s));
  AwaitWorkbenchIdle(workbench);
  workbench.selectTab(WorkbenchApp::CalibrationTab);
  AwaitWorkbenchIdle(workbench);
  RequireRecovery(cal->faultStripVisible() &&
                      workbench.noticeTone() == u"danger"_s &&
                      Item(window, u"notice_clear-fault"_s)->isEnabled(),
                  "latched fault can be cleared from the notice strip");
  emit spin->setPositionReferenceRequested(qQNaN());
  SettleEvents();
  RequireRecovery(workbench.feedbackVisible() &&
                      workbench.feedbackText().contains(u"机械参考值无效"_s),
                  "operation failure shows in the notice strip");
  ClickItem(window, Item(window, u"notice_clear-fault"_s));
  AwaitWorkbenchIdle(workbench);
  RequireRecovery(
      !cal->faultStripVisible() && !workbench.feedbackVisible() &&
          workbench.feedbackText().isEmpty() && cal->canStartCalibration() &&
          saved == workbench.session().simulatedSnapshot(),
      "clearing the fault restores readiness and the strip without changing "
      "RAM or rerunning the action");
  emit spin->setPositionReferenceRequested(qQNaN());
  SettleEvents();
  RequireRecovery(workbench.feedbackVisible() &&
                      workbench.feedbackText().contains(u"机械参考值无效"_s),
                  "idle operation failure shows in the notice strip");
  workbench.selectTab(WorkbenchApp::DeviceTab);
  ClickItem(window, Item(window, u"deviceRefresh"_s));
  AwaitWorkbenchIdle(workbench);
  RequireRecovery(
      !workbench.feedbackVisible() && workbench.feedbackText().isEmpty(),
      "manual refresh clears the stale operation failure");
  for (const int tab : {WorkbenchApp::CalibrationTab, WorkbenchApp::SpinTab,
                        WorkbenchApp::ToneTab, WorkbenchApp::DiagnoseTab}) {
    workbench.selectTab(tab);
    SettleEvents();
    ClickItem(window, Item(window, u"bannerRefresh"_s));
    RequireRecovery(workbench.session().busy() && workbench.currentTab() == tab,
                    "the board can be read again without leaving the page");
    AwaitWorkbenchIdle(workbench);
  }
  workbench.selectTab(WorkbenchApp::DeviceTab);
  workbench.selectSourceIndex(0);
  SettleEvents();
  RequireRecovery(!cal->canStartCalibration() && !cal->showCurve(),
                  "disconnect discards calibration readbacks");
}
}  // namespace

int main(int argc, char** argv) {
  QQuickStyle::setStyle(u"Basic"_s);
  QGuiApplication app(argc, argv);
  if (QGuiApplication::platformName() == u"offscreen"_s) {
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
  }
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
  if (argc >= 2 && QByteArray(argv[1]) == "proxy") {
    CheckWorkbenchCanProxyEmergencyStop(root.path());
#ifdef Q_OS_LINUX
    CheckProxyWorkerEmergencyStop(root.path());
    QDir(root.path()).mkdir("stalled");
    CheckProxyWorkerEmergencyStop(root.path() + "/stalled", true);
#endif
    return 0;
  }
  QSettings settings(root.path() + "/settings.ini", QSettings::IniFormat);
  WorkbenchApp workbench(SerialSession::Source::Calibrated, settings);
  WinFramelessHelper chrome;
  {
    QQmlApplicationEngine engine;
    int qmlWarnings = 0;
    QObject::connect(&engine, &QQmlEngine::warnings, &app,
                     [&](const QList<QQmlError>& warnings) {
                       for (const auto& w : warnings) {
                         std::fprintf(stderr, "QML warning: %s\n",
                                      qPrintable(w.toString()));
                         ++qmlWarnings;
                       }
                     });
    engine.setInitialProperties({
        {u"app"_s, QVariant::fromValue(&workbench)},
        {u"chrome"_s, QVariant::fromValue(&chrome)},
    });
    engine.loadFromModule(u"PhaseChord"_s, u"Main"_s);
    RequireRecovery(!engine.rootObjects().isEmpty(), "Main QML failed to load");
    auto* window =
        qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
    RequireRecovery(window != nullptr, "Main QML root must be QQuickWindow");
    window->resize(1280, 800);
    window->show();
    workbench.session().refresh();
    QElapsedTimer timer;
    timer.start();
    do {
      QCoreApplication::processEvents();
    } while (workbench.session().busy() && timer.elapsed() < 2000);
    RequireRecovery(!workbench.session().busy(),
                    "initial simulated diagnosis completes");
    SettleEvents();

    if (argc >= 2 && QByteArray(argv[1]) == "device-refresh") {
      CheckDeviceRefresh(workbench, *window);
      CheckParameterHandoffIdentity();
      RequireRecovery(qmlWarnings == 0, "unexpected QML warnings");
      return 0;
    }
    if (argc >= 2 && QByteArray(argv[1]) == "calibration") {
      CheckCalibrationPage(
          workbench, *window,
          argc == 3 ? QString::fromLocal8Bit(argv[2]) : QString{});
      RequireRecovery(qmlWarnings == 0, "unexpected QML warnings");
      return 0;
    }

    auto* guide = workbench.guide();
    auto* start = Item(*window, u"deviceReadRam"_s);
    RequireRecovery(
        workbench.tabLabels() == QStringList{u"设备"_s, u"标定"_s, u"试转"_s,
                                             u"音频"_s, u"排查"_s, u"波形"_s,
                                             u"档案"_s, u"外观"_s} &&
            workbench.currentTab() == WorkbenchApp::DeviceTab &&
            start->isEnabled() && workbench.deviceUid().endsWith("373433"),
        "workbench opens on the device page with the board identified");

    ClickItem(*window, Item(*window, u"deviceStatusDetails"_s));
    RequireRecovery(
        workbench.statusDialogOpen() && workbench.readinessRows().size() == 7,
        "status details expose the seven firmware actions");
    ClickItem(*window, start);
    timer.restart();
    auto* ram = Item(*window, u"deviceRamReadback"_s);
    while ((!start->isEnabled() || !workbench.ramDetailVisible()) &&
           timer.elapsed() < 2000) {
      QCoreApplication::processEvents();
    }
    SettleEvents();
    const auto snapshot =
        QJsonDocument::fromJson(workbench.ramDetailText().toUtf8()).object();
    const auto parameters = snapshot["parameters"].toObject();
    RequireRecovery(ram->isVisible() && snapshot["source"] == "simulation" &&
                        parameters.size() == 73 && parameters["can_fd"] == 1 &&
                        parameters["outer_loop_mode"] == 1 &&
                        parameters.contains("viscous_nm_s_per_turn") &&
                        parameters.contains("cascade_position_kp") &&
                        parameters.contains("velocity_kp") &&
                        parameters.contains("velocity_ki") &&
                        parameters.contains("velocity_integral_limit_nm") &&
                        parameters.contains("position_filter_hz") &&
                        parameters.contains("trajectory_decel_turns_s2") &&
                        snapshot["tables"]
                                .toObject()["encoder_correction"]
                                .toArray()
                                .size() == 256,
                    "read-only RAM inspection returns the complete model");
    auto* spin = guide->spin();
    RequireRecovery(
        spin->paramsSyncText() == u"RAM 已读回"_s &&
            spin->currentTarget().parameters["torque_constant_nm_per_a"] ==
                snapshot["parameters"].toObject()["torque_constant_nm_per_a"],
        "the full RAM inspection must synchronize the spin baseline and "
        "marker");

    // 状态详情第 0 行是 current（已就绪）：跳转应直达「试转」页。
    ClickItem(*window, Item(*window, u"guideReasonNavigation"_s));
    RequireRecovery(
        !workbench.statusDialogOpen() &&
            workbench.currentTab() == WorkbenchApp::SpinTab,
        "inspecting a ready current action routes directly to Spin");

    // 点击「查看工程板图」应打开只读 PCB 触点定位页，点返回回到状态详情。
    workbench.selectTab(WorkbenchApp::DeviceTab);
    ClickItem(*window, Item(*window, u"deviceStatusDetails"_s));
    ClickItem(*window, Item(*window, u"deviceBoardMap"_s));
    RequireRecovery(!workbench.statusDialogOpen() &&
                        guide->selectedTask() == u"power.first-dcbus"_s &&
                        Item(*window, u"guideDetail"_s)->isVisible(),
                    "board map button opens read-only PCB guide");
    ClickItem(*window, Item(*window, u"guideBack"_s));
    AwaitWorkbenchIdle(workbench);
    RequireRecovery(workbench.statusDialogOpen(),
                    "back from status-opened PCB guide reopens status details");
    workbench.setStatusDialogOpen(false);
    workbench.selectTab(WorkbenchApp::DeviceTab);
    SettleEvents();

    auto* can_controls = Item(*window, u"deviceCanControls"_s);
    auto* can_node = Item(*window, u"deviceCanNode"_s);
    auto* can_mode = Item(*window, u"deviceCanMode"_s);
    auto* can_backend = Item(*window, u"deviceCanBackend"_s);
    auto* can_channel = Item(*window, u"deviceCanChannel"_s);
    auto* scan_can = Item(*window, u"deviceScanCan"_s);
    auto* can_telemetry = Item(*window, u"deviceCanTelemetry"_s);
    RequireRecovery(workbench.sourceOptions().size() == 3 &&
                        workbench.sourceOptions().at(0) == u"串口"_s &&
                        workbench.sourceOptions().at(1) == u"CAN"_s &&
                        workbench.sourceOptions().at(2) == u"模拟"_s &&
                        can_controls && can_node && can_mode &&
                        workbench.canModeOptions().size() == 2 &&
                        workbench.canModeIndex() == 0 && can_backend &&
                        can_channel && scan_can && can_telemetry,
                    "device CAN connection and converged source widgets exist");
    RequireRecovery(!workbench.canTelemetryChecked(),
                    "CAN periodic telemetry toggle defaults to off");
    RequireRecovery(!can_controls->isVisible(),
                    "CAN controls stay hidden when simulated source is active");
    RequireRecovery(workbench.canNode() == 1 &&
                        can_node->property("from").toInt() == 1 &&
                        can_node->property("to").toInt() == 127,
                    "CAN node selector defaults to 1 with valid 1..127 range");
    const int can_source_index = workbench.sourceOptions().indexOf(u"CAN"_s);
    const int prev_source_index = workbench.sourceIndex();
    RequireRecovery(can_source_index >= 0,
                    "device source lists real CAN option");
    workbench.selectSourceIndex(can_source_index);
    SettleEvents();
    RequireRecovery(can_controls->isVisible(),
                    "selecting real CAN reveals CAN adapter controls");
    workbench.selectSourceIndex(prev_source_index);
    SettleEvents();
    RequireRecovery(!can_controls->isVisible(),
                    "returning to simulated source hides CAN controls again");

    // 模拟模式下开启代理时，仅用于校验 --via-gui
    // 客户端会被明确拒绝而不会误写实板。
    const QString proxyName =
        u"phasechord-recovery-test-"_s +
        QString::number(QCoreApplication::applicationPid());
    RequireRecovery(workbench.startGuiProxy(proxyName),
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
      QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    RequireRecovery(probeThread->wait(100) && rejectedSimulatedProxy,
                    "simulated Workbench rejects --via-gui client connection");
    probeThread->deleteLater();
    RequireRecovery(qmlWarnings == 0, "unexpected QML warnings");
  }
  return 0;
}
