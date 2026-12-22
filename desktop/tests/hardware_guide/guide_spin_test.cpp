/** @file guide_spin_test.cpp
 *  @brief 电机试转面板安全性与控制器状态机、串口协议顺序及停机调参单元测试。
 */

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QJsonArray>
#include <QList>
#include <QMetaObject>
#include <QMouseEvent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickView>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>

#include "../common/test_support.hpp"
#include "appearance/appearance.hpp"
#include "appearance/appearance_model.hpp"
#include "cli/cli.hpp"
#include "communication/stream_wire.h"
#include "hardware_guide/guide_ref_curve.hpp"
#include "hardware_guide/guide_spin_session.hpp"
#include "hardware_guide/guide_spin_view_model.hpp"
#include "hardware_guide/hardware_guide_view_model.hpp"
#include "wave/gpu_wave_plot_item.hpp"
#include "wave/wave_data.hpp"

using namespace Qt::StringLiterals;

namespace {

using test_support::FindVisualItem;
using test_support::Require;
using test_support::SettleEvents;
using test_support::WaitUntil;

void FindVisualItems(QQuickItem* parent, const QString& name,
                     QList<QQuickItem*>& out) {
  if (!parent) return;
  if (parent->objectName() == name) out.append(parent);
  for (QQuickItem* child : parent->childItems()) {
    FindVisualItems(child, name, out);
  }
}

QQuickItem* Item(QQuickWindow& win, const QString& name) {
  auto* item = FindVisualItem(win.contentItem(), name);
  if (!item && win.contentItem()) {
    item = win.contentItem()->findChild<QQuickItem*>(name);
  }
  if (!item) {
    item = win.findChild<QQuickItem*>(name);
  }
  if (!item) {
    if (auto* popup = win.findChild<QObject*>(u"spinBenchDialog"_s)) {
      if (auto* content = popup->property("contentItem").value<QQuickItem*>()) {
        item = FindVisualItem(content, name);
      }
    }
  }
  Require(item != nullptr, qPrintable(u"missing QML item: %1"_s.arg(name)));
  return item;
}

QObject* FindPopup(QQuickWindow& win, const QString& name) {
  auto* popup = win.findChild<QObject*>(name);
  Require(popup != nullptr, qPrintable(u"missing QML popup: %1"_s.arg(name)));
  return popup;
}

QQuickItem* PopupContent(QQuickWindow& win, const QString& name) {
  auto* popup = FindPopup(win, name);
  auto* content = popup->property("contentItem").value<QQuickItem*>();
  Require(content != nullptr,
          qPrintable(u"missing QML popup contentItem: %1"_s.arg(name)));
  return content;
}

void ClickItem(QQuickWindow& win, QQuickItem* item) {
  Require(item != nullptr && item->isVisible() && item->isEnabled(),
          "clickable spin QML item must be visible and enabled");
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

const WavePlotChannel* CurveNamed(WavePlotController* plot,
                                  const QString& title) {
  if (!plot) return nullptr;
  for (const auto& ch : plot->channels()) {
    if (ch.name == title) return &ch;
  }
  return nullptr;
}

int CurvePointCount(const WavePlotChannel* ch) {
  if (!ch) return 0;
  if (ch->liveSeries) return ch->liveSeries->size();
  return ch->baseline.size();
}

QPointF CurveSample(const WavePlotChannel* ch, int index) {
  if (ch->liveSeries) return ch->liveSeries->sample(index);
  return ch->baseline.at(index);
}

struct FakeBoardState {
  std::mutex mutex;
  QString boardUid = u"TEST-BOARD"_s;
  int infoFw = 5;
  bool isCan = true;
  bool streamEnabled = false;
  int streamHz = 200;
  bool rejectStream = false;
  bool impedanceNeedReference = false;
  bool rejectNextImpedanceUpdate = false;
  bool rejectInitialImpedance = false;
  bool rejectRefCurve = false;
  double impFeedbackPosRad = 0.25;
  double impFeedbackVelRadS = 1.5;
  double impFeedbackIqA = 0.35;
  QList<int> impValid{1, 1, 1};
  QByteArrayList queuedStreamLines;
  int outerLoopMode = 0;
  QString state = u"idle"_s;
  int pwm = 0;
  int armed = 0;
  int fault = 0;
  int boardFault = 0;
  bool throwOnNextExchange = false;
  bool throwOnStopConfirm = false;
  bool loseStartReply = false;
  bool blockReady = false;
  bool blockStart = false;
  bool faultOnStop = false;
  bool rejectStop = false;
  bool omitFirstStopReadback = false;
  bool failEmergencyStop = false;
  bool emergencyStopAckPending = false;
  bool rejectSave = false;
  int impedanceExchangeDelayMs = 0;
  int stopDelayMs = 0;
  QElapsedTimer stopClock;
  QSemaphore blockedCommandEntered;
  QSemaphore blockedCommandResume;
  QString rejectedParameter;
  int emergencyStopCalls = 0;
  QStringList commands;
  QMap<QString, double> ram{
      {u"trip_current_a"_s, 3.0}, {u"current_limit_a"_s, 2.0},
      {u"bus_voltage_v"_s, 12.4}, {u"position_kp"_s, 0.8},
      {u"pole_pairs"_s, 7.0},     {u"velocity_limit_turns_s"_s, 20.0},
      {u"min_duty"_s, 0.15},      {u"stop_ramp_a_s"_s, 1.0},
  };
};

class FakeConsole final : public bench::Console {
 public:
  explicit FakeConsole(std::shared_ptr<FakeBoardState> shared)
      : state_(std::move(shared)) {}

  void open(const QString&) override {}
  void openCan(const device::CanEndpoint&) override {}
  bool isCan() const override { return state_->isCan; }

  bench::Row exchange(const QString& command, int) override {
    int postDelayMs = 0;
    bench::Row reply;
    {
      std::lock_guard<std::mutex> lock(state_->mutex);
      state_->commands.append(command);
      if (command.startsWith(u"impedance "_s)) {
        postDelayMs = state_->impedanceExchangeDelayMs;
      }
      reply = exchangeLocked(command);
    }
    if (postDelayMs > 0) {
      QElapsedTimer delay;
      delay.start();
      while (delay.elapsed() < postDelayMs) {
        QThread::yieldCurrentThread();
      }
    }
    return reply;
  }

 private:
  bench::Row exchangeLocked(const QString& command) {
    if (state_->throwOnNextExchange) {
      if (state_->throwOnStopConfirm || command != u"status"_s) {
        throw std::runtime_error("fake timeout");
      }
    }
    if (command == u"info"_s) {
      return {{u"ok"_s, true},
              {u"tick_hz"_s, 170000000.0},
              {u"fw"_s, state_->infoFw},
              {u"board_uid"_s, state_->boardUid}};
    }
    if (command == u"status"_s) {
      if (state_->emergencyStopAckPending) {
        state_->emergencyStopAckPending = false;
        return {{u"ok"_s, true}};
      }
      if (state_->omitFirstStopReadback &&
          state_->commands.contains(u"stop"_s) &&
          state_->emergencyStopCalls == 0)
        return {{u"ok"_s, true}};
      if (state_->stopClock.isValid() &&
          state_->stopClock.elapsed() >= state_->stopDelayMs) {
        state_->state = u"idle"_s;
        state_->pwm = state_->armed = 0;
        state_->stopClock.invalidate();
      }
      return {{u"ok"_s, true},
              {u"state"_s, state_->state},
              {u"pwm"_s, state_->pwm},
              {u"armed"_s, state_->armed},
              {u"zero_active"_s, 0},
              {u"fresh"_s, 1},
              {u"fault"_s, state_->fault},
              {u"board_fault"_s, state_->boardFault},
              {u"encoder_valid"_s, 1},
              {u"current_limited"_s, 0},
              {u"voltage_limited"_s, 0},
              {u"outer_loop_mode"_s, state_->outerLoopMode},
              {u"iq"_s, state_->pwm ? 0.45 : 0.0},
              {u"iq_ref"_s, state_->pwm ? 0.50 : 0.0},
              {u"id"_s, 0.0},
              {u"vq"_s, state_->pwm ? 1.5 : 0.0},
              {u"velocity"_s, state_->pwm ? 6.0 : 0.0},
              {u"position_whole"_s, 0},
              {u"position_turn"_s, 0.25}};
    }
    if (command == u"motion"_s) {
      return {{u"ok"_s, true},
              {u"reference_velocity_turns_s"_s, 2.0},
              {u"reference_valid"_s, 1},
              {u"position_error_turns"_s, 0.05}};
    }
    if (command.startsWith(u"ready "_s)) {
      if (state_->blockReady) {
        state_->blockedCommandEntered.release();
        state_->blockedCommandResume.acquire();
      }
      if (command == u"ready impedance"_s && state_->impedanceNeedReference) {
        return {{u"ok"_s, true},
                {u"ready"_s, false},
                {u"reason"_s, u"position_reference"_s}};
      }
      return {{u"ok"_s, true}, {u"ready"_s, true}, {u"reason"_s, u"ready"_s}};
    }
    if (state_->loseStartReply && command.startsWith(u"start "_s)) {
      state_->state = command.mid(6);
      state_->pwm = state_->armed = 1;
      throw std::runtime_error("start executed but reply lost");
    }
    if (state_->blockStart && command.startsWith(u"start "_s)) {
      state_->blockedCommandEntered.release();
      state_->blockedCommandResume.acquire();
    }
    if (command == u"start open_loop"_s) {
      state_->state = u"open_loop"_s;
      state_->pwm = 1;
      state_->armed = 1;
      return {{u"ok"_s, true}};
    }
    if (command == u"start current"_s) {
      state_->state = u"current"_s;
      state_->pwm = 1;
      state_->armed = 1;
      return {{u"ok"_s, true}};
    }
    if (command == u"start position"_s) {
      state_->state = u"position"_s;
      state_->pwm = 1;
      state_->armed = 1;
      return {{u"ok"_s, true}};
    }
    if (command == u"start impedance"_s) {
      state_->state = u"impedance"_s;
      state_->pwm = 1;
      state_->armed = 1;
      return {{u"ok"_s, true}};
    }
    if (command.startsWith(u"reference "_s)) {
      state_->impedanceNeedReference = false;
      return {{u"ok"_s, true}};
    }
    if (command.startsWith(u"impedance "_s)) {
      const QJsonArray validArr{state_->impValid.value(0, 1),
                                state_->impValid.value(1, 1),
                                state_->impValid.value(2, 1)};
      if (state_->rejectInitialImpedance || state_->rejectNextImpedanceUpdate) {
        state_->rejectNextImpedanceUpdate = false;
        return {{u"ok"_s, false},
                {u"error"_s, u"soft_travel"_s},
                {u"state"_s, state_->state},
                {u"fault"_s, state_->fault},
                {u"q"_s, state_->impFeedbackPosRad},
                {u"omega"_s, state_->impFeedbackVelRadS},
                {u"iq"_s, state_->impFeedbackIqA},
                {u"valid"_s, validArr}};
      }
      return {{u"ok"_s, true},
              {u"state"_s, state_->state},
              {u"fault"_s, state_->fault},
              {u"q"_s, state_->impFeedbackPosRad},
              {u"omega"_s, state_->impFeedbackVelRadS},
              {u"iq"_s, state_->impFeedbackIqA},
              {u"valid"_s, validArr}};
    }
    if (command == u"stop"_s || command == u"clear"_s) {
      if (command == u"stop"_s && state_->faultOnStop) {
        state_->state = u"fault"_s;
        state_->pwm = state_->armed = 0;
        state_->fault = 2;
        return {{u"ok"_s, !state_->rejectStop}};
      }
      if (command == u"stop"_s && state_->rejectStop) return {{u"ok"_s, false}};
      if (command == u"stop"_s && state_->stopDelayMs > 0) {
        state_->stopClock.start();
        return {{u"ok"_s, true}};
      }
      state_->state = u"idle"_s;
      state_->pwm = 0;
      state_->armed = 0;
      state_->fault = 0;
      return {{u"ok"_s, true}};
    }
    if (command.startsWith(u"open_loop "_s) || command.startsWith(u"iq "_s) ||
        command.startsWith(u"move "_s) || command.startsWith(u"velocity "_s) ||
        command == u"ping"_s) {
      return {{u"ok"_s, true}};
    }
    if (command.startsWith(u"ref "_s)) {
      if (state_->rejectRefCurve) {
        return {{u"ok"_s, false}, {u"error"_s, u"ref_amp"_s}};
      }
      return {{u"ok"_s, true}};
    }
    if (command.startsWith(u"stream "_s)) {
      if (command.startsWith(u"stream on"_s)) {
        if (state_->rejectStream) {
          return {{u"ok"_s, false}, {u"error"_s, u"range"_s}};
        }
        const QStringList parts = command.split(u' ', Qt::SkipEmptyParts);
        bool ok = false;
        const int parsed = parts.size() >= 3 ? parts.at(2).toInt(&ok) : 200;
        state_->streamEnabled = true;
        state_->streamHz = (parts.size() >= 3 && ok) ? parsed : 200;
      } else if (command == u"stream off"_s) {
        state_->streamEnabled = false;
      }
      return {{u"ok"_s, true},
              {u"enabled"_s, state_->streamEnabled},
              {u"hz"_s, state_->streamHz}};
    }
    if (command == u"save"_s) {
      if (state_->rejectSave)
        return {{u"ok"_s, false}, {u"error"_s, u"busy"_s}};
      return {{u"ok"_s, true}};
    }
    if (command.startsWith(u"get "_s)) {
      const QString key = command.mid(4);
      return {{u"ok"_s, true}, {u"value"_s, state_->ram.value(key, 0.0)}};
    }
    if (command.startsWith(u"set "_s)) {
      const QStringList parts = command.split(u' ');
      if (parts.size() == 3) {
        if (parts[1] == state_->rejectedParameter)
          return {{u"ok"_s, false}, {u"error"_s, u"range"_s}};
        state_->ram.insert(parts[1], parts[2].toDouble());
        return {{u"ok"_s, true}};
      }
    }
    return {{u"ok"_s, false}, {u"error"_s, u"unknown"_s}};
  }

  bool emergencyStop() override {
    std::lock_guard<std::mutex> lock(state_->mutex);
    ++state_->emergencyStopCalls;
    if (state_->failEmergencyStop) return false;
    state_->emergencyStopAckPending = state_->rejectStop;
    if (!state_->throwOnStopConfirm) {
      state_->state = u"fault"_s;
      state_->pwm = 0;
      state_->armed = 0;
      if (state_->fault == 0) state_->fault = 1;
    }
    return true;
  }

  void setStreamCallback(bench::StreamCallback callback) override {
    streamCb_ = std::move(callback);
  }

  void pumpStream(int waitMs) override {
    QByteArrayList pending;
    {
      std::lock_guard<std::mutex> lock(state_->mutex);
      pending.swap(state_->queuedStreamLines);
    }
    for (const QByteArray& line : pending) {
      if (!streamCb_) continue;
      StreamSample sample{};
      if (StreamWire_Decode(line.constData(), static_cast<size_t>(line.size()),
                            &sample)) {
        streamCb_(sample);
      }
    }
    if (pending.isEmpty() && waitMs > 0) {
      if (state_->impedanceExchangeDelayMs > 0) {
        // Windows 默认 Sleep 粒度约 15.6 ms，会掩盖 2 ms RTT 的锁相调度差异。
        QElapsedTimer wait;
        wait.start();
        const int targetMs = std::min(waitMs, 5);
        while (wait.elapsed() < targetMs) {
          QThread::yieldCurrentThread();
        }
      } else {
        QThread::msleep(static_cast<unsigned long>(std::min(waitMs, 5)));
      }
    }
  }

 private:
  std::shared_ptr<FakeBoardState> state_;
  bench::StreamCallback streamCb_;
};

void TestOuterZeroReadbackAndReadiness() {
  GuideSpinViewModel vm;
  vm.setPageActive(true);
  vm.setConnectionState(true, false, false, false, u"串口 TEST"_s);
  const QJsonObject status{{u"ok"_s, true},        {u"state"_s, u"idle"_s},
                           {u"pwm"_s, 0},          {u"armed"_s, 0},
                           {u"fault"_s, 0},        {u"board_fault"_s, 0},
                           {u"encoder_valid"_s, 1}};
  const auto readiness = [](bool ready, const QString& reason) {
    return QJsonObject{{u"position"_s, QJsonObject{{u"ready"_s, ready},
                                                   {u"reason"_s, reason}}}};
  };
  vm.setDeviceReadback({}, status, readiness(false, u"torque_constant"_s));
  vm.setMode(2);
  auto parameters = vm.currentTarget().parameters;
  parameters.insert(u"torque_constant_nm_per_a"_s, 0.0);
  parameters.insert(u"torque_limit_nm"_s, 0.0);
  parameters.insert(u"velocity_limit_turns_s"_s, 0.0);
  vm.applyLoadedParameters(parameters);
  for (const auto& key : {u"torque_constant_nm_per_a"_s, u"torque_limit_nm"_s,
                          u"velocity_limit_turns_s"_s}) {
    Require(vm.paramDraftValue(key) == 0.0,
            "unconfigured outer parameters must display the actual zero "
            "readback");
  }
  Require(!vm.supportsCascade() && vm.outerView() == 1,
          "firmware without a cascade mode readback locks to single loop");
  Require(vm.paramsSyncText() == u"RAM 已读回"_s && !vm.canApplyParams(),
          "a zero RAM baseline must stay clean without claiming readiness");
  vm.setConfirmChecked(true);
  Require(!vm.canStart(),
          "an acknowledged torque blocker must still prevent starting");
  Require(vm.bannerText().contains(u"缺 3 项"_s) &&
              vm.bannerText().contains(u"力矩常数 Kt"_s) &&
              vm.bannerText().contains(u"力矩上限"_s) &&
              vm.bannerText().contains(u"超速保护阈值"_s) &&
              !vm.bannerText().contains(u"R/L"_s),
          "the readiness banner must list all missing outer parameters "
          "at once");
  Require(vm.bannerVisible() && vm.bannerActionLabel() == u"台架参数…"_s,
          "missing Kt must offer a shortcut to the bench dialog");
  vm.triggerBannerAction();
  Require(
      vm.benchDialogOpen() && vm.currentTarget().mode == guide::SpinMode::Outer,
      "clicking the Kt shortcut opens bench parameters in outer mode");
  QJsonObject written;
  QObject::connect(&vm, &GuideSpinViewModel::writeParametersRequested,
                   [&](const QJsonObject& values) { written = values; });
  vm.setParamDraftValue(u"torque_constant_nm_per_a"_s, 0.01);
  Require(!vm.canApplyParams() && vm.canApplyBench(),
          "editing Kt dirties bench parameters without dirtying outer gains");
  vm.applyBenchParams();
  Require(written.size() == 1 &&
              written.value(u"torque_constant_nm_per_a"_s).toDouble() == 0.01,
          "applying bench parameters requests the actual Kt write");
  vm.setParameterWritePending();
  vm.notifyParametersWritten(written, {});
  Require(vm.benchDialogOpen() && vm.dialogSyncText() == u"已写入 RAM"_s,
          "confirmed Kt write remains visible in the bench dialog");
  vm.setBenchDialogOpen(false);

  int detailRequests = 0;
  QObject::connect(&vm, &GuideSpinViewModel::statusDetailsRequested,
                   [&] { ++detailRequests; });
  vm.setDeviceReadback({}, status, readiness(false, u"future_blocker"_s));
  Require(vm.bannerText().contains(u"future_blocker"_s) &&
              !vm.bannerText().contains(u"R/L"_s) &&
              vm.bannerActionLabel() == u"查看详情"_s,
          "an unknown firmware readiness reason must remain visible verbatim");
  vm.triggerBannerAction();
  Require(detailRequests == 1,
          "an unknown readiness blocker offers status details");
  vm.setDeviceReadback({}, status, readiness(true, u"ready"_s));
  Require(!vm.bannerVisible() && vm.canStart(),
          "a fresh ready reply must remove the blocker and restore confirmed "
          "starting");

  auto cascadeStatus = status;
  cascadeStatus[u"outer_loop_mode"_s] = 1;
  vm.setDeviceReadback({}, cascadeStatus, readiness(false, u"velocity_kp"_s));
  Require(vm.supportsCascade() && vm.outerView() == 0 && !vm.singleVisible() &&
              vm.cascadeVisible() && !vm.canStart() &&
              vm.bannerText().contains(u"速度 Kp"_s),
          "cascade shows its own gains including integral limit and readiness");
  vm.applyLoadedParameters({{u"cascade_position_kp"_s, 0},
                            {u"velocity_limit_turns_s"_s, 20.0},
                            {u"torque_limit_nm"_s, 0.6},
                            {u"velocity_kp"_s, 0.02},
                            {u"velocity_ki"_s, 0.01},
                            {u"velocity_integral_limit_nm"_s, 0.3}});
  vm.setDeviceReadback({}, cascadeStatus, readiness(true, u"ready"_s));
  Require(!vm.canStart() && vm.bannerText().contains(u"cascade_position_kp"_s),
          "cascade position target requires its own position gain");
  vm.setOuterCmd(1);
  Require(vm.paramCellDisabled(u"cascade_position_kp"_s) &&
              vm.velDirectActive() && vm.canStart(),
          "velocity disables cascade position gain in place with explanation");

  // 编辑串联草稿后切到单环视图，二者参数表完全隔离且提示切换到单环。
  vm.setParamDraftValue(u"velocity_kp"_s, 0.05);
  vm.setOuterView(1);
  Require(
      vm.singleVisible() && !vm.cascadeVisible() && !vm.canStart() &&
          !vm.canApplyParams() &&
          vm.bannerText().contains(u"设备当前使用串联"_s) &&
          vm.bannerActionLabel() == u"切换到单环"_s &&
          vm.currentTarget().parameters.value(u"outer_loop_mode"_s).toInt() ==
              1,
      "switching view isolates drafts and blocks start with switch action");
  written = QJsonObject{};
  vm.triggerBannerAction();
  Require(written.size() == 1 && written.value(u"outer_loop_mode"_s) == 0,
          "banner switch action uses the idle RAM write path");
  vm.notifyParametersWritten(written, {});
  Require(!vm.confirmChecked() && !vm.canStart(),
          "controller switch resets safety confirmation");
  vm.setConfirmChecked(true);
  Require(
      vm.canStart() &&
          vm.currentTarget().parameters.value(u"outer_loop_mode"_s).toInt() ==
              0,
      "writeback enables motion with the applied controller");
  vm.setOuterView(0);
  Require(vm.paramDraftValue(u"velocity_kp"_s) == 0.05 && vm.canApplyParams(),
          "returning to cascade preserves its own unwritten draft");
  vm.resetActiveParams();
  Require(std::abs(vm.paramDraftValue(u"velocity_kp"_s) - 0.02) < 1e-6 &&
              !vm.canApplyParams(),
          "resetting cascade reverts only cascade parameters");

  vm.setDeviceReadback({}, cascadeStatus, readiness(true, u"ready"_s));
  vm.setConnectionState(false, false, false, false);
  vm.setConnectionState(true, false, false, false);
  vm.setDeviceReadback({}, status, readiness(true, u"ready"_s));
  Require(!vm.supportsCascade() && vm.outerView() == 1 &&
              !vm.currentTarget().parameters.contains(u"outer_loop_mode"_s) &&
              !vm.currentTarget().parameters.contains(
                  u"velocity_integral_limit_nm"_s),
          "reconnecting to v2 must discard stale v3/v4 controller support");
  vm.setMode(1);
  vm.setDeviceReadback(
      {}, status,
      {{u"current"_s, QJsonObject{{u"ready"_s, false},
                                  {u"reason"_s, u"phase_inductance"_s}}}});
  Require(vm.bannerText().contains(u"phase_inductance"_s) &&
              vm.bannerText().contains(u"相电感"_s),
          "current mode must show its own specific readiness reason");
}

void TestSimulatedCascadeReadiness() {
  GuideSpinViewModel vm;
  vm.setPageActive(true);
  vm.setConnectionState(true, true, false, false, u"模拟"_s);
  vm.selectMode(guide::SpinMode::Outer);
  vm.setConfirmChecked(true);
  Require(!vm.canStart() && vm.bannerText().contains(u"缺 2 项"_s) &&
              vm.bannerText().contains(u"速度 Kp"_s) &&
              vm.bannerText().contains(u"位置 Kp"_s),
          "standalone simulation lists all missing cascade gains");
  vm.notifyParametersWritten({{u"velocity_kp"_s, 0.02}}, {});
  Require(!vm.canStart() && vm.bannerText().contains(u"缺 1 项"_s) &&
              vm.bannerText().contains(u"位置 Kp"_s),
          "writing velocity gain narrows remaining missing items");
  vm.setOuterCmd(1);
  Require(vm.canStart(), "velocity bypasses the position gain");
  vm.setVelSpeedDisplay(vm.velSpeedMax(), false);
  Require(!vm.canStart() && vm.bannerText().contains(u"定速目标超出范围"_s),
          "cascade velocity at the hard limit is not a valid target");
  vm.setVelSpeedDisplay(0, false);
  Require(vm.canStart(), "zero speed is a valid cascade velocity target");
  vm.setOuterCmd(0);
  vm.notifyParametersWritten({{u"cascade_position_kp"_s, 4.0}}, {});
  Require(!vm.canStart() && vm.bannerText().contains(u"移动限速"_s),
          "cascade position needs a move cap below the hard limit");
  vm.notifyParametersWritten({{u"trajectory_velocity_turns_s"_s, 1.0}}, {});
  Require(vm.canStart(), "writing a valid move cap enables position");
}

void TestParameterReadbackPreservesDraft() {
  GuideSpinViewModel vm;
  vm.setPageActive(true);
  vm.setConnectionState(true, true, false, false, u"模拟"_s);
  vm.setMode(2);
  auto parameters = vm.currentTarget().parameters;
  parameters.insert(u"outer_loop_mode"_s, 0);
  vm.applyLoadedParameters(parameters);
  vm.setParamDraftValue(u"position_kp"_s, 0.25);
  vm.setParamDraftValue(u"position_kd"_s, 0.08);
  parameters.insert(u"position_kp"_s, 0.15);
  parameters.insert(u"position_ki"_s, 0.05);
  parameters.insert(u"position_kd"_s, 0.03);
  vm.applyLoadedParameters(parameters);
  Require(vm.paramDraftValue(u"position_kp"_s) == 0.25 &&
              vm.paramDraftValue(u"position_kd"_s) == 0.08 &&
              vm.paramDraftValue(u"position_ki"_s) == 0.05,
          "RAM readback must preserve edited fields while updating untouched "
          "editors");
  Require(
      vm.currentTarget().parameters.value(u"position_kp"_s).toDouble() ==
              0.15 &&
          vm.currentTarget().parameters.value(u"position_kd"_s).toDouble() ==
              0.03,
      "preserving a draft must still update the actual applied RAM baseline");
  QJsonObject written;
  QObject::connect(&vm, &GuideSpinViewModel::writeParametersRequested,
                   [&](const QJsonObject& values) { written = values; });
  vm.applyActiveParams();
  Require(written.size() == 2 &&
              written.value(u"position_kp"_s).toDouble() == 0.25 &&
              written.value(u"position_kd"_s).toDouble() == 0.08,
          "the retained draft must write only fields differing from the "
          "refreshed baseline");
  vm.notifyParametersWritten(written, {});
  Require(vm.paramsSyncText() == u"RAM 已读回"_s,
          "confirmed draft writes must clear the pending changes against the "
          "loaded baseline");
  vm.setParamDraftValue(u"position_kp"_s, 0.35);
  vm.setConnectionState(false, true, false, false, u"模拟"_s);
  vm.setConnectionState(true, true, false, false, u"模拟"_s);
  parameters = vm.currentTarget().parameters;
  parameters.insert(u"position_kp"_s, 0.20);
  vm.applyLoadedParameters(parameters);
  Require(vm.paramDraftValue(u"position_kp"_s) == 0.35,
          "reconnecting the same source must preserve its unwritten draft");
  vm.setConnectionState(true, true, false, false, u"串口 COM3"_s);
  parameters.insert(u"position_kp"_s, 0.45);
  vm.applyLoadedParameters(parameters);
  Require(vm.paramDraftValue(u"position_kp"_s) == 0.45 &&
              vm.paramsSyncText() == u"RAM 已读回"_s && !vm.canApplyParams(),
          "a different source must load its own values without inheriting an "
          "old source's pending draft");
}

void TestRamFeedbackAndProtection() {
  ThemeManager theme;
  ThemeManager::setGlobalInstance(&theme);
  GuideSpinViewModel vm;
  {
    QQuickView view;
    view.setResizeMode(QQuickView::SizeRootObjectToView);
    view.setInitialProperties({{u"viewModel"_s, QVariant::fromValue(&vm)}});
    view.loadFromModule(u"PhaseChord"_s, u"GuideSpinView"_s);
    Require(
        view.status() == QQuickView::Ready,
        "GuideSpinView QML failed to load for TestRamFeedbackAndProtection");
    view.resize(900, 760);
    view.show();
    SettleEvents();

    vm.setConnectionState(true, false, false, false, u"串口 TEST"_s);
    Require(vm.protectMetaText() == u"保护 未知"_s,
            "connected transport alone must not report healthy protection");

    const QJsonObject info{{u"board_uid"_s, u"board-a"_s}};
    QJsonObject status{{u"ok"_s, true},
                       {u"state"_s, u"idle"_s},
                       {u"pwm"_s, 0},
                       {u"armed"_s, 0}};
    vm.setDeviceReadback(info, status, {});
    Require(
        vm.protectMetaText() == u"保护 未知"_s,
        "partial status must not imply that unreported fault flags are clear");
    status.insert(u"fault"_s, 0);
    status.insert(u"board_fault"_s, 0);
    vm.setDeviceReadback(info, status, {});
    Require(vm.protectMetaText() == u"保护 正常"_s,
            "valid idle status reports healthy protection");

    vm.openBenchDialog();
    SettleEvents();
    auto* dialog = PopupContent(view, u"spinBenchDialog"_s);
    auto* badge = FindVisualItem(dialog, u"spinParamsSync"_s);
    auto* note = FindVisualItem(dialog, u"muted"_s);
    auto* edit = FindVisualItem(dialog, u"spinParam-current_limit_a"_s);
    auto* apply = FindVisualItem(dialog, u"spinDialogApplyRam"_s);
    auto* banner = Item(view, u"spinBannerText"_s);
    auto* estop = Item(view, u"spinEstopButton"_s);
    Require(dialog && badge && note && edit && apply && banner && estop,
            "bench dialog QML items must exist");
    const auto normalNote = vm.dialogNoteText();
    vm.setParamDraftValue(u"current_limit_a"_s, 2.5);
    SettleEvents();
    const QRectF actionGeometry(apply->mapToScene(QPointF{}), apply->size());
    vm.setParameterWritePending();
    vm.setConnectionState(true, false, true, false, u"串口 TEST"_s, true);
    Require(!vm.canApplyBench() && !edit->isEnabled() && estop->isEnabled() &&
                !vm.bannerText().contains(u"其他调试任务"_s),
            "own write must retain operation locks with no unrelated busy "
            "banner");
    Require(WaitUntil([&] { return vm.dialogSyncText() == u"写入中…"_s; }),
            "a slow write shows progress in the same dialog");
    SettleEvents();
    Require(
        QRectF(apply->mapToScene(QPointF{}), apply->size()) == actionGeometry,
        "pending feedback must keep the dialog action row stable");

    const auto assertFailure = [&](const QString& message, bool uncertain,
                                   const QString& badgeText) {
      vm.notifyParameterWriteFailed(message, uncertain);
      vm.setConnectionState(true, false, false, false, u"串口 TEST"_s);
      SettleEvents();
      Require(
          vm.benchDialogOpen() && vm.dialogNoteText() == message &&
              vm.dialogSyncTooltip() == message &&
              vm.dialogSyncText() == badgeText && vm.canApplyBench() &&
              std::abs(vm.paramDraftValue(u"current_limit_a"_s) - 2.5) < 1e-6,
          "failed writes preserve the draft and expose the full reason");
      Require(
          QRectF(apply->mapToScene(QPointF{}), apply->size()) == actionGeometry,
          "failure notes must keep the dialog action row stable");
    };
    assertFailure(u"RAM 写入失败：设备拒绝写入"_s, false, u"写入失败"_s);
    vm.setParameterWritePending();
    assertFailure(u"RAM 读回失败：设备未返回参数值\n"_s.repeated(20), true,
                  u"读回未确认"_s);

    vm.setParameterWritePending();
    vm.notifyParametersWritten({{u"current_limit_a"_s, 2.5}}, {});
    vm.setConnectionState(true, false, true, false, u"串口 TEST"_s, true);
    status.insert(u"bus_voltage_v"_s, 24.0);
    vm.setDeviceReadback(info, status, {});
    vm.setConnectionState(true, false, false, false, u"串口 TEST"_s);
    SettleEvents();
    Require(vm.benchDialogOpen() && vm.dialogNoteText() == normalNote &&
                vm.dialogSyncText() == u"已写入 RAM"_s,
            "ordinary status reads must retain confirmed RAM feedback");

    vm.setConnectionState(true, false, true, false, u"串口 TEST"_s, true);
    status.insert(u"board_fault"_s, 1);
    vm.setDeviceReadback(info, status, {});
    SettleEvents();
    Require(vm.bannerText().contains(u"故障"_s) &&
                vm.protectMetaText() == u"保护 故障"_s &&
                vm.dialogSyncText() == u"设备故障"_s && !edit->isEnabled(),
            "board-only fault must appear in both protection and the banner "
            "during reads");
    vm.setConnectionState(true, false, false, true, u"串口 TEST"_s);
    Require(vm.bannerText().contains(u"输出状态未知"_s) &&
                vm.protectMetaText() == u"保护 未知"_s && estop->isEnabled(),
            "unknown output takes precedence and preserves emergency stop");

    status.insert(u"board_fault"_s, 0);
    vm.setDeviceReadback(info, status, {});
    vm.setConnectionState(true, false, false, false, u"串口 TEST"_s);
    vm.setParamDraftValue(u"current_limit_a"_s, 2.6);
    Require(vm.dialogSyncText() == u"待写入 RAM"_s,
            "the next edit clears confirmation");
    vm.setParameterWritePending();
    vm.notifyParametersWritten({{u"current_limit_a"_s, 2.6}}, {});
    vm.setConfirmChecked(true);
    vm.setDeviceReadback({{u"ok"_s, false}}, status, {});
    Require(vm.dialogSyncText() == u"已写入 RAM"_s,
            "temporarily missing identity does not discard a confirmation");
    vm.setDeviceReadback({}, {}, {});
    vm.setDeviceReadback({{u"board_uid"_s, u"board-b"_s}}, status, {});
    Require(vm.dialogSyncText() == u"未读回"_s && !vm.confirmChecked() &&
                vm.paramDraftValue(u"current_limit_a"_s) == 2.0 &&
                vm.currentTarget().parameters[u"current_limit_a"_s] == 2.0,
            "reset before a board handoff on the same link clears its prior "
            "confirmation, readback and draft");
    vm.applyLoadedParameters({{u"current_limit_a"_s, 1.8}});
    Require(
        vm.paramDraftValue(u"current_limit_a"_s) == 1.8 && !vm.canApplyBench(),
        "the new board's readback replaces the old draft");
  }
  ThemeManager::setGlobalInstance(nullptr);
}

void TestRamFeedbackStaysInOriginatingGroup() {
  GuideSpinViewModel vm;
  vm.setPageActive(true);
  vm.setConnectionState(true, true, false, false, u"模拟"_s);
  vm.setMode(1);
  vm.setParameterWritePending();
  vm.notifyParametersWritten({{u"current_bandwidth_hz"_s, 250.0}},
                             u"电流带宽已读回"_s);
  Require(vm.paramsSyncText() == u"已写入 RAM"_s &&
              !vm.paramsSyncTooltip().isEmpty(),
          "write confirmation belongs to the active current parameter group");
  vm.setMode(0);
  Require(
      vm.paramsSyncText() == u"未读回"_s && vm.paramsSyncTooltip().isEmpty(),
      "changing modes must show the destination group's ordinary readback");
  vm.openBenchDialog();
  Require(
      vm.dialogSyncText() == u"未读回"_s && vm.dialogSyncTooltip().isEmpty(),
      "an unrelated bench dialog must not report an inline write");
  vm.setBenchDialogOpen(false);
  vm.setMode(1);
  Require(vm.paramsSyncText() == u"已写入 RAM"_s,
          "returning to the initiating group restores confirmation");

  const auto failure = u"电流带宽读回不一致"_s;
  vm.setParameterWritePending();
  vm.notifyParameterWriteFailed(failure, true);
  Require(vm.paramsSyncText() == u"读回未确认"_s &&
              vm.paramsSyncTooltip() == failure,
          "the initiating group keeps the specific failure reason");
  vm.openBenchDialog();
  Require(vm.dialogSyncTooltip().isEmpty() &&
              vm.dialogSyncText() != u"读回未确认"_s,
          "inline write failure must not leak into the bench dialog");
}

void TestIdlePreviewRefresh() {
  GuideSpinViewModel vm;
  vm.setPageActive(true);
  vm.setConnectionState(true, true, false, false, u"模拟"_s);
  auto* reference = CurveNamed(vm.scopePlot(), u"电流参考"_s);
  auto* speed = CurveNamed(vm.scopePlot(), u"实测转速"_s);
  Require(reference && speed,
          "idle scope must expose reference and encoder curves");
  vm.setIqTarget(1.5, false);
  QJsonObject params{{u"current_limit_a"_s, 2.0}};
  vm.applyLoadedParameters(params);
  reference = CurveNamed(vm.scopePlot(), u"电流参考"_s);
  const auto initialSeries = reference->liveSeries;
  const quint64 initialRevision = vm.scopePlot()->dataRevision();
  vm.setParamDraftValue(u"current_bandwidth_hz"_s, 240.0);
  params.insert(u"current_bandwidth_hz"_s, 200.0);
  vm.applyLoadedParameters(params);
  vm.applyLoadedParameters(params);
  reference = CurveNamed(vm.scopePlot(), u"电流参考"_s);
  Require(reference->liveSeries == initialSeries &&
              vm.scopePlot()->dataRevision() == initialRevision &&
              vm.paramDraftValue(u"current_bandwidth_hz"_s) == 240.0,
          "irrelevant and repeated RAM readbacks preserve idle plot and draft");
  vm.setParameterWritePending();
  vm.notifyParametersWritten({{u"current_limit_a"_s, 1.0}}, {});
  reference = CurveNamed(vm.scopePlot(), u"电流参考"_s);
  Require(
      CurvePointCount(reference) == 1 && CurveSample(reference, 0).y() == 1.0,
      "confirmed limit writes update a clamped idle preview target");

  QJsonObject status{{u"ok"_s, true}, {u"state"_s, u"idle"_s}};
  speed = CurveNamed(vm.scopePlot(), u"实测转速"_s);
  const auto speedBefore = speed->liveSeries;
  status.insert(u"encoder_valid"_s, 0);
  vm.setDeviceReadback({}, status, {});
  speed = CurveNamed(vm.scopePlot(), u"实测转速"_s);
  Require(speed->liveSeries != speedBefore &&
              (CurvePointCount(speed) == 0 ||
               !std::isfinite(CurveSample(speed, 0).y())),
          "loss of encoder validity invalidates the idle speed preview");

  vm.setSpinPhase(guide::SpinPhase::Running);
  guide::SpinTelemetry sample;
  sample.timeSec = 1.0;
  sample.iqRefA = 0.7;
  vm.appendTelemetry(sample);
  vm.setSpinPhase(guide::SpinPhase::Idle);
  reference = CurveNamed(vm.scopePlot(), u"电流参考"_s);
  const auto lastRun = reference->liveSeries;
  const quint64 lastRevision = vm.scopePlot()->dataRevision();
  vm.applyLoadedParameters({{u"current_limit_a"_s, 0.9}});
  reference = CurveNamed(vm.scopePlot(), u"电流参考"_s);
  Require(reference->liveSeries == lastRun &&
              vm.scopePlot()->dataRevision() == lastRevision &&
              CurveSample(reference, 0).y() == 0.7,
          "new readback keeps the previous run's samples intact");
}

void TestFinePrecisionAndTrimmedFormatting() {
  ThemeManager theme;
  ThemeManager::setGlobalInstance(&theme);
  GuideSpinViewModel vm;
  {
    QQuickView view;
    view.setResizeMode(QQuickView::SizeRootObjectToView);
    view.setInitialProperties({{u"viewModel"_s, QVariant::fromValue(&vm)}});
    view.loadFromModule(u"PhaseChord"_s, u"GuideSpinView"_s);
    Require(view.status() == QQuickView::Ready,
            "GuideSpinView QML failed to load for precision test");
    view.resize(1100, 760);
    view.show();
    SettleEvents();

    vm.setConnectionState(true, true, false, false, u"模拟"_s);
    vm.setMode(2);
    vm.setOuterCmd(1);
    SettleEvents();

    auto* kp = Item(view, u"spinParam-position_kp"_s);
    auto* ki = Item(view, u"spinParam-position_ki"_s);
    auto* kd = Item(view, u"spinParam-position_kd"_s);
    auto* kt = Item(view, u"spinParam-torque_constant_nm_per_a"_s);
    auto* vel = Item(view, u"spinVelSpeedSpin"_s);
    auto* pp = Item(view, u"spinParam-pole_pairs"_s);
    const auto fieldInput = [](QQuickItem* field) -> QQuickItem* {
      // 查找 PcSpinField 内部 TextField 的 TextInput 子项。
      for (auto* child : field->childItems()) {
        for (auto* sub : child->childItems()) {
          if (sub->inherits("QQuickTextInput")) {
            return sub;
          }
        }
      }
      return nullptr;
    };
    const auto fieldText = [&](QQuickItem* field) {
      auto* sub = fieldInput(field);
      return sub ? sub->property("text").toString() : QString{};
    };
    Require(kp->property("decimals").toInt() == 4 &&
                ki->property("decimals").toInt() == 4 &&
                kd->property("decimals").toInt() == 4 &&
                kt->property("decimals").toInt() == 4 &&
                vel->property("decimals").toInt() == 4 &&
                pp->property("decimals").toInt() == 0,
            "floating-point spin inputs must allow 4 decimals while pole_pairs "
            "stays integer");
    const double rounded = theme.clampAndRoundSpin(
        0.00005, kp->property("from").toDouble(), kp->property("to").toDouble(),
        kp->property("decimals").toInt());
    const QString fineText =
        theme.formatSpinNumber(0.0025, kp->property("decimals").toInt(), true);
    const QString finerText =
        theme.formatSpinNumber(0.0005, ki->property("decimals").toInt(), true);
    Require(fineText == u"0.0025"_s && finerText == u"0.0005"_s &&
                std::abs(rounded - 0.0001) < 1e-9,
            "outer PI inputs must preserve 4 decimals cleanly");

    QJsonObject params = vm.currentTarget().parameters;
    params.insert(u"position_kp"_s, 0.0025);
    params.insert(u"position_ki"_s, 0.0005);
    vm.applyLoadedParameters(params);
    SettleEvents();
    Require(
        std::abs(vm.paramDraftValue(u"position_kp"_s) - 0.0025) < 1e-9 &&
            std::abs(vm.paramDraftValue(u"position_ki"_s) - 0.0005) < 1e-9 &&
            fieldText(kp) == u"0.0025"_s && fieldText(ki) == u"0.0005"_s,
        "RAM readback must preserve 4-decimal PI values without rounding "
        "to 2 decimals");

    // 去掉无效尾零：0.1 显示为 "0.1"，而不是 "0.1000"。
    vm.setParamDraftValue(u"position_kp"_s, 0.1);
    SettleEvents();
    Require(fieldText(kp) == u"0.1"_s,
            "0.1 must display without trailing zeros as '0.1'");
    vm.setParamDraftValue(u"position_kp"_s, 0.0005);
    SettleEvents();
    Require(
        fieldText(kp) == u"0.0005"_s,
        "4-decimal values must display all 4 significant fractional digits");
    vm.setParamDraftValue(u"position_kp"_s, 0.0);
    SettleEvents();
    Require(fieldText(kp) == u"0"_s, "zero must display simply as '0'");
    vm.setVelSpeedDisplay(1.5, true);
    SettleEvents();
    Require(fieldText(vel) == u"1.5"_s,
            "hero speed input must also trim trailing zeros cleanly");

    // 焦点行为：失焦提交合法输入、回退非法输入，且聚焦期间不被外部更新覆盖。
    auto* kpInput = fieldInput(kp);
    auto* kiInput = fieldInput(ki);
    Require(kpInput && kiInput, "spin fields must expose internal TextInput");
    kpInput->forceActiveFocus();
    SettleEvents();
    kpInput->setProperty("text", u"0.1250"_s);
    kiInput->forceActiveFocus();
    SettleEvents();
    Require(std::abs(vm.paramDraftValue(u"position_kp"_s) - 0.125) < 1e-9 &&
                fieldText(kp) == u"0.125"_s,
            "blurring valid spin input must commit and trim trailing zeros");

    kpInput->forceActiveFocus();
    SettleEvents();
    kpInput->setProperty("text", u"abc"_s);
    kiInput->forceActiveFocus();
    SettleEvents();
    Require(std::abs(vm.paramDraftValue(u"position_kp"_s) - 0.125) < 1e-9 &&
                fieldText(kp) == u"0.125"_s,
            "blurring invalid spin input must revert to previous value");

    kpInput->forceActiveFocus();
    SettleEvents();
    kpInput->setProperty("text", u"0.375"_s);
    vm.setParamDraftValue(u"position_kp"_s, 0.25);
    SettleEvents();
    Require(fieldText(kp) == u"0.375"_s,
            "external value update must not overwrite focused spin input");
    kiInput->forceActiveFocus();
    SettleEvents();
    Require(std::abs(vm.paramDraftValue(u"position_kp"_s) - 0.375) < 1e-9 &&
                fieldText(kp) == u"0.375"_s,
            "blurring after external update must commit user text");
  }
  ThemeManager::setGlobalInstance(nullptr);
}

void TestLiveVoltageDragKeepsControlLayoutStable() {
  ThemeManager theme;
  ThemeManager::setGlobalInstance(&theme);
  GuideSpinViewModel vm;
  Require(!theme.panelText().name().isEmpty(),
          "drag test requires workbench theme colors");
  {
    QQuickView view;
    view.setResizeMode(QQuickView::SizeRootObjectToView);
    view.setInitialProperties({{u"viewModel"_s, QVariant::fromValue(&vm)}});
    view.loadFromModule(u"PhaseChord"_s, u"GuideSpinView"_s);
    Require(view.status() == QQuickView::Ready,
            "GuideSpinView QML failed to load for live voltage drag test");
    view.resize(1100, 760);
    view.show();
    SettleEvents();

    vm.setConnectionState(true, false, false, false, u"串口 TEST"_s);
    auto* slider = Item(view, u"spinOlVoltageSlider"_s);
    auto* open = Item(view, u"spinModeOpenLoop"_s);
    auto* stop = Item(view, u"spinStopButton"_s);
    auto* estop = Item(view, u"spinEstopButton"_s);
    auto* card = Item(view, u"spinControlCard"_s);
    auto* plot = vm.scopePlot();
    Require(slider && open && stop && estop && card && plot,
            "missing live voltage controls");
    ClickItem(view, open);
    vm.setSpinPhase(guide::SpinPhase::Running);
    const auto appendSample = [&](int i) {
      guide::SpinTelemetry sample;
      sample.timeSec = 0.005 * i;
      sample.elapsedSec = sample.timeSec;
      sample.sampleRateHz = 200;
      sample.pwmEnabled = true;
      sample.encoderValid = true;
      sample.iqA = std::sin(sample.timeSec);
      sample.speedRps = 2.0 * sample.iqA;
      sample.posTurns = sample.timeSec;
      vm.appendTelemetry(sample);
    };
    const QString idleKpi = vm.kpiSub3();
    for (int i = 1; i <= 6000; ++i) appendSample(i);
    // KPI 文字首次刷新会改变行高，须等它显示并排版后再取基准几何。
    Require(WaitUntil([&] { return vm.kpiSub3() != idleKpi; }),
            "KPI cards must show the initial samples");
    Q_UNUSED(view.grabWindow());

    QList<double> targets;
    QObject::connect(&vm, &GuideSpinViewModel::targetUpdated,
                     [&](const guide::SpinTarget& target) {
                       targets.append(target.olVoltageV);
                     });
    int stopRequests = 0;
    int estopRequests = 0;
    QObject::connect(&vm, &GuideSpinViewModel::stopSpinRequested,
                     [&] { ++stopRequests; });
    QObject::connect(&vm, &GuideSpinViewModel::emergencyStopRequested,
                     [&] { ++estopRequests; });

    const QRectF initialCardGeom(card->mapToScene(QPointF{}), card->size());
    const double lp = slider->property("leftPadding").toDouble();
    const double aw = slider->property("availableWidth").toDouble();
    const double vp = slider->property("visualPosition").toDouble();
    const QPointF startScene =
        slider->mapToScene(QPointF(lp + vp * aw, slider->height() * 0.5));
    const auto sendSliderMouse = [&](QEvent::Type type, const QPointF& scenePos,
                                     Qt::MouseButton button,
                                     Qt::MouseButtons buttons) {
      QMouseEvent event(type, scenePos, view.mapToGlobal(scenePos), button,
                        buttons, Qt::NoModifier);
      QCoreApplication::sendEvent(&view, &event);
    };
    sendSliderMouse(QEvent::MouseButtonPress, startScene, Qt::LeftButton,
                    Qt::LeftButton);
    for (int i = 1; i <= 5; ++i) {
      appendSample(6000 + i);
      const double latestTime = 0.005 * (6000 + i);
      Require(WaitUntil([&] {
                return plot->visibleTimeRange().second >= latestTime;
              }),
              "waveform must keep advancing while voltage slider is down");
      sendSliderMouse(QEvent::MouseMove,
                      startScene + QPointF(aw * 0.1 * i, 0.0), Qt::NoButton,
                      Qt::LeftButton);
      SettleEvents();
      const QRectF duringGeom(card->mapToScene(QPointF{}), card->size());
      Require(
          std::abs(duringGeom.x() - initialCardGeom.x()) <= 0.5 &&
              std::abs(duringGeom.y() - initialCardGeom.y()) <= 0.5 &&
              std::abs(duringGeom.width() - initialCardGeom.width()) <= 0.5 &&
              std::abs(duringGeom.height() - initialCardGeom.height()) <= 0.5,
          "live voltage drag must not relayout the control card");
    }
    ClickItem(view, stop);
    ClickItem(view, estop);
    sendSliderMouse(QEvent::MouseButtonRelease,
                    startScene + QPointF(aw * 0.5, 0.0), Qt::LeftButton,
                    Qt::NoButton);
    SettleEvents();
    Require(targets.size() >= 3 && targets.front() < targets.back() &&
                std::abs(targets.back() -
                         slider->property("value").toDouble()) < 1e-6,
            "live voltage drag must deliver changing targets");
    Require(stopRequests == 1 && estopRequests == 1,
            "live voltage drag must preserve stop and emergency stop requests");
  }
  ThemeManager::setGlobalInstance(nullptr);
}

void TestPanelSafetyAndWavePlot() {
  ThemeManager theme;
  ThemeManager::setGlobalInstance(&theme);
  GuideSpinViewModel vm;
  {
    QQuickView view;
    view.setResizeMode(QQuickView::SizeRootObjectToView);
    view.setInitialProperties({{u"viewModel"_s, QVariant::fromValue(&vm)}});
    view.loadFromModule(u"PhaseChord"_s, u"GuideSpinView"_s);
    Require(view.status() == QQuickView::Ready,
            "GuideSpinView QML failed to load for TestPanelSafetyAndWavePlot");
    view.resize(1100, 760);
    view.show();
    SettleEvents();

    vm.setConnectionState(true, true, false, false, u"模拟"_s);
    SettleEvents();

    // 确认不存在任何运行期热调/即时生效控件。
    Require(FindVisualItem(view.contentItem(), u"outerLiveApply"_s) == nullptr,
            "panel must not expose runtime hot-tuning controls");

    auto* modeOpen = Item(view, u"spinModeOpenLoop"_s);
    auto* modeCur = Item(view, u"spinModeCurrent"_s);
    auto* modeOuter = Item(view, u"spinModeOuter"_s);
    auto* confirm = Item(view, u"spinConfirmCheck"_s);
    auto* startBtn = Item(view, u"spinStartButton"_s);
    auto* estopBtn = Item(view, u"spinEstopButton"_s);
    auto* applyBtn = Item(view, u"spinApplyParams"_s);
    auto* resetBtn = Item(view, u"spinResetParams"_s);
    auto* saveFlashBtn = Item(view, u"spinSaveFlash"_s);
    auto* dialogApply = Item(view, u"spinDialogApplyRam"_s);
    auto* banner = Item(view, u"spinBanner"_s);
    auto* bannerAction = Item(view, u"spinBannerAction"_s);
    auto* wavePlotItem = Item(view, u"spinWavePlot"_s);
    auto* paramsBadge = Item(view, u"spinParamsSync"_s);
    auto* wavePlot = vm.scopePlot();
    Require(modeOpen && modeCur && modeOuter && confirm && startBtn &&
                applyBtn && resetBtn && saveFlashBtn && dialogApply && banner &&
                bannerAction && wavePlotItem && paramsBadge && wavePlot,
            "missing expected GuideSpin QML items");
    Require(vm.scopeTitle() == u"待机预览"_s,
            "idle preview must be distinct from captured telemetry");

    // 默认参数与部分写后读回都不能冒称已取得当前模式的完整 RAM 基线。
    Require(vm.paramsSyncText() == u"未读回"_s && resetBtn->isEnabled() &&
                saveFlashBtn->isEnabled(),
            "default simulated parameters must stay usable without claiming "
            "readback");
    int flashSaveRequests = 0;
    QObject::connect(&vm, &GuideSpinViewModel::saveToFlashRequested,
                     [&] { ++flashSaveRequests; });
    vm.requestSaveToFlash();
    SettleEvents();
    Require(vm.saveFlashConfirmOpen(),
            "save to Flash must ask confirmation first");
    vm.cancelSaveToFlash();
    Require(
        flashSaveRequests == 0,
        "canceling save-to-Flash dialog must not emit saveToFlashRequested");
    vm.requestSaveToFlash();
    SettleEvents();
    vm.confirmSaveToFlash();
    Require(flashSaveRequests == 1,
            "confirming save-to-Flash must emit saveToFlashRequested");

    vm.applyLoadedParameters({{u"current_bandwidth_hz"_s, 200.0}});
    Require(vm.paramsSyncText() == u"未读回"_s,
            "partial parameter readback must remain incomplete");
    vm.setParamDraftValue(u"deadtime_comp_v"_s, 0.02);
    Require(
        vm.paramsSyncText() == u"待写入 RAM"_s && !saveFlashBtn->isEnabled(),
        "draft edits must take precedence over incomplete readback and "
        "block saving stale RAM to Flash");
    vm.notifyParametersWritten({{u"deadtime_comp_v"_s, 0.02}}, {});
    Require(vm.paramsSyncText() == u"未读回"_s,
            "a confirmed single write cannot prove the remaining parameters");
    vm.applyLoadedParameters({{u"iq_slew_a_s"_s, 0.0},
                              {u"deadtime_blend_a"_s, 0.1},
                              {u"current_limit_a"_s, 2.0},
                              {u"resistance_feedforward_enabled"_s, 0},
                              {u"inductance_feedforward_enabled"_s, 0},
                              {u"back_emf_feedforward_enabled"_s, 0}});
    Require(vm.paramsSyncText() == u"RAM 已读回"_s,
            "all active parameter keys must establish a readback baseline");
    ClickItem(view, modeOpen);
    Require(vm.paramsSyncText() == u"未读回"_s,
            "readback completeness must follow the selected mode");
    ClickItem(view, modeCur);
    Require(vm.paramsSyncText() == u"RAM 已读回"_s,
            "returning to a read mode must preserve its baseline");
    vm.setConnectionState(true, true, false, false, u"串口 COM3"_s);
    Require(vm.paramsSyncText() == u"未读回"_s && resetBtn->isEnabled(),
            "a data source change must invalidate readback without gating "
            "simulation");

    // 未勾选安全确认前不能启动。
    Require(!confirm->property("checked").toBool() && !startBtn->isEnabled(),
            "start must stay disabled before confirmation");
    vm.setConfirmChecked(true);
    SettleEvents();
    Require(startBtn->isEnabled(), "start should enable once confirmed");

    // 切换模式、结束试转、故障/状态未知或连接变化时，安全确认自动复位。
    ClickItem(view, modeOuter);
    Require(!vm.confirmChecked() && !startBtn->isEnabled(),
            "confirmation must reset on mode switch");
    vm.setConfirmChecked(true);
    vm.setSpinPhase(guide::SpinPhase::Running);
    SettleEvents();
    Require(!startBtn->isEnabled(), "start must disable while running");
    Require(vm.scopeTitle() == u"运行记录"_s,
            "running scope must identify live telemetry");

    // 运行及停机阶段锁定全部 RAM 调参编辑器与写入按钮。
    QList<QQuickItem*> paramCells;
    FindVisualItems(view.contentItem(), u"spinParamCell"_s, paramCells);
    Require(!paramCells.isEmpty(), "spinParamCell instances must exist");
    for (const char* key : {"current_limit_a", "pole_pairs", "position_kp"}) {
      Require(vm.paramCellDisabled(QString::fromLatin1(key)),
              "RAM param editor must lock while spinning");
    }
    for (const char* ffName : {"spinFfR", "spinFfL", "spinFfBemf"}) {
      Require(!Item(view, QString::fromLatin1(ffName))->isEnabled(),
              "feedforward toggle must lock while spinning");
    }
    Require(!applyBtn->isEnabled() && !resetBtn->isEnabled() &&
                !saveFlashBtn->isEnabled() && !dialogApply->isEnabled(),
            "RAM apply/reset/save buttons must lock while running");

    vm.setSpinPhase(guide::SpinPhase::Stopping);
    SettleEvents();
    for (const char* key : {"current_limit_a", "pole_pairs", "position_kp"}) {
      Require(vm.paramCellDisabled(QString::fromLatin1(key)),
              "RAM param editor must stay locked while stopping");
    }
    Require(!applyBtn->isEnabled() && !resetBtn->isEnabled() &&
                !saveFlashBtn->isEnabled() && !dialogApply->isEnabled(),
            "RAM apply/reset/save buttons must stay locked while stopping");

    vm.setSpinPhase(guide::SpinPhase::Idle);
    Require(!vm.confirmChecked(),
            "confirmation must reset on transition to Idle");
    vm.setConfirmChecked(true);
    vm.setSpinPhase(guide::SpinPhase::Fault, u"过流跳闸"_s);
    Require(!vm.confirmChecked(), "confirmation must reset on Fault");
    Require(!resetBtn->isEnabled(), "fault phase must lock RAM edits");
    vm.setSpinPhase(guide::SpinPhase::Idle);
    vm.setConfirmChecked(true);
    vm.setSpinPhase(guide::SpinPhase::Uncertain, u"超时"_s);
    Require(!vm.confirmChecked(), "confirmation must reset on Uncertain");
    Require(
        !resetBtn->isEnabled() && vm.scopeTitle() == u"输出未知 · 保留记录"_s,
        "unknown output must lock RAM edits and retain the scope record");
    vm.setSpinPhase(guide::SpinPhase::Idle);
    vm.setConfirmChecked(true);
    vm.setConnectionState(false, true, false, false);
    Require(!vm.confirmChecked(), "confirmation must reset on connection loss");
    vm.setConnectionState(true, true, false, false);

    // 未完成闭环标定时阻塞闭环并可一键切到开环。
    ClickItem(view, modeCur);
    vm.setDeviceReadback(
        {{u"fw"_s, 5}}, {{u"state"_s, u"idle"_s}, {u"encoder_valid"_s, 1}},
        {{u"current"_s,
          QJsonObject{{u"ready"_s, false}, {u"reason"_s, u"commutation"_s}}},
         {u"position"_s,
          QJsonObject{{u"ready"_s, false}, {u"reason"_s, u"commutation"_s}}}});
    vm.setConfirmChecked(true);
    SettleEvents();
    Require(
        banner->isVisible() && !startBtn->isEnabled() &&
            vm.bannerActionLabel().contains(u"切到开环"_s),
        "uncalibrated closed loop must block start and offer open-loop switch");
    ClickItem(view, bannerAction);
    Require(modeOpen->property("checked").toBool() && !vm.confirmChecked(),
            "switching to open loop must reset confirmation");
    vm.setConfirmChecked(true);
    SettleEvents();
    Require(startBtn->isEnabled(), "open loop should be startable when fw>=5");

    // fw<5 时阻塞开环模式并给出告警条。
    vm.setDeviceReadback(
        {{u"fw"_s, 4}}, {{u"state"_s, u"idle"_s}, {u"encoder_valid"_s, 1}}, {});
    SettleEvents();
    Require(banner->isVisible() && vm.bannerTone() == u"warning"_s &&
                !startBtn->isEnabled(),
            "fw<5 must warn and block open-loop start");

    // 三轨示波器接收遥测后，停机复查 refresh 不得清空已采集波形。
    vm.setDeviceReadback(
        {{u"fw"_s, 5}}, {{u"state"_s, u"idle"_s}, {u"encoder_valid"_s, 1}}, {});
    vm.setSpinPhase(guide::SpinPhase::Running);
    for (int i = 0; i < 4; ++i) {
      guide::SpinTelemetry sample;
      sample.timeSec = 0.2 * (i + 1);
      sample.elapsedSec = sample.timeSec;
      sample.iqA = i == 3 ? 1.4 : 0.4;
      sample.iqRefA = 40.0;
      sample.vqV = 80.0;
      sample.speedRps = i == 3 ? 12.5 : 4.0;
      sample.speedRefRps = 12.0;
      sample.posTurns = i == 3 ? 3.2 : 0.5;
      sample.posRefTurns = 3.0;
      sample.encoderValid = true;
      sample.axisState = u"open_loop"_s;
      vm.appendTelemetry(sample);
    }
    vm.setSpinPhase(guide::SpinPhase::Idle);
    SettleEvents();
    auto verifyScopeAxes = [&] {
      const auto axes = wavePlot->rangeAxes();
      bool hasAmp = false;
      bool hasRps = false;
      bool hasTurn = false;
      for (const auto& ax : axes) {
        if (ax.label.contains(u"(A)"_s) && ax.maximum >= 1.35 &&
            ax.maximum < 2.0)
          hasAmp = true;
        if (ax.label.contains(u"(rev/s)"_s) && ax.maximum >= 12.0)
          hasRps = true;
        if (ax.label.contains(u"(rev)"_s) && ax.maximum >= 3.0) hasTurn = true;
      }
      return hasAmp && hasRps && hasTurn;
    };
    Require(verifyScopeAxes(),
            "open-loop scope must show A, turns/s and turn tracks without "
            "voltage sharing the current scale");
    Require(vm.scopeTitle() == u"上次运行"_s,
            "stopped scope must identify the retained run");
    Require(wavePlot->trackCount() == 3,
            "open-loop scope must expose 3 WavePlot tracks");
    int dashedReferences = 0;
    for (int t = 0; t < wavePlot->trackCount(); ++t) {
      Require(wavePlot->trackYTicks(t).size() <= 5,
              "compact tracks must avoid crowded major ticks");
    }
    for (const auto& ch : wavePlot->channels()) {
      if (ch.name.contains(u"目标"_s) || ch.name.contains(u"参考"_s)) {
        Require(ch.reference, "scope references must be marked dashed/ref");
        ++dashedReferences;
      } else {
        Require(!ch.reference, "measured scope samples must use solid style");
      }
    }
    Require(dashedReferences >= 2,
            "all three tracks and reference roles must remain visible");
    Require(!wavePlot->showLegend(),
            "compact spin scope must use the merged header legend");
    QList<QQuickItem*> legendLabels;
    FindVisualItems(Item(view, u"spinScopeLegend"_s), u"spinLegendText"_s,
                    legendLabels);
    Require(legendLabels.size() == 4,
            "merged scope header legend must show all 4 series roles");
    const auto collectTracks = [&] {
      QList<GpuWaveTrackItem*> out;
      std::function<void(QQuickItem*)> walk = [&](QQuickItem* n) {
        if (!n) return;
        if (auto* tr = qobject_cast<GpuWaveTrackItem*>(n)) out.append(tr);
        for (auto* c : n->childItems()) walk(c);
      };
      walk(wavePlotItem);
      return out;
    };
    const auto verifySharedTimeAxis = [&](bool compact) {
      SettleEvents();
      Q_UNUSED(view.grabWindow());
      SettleEvents(2);
      const auto trackItems = collectTracks();
      Require(trackItems.size() == 3, "expected 3 GpuWaveTrackItem canvases");
      double firstLeft = 0.0;
      double firstRight = 0.0;
      for (int i = 0; i < trackItems.size(); ++i) {
        const auto* tr = trackItems[i];
        const QPointF p = tr->mapToScene(QPointF(0.0, 0.0));
        const double left = p.x();
        const double right = p.x() + tr->width();
        Require(compact ? (tr->height() >= 48.0) : (tr->height() >= 150.0),
                "shared-axis track metrics must retain their design height");
        if (i == 0) {
          firstLeft = left;
          firstRight = right;
        } else {
          Require(std::abs(left - firstLeft) <= 1.0 &&
                      std::abs(right - firstRight) <= 1.0,
                  "all track canvases must align the same time coordinates");
        }
      }
    };
    verifySharedTimeAxis(true);
    wavePlot->setCompact(false);
    verifySharedTimeAxis(false);
    wavePlot->setCompact(true);
    verifySharedTimeAxis(true);

    vm.setDeviceReadback(
        {{u"fw"_s, 5}}, {{u"state"_s, u"idle"_s}, {u"encoder_valid"_s, 1}}, {});
    Require(verifyScopeAxes(),
            "post-stop setDeviceReadback must preserve captured spin trace");
    vm.applyLoadedParameters({{u"bus_voltage_v"_s, 12.4},
                              {u"current_limit_a"_s, 2.0},
                              {u"trip_current_a"_s, 3.0},
                              {u"pole_pairs"_s, 7},
                              {u"torque_constant_nm_per_a"_s, 0.12}});
    Require(vm.paramsSyncText() == u"RAM 已读回"_s,
            "open-loop parameters must have their own complete readback");
    vm.setConnectionState(false, true, false, false);
    Require(vm.paramsSyncText() == u"未读回"_s && verifyScopeAxes(),
            "disconnect must invalidate readback while preserving captured "
            "telemetry");
    vm.setConnectionState(true, true, false, false);
    vm.setSpinPhase(guide::SpinPhase::Uncertain);
    Require(verifyScopeAxes(), "unknown output must preserve captured samples");

    // 轴状态与实际桥输出均须读回关断，才允许真实设备调参。
    vm.setSpinPhase(guide::SpinPhase::Idle);
    vm.setConnectionState(true, false, false, false);
    vm.setDeviceReadback({}, {{u"state"_s, u"idle"_s}}, {});
    Require(!resetBtn->isEnabled(),
            "real RAM editing requires bridge readback");
    vm.setDeviceReadback(
        {}, {{u"state"_s, u"idle"_s}, {u"pwm"_s, 1}, {u"armed"_s, 1}}, {});
    Require(!resetBtn->isEnabled(),
            "idle state cannot prove the bridge is off");
    QJsonObject idleStatus{{u"ok"_s, true},
                           {u"state"_s, u"idle"_s},
                           {u"pwm"_s, 0},
                           {u"armed"_s, 0},
                           {u"fault"_s, 0}};
    vm.setDeviceReadback({}, idleStatus, {});
    Require(!resetBtn->isEnabled() && !startBtn->isEnabled() &&
                estopBtn->isEnabled(),
            "missing board fault status must block normal actions but permit "
            "estop");
    idleStatus.insert(u"board_fault"_s, 0);
    vm.setDeviceReadback({}, idleStatus, {});
    SettleEvents();
    Require(resetBtn->isEnabled(),
            "verified bridge-off idle must allow RAM editing");

    // 验证外环位移不带离散预设按钮、参数输入自然小数且无步进箭头。
    vm.setConnectionState(true, true, false, false, u"模拟"_s);
    ClickItem(view, modeOuter);
    vm.applyLoadedParameters({{u"outer_loop_mode"_s, 0}});
    SettleEvents();
    auto* outerPosBtn = Item(view, u"spinOuterPosBtn"_s);
    ClickItem(view, outerPosBtn);
    auto* moveLimit = Item(view, u"spinParam-trajectory_velocity_turns_s"_s);
    auto* acceleration = Item(view, u"spinParam-trajectory_accel_turns_s2"_s);
    vm.setParamDraftValue(u"trajectory_velocity_turns_s"_s, 0.5);
    ClickItem(view, Item(view, u"spinOuterVelBtn"_s));
    Require(moveLimit->isVisible() && !moveLimit->isEnabled() &&
                acceleration->isVisible() && acceleration->isEnabled(),
            "velocity disables moveLimit in place while keeping shared layout");
    ClickItem(view, outerPosBtn);
    Require(moveLimit->isVisible() && moveLimit->isEnabled() &&
                vm.paramDraftValue(u"trajectory_velocity_turns_s"_s) == 0.5,
            "switching back to position restores moveLimit editability and "
            "draft");
    auto* kpSpin = Item(view, u"spinParam-position_kp"_s);
    const int kpDec = kpSpin->property("decimals").toInt();
    const bool kpNat = kpSpin->property("naturalDecimals").toBool();
    const QString f08 = theme.formatSpinNumber(0.8, kpDec, kpNat);
    const QString f0 = theme.formatSpinNumber(0.0, kpDec, kpNat);
    const QString f20 = theme.formatSpinNumber(20.0, kpDec, kpNat);
    Require(!kpSpin->property("showButtons").toBool() && f08 == u"0.8"_s &&
                f0 == u"0"_s && f20 == u"20"_s,
            "spin param inputs must render full-box natural precision without "
            "step buttons");
  }
  ThemeManager::setGlobalInstance(nullptr);
}

void TestStyledPanelLayout() {
#ifdef Q_OS_WIN
  // Windows 离屏插件不枚举系统字体，显式加载以保留真实控件的尺寸约束。
  for (const auto& file :
       {u"msyh.ttc"_s, u"msyhbd.ttc"_s, u"consola.ttf"_s, u"consolab.ttf"_s,
        u"segoeui.ttf"_s, u"segoeuib.ttf"_s})
    QFontDatabase::addApplicationFont(qEnvironmentVariable("WINDIR") +
                                      u"/Fonts/"_s + file);
#endif
  ThemeManager theme;
  ThemeManager::setGlobalInstance(&theme);
  HardwareGuideViewModel guide;
  guide.setAppearance(theme.theme());
  {
    QQuickView view;
    view.setResizeMode(QQuickView::SizeRootObjectToView);
    view.setInitialProperties({{u"viewModel"_s, QVariant::fromValue(&guide)}});
    view.loadFromModule(u"PhaseChord"_s, u"HardwareGuidePage"_s);
    Require(view.status() == QQuickView::Ready,
            "HardwareGuidePage QML failed to load for TestStyledPanelLayout");
    view.resize(1280, 694);
    view.show();
    guide.setConnection(true, true);
    guide.showSection(1);
    auto* vm = guide.spinViewModel();
    vm->setConnectionState(true, true, false, false);
    SettleEvents();

    auto* spinRoot = Item(view, u"guideSpinPanel"_s);
    auto* controlCard = Item(view, u"spinControlCard"_s);
    auto* scopePane = Item(view, u"spinScopePane"_s);
    Require(spinRoot && controlCard && scopePane,
            "styled guide fixture must expose QML spin panes");

    auto checkRightEdge = [&](const QString& label) {
      const qreal vpWidth = spinRoot->width();
      for (const auto& name : {u"spinDetailsBtn"_s, u"spinScopeErrBtn"_s}) {
        auto* btn = FindVisualItem(spinRoot, name);
        if (!btn || !btn->isVisible()) continue;
        const qreal right =
            btn->mapToItem(spinRoot, QPointF(btn->width(), 0)).x();
        if (right > vpWidth + 1.0) {
          std::fprintf(stderr, "%s right=%.1f > viewport=%.1f in %s\n",
                       qPrintable(name), right, vpWidth,
                       label.toUtf8().constData());
        }
        Require(right <= vpWidth + 1.0,
                "right-pane action buttons must fit inside viewport width");
      }
    };
    auto checkVisible = [&](const QString& label) {
      SettleEvents();
      QList<QQuickItem*> inputs;
      std::function<void(QQuickItem*)> walk = [&](QQuickItem* n) {
        if (!n) return;
        if (n->inherits("QQuickTextInput") && n->isVisible()) inputs.append(n);
        for (auto* c : n->childItems()) walk(c);
      };
      walk(spinRoot);
      for (auto* edit : inputs) {
        const QString text = edit->property("text").toString();
        const QFont font = edit->property("font").value<QFont>();
        const int need = QFontMetrics(font).horizontalAdvance(text);
        if (edit->width() < need && edit->width() > 0) {
          std::fprintf(stderr, "clipped input '%s' width=%.1f < %d in %s\n",
                       qPrintable(text), edit->width(), need,
                       qPrintable(label));
        }
        Require(edit->width() >= std::max(12, need - 1),
                "styled spin editor must leave enough width to display its "
                "value");
      }
      // 校验右栏波形卡片在当前页面宽度内对齐且不超出顶底边界。
      QQuickItem* flick = nullptr;
      for (auto* c : spinRoot->childItems()) {
        if (c->inherits("QQuickFlickable")) {
          flick = c;
          break;
        }
      }
      Require(flick != nullptr, "spin panel Flickable must exist");
      const double ch = flick->property("contentHeight").toDouble();
      if (ch > flick->height() + 4.0) {
        std::fprintf(stderr,
                     "scroll overflow in %s: content=%.1f height=%.1f\n",
                     label.toUtf8().constData(), ch, flick->height());
      }
      Require(ch <= flick->height() + 4.0,
              "spin controls and three waveform tracks must fit the default "
              "window");
      checkRightEdge(label);
    };
    for (const auto& mode : {std::pair<int, QString>{0, u"Open"_s},
                             std::pair<int, QString>{1, u"Current"_s},
                             std::pair<int, QString>{2, u"Outer"_s}}) {
      vm->setMode(mode.first);
      if (mode.first == 2) {
        vm->setOuterView(0);
        checkVisible(u"Outer-Cascade"_s);
        vm->setExcitation(2);
        checkVisible(u"Outer-Cascade-Sine"_s);
        vm->setExcitation(4);
        checkVisible(u"Outer-Cascade-Chirp"_s);
        vm->setOuterCmd(1);
        checkVisible(u"Outer-Cascade-Vel-Chirp"_s);
        vm->setOuterCmd(0);
        vm->setExcitation(0);
        vm->setOuterView(1);
        checkVisible(u"Outer-Single"_s);
        vm->setExcitation(2);
        checkVisible(u"Outer-Single-Sine"_s);
        vm->setExcitation(0);
        vm->setOuterView(2);
        checkVisible(u"Outer-Impedance"_s);
      } else {
        checkVisible(mode.second);
      }
    }

    // 验证实板在线正弦曲线弹出“触及限幅”与完整指标数值时不撑宽右栏。
    vm->setConnectionState(true, false, false, false,
                           u"串口 COM6 · USB-Enhanced-SERIAL CH343"_s);
    const QJsonObject status{
        {u"ok"_s, true},         {u"state"_s, u"idle"_s},
        {u"pwm"_s, 0},           {u"armed"_s, 0},
        {u"fault"_s, 0},         {u"board_fault"_s, 0},
        {u"encoder_valid"_s, 1}, {u"outer_loop_mode"_s, 1}};
    const QJsonObject ready{
        {u"position"_s,
         QJsonObject{{u"ready"_s, true}, {u"reason"_s, u"ready"_s}}}};
    auto params = vm->currentTarget().parameters;
    params.insert(u"outer_loop_mode"_s, 1);
    params.insert(u"velocity_kp"_s, 0.008);
    params.insert(u"cascade_position_kp"_s, 10.0);
    params.insert(u"trajectory_velocity_turns_s"_s, 100.0);
    params.insert(u"torque_constant_nm_per_a"_s, 0.04);
    params.insert(u"torque_limit_nm"_s, 0.2);
    params.insert(u"velocity_limit_turns_s"_s, 200.0);
    vm->applyLoadedParameters(params);
    vm->setDeviceReadback({{u"fw"_s, 5}}, status, ready);
    vm->setMode(2);
    vm->setOuterView(0);
    vm->setExcitation(2);
    vm->setRefSlotValue(0, 1.26, false);
    vm->setRefSlotValue(1, 2.45, false);
    vm->commitIdlePreviewAndTarget(false);
    vm->setSpinPhase(guide::SpinPhase::Running, u"输出中"_s);
    constexpr double kPi = 3.14159265358979323846;
    constexpr double kOmega = 2.0 * kPi * 2.45;
    for (int i = 0; i <= 100; ++i) {
      const double t = 0.025 * i;
      guide::SpinTelemetry pt;
      pt.timeSec = t;
      pt.encoderValid = true;
      pt.posRefTurns = 1.26 * std::sin(kOmega * t);
      pt.posTurns = 0.68 * std::sin(kOmega * t - 1.0);
      pt.speedRefRps = 1.26 * kOmega * std::cos(kOmega * t);
      pt.speedRps = 0.68 * kOmega * std::cos(kOmega * t - 1.0);
      pt.currentLimited = (i >= 40);
      vm->appendTelemetry(pt);
    }
    Require(WaitUntil([&] {
              return vm->refSatVisible() &&
                     vm->refPeakText().contains(u"rev"_s) &&
                     vm->refLagText().contains(u"ms"_s);
            }),
            "saturated sine metrics did not populate");
    checkVisible(u"Outer-Cascade-Sine-Saturated-1280"_s);
    view.resize(1080, 694);
    SettleEvents();
    checkRightEdge(u"Outer-Cascade-Sine-Saturated-1080"_s);
    vm->setSpinPhase(guide::SpinPhase::Idle, u"待机"_s);

    // 验证宽窗重设为非默认字体下仍保持正弦与阻抗页无溢出。
    view.resize(1280, 694);
    vm->setOuterView(0);
    vm->setExcitation(2);
    checkVisible(u"Outer-Cascade-Sine-1280"_s);
    vm->setOuterView(2);
    checkVisible(u"Outer-Impedance-1280"_s);
    vm->setOuterView(0);
    vm->setExcitation(0);
  }
  ThemeManager::setGlobalInstance(nullptr);
}

void TestControllerRealProtocols() {
  // 1. fw<5 不支持开环时拒绝启动。
  {
    auto board = std::make_shared<FakeBoardState>();
    board->infoFw = 4;
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    int failCount = 0;
    QList<bool> activeEvents;
    QObject::connect(&ctrl, &guide::SpinController::operationFailed,
                     [&] { ++failCount; });
    QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                     [&](bool a) { activeEvents.append(a); });
    guide::SpinTarget target;
    target.mode = guide::SpinMode::OpenLoop;
    ctrl.startSpin(target,
                   [board] { return std::make_unique<FakeConsole>(board); });
    Require(
        WaitUntil([&] { return activeEvents.size() == 2 && failCount >= 1; }),
        "fw<5 open_loop check did not finish");
    Require(failCount >= 1 && !board->commands.contains(u"start open_loop"_s),
            "controller must refuse start open_loop when fw < 5");
  }

  // 2. 开环正常启停序列。
  {
    auto board = std::make_shared<FakeBoardState>();
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    QList<bool> activeEvents;
    QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                     [&](bool a) { activeEvents.append(a); });
    guide::SpinTarget target;
    target.mode = guide::SpinMode::OpenLoop;
    target.olVoltageV = 1.8;
    target.olSpeedRps = 5.0;
    target.olDir = 1;
    target.durationMode = guide::SpinDurationMode::Continuous;
    ctrl.startSpin(target,
                   [board] { return std::make_unique<FakeConsole>(board); });
    Require(
        WaitUntil([&] { return ctrl.phase() == guide::SpinPhase::Running; }),
        "open-loop run did not enter Running");
    ctrl.stopSpin();
    Require(WaitUntil([&] {
              return ctrl.phase() == guide::SpinPhase::Idle &&
                     activeEvents.size() == 2;
            }),
            "open-loop stop did not return to Idle");
    Require(activeEvents.at(0) && !activeEvents.at(1),
            "activeChanged signals must pair true/false");
    std::lock_guard<std::mutex> lock(board->mutex);
    Require(board->commands.contains(u"ready open_loop"_s) &&
                board->commands.contains(u"start open_loop"_s) &&
                board->commands.contains(u"stop"_s),
            "missing expected open-loop command sequence");
    const bool sentOpenLoopTarget = std::any_of(
        board->commands.cbegin(), board->commands.cend(),
        [](const QString& cmd) { return cmd.startsWith(u"open_loop "_s); });
    Require(sentOpenLoopTarget, "missing open_loop target command");
  }

  // 3. 电流环与外环指令。
  for (auto mode : {guide::SpinMode::Current, guide::SpinMode::Outer}) {
    auto board = std::make_shared<FakeBoardState>();
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    QList<bool> activeEvents;
    int telCount = 0;
    QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                     [&](bool a) { activeEvents.append(a); });
    QObject::connect(&ctrl, &guide::SpinController::telemetryUpdated,
                     [&] { ++telCount; });
    guide::SpinTarget target;
    target.mode = mode;
    target.iqTargetA = 0.6;
    target.outerCmd = guide::SpinOuterCmd::Position;
    target.posMoveTurns = 1.5;
    target.durationMode = guide::SpinDurationMode::Continuous;
    ctrl.startSpin(target,
                   [board] { return std::make_unique<FakeConsole>(board); });
    Require(WaitUntil([&] {
              return ctrl.phase() == guide::SpinPhase::Running && telCount >= 1;
            }),
            "closed-loop run did not enter Running and emit telemetry");
    ctrl.stopSpin();
    Require(WaitUntil([&] { return activeEvents.size() == 2; }),
            "closed-loop run did not stop cleanly");
    std::lock_guard<std::mutex> lock(board->mutex);
    if (mode == guide::SpinMode::Current) {
      Require(board->commands.contains(u"start current"_s) &&
                  std::any_of(
                      board->commands.cbegin(), board->commands.cend(),
                      [](const QString& c) { return c.startsWith(u"iq "_s); }),
              "current mode must issue start current and iq target");
    } else {
      Require(board->commands.contains(u"start position"_s) &&
                  std::any_of(board->commands.cbegin(), board->commands.cend(),
                              [](const QString& c) {
                                return c.startsWith(u"move "_s);
                              }) &&
                  board->commands.contains(u"motion"_s),
              "outer mode must issue start position, move, and motion poll");
    }
  }

  // 4. 运行期与空闲期急停 + 超时转 Uncertain + reprobe 恢复。
  {
    auto board = std::make_shared<FakeBoardState>();
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    QList<bool> activeEvents;
    QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                     [&](bool a) { activeEvents.append(a); });
    guide::SpinTarget target;
    target.mode = guide::SpinMode::Current;
    target.durationMode = guide::SpinDurationMode::Continuous;
    ctrl.startSpin(target,
                   [board] { return std::make_unique<FakeConsole>(board); });
    Require(
        WaitUntil([&] { return ctrl.phase() == guide::SpinPhase::Running; }),
        "run before estop did not start");
    ctrl.emergencyStop();
    Require(WaitUntil([&] {
              return activeEvents.size() == 2 &&
                     ctrl.phase() == guide::SpinPhase::Fault;
            }),
            "active estop must trigger Fault");
    Require(board->emergencyStopCalls == 1,
            "active estop must call Console::emergencyStop");

    // 清除故障后再次测试从空闲期通过 factory 发起独立急停。
    ctrl.clearFault([board] { return std::make_unique<FakeConsole>(board); });
    Require(WaitUntil([&] {
              return activeEvents.size() == 4 &&
                     ctrl.phase() == guide::SpinPhase::Idle;
            }),
            "clearFault must restore Idle");
    ctrl.emergencyStop(
        [board] { return std::make_unique<FakeConsole>(board); });
    Require(WaitUntil([&] {
              return activeEvents.size() == 6 &&
                     ctrl.phase() == guide::SpinPhase::Fault;
            }),
            "idle estop must reach Fault");
    Require(board->emergencyStopCalls == 2,
            "idle estop must call Console::emergencyStop");
  }

  // 5. 运行期间通信异常 -> 尝试急停 -> 锁存 Uncertain -> reprobe 恢复 Idle。
  {
    auto board = std::make_shared<FakeBoardState>();
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    QList<bool> activeEvents;
    QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                     [&](bool a) { activeEvents.append(a); });
    guide::SpinTarget target;
    target.mode = guide::SpinMode::Current;
    target.durationMode = guide::SpinDurationMode::Continuous;
    ctrl.startSpin(target,
                   [board] { return std::make_unique<FakeConsole>(board); });
    Require(
        WaitUntil([&] { return ctrl.phase() == guide::SpinPhase::Running; }),
        "run before timeout injection did not start");
    {
      std::lock_guard<std::mutex> lock(board->mutex);
      board->throwOnNextExchange = true;
      board->throwOnStopConfirm = true;
    }
    Require(WaitUntil([&] {
              return activeEvents.size() == 2 &&
                     ctrl.phase() == guide::SpinPhase::Uncertain;
            }),
            "unconfirmed comms timeout must latch Uncertain");
    {
      std::lock_guard<std::mutex> lock(board->mutex);
      board->throwOnNextExchange = false;
      board->throwOnStopConfirm = false;
      board->state = u"idle"_s;
      board->pwm = 0;
      board->armed = 0;
      board->fault = 0;
    }
    ctrl.reprobe([board] { return std::make_unique<FakeConsole>(board); });
    Require(WaitUntil([&] {
              return activeEvents.size() == 4 &&
                     ctrl.phase() == guide::SpinPhase::Idle;
            }),
            "reprobe on healthy idle board must restore Idle");
  }

  // 6. 停机态 RAM 写入白名单校验、优先级排序与运行期拒绝。
  {
    auto board = std::make_shared<FakeBoardState>();
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    auto factory = [board] { return std::make_unique<FakeConsole>(board); };

    // 越权键 pwm_hz 必须被立即拒绝。
    int failCount = 0;
    int writtenCount = 0;
    QList<bool> activeEvents;
    QObject::connect(&ctrl, &guide::SpinController::operationFailed,
                     [&] { ++failCount; });
    QObject::connect(&ctrl, &guide::SpinController::parametersWritten,
                     [&] { ++writtenCount; });
    QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                     [&](bool a) { activeEvents.append(a); });
    ctrl.writeParameters(factory, {{u"pwm_hz"_s, 20000.0}});
    Require(
        failCount == 1 && board->commands.isEmpty(),
        "non-whitelist key pwm_hz must be rejected without sending commands");

    // 合法白名单键：提高 trip_current_a 必须先于提高
    // current_limit_a，且写后逐键 get 读回。
    ctrl.writeParameters(factory, {{u"current_limit_a"_s, 2.5},
                                   {u"trip_current_a"_s, 4.0},
                                   {u"position_kp"_s, 1.25}});
    Require(WaitUntil(
                [&] { return activeEvents.size() == 2 && writtenCount == 1; }),
            "idle parameter write must complete and emit parametersWritten");
    const int setTripIdx = board->commands.indexOf(u"set trip_current_a 4"_s);
    const int setLimIdx = board->commands.indexOf(u"set current_limit_a 2.5"_s);
    Require(setTripIdx >= 0 && setLimIdx > setTripIdx &&
                board->commands.contains(u"get position_kp"_s),
            "trip_current_a increase must precede current_limit_a increase and "
            "read back via get");
  }
}

void TestLostStartReplyKeepsOutputUncertain() {
  for (const auto mode : {guide::SpinMode::OpenLoop, guide::SpinMode::Current,
                          guide::SpinMode::Outer}) {
    auto board = std::make_shared<FakeBoardState>();
    board->loseStartReply = true;
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    QList<bool> activeEvents;
    QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                     [&](bool active) { activeEvents.append(active); });
    guide::SpinTarget target;
    target.mode = mode;
    ctrl.startSpin(target,
                   [board] { return std::make_unique<FakeConsole>(board); });
    Require(WaitUntil([&] { return activeEvents.size() == 2; }),
            "lost start reply must finish the worker");
    Require(
        ctrl.phase() == guide::SpinPhase::Uncertain &&
            board->emergencyStopCalls == 1,
        "executed start with lost reply must attempt estop and stay uncertain");
    const int commandsBeforeWrite = board->commands.size();
    int rejectedWrites = 0;
    QObject::connect(&ctrl, &guide::SpinController::operationFailed,
                     [&] { ++rejectedWrites; });
    ctrl.writeParameters(
        [board] { return std::make_unique<FakeConsole>(board); },
        {{u"position_kp"_s, 1.25}});
    Require(
        rejectedWrites == 1 && board->commands.size() == commandsBeforeWrite,
        "uncertain output must reject RAM writes before opening a connection");
  }
}

void TestCascadeMotionPreflight() {
  using Cmd = guide::SpinOuterCmd;
  struct Scenario {
    Cmd command;
    double positionGain;
    double moveCap;
    double speed;
    QString reason;
  };
  const Scenario scenarios[]{
      {Cmd::Position, 0, 1, 0.5, u"cascade_position_kp"_s},
      {Cmd::Position, 4, 0, 0.5, u"trajectory_velocity_turns_s"_s},
      {Cmd::Position, 4, 2, 0.5, u"trajectory_velocity_turns_s"_s},
      {Cmd::Position, 4, 3, 0.5, u"trajectory_velocity_turns_s"_s},
      {Cmd::Position, 4, 1, 0.5, {}},
      {Cmd::Velocity, 0, 0, 2.0, u"velocity_target"_s},
      {Cmd::Velocity, 0, 0, -3.0, u"velocity_target"_s},
      {Cmd::Velocity, 0, 0, 1.5, {}},
  };
  for (const auto& scenario : scenarios) {
    auto board = std::make_shared<FakeBoardState>();
    board->isCan = false;
    board->outerLoopMode = 1;
    board->ram[u"cascade_position_kp"_s] = scenario.positionGain;
    board->ram[u"trajectory_velocity_turns_s"_s] = scenario.moveCap;
    board->ram[u"velocity_limit_turns_s"_s] = 2.0;
    guide::SpinController controller;
    controller.setSimulatedMode(false, true);
    QString failure;
    QObject::connect(&controller, &guide::SpinController::operationFailed,
                     [&](const QString& message) { failure = message; });
    guide::SpinTarget target;
    target.mode = guide::SpinMode::Outer;
    target.outerCmd = scenario.command;
    target.velSpeedRps = scenario.speed;
    // 预检须使用本连接的硬阈值，并以实际的串联控制器发送已验证给定。
    target.parameters.insert(u"velocity_limit_turns_s"_s, 0.5);
    target.durationMode = guide::SpinDurationMode::Continuous;
    controller.startSpin(
        target, [board] { return std::make_unique<FakeConsole>(board); });
    if (!scenario.reason.isEmpty()) {
      Require(WaitUntil([&] { return !failure.isEmpty(); }) &&
                  failure.contains(scenario.reason),
              "invalid cascade motion must be refused before arming");
      std::lock_guard<std::mutex> lock(board->mutex);
      Require(board->commands.contains(u"get velocity_limit_turns_s"_s) &&
                  !board->commands.contains(u"start position"_s),
              "live hard limit check must precede start");
    } else {
      Require(WaitUntil([&] {
                return controller.phase() == guide::SpinPhase::Running;
              }),
              "valid cascade target must start");
      controller.stopSpin();
      Require(WaitUntil(
                  [&] { return controller.phase() == guide::SpinPhase::Idle; }),
              "cascade trial must return to Idle");
      std::lock_guard<std::mutex> lock(board->mutex);
      if (scenario.command == Cmd::Velocity) {
        Require(
            !board->commands.contains(u"get cascade_position_kp"_s) &&
                !board->commands.contains(
                    u"get trajectory_velocity_turns_s"_s) &&
                board->commands.contains(u"velocity 1.5"_s),
            "valid direct velocity uses only its own target and hard limit");
      } else {
        Require(
            board->commands.contains(u"get trajectory_velocity_turns_s"_s) &&
                board->commands.contains(u"start position"_s),
            "valid position checks the live move cap before arming");
      }
    }
  }
}

void TestStopDuringPreflight() {
  for (bool emergency : {false, true}) {
    auto board = std::make_shared<FakeBoardState>();
    board->blockReady = true;
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    QList<bool> activeEvents;
    QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                     [&](bool active) { activeEvents.append(active); });
    guide::SpinTarget target;
    target.durationMode = guide::SpinDurationMode::Continuous;
    ctrl.startSpin(target,
                   [board] { return std::make_unique<FakeConsole>(board); });
    Require(
        WaitUntil([&] { return board->blockedCommandEntered.available() > 0; }),
        "preflight must reach the blocked readiness reply");
    if (emergency)
      ctrl.emergencyStop();
    else
      ctrl.stopSpin();
    board->blockedCommandResume.release();
    Require(WaitUntil([&] { return activeEvents.size() == 2; }),
            "cancelled preflight must finish without running");
    Require(std::none_of(
                board->commands.cbegin(), board->commands.cend(),
                [](const QString& c) { return c.startsWith(u"start "_s); }),
            "stop during preflight must prevent any start command");
    Require(ctrl.phase() ==
                (emergency ? guide::SpinPhase::Fault : guide::SpinPhase::Idle),
            "cancelled preflight must preserve the requested stop kind");
    Require(board->emergencyStopCalls == (emergency ? 1 : 0),
            "preflight estop must execute without starting the motor");
  }
}

void TestStoppedFaultAndSlowRamp() {
  for (bool fault : {true, false}) {
    auto board = std::make_shared<FakeBoardState>();
    board->faultOnStop = fault;
    board->stopDelayMs = fault ? 0 : 1800;
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    QList<bool> activeEvents;
    QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                     [&](bool active) { activeEvents.append(active); });
    guide::SpinTarget target;
    target.iqTargetA = 2.0;
    target.durationMode = guide::SpinDurationMode::Continuous;
    ctrl.startSpin(target,
                   [board] { return std::make_unique<FakeConsole>(board); });
    Require(
        WaitUntil([&] { return ctrl.phase() == guide::SpinPhase::Running; }),
        "stop regression must start running");
    ctrl.stopSpin();
    Require(WaitUntil([&] { return activeEvents.size() == 2; }),
            "stop regression must finish");
    Require(ctrl.phase() ==
                (fault ? guide::SpinPhase::Fault : guide::SpinPhase::Idle),
            "normal stop must retain faults and allow the configured ramp");
    Require(board->emergencyStopCalls == 0,
            "a confirmed fault or valid slow ramp must not trigger estop");
  }
}

void TestRejectedStopReportsConfirmedFault() {
  struct StopCase {
    bool faulted;
    bool missedFirstReadback;
    bool failEmergencyStop;
  };
  for (const auto scenario :
       {StopCase{true, false, false}, StopCase{true, true, false},
        StopCase{true, true, true}, StopCase{false, true, true}}) {
    auto board = std::make_shared<FakeBoardState>();
    board->isCan = false;
    board->faultOnStop = scenario.faulted;
    board->rejectStop = true;
    board->omitFirstStopReadback = scenario.missedFirstReadback;
    board->failEmergencyStop = scenario.failEmergencyStop;
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    QString failure;
    QObject::connect(&ctrl, &guide::SpinController::operationFailed,
                     [&](const QString& message) { failure = message; });
    guide::SpinTarget target;
    target.durationMode = guide::SpinDurationMode::Continuous;
    ctrl.startSpin(target,
                   [board] { return std::make_unique<FakeConsole>(board); });
    Require(WaitUntil([&] {
              std::lock_guard<std::mutex> lock(board->mutex);
              return board->streamEnabled;
            }),
            "rejected stop regression must start UART stream");
    ctrl.stopSpin();
    Require(WaitUntil([&] { return !ctrl.isBusy() && !failure.isEmpty(); }),
            "rejected stop regression must finish");
    if (scenario.faulted) {
      Require(ctrl.phase() == guide::SpinPhase::Fault &&
                  failure.contains(u"fault=2，board_fault=0"_s),
              "rejected stop must report the original confirmed fault");
    } else {
      Require(ctrl.phase() == guide::SpinPhase::Uncertain,
              "rejected stop without output-off proof must stay uncertain");
    }
    Require(board->emergencyStopCalls == (scenario.missedFirstReadback ? 1 : 0),
            "rejected stop must attempt estop only without a confirmed fault");
  }
}

void TestCancelWhileWaitingForStartReply() {
  for (const auto mode : {guide::SpinMode::OpenLoop, guide::SpinMode::Current,
                          guide::SpinMode::Outer}) {
    for (bool emergency : {false, true}) {
      auto board = std::make_shared<FakeBoardState>();
      board->blockStart = true;
      guide::SpinController ctrl;
      ctrl.setSimulatedMode(false, true);
      QList<bool> activeEvents;
      QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                       [&](bool active) { activeEvents.append(active); });
      guide::SpinTarget target;
      target.mode = mode;
      target.durationMode = guide::SpinDurationMode::Continuous;
      ctrl.startSpin(target,
                     [board] { return std::make_unique<FakeConsole>(board); });
      Require(WaitUntil(
                  [&] { return board->blockedCommandEntered.available() > 0; }),
              "start cancellation must reach the blocked reply");
      if (emergency)
        ctrl.emergencyStop();
      else
        ctrl.stopSpin();
      board->blockedCommandResume.release();
      Require(WaitUntil([&] { return activeEvents.size() == 2; }),
              "cancelled start must finish after its reply");
      Require(std::none_of(board->commands.cbegin(), board->commands.cend(),
                           [](const QString& command) {
                             return command.startsWith(u"iq "_s) ||
                                    command.startsWith(u"open_loop "_s) ||
                                    command.startsWith(u"move "_s) ||
                                    command.startsWith(u"velocity "_s);
                           }),
              "cancellation during start must skip the initial motion target");
      Require(ctrl.phase() == (emergency ? guide::SpinPhase::Fault
                                         : guide::SpinPhase::Idle),
              "cancelled start must still confirm the requested stop");
    }
  }
}

void TestPartialParameterWriteReadback() {
  auto board = std::make_shared<FakeBoardState>();
  board->rejectedParameter = u"trajectory_velocity_turns_s"_s;
  guide::SpinController ctrl;
  ctrl.setSimulatedMode(false, true);
  QList<bool> activeEvents;
  QJsonObject loaded;
  int failures = 0;
  QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                   [&](bool active) { activeEvents.append(active); });
  QObject::connect(&ctrl, &guide::SpinController::parametersLoaded,
                   [&](const QJsonObject& values) { loaded = values; });
  QObject::connect(&ctrl, &guide::SpinController::operationFailed,
                   [&] { ++failures; });
  ctrl.writeParameters(
      [board] { return std::make_unique<FakeConsole>(board); },
      {{u"position_kp"_s, 1.0}, {u"trajectory_velocity_turns_s"_s, 30.0}});
  Require(WaitUntil([&] { return activeEvents.size() == 2; }),
          "partially rejected parameter batch must finish");
  Require(failures == 1 && loaded.value(u"position_kp"_s).toDouble() == 1.0 &&
              !loaded.contains(u"trajectory_velocity_turns_s"_s),
          "failed batch must publish the parameters already confirmed in RAM");
}

void TestEmergencyDuringStopRamp() {
  auto board = std::make_shared<FakeBoardState>();
  board->stopDelayMs = 30000;
  board->ram[u"stop_ramp_a_s"_s] = 0.1;
  guide::SpinController ctrl;
  ctrl.setSimulatedMode(false, true);
  QList<bool> activeEvents;
  QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                   [&](bool active) { activeEvents.append(active); });
  guide::SpinTarget target;
  target.durationMode = guide::SpinDurationMode::Continuous;
  ctrl.startSpin(target,
                 [board] { return std::make_unique<FakeConsole>(board); });
  Require(WaitUntil([&] { return ctrl.phase() == guide::SpinPhase::Running; }),
          "ramp estop regression must start running");
  ctrl.stopSpin();
  Require(WaitUntil([&] {
            std::lock_guard<std::mutex> lock(board->mutex);
            return board->stopClock.isValid();
          }),
          "ramp estop regression must reach the pending stop");
  ctrl.emergencyStop();
  Require(WaitUntil([&] { return activeEvents.size() == 2; }, 1000) &&
              ctrl.phase() == guide::SpinPhase::Fault &&
              board->emergencyStopCalls == 1,
          "estop must interrupt a long normal-stop ramp and confirm shutdown");
}

void TestFaultClearBoundary() {
  auto board = std::make_shared<FakeBoardState>();
  board->state = "fault";
  board->fault = 8;
  guide::SpinController ctrl;
  ctrl.setSimulatedMode(false, true);
  int finished = 0, cleared = 0, failed = 0;
  QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                   [&](bool active) {
                     if (!active) ++finished;
                   });
  QObject::connect(&ctrl, &guide::SpinController::faultCleared,
                   [&] { ++cleared; });
  QObject::connect(&ctrl, &guide::SpinController::operationFailed,
                   [&] { ++failed; });
  auto invoke = [&](const QString& uid) {
    const int previous = finished;
    ctrl.clearFault([board] { return std::make_unique<FakeConsole>(board); },
                    uid);
    Require(WaitUntil([&] { return finished > previous; }),
            "clear must return ownership");
  };
  invoke("another-board");
  Require(failed == 1 && !board->commands.contains("clear"),
          "different board must not receive clear");
  board->armed = 1;
  invoke({});
  Require(failed == 2 && !board->commands.contains("clear"),
          "armed bridge must not receive clear");
  board->armed = 0;
  board->boardFault = 5;
  invoke({});
  Require(failed == 3 && cleared == 0 && board->commands.count("clear") == 1,
          "clear acknowledgment alone does not clear a persistent board fault");
  board->boardFault = 0;
  board->fault = 8;
  board->state = "fault";
  board->commands.clear();
  invoke({});
  Require(cleared == 1 &&
              board->commands == QStringList{"status", "clear", "status"},
          "clear confirms idle and never restarts");
}

void TestSimulatedVelocityReference() {
  for (const double moveLimit : {0.5, 0.0}) {
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(true, true);
    guide::SpinTarget target;
    target.mode = guide::SpinMode::Outer;
    target.outerCmd = guide::SpinOuterCmd::Velocity;
    target.velSpeedRps = 0.6;
    target.velDir = moveLimit > 0 ? 1 : -1;
    target.parameters = {{u"trajectory_velocity_turns_s"_s, moveLimit},
                         {u"trajectory_accel_turns_s2"_s, 1.0},
                         {u"velocity_limit_turns_s"_s, 3.0}};
    bool ramped = false;
    bool reached = false;
    QObject::connect(&ctrl, &guide::SpinController::telemetryUpdated,
                     [&](const guide::SpinTelemetry& sample) {
                       const double speed = target.velDir * sample.speedRefRps;
                       ramped |= speed > 0 && speed < 0.59;
                       reached |= std::abs(speed - 0.6) < 1e-6;
                     });
    ctrl.startSpin(target);
    Require(WaitUntil([&] { return reached; }) && ramped,
            "velocity must ramp to its own target independently of the move "
            "speed limit");
  }
}

void TestSimulatedCascadeMotionPreflight() {
  guide::SpinController controller;
  controller.setSimulatedMode(true, true);
  guide::SpinTarget target;
  target.mode = guide::SpinMode::Outer;
  target.durationMode = guide::SpinDurationMode::Continuous;
  target.parameters = {{u"outer_loop_mode"_s, 1},
                       {u"pll_filter_hz"_s, 400},
                       {u"cascade_position_kp"_s, 4.0},
                       {u"velocity_kp"_s, 0.02},
                       {u"velocity_limit_turns_s"_s, 2.0},
                       {u"trajectory_velocity_turns_s"_s, 2.0}};
  controller.setSimulatedParameters(target.parameters);
  QString failure;
  QObject::connect(&controller, &guide::SpinController::operationFailed,
                   [&](const QString& message) { failure = message; });
  controller.startSpin(target);
  Require(controller.phase() == guide::SpinPhase::Idle &&
              failure.contains(u"trajectory_velocity_turns_s"_s),
          "simulation refuses a cascade move using the hard limit as its cap");

  target.outerCmd = guide::SpinOuterCmd::Velocity;
  target.velSpeedRps = 2.0;
  controller.startSpin(target);
  Require(controller.phase() == guide::SpinPhase::Idle &&
              failure.contains(u"velocity_target"_s),
          "simulation refuses a cascade velocity at the hard limit");

  target.velSpeedRps = 1.0;
  controller.startSpin(target);
  Require(controller.phase() == guide::SpinPhase::Running,
          "simulation accepts the valid velocity despite the invalid move cap");
  double reference = 0.0;
  QObject::connect(&controller, &guide::SpinController::telemetryUpdated,
                   [&](const guide::SpinTelemetry& sample) {
                     reference = sample.speedRefRps;
                   });
  target.velSpeedRps = 3.0;
  failure.clear();
  controller.updateTarget(target);
  Require(failure.contains(u"velocity_target"_s) &&
              WaitUntil([&] { return reference == 1.0; }),
          "simulation keeps the valid reference after rejecting an update");
  controller.stopSpin();
  Require(
      WaitUntil([&] { return controller.phase() == guide::SpinPhase::Idle; }),
      "simulation stops the cascade velocity trial");
}

void TestSimulatedRunAndRunningWriteLock() {
  guide::SpinController ctrl;
  ctrl.setSimulatedMode(true, true);
  QList<bool> activeEvents;
  int telCount = 0;
  int failCount = 0;
  QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                   [&](bool a) { activeEvents.append(a); });
  QObject::connect(&ctrl, &guide::SpinController::telemetryUpdated,
                   [&] { ++telCount; });
  QObject::connect(&ctrl, &guide::SpinController::operationFailed,
                   [&] { ++failCount; });

  guide::SpinTarget target;
  target.mode = guide::SpinMode::Current;
  target.iqTargetA = 0.5;
  target.durationMode = guide::SpinDurationMode::Continuous;
  ctrl.startSpin(target);
  Require(ctrl.phase() == guide::SpinPhase::Running &&
              activeEvents.size() == 1 && activeEvents.at(0),
          "simulated run must enter Running and emit activeChanged(true)");
  Require(WaitUntil([&] { return telCount >= 2; }),
          "simulated run must emit periodic telemetry samples");

  ctrl.writeParameters({}, {{u"position_kp"_s, 1.5}});
  Require(failCount == 1, "writeParameters must reject while Running");

  ctrl.stopSpin();
  Require(ctrl.phase() == guide::SpinPhase::Stopping,
          "simulated closed-loop stop must enter Stopping ramp");
  ctrl.writeParameters({}, {{u"position_kp"_s, 1.5}});
  Require(failCount == 2, "writeParameters must reject while Stopping");

  Require(WaitUntil([&] {
            return ctrl.phase() == guide::SpinPhase::Idle &&
                   activeEvents.size() == 2;
          }),
          "simulated stop must settle to Idle and emit activeChanged(false)");
  Require(!activeEvents.at(1),
          "simulated finish must emit activeChanged(false)");
}

void TestSaveToFlashBoundary() {
  // 1. 模拟链路在停机空闲时保存。
  {
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(true, true);
    int saved = 0;
    QObject::connect(&ctrl, &guide::SpinController::flashSaved,
                     [&] { ++saved; });
    ctrl.saveToFlash({});
    Require(saved == 1, "simulated saveToFlash must emit flashSaved");
  }

  // 2. 实机协议边界：校验连接身份、停机空闲、拒写拒绝与成功顺序。
  auto board = std::make_shared<FakeBoardState>();
  guide::SpinController ctrl;
  ctrl.setSimulatedMode(false, true);
  int finished = 0, saved = 0, failed = 0;
  QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                   [&](bool active) {
                     if (!active) ++finished;
                   });
  QObject::connect(&ctrl, &guide::SpinController::flashSaved, [&] { ++saved; });
  QObject::connect(&ctrl, &guide::SpinController::operationFailed,
                   [&] { ++failed; });
  auto invoke = [&](const QString& uid) {
    const int previous = finished;
    ctrl.saveToFlash([board] { return std::make_unique<FakeConsole>(board); },
                     uid);
    Require(WaitUntil([&] { return finished > previous; }),
            "saveToFlash worker must finish");
  };

  board->armed = 1;
  invoke({});
  Require(failed == 1 && !board->commands.contains(u"save"_s),
          "armed bridge must not receive save");

  board->armed = 0;
  board->commands.clear();
  invoke(u"OTHER-BOARD"_s);
  Require(failed == 2 && !board->commands.contains(u"save"_s),
          "wrong board UID must not receive save");

  board->rejectSave = true;
  board->commands.clear();
  invoke({});
  Require(failed == 3 && saved == 0 && board->commands.count(u"save"_s) == 1,
          "rejected save must emit operationFailed");

  board->rejectSave = false;
  board->commands.clear();
  invoke({});
  Require(saved == 1 && board->commands ==
                            QStringList{u"status"_s, u"save"_s, u"status"_s},
          "successful saveToFlash checks status before and after save");
}

QByteArray EncodeTestStreamFrame(const StreamSample& sample) {
  char buf[STREAM_LINE_SIZE + 1];
  const size_t n = StreamWire_Encode(&sample, buf);
  Require(n == STREAM_LINE_SIZE, "StreamWire_Encode failed in test");
  return QByteArray(buf, static_cast<qsizetype>(n));
}

void TestUartStreamSpin() {
  // 1. 串口支持精简推流时开启 stream on 200，不再发 status/motion 轮询并按 tick
  // 展开时间。
  {
    auto board = std::make_shared<FakeBoardState>();
    board->isCan = false;
    board->outerLoopMode = 1;
    board->ram.insert(u"cascade_position_kp"_s, 4.0);
    board->ram.insert(u"trajectory_velocity_turns_s"_s, 2.0);
    for (int i = 0; i < 3; ++i) {
      StreamSample s{};
      s.tick = 1000000U + static_cast<std::uint32_t>(i) * 850000U;
      s.state = 3U;
      s.flags = STREAM_FLAG_PWM | STREAM_FLAG_FRESH |
                STREAM_FLAG_ENCODER_VALID | STREAM_FLAG_OUTER_CASCADE |
                STREAM_FLAG_REFERENCE_VALID | STREAM_FLAG_POSITION_VALID;
      s.position_whole = 1;
      s.position_turn = 0.25f;
      s.velocity = 4.0f;
      s.reference_velocity = 4.2f;
      s.position_error = -0.05f;
      s.iq = 0.55f;
      s.iq_ref = 0.60f;
      s.id = 0.01f;
      s.vq = 1.8f;
      s.seq = static_cast<std::uint16_t>(i);
      board->queuedStreamLines.append(EncodeTestStreamFrame(s));
    }

    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    QList<bool> activeEvents;
    QList<guide::SpinTelemetry> samples;
    QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                     [&](bool active) { activeEvents.append(active); });
    QObject::connect(
        &ctrl, &guide::SpinController::telemetryUpdated,
        [&](const guide::SpinTelemetry& tel) { samples.append(tel); });

    guide::SpinTarget target;
    target.mode = guide::SpinMode::Outer;
    target.outerCmd = guide::SpinOuterCmd::Position;
    target.posMoveTurns = 1.0;
    target.durationMode = guide::SpinDurationMode::Continuous;
    target.parameters = {{u"velocity_limit_turns_s"_s, 20.0},
                         {u"cascade_position_kp"_s, 4.0},
                         {u"trajectory_velocity_turns_s"_s, 2.0},
                         {u"torque_constant_nm_per_a"_s, 0.1},
                         {u"bus_voltage_v"_s, 12.4}};
    ctrl.startSpin(target,
                   [board] { return std::make_unique<FakeConsole>(board); });
    Require(WaitUntil([&] {
              return ctrl.phase() == guide::SpinPhase::Running &&
                     samples.size() >= 3;
            }),
            "streamed outer run did not emit 3 samples");

    Require(samples[0].sampleRateHz == 200 &&
                std::abs((samples[1].timeSec - samples[0].timeSec) - 0.005) <
                    1e-6 &&
                std::abs((samples[2].timeSec - samples[1].timeSec) - 0.005) <
                    1e-6 &&
                std::abs(samples[2].iqA - 0.55) < 1e-4 &&
                std::abs(samples[2].speedRefRps - 4.2) < 1e-4 &&
                std::abs(samples[2].posRefTurns - 1.30) < 1e-4,
            "stream telemetry tick timeline or values mismatch");

    ctrl.stopSpin();
    Require(WaitUntil([&] {
              return activeEvents.size() == 2 &&
                     ctrl.phase() == guide::SpinPhase::Idle;
            }),
            "streamed run did not settle cleanly");
    std::lock_guard<std::mutex> lock(board->mutex);
    Require(board->commands.contains(u"stream on 200"_s) &&
                board->commands.contains(u"stream off"_s) &&
                !board->streamEnabled &&
                !board->commands.contains(u"motion"_s) &&
                board->commands.count(u"status"_s) <= 2,
            "streamed run must disable polling and close stream on stop");
  }

  // 2. 推流帧报告故障时须立即切入 Fault 并尽力发 stream off。
  {
    auto board = std::make_shared<FakeBoardState>();
    board->isCan = false;
    StreamSample faultFrame{};
    faultFrame.tick = 2000000U;
    faultFrame.state = STREAM_STATE_FAULT;
    faultFrame.fault = 4U;
    faultFrame.board_fault = 0U;
    faultFrame.flags = STREAM_FLAG_FRESH | STREAM_FLAG_ENCODER_VALID;
    board->queuedStreamLines.append(EncodeTestStreamFrame(faultFrame));

    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    guide::SpinTarget target;
    target.mode = guide::SpinMode::Current;
    target.iqTargetA = 0.4;
    target.durationMode = guide::SpinDurationMode::Continuous;
    ctrl.startSpin(target,
                   [board] { return std::make_unique<FakeConsole>(board); });
    Require(WaitUntil([&] {
              return ctrl.phase() == guide::SpinPhase::Fault && !ctrl.isBusy();
            }),
            "stream fault frame did not abort run into Fault phase");
    std::lock_guard<std::mutex> lock(board->mutex);
    Require(board->commands.contains(u"stream off"_s) &&
                !board->streamEnabled && !board->commands.contains(u"stop"_s),
            "stream fault exit must turn stream off without ramp stop");
  }

  // 3. 视图模型在 200 Hz 节流刷新与停机冲刷后应展示末点并显示串口推流徽标。
  {
    GuideSpinViewModel vm;
    vm.setPageActive(true);
    vm.setConnectionState(true, false, false, false, u"串口 TEST"_s);
    auto* wavePlot = vm.scopePlot();
    Require(wavePlot != nullptr, "missing scope controller");

    vm.setSpinPhase(guide::SpinPhase::Running);
    for (int i = 0; i < 5; ++i) {
      guide::SpinTelemetry tel;
      tel.sampleRateHz = 200;
      tel.timeSec = 0.005 * (i + 1);
      tel.elapsedSec = tel.timeSec;
      tel.iqA = i == 4 ? 1.8 : 0.2;
      tel.iqRefA = 0.5;
      tel.speedRps = i == 4 ? 15.0 : 1.0;
      tel.posTurns = i == 4 ? 4.5 : 0.1;
      tel.encoderValid = true;
      tel.pwmEnabled = true;
      tel.axisState = u"current"_s;
      vm.appendTelemetry(tel);
    }
    vm.setSpinPhase(guide::SpinPhase::Idle);
    Require(vm.scopeSampleText() == u"30 s · 200 Hz 串口推流"_s,
            "scope sample label must reflect 200 Hz uart stream");
    const auto axes = wavePlot->rangeAxes();
    const bool flushed =
        std::any_of(axes.cbegin(), axes.cend(), [](const auto& ax) {
          return ax.label.contains(u"(rev/s)"_s) && ax.maximum >= 14.5;
        });
    Require(flushed, "throttled panel must flush tail stream point on stop");

    guide::SpinTelemetry fault;
    fault.timeSec = 0.030;
    fault.sampleRateHz = 200;
    fault.axisState = u"fault"_s;
    vm.appendTelemetry(fault);
    Require(vm.protectMetaText() == u"保护 故障"_s,
            "lowercase wire fault must mark protection faulty");
  }

  // 4. 支持自定义初始推流频率（例如 500
  // Hz）并在运行中在线调整频率而不重发运动指令。
  {
    auto board = std::make_shared<FakeBoardState>();
    board->isCan = false;
    StreamSample s0{};
    s0.tick = 1000000U;
    s0.state = 2U;
    s0.flags = STREAM_FLAG_PWM | STREAM_FLAG_FRESH | STREAM_FLAG_ENCODER_VALID;
    s0.iq = 0.4f;
    s0.iq_ref = 0.4f;
    s0.velocity = 1.0f;
    s0.seq = 0U;
    board->queuedStreamLines.append(EncodeTestStreamFrame(s0));

    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    QList<guide::SpinTelemetry> samples;
    QObject::connect(
        &ctrl, &guide::SpinController::telemetryUpdated,
        [&](const guide::SpinTelemetry& tel) { samples.append(tel); });

    guide::SpinTarget target;
    target.mode = guide::SpinMode::Current;
    target.iqTargetA = 0.4;
    target.streamRateHz = 500;
    target.durationMode = guide::SpinDurationMode::Continuous;
    ctrl.startSpin(target,
                   [board] { return std::make_unique<FakeConsole>(board); });
    Require(WaitUntil([&] {
              return ctrl.phase() == guide::SpinPhase::Running &&
                     !samples.isEmpty();
            }),
            "custom 500 Hz stream spin did not emit initial sample");
    Require(samples.first().sampleRateHz == 500 && samples.first().uartStream,
            "custom stream rate sample must report 500 Hz uartStream");

    int iqCountBefore = 0;
    {
      std::lock_guard<std::mutex> lock(board->mutex);
      Require(board->commands.contains(u"stream on 500"_s) &&
                  board->streamHz == 500,
              "initial stream command must request 500 Hz");
      for (const auto& cmd : std::as_const(board->commands)) {
        if (cmd.startsWith(u"iq "_s)) ++iqCountBefore;
      }
    }

    ctrl.setStreamRateHz(50);
    Require(WaitUntil([&] {
              std::lock_guard<std::mutex> lock(board->mutex);
              return board->commands.contains(u"stream on 50"_s);
            }),
            "live setStreamRateHz(50) did not issue stream on 50");

    {
      std::lock_guard<std::mutex> lock(board->mutex);
      int iqCountAfter = 0;
      for (const auto& cmd : std::as_const(board->commands)) {
        if (cmd.startsWith(u"iq "_s)) ++iqCountAfter;
      }
      Require(iqCountAfter == iqCountBefore && board->streamHz == 50,
              "live stream rate update must not re-send motion command");
      StreamSample s1 = s0;
      s1.tick += 3400000U;
      s1.seq = 1U;
      board->queuedStreamLines.append(EncodeTestStreamFrame(s1));
    }
    Require(WaitUntil([&] {
              return samples.size() >= 2 && samples.last().sampleRateHz == 50;
            }),
            "stream callback did not adopt updated 50 Hz rate");

    ctrl.stopSpin();
    Require(WaitUntil([&] { return ctrl.phase() == guide::SpinPhase::Idle; }),
            "custom stream rate spin did not settle cleanly");
  }

  // 5. 视图模型校验频率夹紧、链路/协议禁用门控、50 Hz 推流显示与 500 Hz@30s
  // 容量。
  {
    GuideSpinViewModel vm;
    vm.setPageActive(true);
    vm.setConnectionState(true, false, false, false, u"串口 TEST"_s);
    vm.setStreamRateHz(0);
    Require(vm.streamRateHz() == 1,
            "stream rate must clamp lower bound to 1 Hz");
    vm.setStreamRateHz(999);
    Require(vm.streamRateHz() == 500,
            "stream rate must clamp upper bound to 500 Hz");
    vm.setStreamRateHz(50);
    Require(vm.canEditStreamRate() &&
                vm.scopeSampleText() == u"30 s · 50 Hz 串口推流"_s,
            "idle serial scope label must follow configured 50 Hz rate");

    // 即使低于 200 Hz（50 Hz），串口推流反馈条也应识别为 stream
    // 而不是问答模式。
    vm.setMode(2);
    vm.setOuterView(2);
    guide::SpinTelemetry impStream;
    impStream.timeSec = 0.02;
    impStream.sampleRateHz = 50;
    impStream.uartStream = true;
    impStream.isImpedance = true;
    impStream.axisState = u"impedance"_s;
    vm.appendTelemetry(impStream);
    Require(vm.impFbTransport() == u"921600 · stream 50Hz"_s,
            "impedance feedback bar must report 50 Hz uart stream");

    // 500 Hz 连续 30 s（15,001 点）不应被旧的 7,200 点上限截断。
    vm.setSpinPhase(guide::SpinPhase::Running);
    for (int i = 0; i <= 15000; ++i) {
      guide::SpinTelemetry pt;
      pt.timeSec = i * 0.002;
      pt.elapsedSec = pt.timeSec;
      pt.sampleRateHz = 500;
      pt.uartStream = true;
      pt.axisState = u"current"_s;
      vm.appendTelemetry(pt);
    }
    vm.setSpinPhase(guide::SpinPhase::Idle);
    auto* wavePlot = vm.scopePlot();
    Require(wavePlot != nullptr && !wavePlot->channels().isEmpty(),
            "missing scope controller channels for 500 Hz test");
    const WavePlotChannel* ch = &wavePlot->channels().constFirst();
    const QPointF firstPt = CurveSample(ch, 0);
    const int nPts = CurvePointCount(ch);
    Require(nPts == 15001 && std::abs(firstPt.x() - 0.0) < 1e-6,
            "30s 500Hz window must retain all 15001 samples without 7200 cap");

    // fw < 5、CAN 与演练模式下禁止修改串口推流频率。
    vm.setDeviceReadback(
        {{u"ok"_s, true}, {u"fw"_s, 4}, {u"board_uid"_s, u"U4"_s}},
        {{u"ok"_s, true}, {u"state"_s, u"idle"_s}}, {});
    Require(!vm.canEditStreamRate(),
            "fw < 5 firmware must disable serial telemetry rate control");
    vm.setConnectionState(true, false, false, false, u"CAN #1"_s);
    Require(!vm.canEditStreamRate(),
            "CAN transport must disable serial telemetry rate control");
    vm.setConnectionState(true, true, false, false, u"模拟"_s);
    Require(!vm.canEditStreamRate(),
            "simulation mode must disable serial telemetry rate control");
  }
}

void TestTelemetryRedrawFollowsVisibility() {
  ThemeManager theme;
  ThemeManager::setGlobalInstance(&theme);
  GuideSpinViewModel vm;
  {
    QQuickView view;
    view.setResizeMode(QQuickView::SizeRootObjectToView);
    view.setInitialProperties({{u"viewModel"_s, QVariant::fromValue(&vm)}});
    view.loadFromModule(u"PhaseChord"_s, u"GuideSpinView"_s);
    Require(view.status() == QQuickView::Ready,
            "GuideSpinView QML failed to load for visibility test");
    view.resize(1100, 760);
    view.show();
    SettleEvents();

    auto* plot = vm.scopePlot();
    Require(plot != nullptr, "missing spin waveform");
    vm.setSpinPhase(guide::SpinPhase::Running);
    guide::SpinTelemetry sample;
    sample.timeSec = 31.0;
    sample.sampleRateHz = 200;
    const auto initial = plot->visibleTimeRange();
    vm.appendTelemetry(sample);
    Require(plot->visibleTimeRange() == initial,
            "sample delivery must leave rendering to the event loop");
    Require(WaitUntil([&] { return plot->visibleTimeRange().second == 31.0; }),
            "a visible run must display the newest sample");

    sample.timeSec = 31.005;
    sample.iqA = 8.0;
    vm.appendTelemetry(sample);
    view.hide();
    SettleEvents();
    sample.timeSec = 31.010;
    sample.iqA = 0.0;
    vm.appendTelemetry(sample);
    QEventLoop wait;
    QTimer::singleShot(80, &wait, &QEventLoop::quit);
    wait.exec();
    Require(plot->visibleTimeRange().second == 31.0,
            "a hidden plot must skip pending and new telemetry frames");
    view.show();
    Require(
        WaitUntil([&] { return plot->visibleTimeRange().second == 31.010; }),
        "returning to the spin page must display buffered telemetry");
    const auto axes = plot->rangeAxes();
    Require(std::any_of(axes.cbegin(), axes.cend(),
                        [](const auto& axis) {
                          return axis.label.contains(u"(A)"_s) &&
                                 axis.maximum >= 8.0;
                        }),
            "coalescing frames must retain peaks between screen updates");
  }
  ThemeManager::setGlobalInstance(nullptr);
}

void TestImpedancePanelAndIsolation() {
  GuideSpinViewModel vm;
  vm.setPageActive(true);
  vm.setConnectionState(true, false, false, false, u"串口 COM9"_s);

  const QJsonObject status{{u"ok"_s, true},         {u"state"_s, u"idle"_s},
                           {u"pwm"_s, 0},           {u"armed"_s, 0},
                           {u"fault"_s, 0},         {u"board_fault"_s, 0},
                           {u"encoder_valid"_s, 1}, {u"outer_loop_mode"_s, 1}};
  const auto readyImp = [](bool ok, const QString& reason) {
    return QJsonObject{
        {u"position"_s,
         QJsonObject{{u"ready"_s, false}, {u"reason"_s, u"velocity_kp"_s}}},
        {u"impedance"_s, QJsonObject{{u"ready"_s, ok}, {u"reason"_s, reason}}}};
  };

  vm.setMode(2);
  vm.setOuterView(2);
  Require(vm.outerView() == 2 && vm.isImpedanceView() &&
              vm.showImpFeedbackBar() && !vm.cascadeVisible() &&
              !vm.singleVisible() && !vm.sharedOuterVisible(),
          "impedance view isolates its UI from cascade and single PIDs");

  // 1. fw<5 不支持串口阻抗时阻断启动。
  vm.setDeviceReadback({{u"fw"_s, 4}}, status, readyImp(true, u"ready"_s));
  vm.setConfirmChecked(true);
  Require(!vm.canStart() && vm.bannerVisible() &&
              vm.bannerText().contains(u"fw≥5"_s),
          "fw<5 must block impedance start");

  // 2. position_reference 未建立时提供“当前位置设 0 rad”动作并触发参考设置。
  vm.setDeviceReadback({{u"fw"_s, 5}}, status,
                       readyImp(false, u"position_reference"_s));
  Require(vm.isImpedanceView(),
          "outer_loop_mode readback must not override Impedance view");
  Require(!vm.canStart() && vm.bannerVisible() &&
              vm.bannerActionLabel() == u"当前位置设 0 rad"_s,
          "position_reference blocker must expose 0 rad reference button");
  double refTurns = -99.0;
  QObject::connect(&vm, &GuideSpinViewModel::setPositionReferenceRequested,
                   [&](double turns) { refTurns = turns; });
  vm.triggerBannerAction();
  Require(std::abs(refTurns) < 1e-9,
          "clicking 0 rad action must emit setPositionReferenceRequested(0)");

  // 3. 位置/速度 PID 为 0 不阻断阻抗；仅缺力矩上限/超速阈值/Kt 时提示缺失项。
  auto params = vm.currentTarget().parameters;
  params.insert(u"position_kp"_s, 0.0);
  params.insert(u"velocity_kp"_s, 0.0);
  params.insert(u"cascade_position_kp"_s, 0.0);
  params.insert(u"torque_constant_nm_per_a"_s, 0.12);
  params.insert(u"torque_limit_nm"_s, 0.6);
  params.insert(u"velocity_limit_turns_s"_s, 20.0);
  vm.applyLoadedParameters(params);
  vm.setDeviceReadback({{u"fw"_s, 5}}, status, readyImp(true, u"ready"_s));
  Require(!vm.bannerVisible() && vm.canStart(),
          "zero cascade/single gains must not block ready impedance");

  // 4. 目标预检超限时拦截至危险提示并禁止启动；改回合法后恢复。
  vm.setImpFieldValue(4, 1.2, false);
  Require(!vm.canStart() && vm.bannerVisible() &&
              vm.bannerTone() == u"danger"_s &&
              vm.bannerText().contains(u"力矩上限"_s),
          "over-limit tau_ff must trip danger preflight banner");
  vm.applyImpedancePreset(0);
  Require(vm.canStart() && vm.impWireText() == u"impedance 0 0 0 0 0"_s,
          "zero preset must clear preflight error and render wire preview");

  // 5. 运行遥测须以 rad / rad/s 显示在 KPI 与三轨示波器，且反馈徽标更新有效位。
  auto* wavePlot = vm.scopePlot();
  Require(wavePlot != nullptr, "wavePlot missing");
  vm.setSpinPhase(guide::SpinPhase::Running);
  guide::SpinTelemetry tel;
  tel.sampleRateHz = 200;
  tel.timeSec = 0.05;
  tel.elapsedSec = 0.05;
  tel.iqA = 0.4;
  tel.iqRefA = 0.42;
  tel.speedRps = 1.0;
  tel.posTurns = 0.5;
  tel.encoderValid = true;
  tel.pwmEnabled = true;
  tel.axisState = u"impedance"_s;
  tel.isImpedance = true;
  tel.impedance.hasReply = true;
  tel.impedance.accepted = true;
  tel.impedance.qValid = true;
  tel.impedance.omegaValid = false;
  tel.impedance.iqValid = true;
  tel.impedance.commandTorqueNm = 0.05;
  tel.impedance.watchdogRemainMs = 460;
  vm.appendTelemetry(tel);
  const auto refreshed = [&] {
    const auto axes = wavePlot->rangeAxes();
    const bool hasRadAxis = std::any_of(
        axes.cbegin(), axes.cend(),
        [](const auto& ax) { return ax.label.contains(u"(rad)"_s); });
    const bool hasRadSecAxis = std::any_of(
        axes.cbegin(), axes.cend(),
        [](const auto& ax) { return ax.label.contains(u"(rad/s)"_s); });
    return hasRadAxis && hasRadSecAxis && vm.impFbWText() == u"ω 无效"_s;
  };
  Require(WaitUntil(refreshed),
          "impedance scope must use SI rad/rad/s axes and display valid pills");
}

void TestImpedanceRealProtocolAndStream() {
  // 1. fw<5 拒绝启动且不发 start impedance。
  {
    auto board = std::make_shared<FakeBoardState>();
    board->infoFw = 4;
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    int failed = 0;
    QList<bool> activeEvents;
    QObject::connect(&ctrl, &guide::SpinController::operationFailed,
                     [&] { ++failed; });
    QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                     [&](bool a) { activeEvents.append(a); });
    guide::SpinTarget target;
    target.mode = guide::SpinMode::Outer;
    target.outerLoop = guide::SpinOuterLoop::Impedance;
    ctrl.startSpin(target,
                   [board] { return std::make_unique<FakeConsole>(board); });
    Require(WaitUntil([&] { return activeEvents.size() == 2 && failed >= 1; }),
            "unsupported serial impedance did not fail cleanly");
    Require(!board->commands.contains(u"start impedance"_s),
            "must not start impedance when fw < 5");
  }

  // 2. setPositionReference 发送 reference 0 并发出 positionReferenceSet。
  {
    auto board = std::make_shared<FakeBoardState>();
    board->impedanceNeedReference = true;
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    int refSet = 0;
    QList<bool> activeEvents;
    QObject::connect(&ctrl, &guide::SpinController::positionReferenceSet,
                     [&] { ++refSet; });
    QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                     [&](bool a) { activeEvents.append(a); });
    ctrl.setPositionReference(
        [board] { return std::make_unique<FakeConsole>(board); }, 0.0);
    Require(WaitUntil([&] { return activeEvents.size() == 2 && refSet == 1; }),
            "setPositionReference did not emit positionReferenceSet");
    Require(board->commands == QStringList{u"status"_s, u"reference 0"_s} &&
                !board->impedanceNeedReference,
            "setPositionReference command sequence mismatch");
  }

  // 3. 真实串口推流下运行阻抗：发 ready/start/impedance/stream on 200，绝不发
  // ping。
  {
    auto board = std::make_shared<FakeBoardState>();
    board->isCan = false;
    board->ram.insert(u"torque_constant_nm_per_a"_s, 0.12);
    board->ram.insert(u"torque_limit_nm"_s, 0.6);
    board->ram.insert(u"velocity_limit_turns_s"_s, 20.0);
    board->ram.insert(u"command_timeout_ms"_s, 500.0);

    StreamSample s{};
    s.tick = 1000000U;
    s.state = 8U;  // AxisState::kImpedance
    s.flags = STREAM_FLAG_PWM | STREAM_FLAG_FRESH | STREAM_FLAG_ENCODER_VALID |
              STREAM_FLAG_REFERENCE_VALID | STREAM_FLAG_POSITION_VALID;
    s.position_whole = 10;
    s.position_turn = 0.0f;
    s.position_error = -0.025f;
    s.velocity = 1.5f;
    s.iq = 0.30f;
    s.iq_ref = 0.32f;
    board->queuedStreamLines.append(EncodeTestStreamFrame(s));

    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    QList<bool> activeEvents;
    QList<guide::SpinTelemetry> samples;
    QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                     [&](bool a) { activeEvents.append(a); });
    QObject::connect(
        &ctrl, &guide::SpinController::telemetryUpdated,
        [&](const guide::SpinTelemetry& tel) { samples.append(tel); });

    guide::SpinTarget target;
    target.mode = guide::SpinMode::Outer;
    target.outerLoop = guide::SpinOuterLoop::Impedance;
    target.durationMode = guide::SpinDurationMode::Continuous;
    target.impedance = {0.62831853, 0.0, 0.25, 0.006, 0.0, 50};
    target.parameters = {{u"torque_limit_nm"_s, 0.6},
                         {u"velocity_limit_turns_s"_s, 20.0},
                         {u"torque_constant_nm_per_a"_s, 0.12},
                         {u"command_timeout_ms"_s, 500.0}};
    ctrl.startSpin(target,
                   [board] { return std::make_unique<FakeConsole>(board); });
    Require(WaitUntil([&] {
              return ctrl.phase() == guide::SpinPhase::Running &&
                     samples.size() >= 1;
            }),
            "real impedance stream run did not start");
    Require(WaitUntil([&] {
              std::lock_guard<std::mutex> lock(board->mutex);
              int impCount = 0;
              for (const auto& c : board->commands) {
                if (c.startsWith(u"impedance "_s)) ++impCount;
              }
              return impCount >= 3;
            }),
            "impedance loop must periodically renew with impedance command");

    // 运行期注入超限更新应拒绝但保持运行；随后停止并关闭推流。
    guide::SpinTarget bad = target;
    bad.impedance.tauFfNm = 5.0;
    int warns = 0;
    QObject::connect(&ctrl, &guide::SpinController::operationFailed,
                     [&] { ++warns; });
    ctrl.updateTarget(bad);
    Require(warns >= 1 && ctrl.phase() == guide::SpinPhase::Running,
            "invalid live impedance update must warn without stopping");

    ctrl.stopSpin();
    Require(WaitUntil([&] {
              return activeEvents.size() == 2 &&
                     ctrl.phase() == guide::SpinPhase::Idle;
            }),
            "impedance stop did not return to Idle");
    std::lock_guard<std::mutex> lock(board->mutex);
    Require(
        board->commands.contains(u"ready impedance"_s) &&
            board->commands.contains(u"start impedance"_s) &&
            board->commands.contains(u"stream on 200"_s) &&
            board->commands.contains(u"stream off"_s) &&
            !board->commands.contains(u"ping"_s),
        "impedance real protocol sequence invalid or unexpectedly sent ping");
    Require(
        samples[0].isImpedance && std::abs(samples[0].posTurns - 0.075) < 1e-4,
        "stream impedance sample must reconstruct referenced position");
  }

  // 4. CAN 链路（无串口推流）下直接从 impedance JSON 应答发布遥测。
  {
    auto board = std::make_shared<FakeBoardState>();
    board->isCan = true;
    board->ram.insert(u"torque_limit_nm"_s, 0.6);
    board->ram.insert(u"velocity_limit_turns_s"_s, 20.0);
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    QList<guide::SpinTelemetry> samples;
    QObject::connect(
        &ctrl, &guide::SpinController::telemetryUpdated,
        [&](const guide::SpinTelemetry& tel) { samples.append(tel); });
    guide::SpinTarget target;
    target.mode = guide::SpinMode::Outer;
    target.outerLoop = guide::SpinOuterLoop::Impedance;
    target.durationMode = guide::SpinDurationMode::Continuous;
    target.impedance = {0.5, 0.0, 0.25, 0.006, 0.0, 50};
    ctrl.startSpin(target,
                   [board] { return std::make_unique<FakeConsole>(board); });
    Require(WaitUntil([&] { return samples.size() >= 2; }),
            "non-stream impedance must publish telemetry from JSON replies");
    Require(samples[0].isImpedance && samples[0].axisState == u"impedance"_s &&
                std::abs(samples[0].posTurns -
                         0.25 / (2.0 * 3.14159265358979)) < 1e-3,
            "non-stream impedance reply values mismatch");
    ctrl.stopSpin();
    Require(WaitUntil([&] { return ctrl.phase() == guide::SpinPhase::Idle; }),
            "non-stream impedance stop failed");
  }
}

void TestImpedanceSimulatedPhysicsAndPoke() {
  guide::SpinController ctrl;
  ctrl.setSimulatedMode(true, true);
  guide::SpinTarget target;
  target.mode = guide::SpinMode::Outer;
  target.outerLoop = guide::SpinOuterLoop::Impedance;
  target.durationMode = guide::SpinDurationMode::Continuous;
  target.impedance = {0.5, 0.0, 0.3, 0.01, 0.0, 50};
  target.parameters = {{u"outer_loop_mode"_s, 1},
                       {u"velocity_kp"_s, 0.0},
                       {u"position_kp"_s, 0.0},
                       {u"pll_filter_hz"_s, 400.0},
                       {u"torque_constant_nm_per_a"_s, 0.12},
                       {u"torque_limit_nm"_s, 0.6},
                       {u"velocity_limit_turns_s"_s, 20.0},
                       {u"current_limit_a"_s, 2.0}};
  ctrl.setSimulatedParameters(target.parameters);

  QList<guide::SpinTelemetry> samples;
  QObject::connect(
      &ctrl, &guide::SpinController::telemetryUpdated,
      [&](const guide::SpinTelemetry& tel) { samples.append(tel); });
  ctrl.startSpin(target);
  Require(ctrl.phase() == guide::SpinPhase::Running &&
              WaitUntil([&] { return samples.size() >= 3; }),
          "simulated impedance must start and emit telemetry with zero PIDs");
  ctrl.triggerSimulationDisturbance(0.08);
  const int beforePoke = samples.size();
  Require(WaitUntil([&] { return samples.size() >= beforePoke + 2; }),
          "simulated impedance did not advance after disturbance");
  ctrl.stopSpin();
  Require(WaitUntil([&] { return ctrl.phase() == guide::SpinPhase::Idle; }),
          "simulated impedance did not stop cleanly");
}

void TestRefCurveMathAndMetrics() {
  guide::SpinRefCurveConfig cfg;
  cfg.posAmpTurns = 0.5;
  cfg.velAmpRps = 3.0;
  cfg.velBiasRps = -1.0;
  cfg.freqHz = 0.5;
  cfg.chirpStartHz = 0.2;
  cfg.chirpEndHz = 3.0;
  cfg.feedforward = true;
  cfg.rampSec = 0.4;

  // 1. Sine Soft-start + steady value.
  const auto p0 =
      guide::evaluateRefCurve(guide::RefCurveKind::Sine, false, 0.0, 8.0, cfg);
  Require(p0.posTurns.has_value() && std::abs(*p0.posTurns) < 1e-12 &&
              std::abs(p0.velRps) < 1e-12 && !p0.inSteady,
          "sine curve t=0 must start with zero pos and vel in soft-start");
  const auto pSteady =
      guide::evaluateRefCurve(guide::RefCurveKind::Sine, false, 0.5, 8.0, cfg);
  Require(pSteady.posTurns.has_value() && pSteady.inSteady &&
              std::abs(*pSteady.posTurns - 0.5) < 1e-6,
          "sine curve steady peak mismatch");

  // 2. Trapezoid triangle reaches smooth peak at quarter period.
  const auto triQuarter = guide::evaluateRefCurve(guide::RefCurveKind::Triangle,
                                                  false, 0.5, 8.0, cfg);
  Require(triQuarter.posTurns.has_value() &&
              std::abs(*triQuarter.posTurns - 0.5) < 1e-5 &&
              std::abs(triQuarter.velRps) < 1e-5,
          "triangle curve peak and zero-slope apex mismatch");

  // 3. Chirp holds chirpEndHz past durationSec continuously without jump.
  const auto cBefore = guide::evaluateRefCurve(guide::RefCurveKind::Chirp,
                                               false, 9.999, 10.0, cfg);
  const auto cAt = guide::evaluateRefCurve(guide::RefCurveKind::Chirp, false,
                                           10.0, 10.0, cfg);
  const auto cAfter = guide::evaluateRefCurve(guide::RefCurveKind::Chirp, false,
                                              10.001, 10.0, cfg);
  Require(cBefore.posTurns.has_value() && cAt.posTurns.has_value() &&
              cAfter.posTurns.has_value() &&
              std::abs(*cAt.posTurns - *cBefore.posTurns) < 0.02 &&
              std::abs(*cAfter.posTurns - *cAt.posTurns) < 0.02 &&
              std::abs(cAfter.instHz - 3.0) < 1e-6,
          "chirp must hold chirpEndHz continuously past durationSec");

  // 4. Wire command formatting.
  Require(guide::formatRefCurveCommand(guide::RefCurveKind::Sine, false, 8.0,
                                       cfg) == u"ref sine pos 0.5 0.5 ff=1"_s,
          "sine pos wire format mismatch");
  auto velCfg = cfg;
  velCfg.feedforward = false;
  Require(
      guide::formatRefCurveCommand(guide::RefCurveKind::Triangle, true, 8.0,
                                   velCfg) == u"ref tri vel 3 0.5 -1 ff=0"_s,
      "tri vel wire format mismatch");
  auto chirpCfg = cfg;
  chirpCfg.posAmpTurns = 0.12;
  Require(guide::formatRefCurveCommand(guide::RefCurveKind::Chirp, false, 10.0,
                                       chirpCfg) ==
              u"ref chirp pos 0.12 0.2 3 10 ff=1"_s,
          "chirp pos wire format mismatch");
  Require(guide::formatRefCurveFeedforwardCommand(false) == u"ref ff 0"_s &&
              guide::formatRefCurveFeedforwardCommand(true) == u"ref ff 1"_s,
          "feedforward wire command mismatch");

  // 5. Preflight validation blockers and accel warning.
  const QJsonObject params{{u"cascade_position_kp"_s, 18.0},
                           {u"trajectory_velocity_turns_s"_s, 20.0},
                           {u"trajectory_accel_turns_s2"_s, 40.0},
                           {u"velocity_limit_turns_s"_s, 20.0}};
  auto fastCfg = cfg;
  fastCfg.freqHz = 8.0;
  const auto fastVal = guide::validateRefCurve(guide::RefCurveKind::Sine, false,
                                               params, true, 8.0, fastCfg);
  Require(!fastVal.ok && fastVal.code == u"trajectory_velocity_turns_s"_s,
          "high-speed sine curve must trip trajectory_velocity_turns_s");
  auto badOrderCfg = cfg;
  badOrderCfg.chirpStartHz = 3.0;
  badOrderCfg.chirpEndHz = 2.0;
  const auto orderVal = guide::validateRefCurve(
      guide::RefCurveKind::Chirp, false, params, true, 10.0, badOrderCfg);
  Require(!orderVal.ok && orderVal.code == u"ref_chirp_order"_s,
          "inverted chirp frequencies must fail with ref_chirp_order");
  const auto warnVal = guide::validateRefCurve(
      guide::RefCurveKind::Chirp, false, params, true, 10.0, chirpCfg);
  Require(warnVal.ok && !warnVal.warning.isEmpty(),
          "chirp with a_pk > 1.05 * trajAcc should pass with warning");

  // 6. Harmonic least-squares demodulation recovers amplitude ratio and lag.
  QVector<guide::RefCurveSample> samples;
  constexpr double kPi = 3.14159265358979323846;
  constexpr double kOmega = 2.0 * kPi * 1.0;
  constexpr double kLag = 0.2;
  for (int i = 0; i <= 200; ++i) {
    const double t = 0.025 * i;
    const double ref = 0.5 * std::sin(kOmega * t);
    const double val = 0.45 * std::sin(kOmega * t - kLag);
    samples.push_back({t, val, ref, false});
  }
  const auto metrics = guide::computeRefCurveMetrics(
      samples, guide::RefCurveKind::Sine, 1.0, 0.4);
  Require(metrics.hasData && metrics.inSteady && metrics.hasHarmonic &&
              metrics.ampRatioPct.has_value() &&
              metrics.phaseLagDeg.has_value() &&
              std::abs(*metrics.ampRatioPct - 90.0) < 0.2 &&
              std::abs(*metrics.phaseLagDeg - (kLag * 180.0 / kPi)) < 0.2,
          "sine harmonic demodulation amplitude or phase lag mismatch");
}

void TestRefCurvePanelAndErrorTrack() {
  GuideSpinViewModel vm;
  vm.setPageActive(true);
  vm.setConnectionState(true, false, false, false, u"串口 COM9"_s);
  const QJsonObject status{{u"ok"_s, true},         {u"state"_s, u"idle"_s},
                           {u"pwm"_s, 0},           {u"armed"_s, 0},
                           {u"fault"_s, 0},         {u"board_fault"_s, 0},
                           {u"encoder_valid"_s, 1}, {u"outer_loop_mode"_s, 1}};
  const QJsonObject ready{
      {u"position"_s,
       QJsonObject{{u"ready"_s, true}, {u"reason"_s, u"ready"_s}}}};
  auto params = vm.currentTarget().parameters;
  params.insert(u"outer_loop_mode"_s, 1);
  params.insert(u"velocity_kp"_s, 0.6);
  params.insert(u"cascade_position_kp"_s, 18.0);
  params.insert(u"trajectory_velocity_turns_s"_s, 15.0);
  params.insert(u"trajectory_accel_turns_s2"_s, 40.0);
  params.insert(u"torque_constant_nm_per_a"_s, 0.12);
  params.insert(u"torque_limit_nm"_s, 0.6);
  params.insert(u"velocity_limit_turns_s"_s, 20.0);
  vm.applyLoadedParameters(params);
  vm.setDeviceReadback({{u"fw"_s, 5}}, status, ready);

  vm.setMode(2);
  vm.setExcitation(2);
  auto* wavePlot = vm.scopePlot();
  Require(wavePlot != nullptr, "ref curve wavePlot missing");
  vm.setConfirmChecked(true);
  Require(vm.showCurveMetricsBar(), "sine panel metricsBar must be visible");
  Require(vm.canStart(), "sine panel startBtn must be enabled");
  Require(!vm.showErrLegend(), "error legend must stay off initially");
  Require(wavePlot->rangeAxes().size() == 4,
          "sine panel must default to time axis + 3 WavePlot value axes");

  vm.setShowErrorTrack(true);
  const auto axesWithErr = wavePlot->rangeAxes();
  const bool hasErrAxis =
      std::any_of(axesWithErr.cbegin(), axesWithErr.cend(),
                  [](const auto& ax) { return ax.label.contains(u"误差"_s); });
  Require(axesWithErr.size() == 5 && hasErrAxis && vm.showErrLegend(),
          "toggling error track must show 4th WavePlot track");

  vm.setScopeWindowSec(5);
  Require(vm.scopeSampleText().contains(u"5 s"_s),
          "5s scope window did not update scopeSample label");
  vm.setScopeWindowSec(30);
  Require(vm.scopeSampleText().contains(u"30 s"_s),
          "30s scope window did not update scopeSample label");

  vm.setRefSlotValue(0, 0.0, false);
  vm.commitIdlePreviewAndTarget(false);
  Require(!vm.canStart() && vm.bannerVisible() &&
              vm.bannerTone() == u"danger"_s &&
              vm.refWirePillTone() == u"danger"_s,
          "zero curve amplitude must trip danger blocker");

  const auto presets = vm.refPresetList();
  Require(presets.size() >= 2, "sine presets must exist");
  vm.applyRefPreset(presets.at(1).toMap().value(u"id"_s).toString());
  Require(vm.canStart() && !vm.bannerVisible(),
          "preset button must restore valid curve configuration");

  // 验证 3.5 Hz / 10 s 窗下待机预览按每周期至少 32 点采样，避免欠采样拍频。
  vm.setScopeWindowSec(10);
  vm.setRefSlotValue(0, 0.25, false);
  vm.setRefSlotValue(1, 3.5, false);
  vm.commitIdlePreviewAndTarget(false);
  const auto* refPosCurve = CurveNamed(wavePlot, u"参考位置"_s);
  const int refPosCount = CurvePointCount(refPosCurve);
  Require(refPosCurve && refPosCount >= 1120,
          "high-frequency idle sine preview must oversample at least 32 "
          "pts/cycle");
  double maxSteady = -1.0;
  double minSteady = 1.0;
  double maxDt = 0.0;
  for (int i = 0; i < refPosCount; ++i) {
    const QPointF pt = CurveSample(refPosCurve, i);
    if (i > 0) {
      maxDt = std::max(maxDt, pt.x() - CurveSample(refPosCurve, i - 1).x());
    }
    if (pt.x() >= 0.5) {
      maxSteady = std::max(maxSteady, pt.y());
      minSteady = std::min(minSteady, pt.y());
    }
  }
  Require(
      maxDt <= 1.0 / (3.5 * 30.0) && maxSteady >= 0.248 && minSteady <= -0.248,
      "high-frequency idle sine preview must retain full amplitude without "
      "aliasing");

  vm.setDeviceReadback({{u"fw"_s, 4}}, status, ready);
  Require(!vm.canStart() && vm.bannerVisible() &&
              vm.bannerText().contains(u"fw≥5"_s),
          "fw=4 must warn and disable curve start");
}

void TestLiveScopeUsesWindowAndRetainsHistory() {
  GuideSpinViewModel vm;
  vm.setPageActive(true);
  vm.setConnectionState(true, true, false, false);
  vm.selectMode(guide::SpinMode::Outer);
  vm.setExcitation(2);
  auto* wave = vm.scopePlot();
  Require(wave != nullptr, "missing live window controller");
  vm.setScopeWindowSec(5);
  vm.setSpinPhase(guide::SpinPhase::Running);
  guide::SpinTelemetry sample;
  sample.sampleRateHz = 200;
  sample.encoderValid = true;
  sample.axisState = u"position"_s;
  for (int i = 0; i <= 6101; ++i) {
    sample.timeSec = i * 0.005;
    sample.iqA = i == 5200 ? std::numeric_limits<double>::quiet_NaN() : 0.2;
    sample.posTurns = sample.timeSec * 0.5;
    sample.posRefTurns = sample.timeSec;
    vm.appendTelemetry(sample);
  }
  Require(WaitUntil([&] {
            return wave->visibleTimeRange().second == sample.timeSec;
          }),
          "live scope must display the latest sample");
  const auto yBounds = [&](int trackIndex) {
    const auto r = wave->trackYRange(trackIndex);
    return r;
  };
  std::optional<std::pair<double, double>> liveY;
  const auto checkWindow = [&](double span) {
    const auto* ref = CurveNamed(wave, u"参考位置"_s);
    const int n = CurvePointCount(ref);
    const double left =
        wave->liveDataStart(sample.timeSec - span, sample.timeSec);
    Require(ref && n <= static_cast<int>((sample.timeSec - left) * 200.0 + 3.0),
            "running scope must avoid expanding history outside the selected "
            "window");
    Require(n > 1 && CurveSample(ref, 0).x() < left &&
                CurveSample(ref, 1).x() >= left &&
                CurveSample(ref, n - 1).x() == sample.timeSec,
            "live window must retain its left neighbor and newest sample");
    Require(ref->reference,
            "windowed reference channel must keep its dashed phase");
    const auto bounds = yBounds(2);
    Require(bounds.first <= 0.0 && bounds.second >= sample.timeSec,
            "running auto-y must cover the complete retained history");
    if (liveY) {
      Require(std::abs(bounds.first - liveY->first) < 1e-9 &&
                  std::abs(bounds.second - liveY->second) < 1e-9,
              "switching live windows must not change the auto-y range");
    } else {
      liveY = bounds;
    }
  };
  checkWindow(5.0);
  const auto* iq = CurveNamed(wave, u"电流 Iq"_s);
  const int iqCount = CurvePointCount(iq);
  bool hasGap = false;
  for (int i = 0; iq && i < iqCount; ++i)
    hasGap = hasGap || !std::isfinite(CurveSample(iq, i).y());
  Require(hasGap, "windowed channel generation must retain missing samples");
  vm.setScopeWindowSec(10);
  checkWindow(10.0);
  vm.setScopeWindowSec(30);
  checkWindow(30.0);
  vm.setScopeWindowSec(5);
  vm.setSpinPhase(guide::SpinPhase::Idle);
  const auto* stopped = CurveNamed(wave, u"参考位置"_s);
  Require(stopped && CurvePointCount(stopped) > 6000 &&
              CurveSample(stopped, 0).x() < 0.02,
          "stopping must restore the complete retained recording");
  const auto stoppedY = yBounds(2);
  Require(liveY && std::abs(stoppedY.first - liveY->first) < 1e-9 &&
              std::abs(stoppedY.second - liveY->second) < 1e-9,
          "stopping must keep the same auto-y range as the live window");
  vm.setScopeWindowSec(10);
  vm.setScopeWindowSec(30);
  vm.setScopeWindowSec(5);
  stopped = CurveNamed(wave, u"参考位置"_s);
  Require(stopped && CurvePointCount(stopped) > 6000 &&
              CurveSample(stopped, 0).x() < 0.02,
          "stopped window switching must preserve complete history for review");
}

void TestIdlePreviewCoalescesEditing() {
  GuideSpinViewModel vm;
  vm.setPageActive(true);
  vm.setConnectionState(true, true, false, false);
  auto params = vm.currentTarget().parameters;
  params.insert(u"outer_loop_mode"_s, 1);
  params.insert(u"velocity_kp"_s, 0.6);
  params.insert(u"cascade_position_kp"_s, 18.0);
  params.insert(u"trajectory_velocity_turns_s"_s, 15.0);
  params.insert(u"trajectory_accel_turns_s2"_s, 40.0);
  params.insert(u"torque_constant_nm_per_a"_s, 0.12);
  params.insert(u"torque_limit_nm"_s, 0.6);
  params.insert(u"velocity_limit_turns_s"_s, 20.0);
  vm.applyLoadedParameters(params);
  vm.setMode(2);
  vm.setExcitation(2);
  const auto peak = [&] {
    double value = 0.0;
    const auto* ch = CurveNamed(vm.scopePlot(), u"参考位置"_s);
    const int n = CurvePointCount(ch);
    for (int i = 0; i < n; ++i) {
      value = std::max(value, std::abs(CurveSample(ch, i).y()));
    }
    return value;
  };
  vm.setRefSlotValue(0, 0.2, false);
  vm.commitIdlePreviewAndTarget(false);
  const double initialPeak = peak();
  Require(initialPeak > 0.19, "missing initial sine preview");

  for (int tick = 10; tick < 30; ++tick) {
    vm.setRefSlotValue(0, tick / 100.0, true);
  }
  Require(std::abs(vm.currentTarget().refCurve.posAmpTurns - 0.29) < 1e-9,
          "dragging must update the target immediately");
  Require(peak() == initialPeak,
          "dragging must coalesce preview generation before the next frame");
  Require(WaitUntil([&] { return std::abs(peak() - 0.29) < 0.002; }),
          "dragging must display the newest target on the next frame");

  vm.setRefSlotValue(0, 0.4, true);
  Require(std::abs(peak() - 0.29) < 0.002,
          "a new drag value must wait for the next preview frame");
  vm.commitIdlePreviewAndTarget(true);
  Require(std::abs(peak() - 0.4) < 0.002,
          "releasing the slider must synchronously display the final value");

  vm.setRefSlotValue(0, 0.3, false);
  vm.setRefSlotValue(0, 0.35, false);
  Require(std::abs(peak() - 0.4) < 0.002,
          "focused numeric edits must coalesce preview generation");
  vm.commitIdlePreviewAndTarget(false);
  Require(
      std::abs(peak() - 0.35) < 0.002,
      "finishing a numeric edit must synchronously display the final value");

  vm.setConfirmChecked(true);
  vm.setRefSlotValue(0, 0.0, true);
  Require(!vm.canStart() && vm.refWirePillTone() == u"danger"_s,
          "invalid targets must block start before deferred preview rendering");
  vm.setRefSlotValue(0, 0.2, true);
  vm.setSpinPhase(guide::SpinPhase::Running);
  guide::SpinTelemetry sample;
  sample.timeSec = 0.1;
  sample.posRefTurns = 0.8;
  sample.posTurns = 0.7;
  sample.encoderValid = true;
  sample.axisState = u"position"_s;
  vm.appendTelemetry(sample);
  vm.setSpinPhase(guide::SpinPhase::Idle);
  const double recordedPeak = peak();
  vm.commitIdlePreviewAndTarget(true);
  QEventLoop wait;
  QTimer::singleShot(60, &wait, &QEventLoop::quit);
  wait.exec();
  Require(recordedPeak == 0.8 && peak() == recordedPeak,
          "a pending preview must not replace a retained run recording");

  GuideSpinViewModel currentVm;
  currentVm.setPageActive(true);
  currentVm.selectMode(guide::SpinMode::Current);
  currentVm.setSpinPhase(guide::SpinPhase::Running);
  int updates = 0;
  QObject::connect(&currentVm, &GuideSpinViewModel::targetUpdated,
                   [&](const guide::SpinTarget&) { ++updates; });
  currentVm.setIqTarget(0.4, false);
  Require(updates == 1 && currentVm.currentTarget().iqTargetA == 0.4,
          "running target updates must not wait for idle preview rendering");
}

void TestRefCurveRealProtocolAndLiveFf() {
  // 1. fw < 5 拒绝启动参考曲线。
  {
    auto board = std::make_shared<FakeBoardState>();
    board->outerLoopMode = 1;
    board->infoFw = 4;
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    int failed = 0;
    QList<bool> activeEvents;
    QObject::connect(&ctrl, &guide::SpinController::operationFailed,
                     [&] { ++failed; });
    QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                     [&](bool a) { activeEvents.append(a); });
    guide::SpinTarget target;
    target.mode = guide::SpinMode::Outer;
    target.outerLoop = guide::SpinOuterLoop::Position;
    target.outerCmd = guide::SpinOuterCmd::Position;
    target.excitation = guide::SpinExcitation::Sine;
    target.durationSec = 8.0;
    target.parameters = {{u"outer_loop_mode"_s, 1},
                         {u"velocity_kp"_s, 0.6},
                         {u"cascade_position_kp"_s, 18.0},
                         {u"trajectory_velocity_turns_s"_s, 15.0},
                         {u"velocity_limit_turns_s"_s, 20.0},
                         {u"torque_limit_nm"_s, 0.6},
                         {u"torque_constant_nm_per_a"_s, 0.12}};
    ctrl.startSpin(target,
                   [board] { return std::make_unique<FakeConsole>(board); });
    Require(WaitUntil([&] { return activeEvents.size() == 2 && failed >= 1; }),
            "unsupported ref_curve did not fail cleanly");
    Require(!board->commands.contains(u"start position"_s),
            "must not start position when fw < 5");
  }

  // 2. 运行 Sine 曲线：即使 STREAM_FLAG_REFERENCE_VALID==0 也能反推出
  // posRefTurns，且支持在线 ref ff 0 切换。
  {
    auto board = std::make_shared<FakeBoardState>();
    board->isCan = false;
    board->outerLoopMode = 1;
    board->ram.insert(u"velocity_kp"_s, 0.6);
    board->ram.insert(u"cascade_position_kp"_s, 18.0);
    board->ram.insert(u"trajectory_velocity_turns_s"_s, 15.0);
    board->ram.insert(u"trajectory_accel_turns_s2"_s, 40.0);
    board->ram.insert(u"torque_constant_nm_per_a"_s, 0.12);
    board->ram.insert(u"torque_limit_nm"_s, 0.6);

    StreamSample s{};
    s.tick = 2000000U;
    s.state = 3U;  // StreamWire "position" state
    s.flags = STREAM_FLAG_PWM | STREAM_FLAG_FRESH | STREAM_FLAG_ENCODER_VALID;
    s.position_whole = 1;
    s.position_turn = 0.25f;
    s.position_error = -0.10f;
    s.velocity = 1.2f;
    s.iq = 0.25f;
    s.iq_ref = 0.27f;
    board->queuedStreamLines.append(EncodeTestStreamFrame(s));

    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    QList<bool> activeEvents;
    QList<guide::SpinTelemetry> samples;
    QObject::connect(&ctrl, &guide::SpinController::activeChanged,
                     [&](bool a) { activeEvents.append(a); });
    QObject::connect(
        &ctrl, &guide::SpinController::telemetryUpdated,
        [&](const guide::SpinTelemetry& tel) { samples.append(tel); });

    guide::SpinTarget target;
    target.mode = guide::SpinMode::Outer;
    target.outerLoop = guide::SpinOuterLoop::Position;
    target.outerCmd = guide::SpinOuterCmd::Position;
    target.excitation = guide::SpinExcitation::Sine;
    target.durationMode = guide::SpinDurationMode::Continuous;
    target.durationSec = 8.0;
    target.refCurve.posAmpTurns = 0.5;
    target.refCurve.freqHz = 0.5;
    target.refCurve.feedforward = true;
    target.parameters = {{u"outer_loop_mode"_s, 1},
                         {u"velocity_kp"_s, 0.6},
                         {u"cascade_position_kp"_s, 18.0},
                         {u"trajectory_velocity_turns_s"_s, 15.0},
                         {u"velocity_limit_turns_s"_s, 20.0},
                         {u"torque_limit_nm"_s, 0.6},
                         {u"torque_constant_nm_per_a"_s, 0.12}};
    ctrl.startSpin(target,
                   [board] { return std::make_unique<FakeConsole>(board); });
    Require(WaitUntil([&] {
              return ctrl.phase() == guide::SpinPhase::Running &&
                     samples.size() >= 1;
            }),
            "real ref curve stream run did not start");
    Require(std::abs(samples[0].posRefTurns - 1.35) < 1e-4,
            "outer stream sample must reconstruct posRefTurns when "
            "REFERENCE_VALID bit is 0");

    auto noFfTarget = target;
    noFfTarget.refCurve.feedforward = false;
    ctrl.updateTarget(noFfTarget);
    Require(WaitUntil([&] {
              std::lock_guard<std::mutex> lock(board->mutex);
              return board->commands.contains(u"ref ff 0"_s);
            }),
            "live feedforward toggle did not emit ref ff 0 command");
    Require(ctrl.phase() == guide::SpinPhase::Running,
            "live ref ff toggle must keep run active");

    ctrl.stopSpin();
    Require(WaitUntil([&] {
              return activeEvents.size() == 2 &&
                     ctrl.phase() == guide::SpinPhase::Idle;
            }),
            "ref curve stop did not return to Idle");
    std::lock_guard<std::mutex> lock(board->mutex);
    Require(board->commands.contains(u"start position"_s) &&
                board->commands.contains(u"ref sine pos 0.5 0.5 ff=1"_s) &&
                board->commands.contains(u"stream on 200"_s) &&
                board->commands.contains(u"stream off"_s),
            "ref curve real protocol command sequence mismatch");
  }
}

void TestRefCurveSimulatedPhysics() {
  const auto runOnce = [](bool ffEnabled) {
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(true, true);
    guide::SpinTarget target;
    target.mode = guide::SpinMode::Outer;
    target.outerLoop = guide::SpinOuterLoop::Position;
    target.outerCmd = guide::SpinOuterCmd::Position;
    target.excitation = guide::SpinExcitation::Sine;
    target.durationMode = guide::SpinDurationMode::Continuous;
    target.durationSec = 8.0;
    target.refCurve.posAmpTurns = 0.2;
    target.refCurve.freqHz = 1.0;
    target.refCurve.rampSec = 0.2;
    target.refCurve.feedforward = ffEnabled;
    target.parameters = {{u"outer_loop_mode"_s, 1},
                         {u"velocity_kp"_s, 0.5},
                         {u"cascade_position_kp"_s, 10.0},
                         {u"trajectory_velocity_turns_s"_s, 15.0},
                         {u"trajectory_accel_turns_s2"_s, 80.0},
                         {u"pll_filter_hz"_s, 400.0},
                         {u"torque_constant_nm_per_a"_s, 0.12},
                         {u"torque_limit_nm"_s, 0.6},
                         {u"velocity_limit_turns_s"_s, 20.0},
                         {u"current_limit_a"_s, 2.0}};
    ctrl.setSimulatedParameters(target.parameters);

    QVector<guide::RefCurveSample> trace;
    QObject::connect(&ctrl, &guide::SpinController::telemetryUpdated,
                     [&](const guide::SpinTelemetry& tel) {
                       trace.push_back({tel.timeSec, tel.posTurns,
                                        tel.posRefTurns, tel.currentLimited});
                     });
    ctrl.startSpin(target);
    Require(
        ctrl.phase() == guide::SpinPhase::Running &&
            WaitUntil(
                [&] { return trace.size() >= 60 && trace.last().t >= 1.25; },
                8000),
        "simulated sine ref curve did not advance cleanly");
    ctrl.stopSpin();
    Require(WaitUntil([&] { return ctrl.phase() == guide::SpinPhase::Idle; }),
            "simulated sine ref curve did not stop cleanly");
    return guide::computeRefCurveMetrics(trace, guide::RefCurveKind::Sine, 1.0,
                                         0.2);
  };

  const auto withFf = runOnce(true);
  const auto noFf = runOnce(false);
  if (!(withFf.hasData && withFf.inSteady && withFf.hasHarmonic &&
        noFf.hasData && noFf.inSteady && noFf.hasHarmonic &&
        withFf.rmsErr < noFf.rmsErr)) {
    std::fprintf(stderr,
                 "sim ff check failed: ffOn(rms=%.5f lag=%.2f amp=%.1f) "
                 "ffOff(rms=%.5f lag=%.2f amp=%.1f)\n",
                 withFf.rmsErr, withFf.phaseLagDeg.value_or(0.0),
                 withFf.ampRatioPct.value_or(0.0), noFf.rmsErr,
                 noFf.phaseLagDeg.value_or(0.0),
                 noFf.ampRatioPct.value_or(0.0));
  }
  Require(withFf.hasData && withFf.inSteady && withFf.hasHarmonic &&
              noFf.hasData && noFf.inSteady && noFf.hasHarmonic &&
              withFf.rmsErr < noFf.rmsErr,
          "simulated feedforward must reduce steady-state sine tracking error");
}

void TestRefCurveMetricsResetOnLiveFfToggle() {
  GuideSpinViewModel vm;
  vm.setPageActive(true);
  vm.setConnectionState(true, false, false, false, u"串口 COM9"_s);
  const QJsonObject status{{u"ok"_s, true},         {u"state"_s, u"idle"_s},
                           {u"pwm"_s, 0},           {u"armed"_s, 0},
                           {u"fault"_s, 0},         {u"board_fault"_s, 0},
                           {u"encoder_valid"_s, 1}, {u"outer_loop_mode"_s, 1}};
  const QJsonObject ready{
      {u"position"_s,
       QJsonObject{{u"ready"_s, true}, {u"reason"_s, u"ready"_s}}}};
  auto params = vm.currentTarget().parameters;
  params.insert(u"outer_loop_mode"_s, 1);
  params.insert(u"velocity_kp"_s, 0.6);
  params.insert(u"cascade_position_kp"_s, 18.0);
  params.insert(u"trajectory_velocity_turns_s"_s, 15.0);
  params.insert(u"torque_constant_nm_per_a"_s, 0.12);
  params.insert(u"torque_limit_nm"_s, 0.6);
  params.insert(u"velocity_limit_turns_s"_s, 20.0);
  vm.applyLoadedParameters(params);
  vm.setDeviceReadback({{u"fw"_s, 5}}, status, ready);
  vm.setMode(2);
  vm.setExcitation(2);
  vm.setRefSlotValue(1, 1.0, false);
  vm.setRefSlotValue(0, 0.5, false);
  vm.commitIdlePreviewAndTarget(false);

  const auto positionPointCount = [&]() -> int {
    return CurvePointCount(CurveNamed(vm.scopePlot(), u"实测位置"_s));
  };

  // 启动运行并注入含饱和的前半段（前馈开，大误差 + 限幅）。
  vm.setSpinPhase(guide::SpinPhase::Running, u"运行中"_s);
  constexpr double kPi = 3.14159265358979323846;
  constexpr double kOmega = 2.0 * kPi * 1.0;
  for (int i = 0; i <= 80; ++i) {
    const double t = 0.025 * i;  // 0 .. 2.0 s
    guide::SpinTelemetry pt;
    pt.timeSec = t;
    pt.encoderValid = true;
    pt.posRefTurns = 0.5 * std::sin(kOmega * t);
    pt.posTurns = 0.25 * std::sin(kOmega * t - 0.5);
    pt.speedRefRps = 0.5 * kOmega * std::cos(kOmega * t);
    pt.speedRps = 0.25 * kOmega * std::cos(kOmega * t - 0.5);
    pt.currentLimited = (i == 70 || i == 80);
    vm.appendTelemetry(pt);
  }
  Require(WaitUntil([&] {
            return vm.refTagText() == u"正弦 · 前馈开"_s &&
                   vm.refSatVisible() && positionPointCount() >= 81;
          }),
          "pre-toggle metrics must reflect feedforward on and saturation");

  // 运行中关闭前馈：保留已有波形点，重置指标与饱和锁存。
  const int preTogglePoints = positionPointCount();
  vm.setRefFeedforward(false);
  Require(vm.refTagText() == u"正弦 · 纯反馈"_s && !vm.refSatVisible(),
          "live toggle must switch tag and clear pre-toggle saturation");
  Require(positionPointCount() >= preTogglePoints,
          "live toggle must preserve existing waveform trace");

  // 注入切换后 0.25 s 过渡 + 2.0 s 稳态干净纯反馈数据（零误差、无饱和）。
  for (int i = 81; i <= 170; ++i) {
    const double t = 0.025 * i;  // 2.025 .. 4.25 s
    guide::SpinTelemetry pt;
    pt.timeSec = t;
    pt.encoderValid = true;
    pt.posRefTurns = 0.5 * std::sin(kOmega * t);
    pt.posTurns = (i <= 90) ? 0.0 : pt.posRefTurns;
    pt.speedRefRps = 0.5 * kOmega * std::cos(kOmega * t);
    pt.speedRps = (i <= 90) ? 0.0 : pt.speedRefRps;
    pt.currentLimited = false;
    vm.appendTelemetry(pt);
  }
  Require(
      WaitUntil([&] {
        return vm.refPeakText() == u"Peak ±0.000 rev"_s &&
               vm.refLagText().contains(u"+0.0°"_s) && !vm.refSatVisible() &&
               positionPointCount() >= 171;
      }),
      "post-toggle steady metrics must exclude pre-toggle and settle error");

  // 停机后再切换前馈按钮，不得篡改已完成试转的标签和指标。
  vm.setSpinPhase(guide::SpinPhase::Idle, u"待机"_s);
  const QString finishedPeak = vm.refPeakText();
  vm.setRefFeedforward(true);
  Require(
      vm.refTagText() == u"正弦 · 纯反馈"_s && vm.refPeakText() == finishedPeak,
      "idle ff toggle must not overwrite finished run tag or metrics");
}

void TestScopeHeaderOfflineRefFreezeAndClear() {
  GuideSpinViewModel vm;
  vm.setPageActive(true);
  auto* plot = vm.scopePlot();
  auto* iqCurve = CurveNamed(plot, u"电流 Iq"_s);
  auto* iqRefCurve = CurveNamed(plot, u"电流参考"_s);
  Require(iqCurve && iqRefCurve, "missing spin scope series");
  Require(vm.showOfflineHint() && CurvePointCount(iqCurve) == 0 &&
              CurvePointCount(iqRefCurve) == 0,
          "offline spin scope must show centered hint without fake 0 trace");

  vm.setConnectionState(true, true, false, false, u"模拟"_s);
  iqRefCurve = CurveNamed(plot, u"电流参考"_s);
  Require(!vm.showOfflineHint() && vm.showRefTraces() &&
              CurvePointCount(iqRefCurve) >= 1 &&
              std::isfinite(CurveSample(iqRefCurve, 0).y()),
          "connected spin scope must hide offline hint and show reference");

  vm.setShowRefTraces(false);
  iqRefCurve = CurveNamed(plot, u"电流参考"_s);
  bool anyFiniteRef = false;
  for (int i = 0; i < CurvePointCount(iqRefCurve); ++i) {
    if (std::isfinite(CurveSample(iqRefCurve, i).y())) anyFiniteRef = true;
  }
  Require(!vm.showRefTraces() && !anyFiniteRef,
          "unchecking reference toggle must hide reference curves");
  vm.setShowRefTraces(true);
  iqRefCurve = CurveNamed(plot, u"电流参考"_s);
  Require(vm.showRefTraces() && CurvePointCount(iqRefCurve) >= 1 &&
              std::isfinite(CurveSample(iqRefCurve, 0).y()),
          "rechecking reference toggle must restore reference curves");

  vm.setExcitation(1);
  iqRefCurve = CurveNamed(plot, u"电流参考"_s);
  Require(CurvePointCount(iqRefCurve) > 2,
          "step excitation idle preview must generate square-wave corners");

  vm.setSpinPhase(guide::SpinPhase::Running);
  guide::SpinTelemetry first;
  first.timeSec = 1.0;
  first.elapsedSec = 1.0;
  first.iqA = 0.4;
  first.encoderValid = true;
  vm.appendTelemetry(first);
  Require(WaitUntil([&] {
            const auto* c = CurveNamed(plot, u"电流 Iq"_s);
            return CurvePointCount(c) == 1 && CurveSample(c, 0).x() == 1.0;
          }),
          "first telemetry sample must render before freezing");

  vm.setScopeFrozen(true);
  Require(vm.scopeFrozen() && vm.scopeTitle().contains(u"已定格"_s),
          "freeze button must update scope title badge");

  guide::SpinTelemetry newer;
  newer.timeSec = 5.0;
  newer.elapsedSec = 5.0;
  newer.iqA = 1.5;
  newer.encoderValid = true;
  vm.appendTelemetry(newer);
  QEventLoop settle;
  QTimer::singleShot(60, &settle, &QEventLoop::quit);
  settle.exec();
  iqCurve = CurveNamed(plot, u"电流 Iq"_s);
  Require(
      CurvePointCount(iqCurve) == 1 && CurveSample(iqCurve, 0).x() == 1.0,
      "frozen scope must retain the frozen snapshot while telemetry arrives");
  Require(vm.kpiVal0() == u"+1.50 A"_s,
          "KPI cards must keep updating while scope is frozen");

  vm.setScopeFrozen(false);
  Require(WaitUntil([&] {
            const auto* c = CurveNamed(plot, u"电流 Iq"_s);
            const int n = CurvePointCount(c);
            return n >= 2 && CurveSample(c, n - 1).x() == 5.0;
          }),
          "unfreezing scope must catch up to live samples");

  vm.setSpinPhase(guide::SpinPhase::Idle);
  Require(vm.canClearScope() && vm.scopeTitle() == u"上次运行"_s,
          "clear button must enable for retained idle trace");
  vm.clearScopeTrace();
  Require(!vm.canClearScope() && vm.scopeTitle() == u"待机预览"_s,
          "clearing trace must restore idle preview and disable clear button");
  Require(!vm.canExportScope() && !vm.canResetScopeView(),
          "empty preview must disable export and reset view buttons");
}

void TestScopeResetViewAndCsvExport() {
  GuideSpinViewModel vm;
  vm.setPageActive(true);
  vm.setConnectionState(true, false, false, false, u"串口"_s);
  vm.setMode(1);
  vm.setSpinPhase(guide::SpinPhase::Running);

  for (int i = 0; i < 6; ++i) {
    guide::SpinTelemetry s;
    s.timeSec = 1.0 + i * 0.01;
    s.elapsedSec = i * 0.01;
    s.iqA = 0.25 + i * 0.05;
    s.iqRefA = 0.5;
    s.idA = -0.02;
    s.vqV = 1.1;
    s.speedRps = 2.0 + i * 0.2;
    s.speedRefRps = 3.0;
    s.posTurns = 0.1 * i;
    s.posRefTurns = 0.15 * i;
    s.encoderValid = true;
    s.currentLimited = (i == 4);
    s.voltageLimited = (i == 5);
    s.sampleRateHz = 100;
    s.uartStream = true;
    vm.appendTelemetry(s);
  }
  Require(WaitUntil([&] {
            const auto* c = CurveNamed(vm.scopePlot(), u"电流 Iq"_s);
            return CurvePointCount(c) == 6;
          }),
          "telemetry batch must populate 6 scope samples");

  vm.setSpinPhase(guide::SpinPhase::Idle);
  auto* plot = vm.scopePlot();
  Require(
      plot->trackCount() == 3 && !vm.canResetScopeView() && vm.canExportScope(),
      "idle trace must enable export and keep reset disabled before zoom");

  const auto origX = plot->visibleTimeRange();
  const std::array<std::pair<double, double>, 3> origY{
      plot->trackYRange(0), plot->trackYRange(1), plot->trackYRange(2)};
  plot->addCursorAt(1.02);

  // 逐轨缩放纵轴并平移时间轴，验证一键复位还原全部 3 轨且保留样点与游标。
  for (int tr = 0; tr < 3; ++tr) {
    plot->zoomTrack(tr, 0.5, 0.5, 0.25, tr == 0, true);
  }
  plot->panTime(0.2);
  Require(vm.canResetScopeView() && plot->visibleTimeRange() != origX &&
              plot->trackYRange(0) != origY[0] &&
              plot->trackYRange(1) != origY[1] &&
              plot->trackYRange(2) != origY[2],
          "manual zoom/pan must alter all 3 tracks and enable reset button");

  vm.resetScopeView();
  Require(!vm.canResetScopeView() && plot->visibleTimeRange() == origX &&
              plot->trackYRange(0) == origY[0] &&
              plot->trackYRange(1) == origY[1] &&
              plot->trackYRange(2) == origY[2],
          "resetScopeView must restore X and all 3 Y track ranges");
  const auto* iqAfter = CurveNamed(plot, u"电流 Iq"_s);
  Require(CurvePointCount(iqAfter) == 6 &&
              std::abs(CurveSample(iqAfter, 5).y() - 0.5) < 1e-6 &&
              plot->cursorCount() >= 1 &&
              std::abs(plot->cursorTimeAt(0) - 1.02) < 1e-9,
          "resetScopeView must preserve scope points and cursors");

  // 定格快照后追加新点，验证导出的是定格快照且可被 wave::load() 完整回读。
  QTemporaryDir tmp;
  Require(tmp.isValid(), "temporary dir for scope CSV export must be valid");
  vm.setScopeFrozen(true);
  guide::SpinTelemetry extra;
  extra.timeSec = 2.0;
  extra.iqA = 9.9;
  extra.encoderValid = true;
  vm.appendTelemetry(extra);
  QEventLoop settle;
  QTimer::singleShot(40, &settle, &QEventLoop::quit);
  settle.exec();

  const QString frozenCsv = tmp.filePath(u"frozen.csv"_s);
  Require(vm.exportScopeCsvPath(frozenCsv),
          "exportScopeCsvPath must succeed for frozen run trace");
  QString loadErr;
  const auto loaded = wave::load(frozenCsv, loadErr);
  Require(
      loaded.has_value() && loadErr.isEmpty() && loaded->captures.size() == 1 &&
          loaded->captures.front().times.size() == 6,
      qPrintable(u"exported CSV must reload cleanly in wave::load: %1"_s.arg(
          loadErr)));
  QFile csvFile(frozenCsv);
  Require(csvFile.open(QIODevice::ReadOnly), "exported CSV must be readable");
  const QString text = QString::fromUtf8(csvFile.readAll());
  Require(text.startsWith(u"label,sample,tick,time_s,iq,iq_ref,id,vq,velocity,"
                          "velocity_ref,position,position_ref,position_error,"
                          "current_limited,voltage_limited\n"_s) &&
              text.contains(u"spin_current,4,"_s) && !text.contains(u"9.9"_s) &&
              text.contains(u",-0.02,1.1,"_s),
          "frozen export must contain full raw telemetry columns without "
          "post-freeze samples");
  Require(vm.progressText().contains(u"已导出 6 点遥测"_s),
          "exportScopeCsvPath must report exported sample count in status");

  // 解冻后导出应包含新增第 7 点。
  vm.setScopeFrozen(false);
  const QString liveCsv = tmp.filePath(u"live.csv"_s);
  const auto res = vm.exportScopeCsv(liveCsv);
  Require(res.ok && res.samples == 7 && !res.frozen,
          "unfrozen export must include newly appended telemetry sample");
}

void TestImpedanceRenewPacingAndScopeCadence() {
  // 1. 100 Hz 阻抗续租配合 2 ms RTT 延迟下，锁相调度不应把 RTT 累加成 67 Hz。
  {
    auto board = std::make_shared<FakeBoardState>();
    board->impedanceExchangeDelayMs = 2;
    board->ram.insert(u"torque_limit_nm"_s, 0.6);
    board->ram.insert(u"velocity_limit_turns_s"_s, 20.0);
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, true);
    guide::SpinTarget target;
    target.mode = guide::SpinMode::Outer;
    target.outerLoop = guide::SpinOuterLoop::Impedance;
    target.durationMode = guide::SpinDurationMode::Continuous;
    target.streamRateHz = 200;
    target.impedance = {0.0, 0.0, 0.0, 0.0, 0.0, 100};
    ctrl.startSpin(target,
                   [board] { return std::make_unique<FakeConsole>(board); });
    Require(
        WaitUntil([&] { return ctrl.phase() == guide::SpinPhase::Running; }),
        "impedance pacing test did not enter Running");
    QElapsedTimer runClock;
    runClock.start();
    while (runClock.elapsed() < 400) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
      QThread::msleep(5);
    }
    const qint64 elapsedMs = runClock.elapsed();
    ctrl.stopSpin();
    Require(WaitUntil([&] { return ctrl.phase() == guide::SpinPhase::Idle; }),
            "impedance pacing test did not stop cleanly");
    std::lock_guard<std::mutex> lock(board->mutex);
    int impCount = 0;
    for (const QString& cmd : std::as_const(board->commands)) {
      if (cmd.startsWith(u"impedance "_s)) ++impCount;
    }
    // 放宽下限以避开 Windows 调度抖动；同时确保不退回 ping 保活。
    const double avgPeriodMs =
        impCount > 1 ? double(elapsedMs) / double(impCount - 1) : 1e9;
    Require(
        impCount >= 15 && avgPeriodMs <= 35.0 &&
            !board->commands.contains(u"ping"_s),
        qPrintable(u"impedance renew pacing degraded: %1 commands in %2 ms"_s
                       .arg(impCount)
                       .arg(elapsedMs)));
  }

  // 2. 验证连续喂数下实时示波重绘被有效合并，且页面隐藏后不再触发重绘。
  {
    GuideSpinViewModel vm;
    vm.setPageActive(true);
    vm.setSpinPhase(guide::SpinPhase::Running);
    int redraws = 0;
    QObject::connect(vm.scopePlot(), &WavePlotController::redrawNeeded,
                     [&] { ++redraws; });
    constexpr int kSampleCount = 40;
    QEventLoop loop;
    QTimer feedTimer;
    feedTimer.setInterval(5);
    int idx = 0;
    QObject::connect(&feedTimer, &QTimer::timeout, &loop, [&] {
      guide::SpinTelemetry tel;
      tel.timeSec = ++idx * 0.005;
      tel.elapsedSec = tel.timeSec;
      tel.sampleRateHz = 500;
      tel.iqA = std::sin(tel.timeSec * 20.0);
      tel.encoderValid = true;
      vm.appendTelemetry(tel);
      if (idx >= kSampleCount) {
        feedTimer.stop();
        QTimer::singleShot(40, &loop, &QEventLoop::quit);
      }
    });
    feedTimer.start();
    loop.exec();
    Require(
        redraws >= 2 && redraws < kSampleCount,
        qPrintable(u"scope live redraw must coalesce samples: %1 / %2"_s.arg(
            redraws, kSampleCount)));

    const int redrawsBeforeHide = redraws;
    vm.setPageActive(false);
    for (int i = 0; i < 10; ++i) {
      guide::SpinTelemetry tel;
      tel.timeSec = ++idx * 0.005;
      tel.elapsedSec = tel.timeSec;
      tel.sampleRateHz = 500;
      tel.iqA = std::sin(tel.timeSec * 20.0);
      tel.encoderValid = true;
      vm.appendTelemetry(tel);
    }
    QEventLoop hiddenWait;
    QTimer::singleShot(60, &hiddenWait, &QEventLoop::quit);
    hiddenWait.exec();
    Require(redraws == redrawsBeforeHide,
            "hidden spin page must not trigger live scope redraws");
  }
}

void TestSafetyEstopReprobeAndShutdown() {
  // D4：reprobe 无法确认安全空闲或通信异常时必须进入 Uncertain。
  {
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, false);
    ctrl.reprobe([] {
      auto state = std::make_shared<FakeBoardState>();
      state->pwm = 1;
      state->state = u"current"_s;
      return std::make_unique<FakeConsole>(state);
    });
    Require(WaitUntil([&] { return !ctrl.isBusy(); }, 2000),
            "reprobe running status finishes");
    Require(ctrl.phase() == guide::SpinPhase::Uncertain,
            "reprobe running status transitions to Uncertain");
  }
  {
    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, false);
    ctrl.reprobe([] {
      auto state = std::make_shared<FakeBoardState>();
      state->throwOnNextExchange = true;
      state->throwOnStopConfirm = true;
      return std::make_unique<FakeConsole>(state);
    });
    Require(WaitUntil([&] { return !ctrl.isBusy(); }, 2000),
            "reprobe throwing finishes");
    Require(ctrl.phase() == guide::SpinPhase::Uncertain,
            "reprobe error transitions to Uncertain");
  }

  // D2：requestEmergencyStopAsync 回传真实写出结果，不得假成功。
  {
    struct EstopFailConsole final : public bench::Console {
      explicit EstopFailConsole(bool ok) : ok_(ok) {}
      bench::Row exchange(const QString& cmd, int) override {
        if (cmd == u"status"_s) {
          return {{u"ok"_s, true},
                  {u"state"_s, u"fault"_s},
                  {u"pwm"_s, 0},
                  {u"armed"_s, 0}};
        }
        return {{u"ok"_s, true}};
      }
      bool emergencyStop() override { return ok_; }
      bool ok_;
    };

    guide::SpinController ctrl;
    ctrl.setSimulatedMode(false, false);
    bool doneCalled = false;
    bool gotSent = true;
    ctrl.requestEmergencyStopAsync(
        [&](bool sent, const QString&) {
          doneCalled = true;
          gotSent = sent;
        },
        [] { return std::make_unique<EstopFailConsole>(false); });
    Require(WaitUntil([&] { return doneCalled && !ctrl.isBusy(); }, 2000),
            "async estop failure finishes");
    Require(!gotSent && ctrl.phase() == guide::SpinPhase::Uncertain,
            "async estop failure reports false and enters Uncertain");

    doneCalled = false;
    gotSent = false;
    ctrl.requestEmergencyStopAsync(
        [&](bool sent, const QString&) {
          doneCalled = true;
          gotSent = sent;
        },
        [] { return std::make_unique<EstopFailConsole>(true); });
    Require(WaitUntil([&] { return doneCalled && !ctrl.isBusy(); }, 2000),
            "async estop success finishes");
    Require(gotSent && ctrl.phase() == guide::SpinPhase::Fault,
            "async estop success reports true and confirms Fault");
  }

  // D1：SpinController 析构时阻塞的短任务经协作取消正常退出。
  {
    std::atomic_bool entered{false};
    std::atomic_bool exitedCleanly{false};
    struct BlockingReadConsole final : public bench::Console {
      BlockingReadConsole(std::atomic_bool& enteredFlag,
                          std::atomic_bool& exitedFlag)
          : entered_(enteredFlag), exited_(exitedFlag) {}
      ~BlockingReadConsole() override { exited_.store(true); }
      bench::Row exchange(const QString& cmd, int) override {
        entered_.store(true);
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 5000) {
          // 触发基类 checkEmergencyStop / checkCancelled。
          try {
            bench::Console::exchange(cmd, 50);
          } catch (const std::runtime_error& e) {
            if (QString::fromUtf8(e.what()).contains(u"取消"_s) ||
                QString::fromUtf8(e.what()).contains(u"急停"_s)) {
              throw;
            }
          }
          QThread::msleep(10);
        }
        return {{u"ok"_s, true}, {u"value"_s, 1.0}};
      }
      bool emergencyStop() override { return true; }
      std::atomic_bool& entered_;
      std::atomic_bool& exited_;
    };

    {
      guide::SpinController ctrl;
      ctrl.setSimulatedMode(false, false);
      ctrl.readParameters(
          [&] {
            return std::make_unique<BlockingReadConsole>(entered,
                                                         exitedCleanly);
          },
          {u"bus_voltage_v"_s});
      Require(WaitUntil([&] { return entered.load(); }, 2000),
              "blocking readParameters started");
    }
    Require(exitedCleanly.load(),
            "SpinController destructor cancels worker cooperatively");
  }
}

void TestErrorTrackFitsInsideScopeCard() {
  ThemeManager theme;
  ThemeManager::setGlobalInstance(&theme);
  GuideSpinViewModel vm;
  {
    QQuickView view;
    view.setResizeMode(QQuickView::SizeRootObjectToView);
    view.setInitialProperties({{u"viewModel"_s, QVariant::fromValue(&vm)}});
    view.loadFromModule(u"PhaseChord"_s, u"GuideSpinView"_s);
    Require(view.status() == QQuickView::Ready,
            "GuideSpinView QML failed to load for "
            "TestErrorTrackFitsInsideScopeCard");
    view.resize(1280, 650);
    view.show();
    SettleEvents();

    vm.setConnectionState(true, true, false, false, u"模拟"_s);
    vm.setMode(2);
    vm.setExcitation(2);
    vm.showMessage(u"定时试转已完成"_s);
    vm.setShowErrorTrack(false);
    SettleEvents();
    Q_UNUSED(view.grabWindow());
    SettleEvents(2);

    auto* scopeCard = Item(view, u"spinScopeCard"_s);
    auto* wavePlotItem = Item(view, u"spinWavePlot"_s);
    auto* scopeLegend = Item(view, u"spinScopeLegend"_s);
    auto* metaBar = Item(view, u"spinMetaBar"_s);
    Require(scopeCard && wavePlotItem && scopeLegend && metaBar,
            "missing GuideSpin scope layout items");

    const double height3Tracks = scopeCard->height();

    vm.setShowErrorTrack(true);
    SettleEvents();
    Q_UNUSED(view.grabWindow());
    SettleEvents(2);

    // 宽窗下开启误差轨应保持一屏高度不膨胀。
    Require(scopeCard->height() <= height3Tracks + 1.0,
            "enabling error track must not expand wide scope card height");

    const auto collectTracks = [&] {
      QList<GpuWaveTrackItem*> out;
      std::function<void(QQuickItem*)> walk = [&](QQuickItem* n) {
        if (!n) return;
        if (auto* tr = qobject_cast<GpuWaveTrackItem*>(n)) out.append(tr);
        for (auto* c : n->childItems()) walk(c);
      };
      walk(wavePlotItem);
      return out;
    };

    for (const QSize sz : {QSize(1280, 650), QSize(960, 650)}) {
      view.resize(sz);
      SettleEvents();
      Q_UNUSED(view.grabWindow());
      SettleEvents(2);

      Require(vm.scopePlot() && vm.scopePlot()->trackCount() == 4,
              "error track mode must expose 4 WavePlot tracks");
      const auto trackItems = collectTracks();
      Require(trackItems.size() == 4, "expected 4 GpuWaveTrackItem canvases");

      auto* xAxis = Item(view, u"wavePlotXAxis"_s);
      Require(xAxis != nullptr, "missing wavePlotXAxis item");

      const double xAxisTop = xAxis->mapToScene(QPointF(0.0, 0.0)).y();
      const double xAxisBottom =
          xAxis->mapToScene(QPointF(0.0, xAxis->height())).y();
      const double wavePlotBottom =
          wavePlotItem->mapToScene(QPointF(0.0, wavePlotItem->height())).y();
      const double legendTop = scopeLegend->mapToScene(QPointF(0.0, 0.0)).y();
      const double legendBottom =
          scopeLegend->mapToScene(QPointF(0.0, scopeLegend->height())).y();
      const double scopeCardBottom =
          scopeCard->mapToScene(QPointF(0.0, scopeCard->height())).y();
      const double metaBarTop = metaBar->mapToScene(QPointF(0.0, 0.0)).y();

      for (const auto* tr : trackItems) {
        Require(tr->height() >= 48.0,
                "4-track compact wave height must stay >= 48 px");
        const double trackBottom =
            tr->mapToScene(QPointF(0.0, tr->height())).y();
        Require(trackBottom <= xAxisTop + 0.5,
                "wave track must not overlap shared x-axis");
      }

      // 校验共享时间轴完整留在画布内，且不与底栏或下方状态条重叠。
      Require(xAxisBottom <= wavePlotBottom + 0.5,
              "shared x-axis must fit inside spinWavePlot");
      Require(xAxisBottom <= legendTop + 0.5,
              "shared x-axis must not overlap scope legend bar");
      Require(legendBottom <= scopeCardBottom + 0.5,
              "scope legend bar must stay inside spinScopeCard");
      Require(scopeCardBottom <= metaBarTop + 0.5,
              "spinScopeCard must not overlap spinMetaBar");
    }
  }
  ThemeManager::setGlobalInstance(nullptr);
}

void RunPanelSuite() {
  TestIdlePreviewCoalescesEditing();
  TestLiveScopeUsesWindowAndRetainsHistory();
  TestTelemetryRedrawFollowsVisibility();
  TestOuterZeroReadbackAndReadiness();
  TestSimulatedCascadeReadiness();
  TestParameterReadbackPreservesDraft();
  TestRamFeedbackAndProtection();
  TestRamFeedbackStaysInOriginatingGroup();
  TestIdlePreviewRefresh();
  TestFinePrecisionAndTrimmedFormatting();
  TestLiveVoltageDragKeepsControlLayoutStable();
  TestPanelSafetyAndWavePlot();
  TestStyledPanelLayout();
  TestScopeHeaderOfflineRefFreezeAndClear();
  TestScopeResetViewAndCsvExport();
  TestErrorTrackFitsInsideScopeCard();
}

void RunProtocolSuite() {
  TestControllerRealProtocols();
  TestLostStartReplyKeepsOutputUncertain();
  TestCascadeMotionPreflight();
  TestStopDuringPreflight();
  TestCancelWhileWaitingForStartReply();
  TestStoppedFaultAndSlowRamp();
  TestRejectedStopReportsConfirmedFault();
  TestPartialParameterWriteReadback();
  TestEmergencyDuringStopRamp();
  TestSimulatedVelocityReference();
  TestSimulatedCascadeMotionPreflight();
  TestFaultClearBoundary();
  TestSimulatedRunAndRunningWriteLock();
  TestSaveToFlashBoundary();
  TestUartStreamSpin();
}

void RunImpedanceSuite() {
  TestImpedancePanelAndIsolation();
  TestImpedanceRealProtocolAndStream();
  TestImpedanceSimulatedPhysicsAndPoke();
  TestImpedanceRenewPacingAndScopeCadence();
}

void RunRefCurveSuite() {
  TestRefCurveMathAndMetrics();
  TestRefCurvePanelAndErrorTrack();
  TestRefCurveRealProtocolAndLiveFf();
  TestRefCurveSimulatedPhysics();
  TestRefCurveMetricsResetOnLiveFfToggle();
}

}  // namespace

int main(int argc, char** argv) {
  QQuickStyle::setStyle(u"Basic"_s);
  QGuiApplication app(argc, argv);
  if (QGuiApplication::platformName() == u"offscreen"_s) {
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
  }
  const QStringList args = app.arguments();
  if (args.contains(u"--idle-preview"_s)) {
    TestIdlePreviewCoalescesEditing();
    return 0;
  }
  if (args.contains(u"--live-window"_s)) {
    TestLiveScopeUsesWindowAndRetainsHistory();
    return 0;
  }
  const int suiteIdx = args.indexOf(u"--suite"_s);
  if (suiteIdx >= 0) {
    Require(suiteIdx + 1 < args.size(), "--suite requires a suite name");
    const QString suite = args.at(suiteIdx + 1);
    if (suite == u"panel"_s) {
      RunPanelSuite();
    } else if (suite == u"protocol"_s) {
      RunProtocolSuite();
    } else if (suite == u"impedance"_s) {
      RunImpedanceSuite();
    } else if (suite == u"ref-curve"_s) {
      RunRefCurveSuite();
    } else if (suite == u"safety"_s) {
      TestSafetyEstopReprobeAndShutdown();
    } else {
      Require(false, "unknown guide_spin_test suite");
    }
    return 0;
  }
  RunPanelSuite();
  RunProtocolSuite();
  RunImpedanceSuite();
  RunRefCurveSuite();
  TestSafetyEstopReprobeAndShutdown();
  return 0;
}
