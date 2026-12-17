/** @file guide_spin_test.cpp
 *  @brief 电机试转面板安全性与控制器状态机、串口协议顺序及停机调参单元测试。
 */

#include <qwt_legend.h>
#include <qwt_plot.h>
#include <qwt_plot_curve.h>
#include <qwt_scale_div.h>
#include <qwt_scale_draw.h>
#include <qwt_scale_map.h>
#include <qwt_text.h>

#include <QAbstractButton>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QFrame>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollBar>
#include <QSemaphore>
#include <QSlider>
#include <QStyleOptionSlider>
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

#include "appearance/appearance.hpp"
#include "cli/cli.hpp"
#include "communication/stream_wire.h"
#include "hardware_guide/guide_ref_curve.hpp"
#include "hardware_guide/guide_spin_panel.hpp"
#include "hardware_guide/guide_spin_session.hpp"
#include "hardware_guide/hardware_guide_page.hpp"
#include "wave/wave_plot.hpp"

using namespace Qt::StringLiterals;

namespace {

void Require(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", message);
    std::exit(1);
  }
}

template <typename Pred>
bool WaitUntil(Pred&& pred, int timeoutMs = 5000) {
  QElapsedTimer timer;
  timer.start();
  while (!pred() && timer.elapsed() < timeoutMs) {
    QApplication::processEvents(QEventLoop::AllEvents, 20);
  }
  return pred();
}

struct FakeBoardState {
  std::mutex mutex;
  QString boardUid = u"TEST-BOARD"_s;
  int infoFw = 5;
  bool isCan = true;
  bool streamEnabled = false;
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
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->commands.append(command);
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
        state_->streamEnabled = true;
      } else if (command == u"stream off"_s) {
        state_->streamEnabled = false;
      }
      return {{u"ok"_s, true},
              {u"enabled"_s, state_->streamEnabled},
              {u"hz"_s, 200}};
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
      QThread::msleep(static_cast<unsigned long>(std::min(waitMs, 5)));
    }
  }

 private:
  std::shared_ptr<FakeBoardState> state_;
  bench::StreamCallback streamCb_;
};

void TestOuterZeroReadbackAndReadiness() {
  GuideSpinPanel panel;
  panel.resize(1100, 760);
  panel.show();
  panel.setConnectionState(true, false, false, false, u"串口 TEST"_s);
  const QJsonObject status{{u"ok"_s, true},        {u"state"_s, u"idle"_s},
                           {u"pwm"_s, 0},          {u"armed"_s, 0},
                           {u"fault"_s, 0},        {u"board_fault"_s, 0},
                           {u"encoder_valid"_s, 1}};
  const auto readiness = [](bool ready, const QString& reason) {
    return QJsonObject{{u"position"_s, QJsonObject{{u"ready"_s, ready},
                                                   {u"reason"_s, reason}}}};
  };
  panel.setDeviceReadback({}, status, readiness(false, u"torque_constant"_s));
  panel.findChild<QPushButton*>(u"spinModeOuter"_s)->click();
  auto parameters = panel.currentTarget().parameters;
  parameters.insert(u"torque_constant_nm_per_a"_s, 0.0);
  parameters.insert(u"torque_limit_nm"_s, 0.0);
  parameters.insert(u"velocity_limit_turns_s"_s, 0.0);
  panel.applyLoadedParameters(parameters);
  for (const auto& key : {u"torque_constant_nm_per_a"_s, u"torque_limit_nm"_s,
                          u"velocity_limit_turns_s"_s}) {
    auto* editor = panel.findChild<QDoubleSpinBox*>(u"spinParam-"_s + key);
    Require(
        editor && editor->value() == 0.0 &&
            editor->findChild<QLineEdit*>()->text().toDouble() == 0.0,
        "unconfigured outer parameters must display the actual zero readback");
  }
  auto* badge = panel.findChild<QLabel*>(u"spinParamsSync"_s);
  auto* apply = panel.findChild<QPushButton*>(u"spinApplyParams"_s);
  auto* confirm = panel.findChild<QCheckBox*>(u"spinConfirmCheck"_s);
  auto* start = panel.findChild<QPushButton*>(u"spinStartButton"_s);
  auto* banner = panel.findChild<QFrame*>(u"spinBanner"_s);
  auto* bannerText = panel.findChild<QLabel*>(u"spinBannerText"_s);
  auto* bannerAction = panel.findChild<QPushButton*>(u"spinBannerAction"_s);
  auto* outerCascadeBtn =
      panel.findChild<QPushButton*>(u"spinOuterViewCascade"_s);
  auto* outerSingleBtn =
      panel.findChild<QPushButton*>(u"spinOuterViewSingle"_s);
  auto* benchDialog = panel.findChild<QDialog*>(u"spinBenchDialog"_s);
  auto* benchApply = panel.findChild<QPushButton*>(u"spinDialogApplyRam"_s);
  Require(outerCascadeBtn && outerSingleBtn && !outerCascadeBtn->isEnabled() &&
              outerSingleBtn->isChecked() && benchDialog && benchApply,
          "firmware without a cascade mode readback locks to single loop");
  Require(badge->text() == u"RAM 已读回"_s && !apply->isEnabled(),
          "a zero RAM baseline must stay clean without claiming readiness");
  confirm->setChecked(true);
  Require(!start->isEnabled(),
          "an acknowledged torque blocker must still prevent starting");
  Require(bannerText->text().contains(u"缺 3 项"_s) &&
              bannerText->text().contains(u"力矩常数 Kt"_s) &&
              bannerText->text().contains(u"力矩上限"_s) &&
              bannerText->text().contains(u"超速保护阈值"_s) &&
              !bannerText->text().contains(u"R/L"_s),
          "the readiness banner must list all missing outer parameters "
          "at once");
  Require(bannerAction->isVisible() && bannerAction->text() == u"台架参数…"_s,
          "missing Kt must offer a shortcut to the bench dialog");
  bannerAction->click();
  Require(benchDialog->isVisible() &&
              panel.currentTarget().mode == guide::SpinMode::Outer,
          "clicking the Kt shortcut opens bench parameters in outer mode");
  QJsonObject written;
  QObject::connect(&panel, &GuideSpinPanel::writeParametersRequested,
                   [&](const QJsonObject& values) { written = values; });
  benchDialog
      ->findChild<QDoubleSpinBox*>(u"spinParam-torque_constant_nm_per_a"_s)
      ->setValue(0.01);
  Require(!apply->isEnabled() && benchApply->isEnabled(),
          "editing Kt dirties bench parameters without dirtying outer gains");
  benchApply->click();
  Require(written.size() == 1 &&
              written.value(u"torque_constant_nm_per_a"_s).toDouble() == 0.01,
          "applying bench parameters requests the actual Kt write");
  panel.setParameterWritePending();
  panel.notifyParametersWritten(written, {});
  Require(benchDialog->isVisible() &&
              benchDialog->findChild<QLabel*>(u"spinParamsSync"_s)->text() ==
                  u"已写入 RAM"_s,
          "confirmed Kt write remains visible in the bench dialog");
  benchDialog->accept();

  int detailRequests = 0;
  QObject::connect(&panel, &GuideSpinPanel::statusDetailsRequested,
                   [&] { ++detailRequests; });
  panel.setDeviceReadback({}, status, readiness(false, u"future_blocker"_s));
  Require(bannerText->text().contains(u"future_blocker"_s) &&
              !bannerText->text().contains(u"R/L"_s) &&
              bannerAction->text() == u"查看详情"_s,
          "an unknown firmware readiness reason must remain visible verbatim");
  bannerAction->click();
  Require(detailRequests == 1,
          "an unknown readiness blocker offers status details");
  panel.setDeviceReadback({}, status, readiness(true, u"ready"_s));
  Require(!banner->isVisible() && start->isEnabled(),
          "a fresh ready reply must remove the blocker and restore confirmed "
          "starting");

  auto cascadeStatus = status;
  cascadeStatus[u"outer_loop_mode"_s] = 1;
  panel.setDeviceReadback({}, cascadeStatus,
                          readiness(false, u"velocity_kp"_s));
  auto* legacyGain =
      panel.findChild<QDoubleSpinBox*>(u"spinParam-position_kp"_s);
  auto* cascadePosition =
      panel.findChild<QDoubleSpinBox*>(u"spinParam-cascade_position_kp"_s);
  auto* velocityGain =
      panel.findChild<QDoubleSpinBox*>(u"spinParam-velocity_kp"_s);
  auto* velIntegralLimit = panel.findChild<QDoubleSpinBox*>(
      u"spinParam-velocity_integral_limit_nm"_s);
  auto* posNote = panel.findChild<QLabel*>(u"spinParamNote"_s);
  Require(outerCascadeBtn->isEnabled() && outerCascadeBtn->isChecked() &&
              !legacyGain->isVisibleTo(&panel) &&
              cascadePosition->isVisibleTo(&panel) &&
              velocityGain->isVisibleTo(&panel) &&
              velIntegralLimit->isVisibleTo(&panel) && !start->isEnabled() &&
              bannerText->text().contains(u"速度 Kp"_s),
          "cascade shows its own gains including integral limit and readiness");
  panel.applyLoadedParameters({{u"cascade_position_kp"_s, 0},
                               {u"velocity_limit_turns_s"_s, 20.0},
                               {u"torque_limit_nm"_s, 0.6},
                               {u"velocity_kp"_s, 0.02},
                               {u"velocity_ki"_s, 0.01},
                               {u"velocity_integral_limit_nm"_s, 0.3}});
  panel.setDeviceReadback({}, cascadeStatus, readiness(true, u"ready"_s));
  Require(!start->isEnabled() &&
              bannerText->text().contains(u"cascade_position_kp"_s),
          "cascade position target requires its own position gain");
  panel.findChild<QPushButton*>(u"spinOuterVelBtn"_s)->click();
  Require(cascadePosition->isVisibleTo(&panel) &&
              !cascadePosition->isEnabled() && posNote->isVisibleTo(&panel) &&
              velocityGain->isVisibleTo(&panel) && start->isEnabled(),
          "velocity disables cascade position gain in place with explanation");

  // 编辑串联草稿后切到单环视图，二者参数表完全隔离且提示切换到单环。
  velocityGain->setValue(0.05);
  outerSingleBtn->click();
  Require(legacyGain->isVisibleTo(&panel) &&
              !velocityGain->isVisibleTo(&panel) && !start->isEnabled() &&
              !apply->isEnabled() &&
              bannerText->text().contains(u"设备当前使用串联"_s) &&
              bannerAction->text() == u"切换到单环"_s &&
              panel.currentTarget()
                      .parameters.value(u"outer_loop_mode"_s)
                      .toInt() == 1,
          "switching view isolates drafts and blocks start with switch action");
  written = QJsonObject{};
  bannerAction->click();
  Require(written.size() == 1 && written.value(u"outer_loop_mode"_s) == 0,
          "banner switch action uses the idle RAM write path");
  panel.notifyParametersWritten(written, {});
  Require(!confirm->isChecked() && !start->isEnabled(),
          "controller switch resets safety confirmation");
  confirm->setChecked(true);
  Require(start->isEnabled() && panel.currentTarget()
                                        .parameters.value(u"outer_loop_mode"_s)
                                        .toInt() == 0,
          "writeback enables motion with the applied controller");
  outerCascadeBtn->click();
  Require(velocityGain->value() == 0.05 && apply->isEnabled(),
          "returning to cascade preserves its own unwritten draft");
  panel.findChild<QPushButton*>(u"spinResetParams"_s)->click();
  Require(std::abs(velocityGain->value() - 0.02) < 1e-6 && !apply->isEnabled(),
          "resetting cascade reverts only cascade parameters");

  panel.setDeviceReadback({}, cascadeStatus, readiness(true, u"ready"_s));
  panel.setConnectionState(false, false, false, false);
  panel.setConnectionState(true, false, false, false);
  panel.setDeviceReadback({}, status, readiness(true, u"ready"_s));
  Require(
      !outerCascadeBtn->isEnabled() && outerSingleBtn->isChecked() &&
          !panel.currentTarget().parameters.contains(u"outer_loop_mode"_s) &&
          !panel.currentTarget().parameters.contains(
              u"velocity_integral_limit_nm"_s),
      "reconnecting to v2 must discard stale v3/v4 controller support");
  panel.findChild<QPushButton*>(u"spinModeCurrent"_s)->click();
  panel.setDeviceReadback(
      {}, status,
      {{u"current"_s, QJsonObject{{u"ready"_s, false},
                                  {u"reason"_s, u"phase_inductance"_s}}}});
  Require(bannerText->text().contains(u"phase_inductance"_s) &&
              bannerText->text().contains(u"相电感"_s),
          "current mode must show its own specific readiness reason");
}

void TestSimulatedCascadeReadiness() {
  GuideSpinPanel panel;
  panel.setConnectionState(true, true, false, false, u"模拟"_s);
  panel.selectMode(guide::SpinMode::Outer);
  auto* start = panel.findChild<QPushButton*>(u"spinStartButton"_s);
  auto* banner = panel.findChild<QLabel*>(u"spinBannerText"_s);
  panel.findChild<QCheckBox*>(u"spinConfirmCheck"_s)->setChecked(true);
  Require(!start->isEnabled() && banner->text().contains(u"缺 2 项"_s) &&
              banner->text().contains(u"速度 Kp"_s) &&
              banner->text().contains(u"位置 Kp"_s),
          "standalone simulation lists all missing cascade gains");
  panel.notifyParametersWritten({{u"velocity_kp"_s, 0.02}}, {});
  Require(!start->isEnabled() && banner->text().contains(u"缺 1 项"_s) &&
              banner->text().contains(u"位置 Kp"_s),
          "writing velocity gain narrows remaining missing items");
  panel.findChild<QPushButton*>(u"spinOuterVelBtn"_s)->click();
  Require(start->isEnabled(), "velocity bypasses the position gain");
  auto* velocity = panel.findChild<QDoubleSpinBox*>(u"spinVelSpeedSpin"_s);
  velocity->setValue(velocity->maximum());
  Require(!start->isEnabled() && banner->text().contains(u"定速目标超出范围"_s),
          "cascade velocity at the hard limit is not a valid target");
  velocity->setValue(0);
  Require(start->isEnabled(), "zero speed is a valid cascade velocity target");
  panel.findChild<QPushButton*>(u"spinOuterPosBtn"_s)->click();
  panel.notifyParametersWritten({{u"cascade_position_kp"_s, 4.0}}, {});
  Require(!start->isEnabled() && banner->text().contains(u"移动限速"_s),
          "cascade position needs a move cap below the hard limit");
  panel.notifyParametersWritten({{u"trajectory_velocity_turns_s"_s, 1.0}}, {});
  Require(start->isEnabled(), "writing a valid move cap enables position");
}

void TestParameterReadbackPreservesDraft() {
  GuideSpinPanel panel;
  panel.setConnectionState(true, true, false, false, u"模拟"_s);
  panel.findChild<QPushButton*>(u"spinModeOuter"_s)->click();
  auto parameters = panel.currentTarget().parameters;
  parameters.insert(u"outer_loop_mode"_s, 0);
  panel.applyLoadedParameters(parameters);
  auto* kp = panel.findChild<QDoubleSpinBox*>(u"spinParam-position_kp"_s);
  auto* ki = panel.findChild<QDoubleSpinBox*>(u"spinParam-position_ki"_s);
  auto* kd = panel.findChild<QDoubleSpinBox*>(u"spinParam-position_kd"_s);
  kp->setValue(0.25);
  kd->setValue(0.08);
  parameters.insert(u"position_kp"_s, 0.15);
  parameters.insert(u"position_ki"_s, 0.05);
  parameters.insert(u"position_kd"_s, 0.03);
  panel.applyLoadedParameters(parameters);
  Require(kp->value() == 0.25 && kd->value() == 0.08 && ki->value() == 0.05,
          "RAM readback must preserve edited fields while updating untouched "
          "editors");
  Require(
      panel.currentTarget().parameters.value(u"position_kp"_s).toDouble() ==
              0.15 &&
          panel.currentTarget().parameters.value(u"position_kd"_s).toDouble() ==
              0.03,
      "preserving a draft must still update the actual applied RAM baseline");
  QJsonObject written;
  QObject::connect(&panel, &GuideSpinPanel::writeParametersRequested,
                   [&](const QJsonObject& values) { written = values; });
  panel.findChild<QPushButton*>(u"spinApplyParams"_s)->click();
  Require(written.size() == 2 &&
              written.value(u"position_kp"_s).toDouble() == 0.25 &&
              written.value(u"position_kd"_s).toDouble() == 0.08,
          "the retained draft must write only fields differing from the "
          "refreshed baseline");
  panel.notifyParametersWritten(written, {});
  Require(
      panel.findChild<QLabel*>(u"spinParamsSync"_s)->text() == u"RAM 已读回"_s,
      "confirmed draft writes must clear the pending changes against the "
      "loaded baseline");
  kp->setValue(0.35);
  panel.setConnectionState(false, true, false, false, u"模拟"_s);
  panel.setConnectionState(true, true, false, false, u"模拟"_s);
  parameters = panel.currentTarget().parameters;
  parameters.insert(u"position_kp"_s, 0.20);
  panel.applyLoadedParameters(parameters);
  Require(kp->value() == 0.35,
          "reconnecting the same source must preserve its unwritten draft");
  panel.setConnectionState(true, true, false, false, u"串口 COM3"_s);
  parameters.insert(u"position_kp"_s, 0.45);
  panel.applyLoadedParameters(parameters);
  Require(kp->value() == 0.45 &&
              panel.findChild<QLabel*>(u"spinParamsSync"_s)->text() ==
                  u"RAM 已读回"_s &&
              !panel.findChild<QPushButton*>(u"spinApplyParams"_s)->isEnabled(),
          "a different source must load its own values without inheriting an "
          "old source's pending draft");
}

void TestRamFeedbackAndProtection() {
  GuideSpinPanel panel;
  panel.setStyleSheet(AppearanceTheme{}.styleSheet());
  panel.resize(900, 760);
  panel.show();
  panel.setConnectionState(true, false, false, false, u"串口 TEST"_s);
  const auto protectionShows = [&](const QString& text) {
    const auto labels = panel.findChildren<QLabel*>(u"spinSubNote"_s);
    return std::any_of(labels.begin(), labels.end(), [&](const QLabel* label) {
      return label->text() == text;
    });
  };
  Require(protectionShows(u"保护 未知"_s),
          "connected transport alone must not report healthy protection");

  const QJsonObject info{{u"board_uid"_s, u"board-a"_s}};
  QJsonObject status{
      {u"ok"_s, true}, {u"state"_s, u"idle"_s}, {u"pwm"_s, 0}, {u"armed"_s, 0}};
  panel.setDeviceReadback(info, status, {});
  Require(
      protectionShows(u"保护 未知"_s),
      "partial status must not imply that unreported fault flags are clear");
  status.insert(u"fault"_s, 0);
  status.insert(u"board_fault"_s, 0);
  panel.setDeviceReadback(info, status, {});
  Require(protectionShows(u"保护 正常"_s),
          "valid idle status reports healthy protection");

  panel.openBenchDialog();
  auto* dialog = panel.findChild<QDialog*>(u"spinBenchDialog"_s);
  auto* badge = dialog->findChild<QLabel*>(u"spinParamsSync"_s);
  auto* note = dialog->findChild<QLabel*>(u"muted"_s);
  const auto normalNote = note->toolTip();
  auto* edit =
      dialog->findChild<QDoubleSpinBox*>(u"spinParam-current_limit_a"_s);
  auto* apply = dialog->findChild<QPushButton*>(u"spinDialogApplyRam"_s);
  auto* banner = panel.findChild<QLabel*>(u"spinBannerText"_s);
  auto* estop = panel.findChild<QPushButton*>(u"spinEstopButton"_s);
  edit->setValue(2.5);
  QApplication::processEvents();
  const auto actionGeometry = apply->geometry();
  panel.setParameterWritePending();
  panel.setConnectionState(true, false, true, false, u"串口 TEST"_s, true);
  Require(
      !apply->isEnabled() && !edit->isEnabled() && estop->isEnabled() &&
          !banner->text().contains(u"其他调试任务"_s),
      "own write must retain operation locks with no unrelated busy banner");
  Require(WaitUntil([&] { return badge->text() == u"写入中…"_s; }),
          "a slow write shows progress in the same dialog");
  Require(apply->geometry() == actionGeometry,
          "pending feedback must keep the dialog action row stable");

  const auto assertFailure = [&](const QString& message, bool uncertain,
                                 const QString& badgeText) {
    panel.notifyParameterWriteFailed(message, uncertain);
    panel.setConnectionState(true, false, false, false, u"串口 TEST"_s);
    QApplication::processEvents();
    Require(dialog->isVisible() && note->isVisible() &&
                note->toolTip() == message &&
                note->accessibleDescription() == message &&
                badge->text() == badgeText && apply->isEnabled() &&
                edit->value() == 2.5,
            "failed writes preserve the draft and expose the full reason");
    Require(apply->geometry() == actionGeometry,
            "failure notes must keep the dialog action row stable");
  };
  assertFailure(u"RAM 写入失败：设备拒绝写入"_s, false, u"写入失败"_s);
  panel.setParameterWritePending();
  assertFailure(u"RAM 读回失败：设备未返回参数值\n"_s.repeated(20), true,
                u"读回未确认"_s);

  panel.setParameterWritePending();
  panel.notifyParametersWritten({{u"current_limit_a"_s, 2.5}}, {});
  panel.setConnectionState(true, false, true, false, u"串口 TEST"_s, true);
  status.insert(u"bus_voltage_v"_s, 24.0);
  panel.setDeviceReadback(info, status, {});
  panel.setConnectionState(true, false, false, false, u"串口 TEST"_s);
  Require(dialog->isVisible() && note->toolTip() == normalNote &&
              badge->text() == u"已写入 RAM"_s,
          "ordinary status reads must retain confirmed RAM feedback");

  panel.setConnectionState(true, false, true, false, u"串口 TEST"_s, true);
  status.insert(u"board_fault"_s, 1);
  panel.setDeviceReadback(info, status, {});
  Require(banner->text().contains(u"故障"_s) &&
              protectionShows(u"保护 故障"_s) &&
              badge->text() == u"设备故障"_s && !edit->isEnabled(),
          "board-only fault must appear in both protection and the banner "
          "during reads");
  panel.setConnectionState(true, false, false, true, u"串口 TEST"_s);
  Require(banner->text().contains(u"输出状态未知"_s) &&
              protectionShows(u"保护 未知"_s) && estop->isEnabled(),
          "unknown output takes precedence and preserves emergency stop");

  status.insert(u"board_fault"_s, 0);
  panel.setDeviceReadback(info, status, {});
  panel.setConnectionState(true, false, false, false, u"串口 TEST"_s);
  edit->setValue(2.6);
  Require(badge->text() == u"待写入 RAM"_s,
          "the next edit clears confirmation");
  panel.setParameterWritePending();
  panel.notifyParametersWritten({{u"current_limit_a"_s, 2.6}}, {});
  auto* confirm = panel.findChild<QCheckBox*>(u"spinConfirmCheck"_s);
  confirm->setChecked(true);
  panel.setDeviceReadback({{u"ok"_s, false}}, status, {});
  Require(badge->text() == u"已写入 RAM"_s,
          "temporarily missing identity does not discard a confirmation");
  panel.setDeviceReadback({}, {}, {});
  panel.setDeviceReadback({{u"board_uid"_s, u"board-b"_s}}, status, {});
  Require(badge->text() == u"未读回"_s && !confirm->isChecked() &&
              edit->value() == 2.0 &&
              panel.currentTarget().parameters[u"current_limit_a"_s] == 2.0,
          "reset before a board handoff on the same link clears its prior "
          "confirmation, readback and draft");
  panel.applyLoadedParameters({{u"current_limit_a"_s, 1.8}});
  Require(edit->value() == 1.8 && !apply->isEnabled(),
          "the new board's readback replaces the old draft");
}

void TestRamFeedbackStaysInOriginatingGroup() {
  GuideSpinPanel panel;
  panel.show();
  panel.setConnectionState(true, true, false, false, u"模拟"_s);
  auto* inlineBadge = panel.findChild<QLabel*>(u"spinParamsSync"_s);
  auto* dialog = panel.findChild<QDialog*>(u"spinBenchDialog"_s);
  auto* benchBadge = dialog->findChild<QLabel*>(u"spinParamsSync"_s);
  auto* benchNote = dialog->findChild<QLabel*>(u"muted"_s);
  const auto normalNote = benchNote->toolTip();
  auto* openMode = panel.findChild<QPushButton*>(u"spinModeOpen"_s);
  auto* currentMode = panel.findChild<QPushButton*>(u"spinModeCurrent"_s);
  panel.setParameterWritePending();
  panel.notifyParametersWritten({{u"current_bandwidth_hz"_s, 250.0}},
                                u"电流带宽已读回"_s);
  Require(inlineBadge->text() == u"已写入 RAM"_s &&
              !inlineBadge->toolTip().isEmpty(),
          "write confirmation belongs to the active current parameter group");
  openMode->click();
  Require(
      inlineBadge->text() == u"未读回"_s && inlineBadge->toolTip().isEmpty(),
      "changing modes must show the destination group's ordinary readback");
  panel.openBenchDialog();
  Require(benchBadge->text() == u"未读回"_s && benchBadge->toolTip().isEmpty(),
          "an unrelated bench dialog must not report an inline write");
  dialog->accept();
  currentMode->click();
  Require(inlineBadge->text() == u"已写入 RAM"_s,
          "returning to the initiating group restores confirmation");

  const auto failure = u"电流带宽读回不一致"_s;
  panel.setParameterWritePending();
  panel.notifyParameterWriteFailed(failure, true);
  Require(inlineBadge->text() == u"读回未确认"_s &&
              inlineBadge->toolTip() == failure,
          "the initiating group keeps the specific failure reason");
  panel.openBenchDialog();
  Require(benchBadge->toolTip().isEmpty() && benchNote->toolTip() == normalNote,
          "inline write failure must not leak into the bench dialog");
}

void TestIdlePreviewRefresh() {
  GuideSpinPanel panel;
  panel.setConnectionState(true, true, false, false, u"模拟"_s);
  const auto curveNamed = [&](const QString& title) -> const QwtPlotCurve* {
    for (const auto* plot : panel.findChildren<QwtPlot*>()) {
      for (const auto* item : plot->itemList(QwtPlotItem::Rtti_PlotCurve)) {
        if (item->title().text() == title)
          return static_cast<const QwtPlotCurve*>(item);
      }
    }
    return nullptr;
  };
  auto* reference = curveNamed(u"电流参考"_s);
  auto* speed = curveNamed(u"实测转速"_s);
  Require(reference && speed,
          "idle scope must expose reference and encoder curves");
  auto* target = panel.findChild<QDoubleSpinBox*>(u"spinIqSpin"_s);
  target->setValue(1.5);
  QJsonObject params{{u"current_limit_a"_s, 2.0}};
  panel.applyLoadedParameters(params);
  const auto* initial = reference->data();
  auto* draft =
      panel.findChild<QDoubleSpinBox*>(u"spinParam-current_bandwidth_hz"_s);
  draft->setValue(240.0);
  params.insert(u"current_bandwidth_hz"_s, 200.0);
  panel.applyLoadedParameters(params);
  panel.applyLoadedParameters(params);
  Require(reference->data() == initial && draft->value() == 240.0,
          "irrelevant and repeated RAM readbacks preserve idle plot and draft");
  panel.setParameterWritePending();
  panel.notifyParametersWritten({{u"current_limit_a"_s, 1.0}}, {});
  Require(reference->dataSize() == 1 && reference->sample(0).y() == 1.0,
          "confirmed limit writes update a clamped idle preview target");

  QJsonObject status{{u"ok"_s, true}, {u"state"_s, u"idle"_s}};
  const auto* speedBefore = speed->data();
  status.insert(u"encoder_valid"_s, 0);
  panel.setDeviceReadback({}, status, {});
  Require(speed->data() != speedBefore &&
              (speed->dataSize() == 0 || !std::isfinite(speed->sample(0).y())),
          "loss of encoder validity invalidates the idle speed preview");

  panel.setSpinPhase(guide::SpinPhase::Running);
  guide::SpinTelemetry sample;
  sample.timeSec = 1.0;
  sample.iqRefA = 0.7;
  panel.appendTelemetry(sample);
  panel.setSpinPhase(guide::SpinPhase::Idle);
  const auto* lastRun = reference->data();
  panel.applyLoadedParameters({{u"current_limit_a"_s, 0.9}});
  Require(reference->data() == lastRun && reference->sample(0).y() == 0.7,
          "new readback keeps the previous run's samples intact");
}

void TestFinePrecisionAndTrimmedFormatting() {
  GuideSpinPanel panel;
  panel.setConnectionState(true, true, false, false, u"模拟"_s);
  panel.findChild<QPushButton*>(u"spinModeOuter"_s)->click();
  panel.findChild<QPushButton*>(u"spinOuterVelBtn"_s)->click();

  auto* kp = panel.findChild<QDoubleSpinBox*>(u"spinParam-position_kp"_s);
  auto* ki = panel.findChild<QDoubleSpinBox*>(u"spinParam-position_ki"_s);
  auto* kd = panel.findChild<QDoubleSpinBox*>(u"spinParam-position_kd"_s);
  auto* kt =
      panel.findChild<QDoubleSpinBox*>(u"spinParam-torque_constant_nm_per_a"_s);
  auto* vel = panel.findChild<QDoubleSpinBox*>(u"spinVelSpeedSpin"_s);
  auto* pp = panel.findChild<QDoubleSpinBox*>(u"spinParam-pole_pairs"_s);
  Require(kp && ki && kd && kt && vel && pp,
          "expected outer spinbox controls must exist");
  Require(kp->decimals() == 4 && ki->decimals() == 4 && kd->decimals() == 4 &&
              kt->decimals() == 4 && vel->decimals() == 4 &&
              pp->decimals() == 0,
          "floating-point spin inputs must allow 4 decimals while pole_pairs "
          "stays integer");

  int pos = 0;
  QString fine = u"0.0025"_s;
  QString finer = u"0.0005"_s;
  QString tooFine = u"0.00005"_s;
  Require(kp->validate(fine, pos) == QValidator::Acceptable &&
              ki->validate(finer, pos) == QValidator::Acceptable &&
              kp->validate(tooFine, pos) == QValidator::Invalid,
          "outer PI inputs must accept up to 4 decimals and reject 5 decimals");

  QJsonObject params = panel.currentTarget().parameters;
  params.insert(u"position_kp"_s, 0.0025);
  params.insert(u"position_ki"_s, 0.0005);
  panel.applyLoadedParameters(params);
  Require(
      std::abs(kp->value() - 0.0025) < 1e-9 &&
          std::abs(ki->value() - 0.0005) < 1e-9 && kp->text() == u"0.0025"_s &&
          ki->text() == u"0.0005"_s,
      "RAM readback must preserve 4-decimal PI values without rounding to 2 "
      "decimals");

  // 去掉无效尾零：0.1 显示为 "0.1"，而不是 "0.1000"。
  kp->setValue(0.1);
  Require(kp->text() == u"0.1"_s,
          "0.1 must display without trailing zeros as '0.1'");
  kp->setValue(0.0005);
  Require(kp->text() == u"0.0005"_s,
          "4-decimal values must display all 4 significant fractional digits");
  kp->setValue(0.0);
  Require(kp->text() == u"0"_s, "zero must display simply as '0'");
  vel->setValue(1.5);
  Require(vel->text() == u"1.5"_s,
          "hero speed input must also trim trailing zeros cleanly");
}

void TestLiveVoltageDragKeepsControlLayoutStable() {
  GuideSpinPanel panel;
  panel.setStyleSheet(AppearanceTheme{}.styleSheet());
  Require(!panel.styleSheet().isEmpty(), "drag test requires workbench styles");
  panel.resize(1100, 760);
  panel.show();
  panel.setConnectionState(true, false, false, false, u"串口 TEST"_s);
  auto* slider = panel.findChild<QSlider*>(u"spinOlVoltageSlider"_s);
  auto* open = panel.findChild<QPushButton*>(u"spinModeOpen"_s);
  auto* stop = panel.findChild<QPushButton*>(u"spinStopButton"_s);
  auto* estop = panel.findChild<QPushButton*>(u"spinEstopButton"_s);
  auto* card = panel.findChild<QWidget*>(u"spinControlCard"_s);
  auto* plot =
      dynamic_cast<WavePlot*>(panel.findChild<QWidget*>(u"spinWavePlot"_s));
  Require(slider && open && stop && estop && card && plot,
          "missing live voltage controls");
  open->click();
  panel.setSpinPhase(guide::SpinPhase::Running);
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
    panel.appendTelemetry(sample);
  };
  for (int i = 1; i <= 6000; ++i) appendSample(i);
  QApplication::processEvents();

  class LayoutRequests : public QObject {
   public:
    int count = 0;

   protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
      if (event->type() == QEvent::LayoutRequest) ++count;
      return QObject::eventFilter(watched, event);
    }
  } requests;
  card->installEventFilter(&requests);

  QList<double> targets;
  QObject::connect(&panel, &GuideSpinPanel::targetUpdated,
                   [&](const guide::SpinTarget& target) {
                     targets.append(target.olVoltageV);
                   });
  int stopRequests = 0;
  int estopRequests = 0;
  QObject::connect(&panel, &GuideSpinPanel::stopSpinRequested,
                   [&] { ++stopRequests; });
  QObject::connect(&panel, &GuideSpinPanel::emergencyStopRequested,
                   [&] { ++estopRequests; });
  QStyleOptionSlider option;
  option.initFrom(slider);
  option.orientation = slider->orientation();
  option.minimum = slider->minimum();
  option.maximum = slider->maximum();
  option.sliderPosition = slider->sliderPosition();
  option.sliderValue = slider->value();
  const QPoint handle = slider->style()
                            ->subControlRect(QStyle::CC_Slider, &option,
                                             QStyle::SC_SliderHandle, slider)
                            .center();
  const auto mouse = [&](QEvent::Type type, const QPoint& point,
                         Qt::MouseButton button, Qt::MouseButtons buttons) {
    QMouseEvent event(type, QPointF(point), QPointF(slider->mapToGlobal(point)),
                      button, buttons, Qt::NoModifier);
    QApplication::sendEvent(slider, &event);
  };
  mouse(QEvent::MouseButtonPress, handle, Qt::LeftButton, Qt::LeftButton);
  int dragLayouts = 0;
  for (int i = 1; i <= 5; ++i) {
    appendSample(6000 + i);
    const double latestTime = 0.005 * (6000 + i);
    Require(WaitUntil(
                [&] { return plot->visibleTimeRange().second >= latestTime; }),
            "waveform must keep advancing while voltage slider is down");
    QApplication::sendPostedEvents(card, QEvent::LayoutRequest);
    requests.count = 0;
    mouse(QEvent::MouseMove, handle + QPoint(12 * i, 0), Qt::NoButton,
          Qt::LeftButton);
    QApplication::sendPostedEvents(card, QEvent::LayoutRequest);
    dragLayouts += requests.count;
  }
  stop->click();
  estop->click();
  mouse(QEvent::MouseButtonRelease, handle + QPoint(60, 0), Qt::LeftButton,
        Qt::NoButton);
  Require(targets.size() >= 3 && targets.front() < targets.back() &&
              std::abs(targets.back() - slider->value() / 10.0) < 1e-6,
          "live voltage drag must deliver changing targets");
  Require(dragLayouts == 0,
          "live voltage drag must not relayout the control card");
  Require(stopRequests == 1 && estopRequests == 1,
          "live voltage drag must preserve stop and emergency stop requests");
}

void TestPanelSafetyAndWavePlot() {
  GuideSpinPanel panel;
  panel.resize(1100, 760);
  panel.show();
  panel.setConnectionState(true, true, false, false, u"模拟"_s);
  QApplication::processEvents();

  // 确认不存在任何运行期热调/即时生效控件。
  for (auto* btn : panel.findChildren<QAbstractButton*>()) {
    Require(btn->objectName() != u"outerLiveApply"_s &&
                !btn->text().contains(u"即时生效"_s),
            "panel must not expose runtime hot-tuning controls");
  }

  auto* modeOpen = panel.findChild<QPushButton*>(u"spinModeOpen"_s);
  auto* modeCur = panel.findChild<QPushButton*>(u"spinModeCurrent"_s);
  auto* modeOuter = panel.findChild<QPushButton*>(u"spinModeOuter"_s);
  auto* confirm = panel.findChild<QCheckBox*>(u"spinConfirmCheck"_s);
  auto* startBtn = panel.findChild<QPushButton*>(u"spinStartButton"_s);
  auto* estopBtn = panel.findChild<QPushButton*>(u"spinEstopButton"_s);
  auto* applyBtn = panel.findChild<QPushButton*>(u"spinApplyParams"_s);
  auto* resetBtn = panel.findChild<QPushButton*>(u"spinResetParams"_s);
  auto* saveFlashBtn = panel.findChild<QPushButton*>(u"spinSaveFlash"_s);
  auto* dialogApply = panel.findChild<QPushButton*>(u"spinDialogApplyRam"_s);
  auto* banner = panel.findChild<QFrame*>(u"spinBanner"_s);
  auto* bannerAction = panel.findChild<QPushButton*>(u"spinBannerAction"_s);
  auto* scopeTitle = panel.findChild<QLabel*>(u"spinScopeTitle"_s);
  auto* paramsBadge = panel.findChild<QLabel*>(u"spinParamsSync"_s);
  auto* wavePlot =
      dynamic_cast<WavePlot*>(panel.findChild<QWidget*>(u"spinWavePlot"_s));
  Require(modeOpen && modeCur && modeOuter && confirm && startBtn && applyBtn &&
              resetBtn && saveFlashBtn && dialogApply && banner &&
              bannerAction && wavePlot && scopeTitle && paramsBadge,
          "missing expected GuideSpinPanel widgets");
  Require(scopeTitle->text() == u"待机预览"_s,
          "idle preview must be distinct from captured telemetry");

  // 默认参数与部分写后读回都不能冒称已取得当前模式的完整 RAM 基线。
  Require(paramsBadge->text() == u"未读回"_s && resetBtn->isEnabled() &&
              saveFlashBtn->isEnabled(),
          "default simulated parameters must stay usable without claiming "
          "readback");
  int flashSaveRequests = 0;
  QObject::connect(&panel, &GuideSpinPanel::saveToFlashRequested,
                   [&] { ++flashSaveRequests; });
  QTimer::singleShot(0, [] {
    auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
    Require(box && box->button(QMessageBox::Cancel),
            "save to Flash must ask confirmation first");
    box->button(QMessageBox::Cancel)->click();
  });
  saveFlashBtn->click();
  Require(flashSaveRequests == 0,
          "canceling save-to-Flash dialog must not emit saveToFlashRequested");
  QTimer::singleShot(0, [] {
    auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
    Require(box && box->button(QMessageBox::Ok),
            "save to Flash dialog must offer Ok");
    box->button(QMessageBox::Ok)->click();
  });
  saveFlashBtn->click();
  Require(flashSaveRequests == 1,
          "confirming save-to-Flash must emit saveToFlashRequested");
  panel.applyLoadedParameters({{u"current_bandwidth_hz"_s, 200.0}});
  Require(paramsBadge->text() == u"未读回"_s,
          "partial parameter readback must remain incomplete");
  panel.findChild<QDoubleSpinBox*>(u"spinParam-deadtime_comp_v"_s)
      ->setValue(0.02);
  Require(paramsBadge->text() == u"待写入 RAM"_s && !saveFlashBtn->isEnabled(),
          "draft edits must take precedence over incomplete readback and block "
          "saving stale RAM to Flash");
  panel.notifyParametersWritten({{u"deadtime_comp_v"_s, 0.02}}, {});
  Require(paramsBadge->text() == u"未读回"_s,
          "a confirmed single write cannot prove the remaining parameters");
  panel.applyLoadedParameters({{u"iq_slew_a_s"_s, 0.0},
                               {u"deadtime_blend_a"_s, 0.1},
                               {u"current_limit_a"_s, 2.0},
                               {u"resistance_feedforward_enabled"_s, 0},
                               {u"inductance_feedforward_enabled"_s, 0},
                               {u"back_emf_feedforward_enabled"_s, 0}});
  Require(paramsBadge->text() == u"RAM 已读回"_s,
          "all active parameter keys must establish a readback baseline");
  modeOpen->click();
  Require(paramsBadge->text() == u"未读回"_s,
          "readback completeness must follow the selected mode");
  modeCur->click();
  Require(paramsBadge->text() == u"RAM 已读回"_s,
          "returning to a read mode must preserve its baseline");
  panel.setConnectionState(true, true, false, false, u"串口 COM3"_s);
  Require(paramsBadge->text() == u"未读回"_s && resetBtn->isEnabled(),
          "a data source change must invalidate readback without gating "
          "simulation");

  // 未勾选安全确认前不能启动。
  Require(!confirm->isChecked() && !startBtn->isEnabled(),
          "start must stay disabled before confirmation");
  confirm->setChecked(true);
  Require(startBtn->isEnabled(), "start should enable once confirmed");

  // 切换模式、结束试转、故障/状态未知或连接变化时，安全确认自动复位。
  modeOuter->click();
  Require(!confirm->isChecked() && !startBtn->isEnabled(),
          "confirmation must reset on mode switch");
  confirm->setChecked(true);
  panel.setSpinPhase(guide::SpinPhase::Running);
  Require(!startBtn->isEnabled(), "start must disable while running");
  Require(scopeTitle->text() == u"运行记录"_s,
          "running scope must identify live telemetry");

  // 运行及停机阶段锁定全部 RAM 调参编辑器与写入按钮。
  for (auto* sp : panel.findChildren<QDoubleSpinBox*>()) {
    if (sp->objectName().startsWith(u"spinParam-"_s)) {
      Require(!sp->isEnabled(), "RAM param editor must lock while spinning");
    }
  }
  for (const char* ffName : {"spinFfR", "spinFfL", "spinFfBemf"}) {
    Require(!panel.findChild<QPushButton*>(QString::fromLatin1(ffName))
                 ->isEnabled(),
            "feedforward toggle must lock while spinning");
  }
  Require(!applyBtn->isEnabled() && !resetBtn->isEnabled() &&
              !saveFlashBtn->isEnabled() && !dialogApply->isEnabled(),
          "RAM apply/reset/save buttons must lock while running");

  panel.setSpinPhase(guide::SpinPhase::Stopping);
  for (auto* sp : panel.findChildren<QDoubleSpinBox*>()) {
    if (sp->objectName().startsWith(u"spinParam-"_s)) {
      Require(!sp->isEnabled(),
              "RAM param editor must stay locked while stopping");
    }
  }
  Require(!applyBtn->isEnabled() && !resetBtn->isEnabled() &&
              !saveFlashBtn->isEnabled() && !dialogApply->isEnabled(),
          "RAM apply/reset/save buttons must stay locked while stopping");

  panel.setSpinPhase(guide::SpinPhase::Idle);
  Require(!confirm->isChecked(),
          "confirmation must reset on transition to Idle");
  confirm->setChecked(true);
  panel.setSpinPhase(guide::SpinPhase::Fault, u"过流跳闸"_s);
  Require(!confirm->isChecked(), "confirmation must reset on Fault");
  Require(!resetBtn->isEnabled(), "fault phase must lock RAM edits");
  panel.setSpinPhase(guide::SpinPhase::Idle);
  confirm->setChecked(true);
  panel.setSpinPhase(guide::SpinPhase::Uncertain, u"超时"_s);
  Require(!confirm->isChecked(), "confirmation must reset on Uncertain");
  Require(
      !resetBtn->isEnabled() && scopeTitle->text() == u"输出未知 · 保留记录"_s,
      "unknown output must lock RAM edits and retain the scope record");
  panel.setSpinPhase(guide::SpinPhase::Idle);
  confirm->setChecked(true);
  panel.setConnectionState(false, true, false, false);
  Require(!confirm->isChecked(), "confirmation must reset on connection loss");
  panel.setConnectionState(true, true, false, false);

  // 未完成闭环标定时阻塞闭环并可一键切到开环。
  modeCur->click();
  panel.setDeviceReadback(
      {{u"fw"_s, 5}}, {{u"state"_s, u"idle"_s}, {u"encoder_valid"_s, 1}},
      {{u"current"_s,
        QJsonObject{{u"ready"_s, false}, {u"reason"_s, u"commutation"_s}}},
       {u"position"_s,
        QJsonObject{{u"ready"_s, false}, {u"reason"_s, u"commutation"_s}}}});
  confirm->setChecked(true);
  Require(
      banner->isVisible() && !startBtn->isEnabled() &&
          bannerAction->text().contains(u"切到开环"_s),
      "uncalibrated closed loop must block start and offer open-loop switch");
  bannerAction->click();
  Require(modeOpen->isChecked() && !confirm->isChecked(),
          "switching to open loop must reset confirmation");
  confirm->setChecked(true);
  Require(startBtn->isEnabled(), "open loop should be startable when fw>=5");

  // fw<5 时阻塞开环模式并给出告警条。
  panel.setDeviceReadback(
      {{u"fw"_s, 4}}, {{u"state"_s, u"idle"_s}, {u"encoder_valid"_s, 1}}, {});
  Require(banner->isVisible() && banner->property("tone") == u"warning"_s &&
              !startBtn->isEnabled(),
          "fw<5 must warn and block open-loop start");

  // 三轨示波器接收遥测后，停机复查 refresh 不得清空已采集波形。
  panel.setDeviceReadback(
      {{u"fw"_s, 5}}, {{u"state"_s, u"idle"_s}, {u"encoder_valid"_s, 1}}, {});
  panel.setSpinPhase(guide::SpinPhase::Running);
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
    panel.appendTelemetry(sample);
  }
  panel.setSpinPhase(guide::SpinPhase::Idle);
  auto verifyScopeAxes = [&] {
    const auto axes = wavePlot->rangeAxes();
    bool hasAmp = false;
    bool hasRps = false;
    bool hasTurn = false;
    for (const auto& ax : axes) {
      if (ax.label.contains(u"(A)"_s) && ax.maximum >= 1.35 && ax.maximum < 2.0)
        hasAmp = true;
      if (ax.label.contains(u"(rev/s)"_s) && ax.maximum >= 12.0) hasRps = true;
      if (ax.label.contains(u"(rev)"_s) && ax.maximum >= 3.0) hasTurn = true;
    }
    return hasAmp && hasRps && hasTurn;
  };
  Require(verifyScopeAxes(),
          "open-loop scope must show A, turns/s and turn tracks without "
          "voltage sharing the current scale");
  Require(scopeTitle->text() == u"上次运行"_s,
          "stopped scope must identify the retained run");
  int plotCount = 0;
  int dashedReferences = 0;
  QVector<QwtPlot*> tracks;
  for (auto* widget : wavePlot->findChildren<QWidget*>()) {
    auto* plot = dynamic_cast<QwtPlot*>(widget);
    if (!plot) continue;
    tracks.append(plot);
    ++plotCount;
    Require(plot->axisScaleDiv(QwtPlot::yLeft)
                    .ticks(QwtScaleDiv::MajorTick)
                    .size() <= 5,
            "compact tracks must avoid crowded major ticks");
    for (auto* item : plot->itemList(QwtPlotItem::Rtti_PlotCurve)) {
      auto* curve = static_cast<QwtPlotCurve*>(item);
      if (curve->title().text().contains(u"目标"_s) ||
          curve->title().text().contains(u"参考"_s)) {
        Require(curve->pen().style() == Qt::DashLine,
                "scope references must use dashed lines");
        ++dashedReferences;
      } else {
        Require(curve->pen().style() == Qt::SolidLine,
                "measured scope samples must use solid lines");
      }
    }
  }
  Require(plotCount == 3 && dashedReferences >= 2,
          "all three tracks and reference roles must remain visible");
  Require(wavePlot->findChildren<QwtLegend*>().isEmpty(),
          "compact spin scope must use the merged header legend without "
          "per-track QwtLegend rows");
  auto* legendBox = panel.findChild<QWidget*>(u"spinScopeLegend"_s);
  Require(legendBox &&
              legendBox->findChildren<QLabel*>(u"spinLegendText"_s).size() == 4,
          "merged scope header legend must show all 4 series roles");
  const auto verifySharedTimeAxis = [&](bool compact) {
    QApplication::processEvents();
    double firstLeft = 0.0;
    double firstRight = 0.0;
    for (int i = 0; i < tracks.size(); ++i) {
      auto* plot = tracks[i];
      const bool visible = !compact || i == tracks.size() - 1;
      const auto* draw = plot->axisScaleDraw(QwtPlot::xBottom);
      Require(draw->hasComponent(QwtAbstractScaleDraw::Labels) == visible &&
                  draw->hasComponent(QwtAbstractScaleDraw::Ticks) == visible &&
                  plot->axisTitle(QwtPlot::xBottom).isEmpty() != visible,
              "compact tracks must share the final time axis");
      Require(plot->minimumHeight() == (compact ? (visible ? 114 : 88) : 260) &&
                  plot->canvas()->minimumHeight() == (compact ? 48 : 170),
              "shared-axis track metrics must retain their design size");
      const auto map = plot->canvasMap(QwtPlot::xBottom);
      const int canvasLeft = plot->canvas()->mapTo(wavePlot, QPoint()).x();
      const double left = canvasLeft + map.transform(0.0);
      const double right = canvasLeft + map.transform(30.0);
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
  panel.setDeviceReadback(
      {{u"fw"_s, 5}}, {{u"state"_s, u"idle"_s}, {u"encoder_valid"_s, 1}}, {});
  Require(verifyScopeAxes(),
          "post-stop setDeviceReadback must preserve captured spin trace");
  panel.applyLoadedParameters({{u"bus_voltage_v"_s, 12.4},
                               {u"current_limit_a"_s, 2.0},
                               {u"trip_current_a"_s, 3.0},
                               {u"pole_pairs"_s, 7},
                               {u"torque_constant_nm_per_a"_s, 0.12}});
  Require(paramsBadge->text() == u"RAM 已读回"_s,
          "open-loop parameters must have their own complete readback");
  panel.setConnectionState(false, true, false, false);
  Require(paramsBadge->text() == u"未读回"_s && verifyScopeAxes(),
          "disconnect must invalidate readback while preserving captured "
          "telemetry");
  panel.setConnectionState(true, true, false, false);
  panel.setSpinPhase(guide::SpinPhase::Uncertain);
  Require(verifyScopeAxes(), "unknown output must preserve captured samples");

  // 轴状态与实际桥输出均须读回关断，才允许真实设备调参。
  panel.setSpinPhase(guide::SpinPhase::Idle);
  panel.setConnectionState(true, false, false, false);
  panel.setDeviceReadback({}, {{u"state"_s, u"idle"_s}}, {});
  Require(!resetBtn->isEnabled(), "real RAM editing requires bridge readback");
  panel.setDeviceReadback(
      {}, {{u"state"_s, u"idle"_s}, {u"pwm"_s, 1}, {u"armed"_s, 1}}, {});
  Require(!resetBtn->isEnabled(), "idle state cannot prove the bridge is off");
  QJsonObject idleStatus{{u"ok"_s, true},
                         {u"state"_s, u"idle"_s},
                         {u"pwm"_s, 0},
                         {u"armed"_s, 0},
                         {u"fault"_s, 0}};
  panel.setDeviceReadback({}, idleStatus, {});
  Require(
      !resetBtn->isEnabled() && !startBtn->isEnabled() && estopBtn->isEnabled(),
      "missing board fault status must block normal actions but permit estop");
  idleStatus.insert(u"board_fault"_s, 0);
  panel.setDeviceReadback({}, idleStatus, {});
  Require(resetBtn->isEnabled(),
          "verified bridge-off idle must allow RAM editing");

  // 验证外环位移不带离散预设按钮、约束区为
  // 2x2，且参数输入框使用自然小数无步进箭头。
  panel.setConnectionState(true, true, false, false, u"模拟"_s);
  modeOuter->click();
  panel.applyLoadedParameters({{u"outer_loop_mode"_s, 0}});
  QApplication::processEvents();
  auto* outerPosBtn = panel.findChild<QPushButton*>(u"spinOuterPosBtn"_s);
  Require(outerPosBtn != nullptr, "outer position button must exist");
  outerPosBtn->click();
  QApplication::processEvents();
  auto* moveLimit = panel.findChild<QDoubleSpinBox*>(
      u"spinParam-trajectory_velocity_turns_s"_s);
  auto* acceleration = panel.findChild<QDoubleSpinBox*>(
      u"spinParam-trajectory_accel_turns_s2"_s);
  moveLimit->setValue(0.5);
  panel.findChild<QPushButton*>(u"spinOuterVelBtn"_s)->click();
  Require(moveLimit->isVisibleTo(&panel) && !moveLimit->isEnabled() &&
              acceleration->isVisibleTo(&panel) && acceleration->isEnabled(),
          "velocity disables moveLimit in place while keeping shared layout");
  for (auto* button : panel.findChildren<QPushButton*>())
    Require(!(button->isVisibleTo(&panel) &&
              button->property("spinPreset").toBool()),
            "constant speed must not show speed presets");
  outerPosBtn->click();
  Require(moveLimit->isVisibleTo(&panel) && moveLimit->isEnabled() &&
              moveLimit->value() == 0.5,
          "switching back to position restores moveLimit editability and "
          "draft");
  for (auto* b : panel.findChildren<QAbstractButton*>()) {
    if (b->isVisibleTo(&panel) && b->property("spinPreset").toBool()) {
      Require(!b->text().contains(u"圈"_s) && !b->text().contains(u"rev"_s),
              "outer displacement must not show discrete preset buttons");
    }
  }
  auto* kpSpin = panel.findChild<QDoubleSpinBox*>(u"spinParam-position_kp"_s);
  Require(kpSpin && kpSpin->buttonSymbols() == QAbstractSpinBox::NoButtons &&
              kpSpin->textFromValue(0.8) == u"0.8"_s &&
              kpSpin->textFromValue(0.0) == u"0"_s &&
              kpSpin->textFromValue(20.0) == u"20"_s,
          "spin param inputs must render full-box natural precision without "
          "step buttons");
  Require(panel.findChild<QFrame*>(u"spinCellCtrl"_s) != nullptr,
          "spin param inputs must sit inside full-bordered spinCellCtrl");
  for (auto* g : panel.findChildren<QWidget*>(u"spinParamGroup"_s)) {
    const auto group = g->property("group").toString();
    if (group == u"single-pid"_s) {
      auto cells = g->findChildren<QWidget*>(u"spinParamCell"_s);
      Require(cells.size() == 4 && cells[0]->y() == cells[1]->y() &&
                  cells[2]->y() == cells[3]->y() &&
                  cells[2]->y() > cells[0]->y(),
              "single PID parameter group must wrap into 2x2 grid");
    } else if (group == u"shared"_s) {
      auto cells = g->findChildren<QWidget*>(u"spinParamCell"_s);
      Require(
          cells.size() == 4 && cells[0]->y() == cells[1]->y() &&
              cells[0]->y() == cells[2]->y() &&
              cells[0]->y() == cells[3]->y() && cells[0]->x() < cells[1]->x() &&
              cells[1]->x() < cells[2]->x() && cells[2]->x() < cells[3]->x(),
          "shared outer parameter group must lay out in 1x4 single row");
    }
  }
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
  HardwareGuidePage page;
  QFont font(u"Microsoft YaHei UI"_s);
  font.setPixelSize(14);
  page.setFont(font);
  AppearanceTheme theme;
  page.setStyleSheet(theme.styleSheet());
  page.setAppearance(theme);
  page.resize(1280, 694);
  page.setConnection(true, true);
  auto* sections = page.findChild<QButtonGroup*>(u"guideSections"_s);
  Require(sections && page.spinPanel(), "styled guide fixture must load");
  sections->button(1)->click();
  auto* panel = page.spinPanel();
  panel->setConnectionState(true, true, false, false);
  page.show();
  auto checkRightEdge = [&](const QString& label) {
    auto* vp = page.viewport();
    Require(vp != nullptr, "guide page viewport must exist");
    if (page.horizontalScrollBar()->maximum() != 0) {
      std::fprintf(stderr, "horizontal overflow in %s: max=%d\n",
                   label.toUtf8().constData(),
                   page.horizontalScrollBar()->maximum());
    }
    Require(page.horizontalScrollBar()->maximum() == 0,
            "spin panel must not overflow horizontally");
    for (const auto& name : {u"spinDetailsBtn"_s, u"spinScopeErrBtn"_s}) {
      auto* btn = panel->findChild<QPushButton*>(name);
      if (!btn || !btn->isVisibleTo(&page)) continue;
      const int right = btn->mapTo(vp, QPoint(btn->width(), 0)).x();
      if (right > vp->width()) {
        std::fprintf(stderr, "%s right=%d > viewport=%d in %s\n",
                     qPrintable(name), right, vp->width(),
                     label.toUtf8().constData());
      }
      Require(right <= vp->width(),
              "right-pane action buttons must fit inside viewport width");
    }
  };
  auto checkVisible = [&](const QString& label) {
    QApplication::processEvents();
    for (auto* spin : panel->findChildren<QDoubleSpinBox*>()) {
      if (!spin->isVisible()) continue;
      auto* edit = spin->findChild<QLineEdit*>();
      Require(
          edit && edit->width() >=
                      std::max(16, edit->fontMetrics().horizontalAdvance(
                                       edit->text())),
          "styled spin editor must leave enough width to display its value");
    }
    if (page.verticalScrollBar()->maximum() != 0) {
      std::fprintf(stderr, "scroll overflow in %s: max=%d\n",
                   label.toUtf8().constData(),
                   page.verticalScrollBar()->maximum());
    }
    Require(
        page.verticalScrollBar()->maximum() == 0,
        "spin controls and three waveform tracks must fit the default window");
    checkRightEdge(label);
  };
  for (const auto& mode : {u"Open"_s, u"Current"_s, u"Outer"_s}) {
    panel->findChild<QPushButton*>(u"spinMode"_s + mode)->click();
    if (mode == u"Outer"_s) {
      panel->findChild<QPushButton*>(u"spinOuterViewCascade"_s)->click();
      checkVisible(u"Outer-Cascade"_s);
      panel->findChild<QPushButton*>(u"spinOuterExciteSine"_s)->click();
      checkVisible(u"Outer-Cascade-Sine"_s);
      panel->findChild<QPushButton*>(u"spinOuterExciteChirp"_s)->click();
      checkVisible(u"Outer-Cascade-Chirp"_s);
      panel->findChild<QPushButton*>(u"spinOuterVelBtn"_s)->click();
      checkVisible(u"Outer-Cascade-Vel-Chirp"_s);
      panel->findChild<QPushButton*>(u"spinOuterPosBtn"_s)->click();
      panel->findChild<QPushButton*>(u"spinOuterExciteConst"_s)->click();
      panel->findChild<QPushButton*>(u"spinOuterViewSingle"_s)->click();
      checkVisible(u"Outer-Single"_s);
      panel->findChild<QPushButton*>(u"spinOuterExciteSine"_s)->click();
      checkVisible(u"Outer-Single-Sine"_s);
      panel->findChild<QPushButton*>(u"spinOuterExciteConst"_s)->click();
      panel->findChild<QPushButton*>(u"spinOuterViewImpedance"_s)->click();
      checkVisible(u"Outer-Impedance"_s);
    } else {
      checkVisible(mode);
    }
  }

  // 验证实板在线正弦曲线弹出“触及限幅”与完整指标数值时不撑宽右栏。
  panel->setConnectionState(true, false, false, false,
                            u"串口 COM6 · USB-Enhanced-SERIAL CH343"_s);
  const QJsonObject status{{u"ok"_s, true},         {u"state"_s, u"idle"_s},
                           {u"pwm"_s, 0},           {u"armed"_s, 0},
                           {u"fault"_s, 0},         {u"board_fault"_s, 0},
                           {u"encoder_valid"_s, 1}, {u"outer_loop_mode"_s, 1}};
  const QJsonObject ready{
      {u"position"_s,
       QJsonObject{{u"ready"_s, true}, {u"reason"_s, u"ready"_s}}}};
  auto params = panel->currentTarget().parameters;
  params.insert(u"outer_loop_mode"_s, 1);
  params.insert(u"velocity_kp"_s, 0.008);
  params.insert(u"cascade_position_kp"_s, 10.0);
  params.insert(u"trajectory_velocity_turns_s"_s, 100.0);
  params.insert(u"torque_constant_nm_per_a"_s, 0.04);
  params.insert(u"torque_limit_nm"_s, 0.2);
  params.insert(u"velocity_limit_turns_s"_s, 200.0);
  panel->applyLoadedParameters(params);
  panel->setDeviceReadback({{u"fw"_s, 5}}, status, ready);
  panel->findChild<QPushButton*>(u"spinModeOuter"_s)->click();
  panel->findChild<QPushButton*>(u"spinOuterViewCascade"_s)->click();
  panel->findChild<QPushButton*>(u"spinOuterExciteSine"_s)->click();
  panel->findChild<QDoubleSpinBox*>(u"spinRefAmp"_s)->setValue(1.26);
  panel->findChild<QDoubleSpinBox*>(u"spinRefFreq"_s)->setValue(2.45);
  panel->setSpinPhase(guide::SpinPhase::Running, u"输出中"_s);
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
    panel->appendTelemetry(pt);
  }
  QLabel* satPill = nullptr;
  for (auto* lbl : panel->findChildren<QLabel*>(u"spinImpFbPill"_s)) {
    if (lbl->text().contains(u"触及限幅"_s)) {
      satPill = lbl;
      break;
    }
  }
  const auto metrics = panel->findChildren<QLabel*>(u"spinRefMetricPill"_s);
  Require(satPill && metrics.size() >= 4,
          "saturated sine layout test widgets missing");
  Require(WaitUntil([&] {
            return satPill->isVisibleTo(&page) &&
                   metrics[0]->text().contains(u"rev") &&
                   metrics[2]->text().contains(u"ms");
          }),
          "saturated sine metrics did not populate");
  checkVisible(u"Outer-Cascade-Sine-Saturated-1280"_s);
  page.resize(1080, 694);
  QApplication::processEvents();
  checkRightEdge(u"Outer-Cascade-Sine-Saturated-1080"_s);
  panel->setSpinPhase(guide::SpinPhase::Idle, u"待机"_s);

  // 验证回退字体度量下（非 Microsoft YaHei
  // UI）宽窗正弦与阻抗页同样无纵向滚动溢出。
  QFont fallbackFont(u"PhaseChordFallbackSans"_s);
  fallbackFont.setStyleHint(QFont::SansSerif);
  fallbackFont.setPixelSize(14);
  page.setFont(fallbackFont);
  page.resize(1280, 694);
  panel->findChild<QPushButton*>(u"spinOuterViewCascade"_s)->click();
  panel->findChild<QPushButton*>(u"spinOuterExciteSine"_s)->click();
  checkVisible(u"FallbackFont-Outer-Cascade-Sine-1280"_s);
  panel->findChild<QPushButton*>(u"spinOuterViewImpedance"_s)->click();
  checkVisible(u"FallbackFont-Outer-Impedance-1280"_s);
  panel->findChild<QPushButton*>(u"spinOuterViewCascade"_s)->click();
  panel->findChild<QPushButton*>(u"spinOuterExciteConst"_s)->click();
  page.setFont(font);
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

  // 3. 面板在 200 Hz 节流绘制与停机冲刷后应展示末点并显示串口推流徽标。
  {
    GuideSpinPanel panel;
    panel.resize(1100, 760);
    panel.show();
    panel.setConnectionState(true, false, false, false, u"串口 TEST"_s);
    auto* scopeSample = panel.findChild<QLabel*>(u"spinScopeSample"_s);
    WavePlot* wavePlot = nullptr;
    for (auto* w : panel.findChildren<QWidget*>()) {
      if (auto* candidate = dynamic_cast<WavePlot*>(w)) {
        wavePlot = candidate;
        break;
      }
    }
    Require(scopeSample && wavePlot, "missing scope widgets");

    panel.setSpinPhase(guide::SpinPhase::Running);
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
      panel.appendTelemetry(tel);
    }
    panel.setSpinPhase(guide::SpinPhase::Idle);
    Require(scopeSample->text() == u"30 s · 200 Hz 串口推流"_s,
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
    panel.appendTelemetry(fault);
    const auto labels = panel.findChildren<QLabel*>();
    Require(std::any_of(labels.cbegin(), labels.cend(),
                        [](const auto* label) {
                          return label->text() == u"保护 故障"_s;
                        }),
            "lowercase wire fault must mark protection faulty");
  }
}

void TestTelemetryRedrawFollowsVisibility() {
  GuideSpinPanel panel;
  panel.resize(1100, 760);
  panel.show();
  auto* plot =
      dynamic_cast<WavePlot*>(panel.findChild<QWidget*>(u"spinWavePlot"_s));
  Require(plot, "missing spin waveform");
  panel.setSpinPhase(guide::SpinPhase::Running);
  guide::SpinTelemetry sample;
  sample.timeSec = 31.0;
  sample.sampleRateHz = 200;
  const auto initial = plot->visibleTimeRange();
  panel.appendTelemetry(sample);
  Require(plot->visibleTimeRange() == initial,
          "sample delivery must leave rendering to the event loop");
  Require(WaitUntil([&] { return plot->visibleTimeRange().second == 31.0; }),
          "a visible run must display the newest sample");

  sample.timeSec = 31.005;
  sample.iqA = 8.0;
  panel.appendTelemetry(sample);
  panel.hide();
  sample.timeSec = 31.010;
  sample.iqA = 0.0;
  panel.appendTelemetry(sample);
  QEventLoop wait;
  QTimer::singleShot(80, &wait, &QEventLoop::quit);
  wait.exec();
  Require(plot->visibleTimeRange().second == 31.0,
          "a hidden plot must skip pending and new telemetry frames");
  panel.show();
  Require(WaitUntil([&] { return plot->visibleTimeRange().second == 31.010; }),
          "returning to the spin page must display buffered telemetry");
  const auto axes = plot->rangeAxes();
  Require(std::any_of(axes.cbegin(), axes.cend(),
                      [](const auto& axis) {
                        return axis.label.contains(u"(A)"_s) &&
                               axis.maximum >= 8.0;
                      }),
          "coalescing frames must retain peaks between screen updates");
}

void TestImpedancePanelAndIsolation() {
  GuideSpinPanel panel;
  panel.resize(1100, 760);
  panel.show();
  panel.setConnectionState(true, false, false, false, u"串口 COM9"_s);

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

  panel.findChild<QPushButton*>(u"spinModeOuter"_s)->click();
  auto* impBtn = panel.findChild<QPushButton*>(u"spinOuterViewImpedance"_s);
  auto* confirm = panel.findChild<QCheckBox*>(u"spinConfirmCheck"_s);
  auto* start = panel.findChild<QPushButton*>(u"spinStartButton"_s);
  auto* banner = panel.findChild<QFrame*>(u"spinBanner"_s);
  auto* bannerText = panel.findChild<QLabel*>(u"spinBannerText"_s);
  auto* bannerAction = panel.findChild<QPushButton*>(u"spinBannerAction"_s);
  auto* velKp = panel.findChild<QDoubleSpinBox*>(u"spinParam-velocity_kp"_s);
  auto* singleKp = panel.findChild<QDoubleSpinBox*>(u"spinParam-position_kp"_s);
  auto* impTorqueLim =
      panel.findChild<QDoubleSpinBox*>(u"spinImpParam-torque_limit_nm"_s);
  auto* impFbBar = panel.findChild<QFrame*>(u"spinImpFeedbackBar"_s);
  Require(impBtn && confirm && start && banner && bannerText && bannerAction &&
              velKp && singleKp && impTorqueLim && impFbBar,
          "impedance panel widgets must exist");

  impBtn->click();
  QApplication::processEvents();
  Require(impBtn->isChecked() && impFbBar->isVisibleTo(&panel) &&
              impTorqueLim->isVisibleTo(&panel) &&
              !velKp->isVisibleTo(&panel) && !singleKp->isVisibleTo(&panel),
          "impedance view isolates its UI from cascade and single PIDs");

  // 1. fw<5 不支持串口阻抗时阻断启动。
  panel.setDeviceReadback({{u"fw"_s, 4}}, status, readyImp(true, u"ready"_s));
  confirm->setChecked(true);
  Require(!start->isEnabled() && banner->isVisible() &&
              bannerText->text().contains(u"fw≥5"_s),
          "fw<5 must block impedance start");

  // 2. position_reference 未建立时提供“当前位置设 0 rad”动作并触发参考设置。
  panel.setDeviceReadback({{u"fw"_s, 5}}, status,
                          readyImp(false, u"position_reference"_s));
  Require(impBtn->isChecked(),
          "outer_loop_mode readback must not override Impedance view");
  Require(!start->isEnabled() && bannerAction->isVisible() &&
              bannerAction->text() == u"当前位置设 0 rad"_s,
          "position_reference blocker must expose 0 rad reference button");
  double refTurns = -99.0;
  QObject::connect(&panel, &GuideSpinPanel::setPositionReferenceRequested,
                   [&](double turns) { refTurns = turns; });
  bannerAction->click();
  Require(std::abs(refTurns) < 1e-9,
          "clicking 0 rad action must emit setPositionReferenceRequested(0)");

  // 3. 位置/速度 PID 为 0 不阻断阻抗；仅缺力矩上限/超速阈值/Kt 时提示缺失项。
  auto params = panel.currentTarget().parameters;
  params.insert(u"position_kp"_s, 0.0);
  params.insert(u"velocity_kp"_s, 0.0);
  params.insert(u"cascade_position_kp"_s, 0.0);
  params.insert(u"torque_constant_nm_per_a"_s, 0.12);
  params.insert(u"torque_limit_nm"_s, 0.6);
  params.insert(u"velocity_limit_turns_s"_s, 20.0);
  panel.applyLoadedParameters(params);
  panel.setDeviceReadback({{u"fw"_s, 5}}, status, readyImp(true, u"ready"_s));
  Require(!banner->isVisible() && start->isEnabled(),
          "zero cascade/single gains must not block ready impedance");

  // 4. 目标预检超限时拦截至危险提示并禁止启动；改回合法后恢复。
  auto* ffSpin = panel.findChild<QDoubleSpinBox*>(u"spinImp-tau_ff"_s);
  auto* wireText = panel.findChild<QLabel*>(u"spinImpWireText"_s);
  Require(ffSpin && wireText,
          "impedance tau_ff input and wire preview missing");
  ffSpin->setValue(1.2);
  Require(!start->isEnabled() && banner->isVisible() &&
              banner->property("tone").toString() == u"danger"_s &&
              bannerText->text().contains(u"力矩上限"_s),
          "over-limit tau_ff must trip danger preflight banner");
  panel.findChild<QPushButton*>(u"spinImpPreset-zero"_s)->click();
  Require(start->isEnabled() && wireText->text() == u"impedance 0 0 0 0 0"_s,
          "zero preset must clear preflight error and render wire preview");

  // 5. 运行遥测须以 rad / rad/s 显示在 KPI 与三轨示波器，且反馈徽标更新有效位。
  WavePlot* wavePlot = nullptr;
  for (auto* w : panel.findChildren<QWidget*>()) {
    if (auto* candidate = dynamic_cast<WavePlot*>(w)) {
      wavePlot = candidate;
      break;
    }
  }
  Require(wavePlot != nullptr, "wavePlot missing");
  panel.setSpinPhase(guide::SpinPhase::Running);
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
  panel.appendTelemetry(tel);
  const auto refreshed = [&] {
    const auto axes = wavePlot->rangeAxes();
    const bool hasRadAxis = std::any_of(
        axes.cbegin(), axes.cend(),
        [](const auto& ax) { return ax.label.contains(u"(rad)"_s); });
    const bool hasRadSecAxis = std::any_of(
        axes.cbegin(), axes.cend(),
        [](const auto& ax) { return ax.label.contains(u"(rad/s)"_s); });
    const auto allLabels = panel.findChildren<QLabel*>();
    const bool hasInvalidW =
        std::any_of(allLabels.cbegin(), allLabels.cend(),
                    [](const auto* l) { return l->text() == u"ω 无效"_s; });
    return hasRadAxis && hasRadSecAxis && hasInvalidW;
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
  GuideSpinPanel panel;
  panel.resize(1200, 760);
  panel.show();
  panel.setConnectionState(true, false, false, false, u"串口 COM9"_s);
  const QJsonObject status{{u"ok"_s, true},         {u"state"_s, u"idle"_s},
                           {u"pwm"_s, 0},           {u"armed"_s, 0},
                           {u"fault"_s, 0},         {u"board_fault"_s, 0},
                           {u"encoder_valid"_s, 1}, {u"outer_loop_mode"_s, 1}};
  const QJsonObject ready{
      {u"position"_s,
       QJsonObject{{u"ready"_s, true}, {u"reason"_s, u"ready"_s}}}};
  auto params = panel.currentTarget().parameters;
  params.insert(u"outer_loop_mode"_s, 1);
  params.insert(u"velocity_kp"_s, 0.6);
  params.insert(u"cascade_position_kp"_s, 18.0);
  params.insert(u"trajectory_velocity_turns_s"_s, 15.0);
  params.insert(u"trajectory_accel_turns_s2"_s, 40.0);
  params.insert(u"torque_constant_nm_per_a"_s, 0.12);
  params.insert(u"torque_limit_nm"_s, 0.6);
  params.insert(u"velocity_limit_turns_s"_s, 20.0);
  panel.applyLoadedParameters(params);
  panel.setDeviceReadback({{u"fw"_s, 5}}, status, ready);

  panel.findChild<QPushButton*>(u"spinModeOuter"_s)->click();
  panel.findChild<QPushButton*>(u"spinOuterExciteSine"_s)->click();
  QApplication::processEvents();

  auto* metricsBar = panel.findChild<QFrame*>(u"spinRefMetricsBar"_s);
  auto* errBtn = panel.findChild<QPushButton*>(u"spinScopeErrBtn"_s);
  auto* win5Btn = panel.findChild<QPushButton*>(u"spinRefWin5"_s);
  auto* win30Btn = panel.findChild<QPushButton*>(u"spinRefWin30"_s);
  auto* scopeSample = panel.findChild<QLabel*>(u"spinScopeSample"_s);
  auto* legendBox = panel.findChild<QWidget*>(u"spinScopeLegend"_s);
  auto* confirm = panel.findChild<QCheckBox*>(u"spinConfirmCheck"_s);
  auto* start = panel.findChild<QPushButton*>(u"spinStartButton"_s);
  auto* banner = panel.findChild<QFrame*>(u"spinBanner"_s);
  auto* bannerText = panel.findChild<QLabel*>(u"spinBannerText"_s);
  auto* wavePlot =
      dynamic_cast<WavePlot*>(panel.findChild<QWidget*>(u"spinWavePlot"_s));
  Require(metricsBar && errBtn && win5Btn && win30Btn && scopeSample &&
              legendBox && confirm && start && banner && bannerText && wavePlot,
          "ref curve panel widgets missing");
  confirm->setChecked(true);
  Require(metricsBar->isVisibleTo(&panel),
          "sine panel metricsBar must be visible");
  Require(start->isEnabled(), "sine panel startBtn must be enabled");
  Require(legendBox->findChildren<QLabel*>(u"spinLegendText"_s).size() == 4,
          "sine panel must preserve 4 spinLegendText labels");
  Require(wavePlot->rangeAxes().size() == 4,
          "sine panel must default to time axis + 3 WavePlot value axes");

  errBtn->click();
  QApplication::processEvents();
  const auto axesWithErr = wavePlot->rangeAxes();
  const bool hasErrAxis =
      std::any_of(axesWithErr.cbegin(), axesWithErr.cend(),
                  [](const auto& ax) { return ax.label.contains(u"误差"_s); });
  Require(axesWithErr.size() == 5 && hasErrAxis &&
              legendBox->findChildren<QLabel*>(u"spinLegendText"_s).size() == 4,
          "toggling error track must show 4th WavePlot track without changing "
          "base spinLegendText count");

  win5Btn->click();
  Require(scopeSample->text().contains(u"5 s"_s),
          "5s scope window did not update scopeSample label");
  win30Btn->click();
  Require(scopeSample->text().contains(u"30 s"_s),
          "30s scope window did not update scopeSample label");

  auto* ampSpin = panel.findChild<QDoubleSpinBox*>(u"spinRefAmp"_s);
  auto* wirePill = panel.findChild<QLabel*>(u"spinRefWirePill"_s);
  Require(ampSpin && wirePill, "spinRefAmp or spinRefWirePill missing");
  ampSpin->setValue(0.0);
  QApplication::processEvents();
  Require(!start->isEnabled() && banner->isVisible() &&
              banner->property("tone").toString() == u"danger"_s &&
              wirePill->property("tone").toString() == u"danger"_s,
          "zero curve amplitude must trip danger blocker");

  panel.findChild<QPushButton*>(u"spinRefPreset-1"_s)->click();
  QApplication::processEvents();
  Require(start->isEnabled() && !banner->isVisible(),
          "preset button must restore valid curve configuration");

  // 验证 3.5 Hz / 10 s 窗下待机预览按每周期至少 32 点采样，避免欠采样拍频。
  panel.findChild<QPushButton*>(u"spinRefWin10"_s)->click();
  auto* freqSpin = panel.findChild<QDoubleSpinBox*>(u"spinRefFreq"_s);
  Require(freqSpin != nullptr, "spinRefFreq missing");
  ampSpin->setValue(0.25);
  freqSpin->setValue(3.5);
  QApplication::processEvents();
  const QwtPlotCurve* refPosCurve = nullptr;
  for (const auto* plot : panel.findChildren<QwtPlot*>()) {
    for (const auto* item : plot->itemList(QwtPlotItem::Rtti_PlotCurve)) {
      if (item->title().text() == u"参考位置"_s) {
        refPosCurve = static_cast<const QwtPlotCurve*>(item);
        break;
      }
    }
    if (refPosCurve) break;
  }
  Require(
      refPosCurve && refPosCurve->dataSize() >= 1120,
      "high-frequency idle sine preview must oversample at least 32 pts/cycle");
  double maxSteady = -1.0;
  double minSteady = 1.0;
  double maxDt = 0.0;
  for (size_t i = 0; i < refPosCurve->dataSize(); ++i) {
    const QPointF pt = refPosCurve->sample(i);
    if (i > 0) {
      maxDt = std::max(maxDt, pt.x() - refPosCurve->sample(i - 1).x());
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

  panel.setDeviceReadback({{u"fw"_s, 4}}, status, ready);
  QApplication::processEvents();
  Require(!start->isEnabled() && banner->isVisible() &&
              bannerText->text().contains(u"fw≥5"_s),
          "fw=4 must warn and disable curve start");
}

void TestLiveScopeUsesWindowAndRetainsHistory() {
  GuideSpinPanel panel;
  panel.resize(1200, 760);
  panel.show();
  panel.setConnectionState(true, true, false, false);
  panel.selectMode(guide::SpinMode::Outer);
  panel.findChild<QPushButton*>(u"spinOuterExciteSine"_s)->click();
  auto* win5 = panel.findChild<QPushButton*>(u"spinRefWin5"_s);
  auto* win10 = panel.findChild<QPushButton*>(u"spinRefWin10"_s);
  auto* win30 = panel.findChild<QPushButton*>(u"spinRefWin30"_s);
  auto* wave =
      dynamic_cast<WavePlot*>(panel.findChild<QWidget*>(u"spinWavePlot"_s));
  Require(win5 && win10 && win30 && wave, "missing live window controls");
  win5->click();
  panel.setSpinPhase(guide::SpinPhase::Running);
  guide::SpinTelemetry sample;
  sample.sampleRateHz = 200;
  sample.encoderValid = true;
  sample.axisState = u"position"_s;
  for (int i = 0; i <= 6101; ++i) {
    sample.timeSec = i * 0.005;
    sample.iqA = i == 5200 ? std::numeric_limits<double>::quiet_NaN() : 0.2;
    sample.posTurns = sample.timeSec * 0.5;
    sample.posRefTurns = sample.timeSec;
    panel.appendTelemetry(sample);
  }
  Require(WaitUntil([&] {
            return wave->visibleTimeRange().second == sample.timeSec;
          }),
          "live scope must display the latest sample");
  const auto curve = [&](const QString& title) -> const QwtPlotCurve* {
    for (const auto* plot : panel.findChildren<QwtPlot*>()) {
      for (const auto* item : plot->itemList(QwtPlotItem::Rtti_PlotCurve)) {
        if (item->title().text() == title)
          return static_cast<const QwtPlotCurve*>(item);
      }
    }
    return nullptr;
  };
  const auto yBounds = [](const QwtPlotCurve* item) {
    const auto& range = item->plot()->axisScaleDiv(QwtPlot::yLeft);
    return std::pair<double, double>{range.lowerBound(), range.upperBound()};
  };
  std::optional<std::pair<double, double>> liveY;
  const auto checkWindow = [&](double span) {
    const auto* ref = curve(u"参考位置"_s);
    const double left =
        wave->liveDataStart(sample.timeSec - span, sample.timeSec);
    Require(
        ref && ref->dataSize() <=
                   static_cast<size_t>((sample.timeSec - left) * 200.0 + 3.0),
        "running scope must avoid expanding history outside the selected "
        "window");
    Require(ref->dataSize() > 1 && ref->sample(0).x() < left &&
                ref->sample(1).x() >= left &&
                ref->sample(ref->dataSize() - 1).x() == sample.timeSec,
            "live window must retain its left neighbor and newest sample");
    Require(ref->pen().style() == Qt::DashLine,
            "windowed reference channel must keep its dashed phase");
    const auto bounds = yBounds(ref);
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
  const auto* iq = curve(u"电流 Iq"_s);
  bool hasGap = false;
  for (size_t i = 0; iq && i < iq->dataSize(); ++i)
    hasGap = hasGap || !std::isfinite(iq->sample(i).y());
  Require(hasGap, "windowed channel generation must retain missing samples");
  win10->click();
  checkWindow(10.0);
  win30->click();
  checkWindow(30.0);
  win5->click();
  panel.setSpinPhase(guide::SpinPhase::Idle);
  const auto* stopped = curve(u"参考位置"_s);
  Require(
      stopped && stopped->dataSize() > 6000 && stopped->sample(0).x() < 0.02,
      "stopping must restore the complete retained recording");
  const auto stoppedY = yBounds(stopped);
  Require(liveY && std::abs(stoppedY.first - liveY->first) < 1e-9 &&
              std::abs(stoppedY.second - liveY->second) < 1e-9,
          "stopping must keep the same auto-y range as the live window");
  win10->click();
  win30->click();
  win5->click();
  stopped = curve(u"参考位置"_s);
  Require(
      stopped && stopped->dataSize() > 6000 && stopped->sample(0).x() < 0.02,
      "stopped window switching must preserve complete history for review");
}

void TestIdlePreviewCoalescesEditing() {
  GuideSpinPanel panel;
  panel.resize(1200, 760);
  panel.show();
  panel.setConnectionState(true, true, false, false);
  auto params = panel.currentTarget().parameters;
  params.insert(u"outer_loop_mode"_s, 1);
  params.insert(u"velocity_kp"_s, 0.6);
  params.insert(u"cascade_position_kp"_s, 18.0);
  params.insert(u"trajectory_velocity_turns_s"_s, 15.0);
  params.insert(u"trajectory_accel_turns_s2"_s, 40.0);
  params.insert(u"torque_constant_nm_per_a"_s, 0.12);
  params.insert(u"torque_limit_nm"_s, 0.6);
  params.insert(u"velocity_limit_turns_s"_s, 20.0);
  panel.applyLoadedParameters(params);
  panel.findChild<QPushButton*>(u"spinModeOuter"_s)->click();
  panel.findChild<QPushButton*>(u"spinOuterExciteSine"_s)->click();
  QApplication::processEvents();
  auto* spin = panel.findChild<QDoubleSpinBox*>(u"spinRefAmp"_s);
  auto* slider = panel.findChild<QSlider*>(u"spinRefSlider-0"_s);
  auto* start = panel.findChild<QPushButton*>(u"spinStartButton"_s);
  auto* confirm = panel.findChild<QCheckBox*>(u"spinConfirmCheck"_s);
  auto* wire = panel.findChild<QLabel*>(u"spinRefWirePill"_s);
  Require(spin && slider && start && confirm && wire,
          "missing preview editing widgets");
  const auto peak = [&] {
    double value = 0.0;
    for (const auto* plot : panel.findChildren<QwtPlot*>()) {
      for (const auto* item : plot->itemList(QwtPlotItem::Rtti_PlotCurve)) {
        if (item->title().text() != u"参考位置"_s) continue;
        const auto* curve = static_cast<const QwtPlotCurve*>(item);
        for (size_t i = 0; i < curve->dataSize(); ++i)
          value = std::max(value, std::abs(curve->sample(i).y()));
      }
    }
    return value;
  };
  spin->setValue(0.2);
  const double initialPeak = peak();
  Require(initialPeak > 0.19, "missing initial sine preview");

  slider->setSliderDown(true);
  for (int tick = 10; tick < 30; ++tick) slider->setValue(tick);
  Require(std::abs(panel.currentTarget().refCurve.posAmpTurns - 0.29) < 1e-9,
          "dragging must update the target immediately");
  Require(peak() == initialPeak,
          "dragging must coalesce preview generation before the next frame");
  Require(WaitUntil([&] { return std::abs(peak() - 0.29) < 0.002; }),
          "dragging must display the newest target on the next frame");

  slider->setValue(40);
  Require(std::abs(peak() - 0.29) < 0.002,
          "a new drag value must wait for the next preview frame");
  slider->setSliderDown(false);
  Require(std::abs(peak() - 0.4) < 0.002,
          "releasing the slider must synchronously display the final value");

  spin->setFocus();
  spin->setValue(0.3);
  spin->setValue(0.35);
  Require(std::abs(peak() - 0.4) < 0.002,
          "focused numeric edits must coalesce preview generation");
  QMetaObject::invokeMethod(spin, "editingFinished", Qt::DirectConnection);
  Require(
      std::abs(peak() - 0.35) < 0.002,
      "finishing a numeric edit must synchronously display the final value");
  spin->clearFocus();

  confirm->setChecked(true);
  slider->setSliderDown(true);
  spin->setValue(0.0);
  Require(
      !start->isEnabled() && wire->property("tone").toString() == u"danger"_s,
      "invalid targets must block start before deferred preview rendering");
  slider->setValue(20);
  panel.setSpinPhase(guide::SpinPhase::Running);
  guide::SpinTelemetry sample;
  sample.timeSec = 0.1;
  sample.posRefTurns = 0.8;
  sample.posTurns = 0.7;
  sample.encoderValid = true;
  sample.axisState = u"position"_s;
  panel.appendTelemetry(sample);
  panel.setSpinPhase(guide::SpinPhase::Idle);
  const double recordedPeak = peak();
  slider->setSliderDown(false);
  QEventLoop wait;
  QTimer::singleShot(60, &wait, &QEventLoop::quit);
  wait.exec();
  Require(recordedPeak == 0.8 && peak() == recordedPeak,
          "a pending preview must not replace a retained run recording");

  GuideSpinPanel currentPanel;
  currentPanel.show();
  currentPanel.selectMode(guide::SpinMode::Current);
  currentPanel.setSpinPhase(guide::SpinPhase::Running);
  int updates = 0;
  QObject::connect(&currentPanel, &GuideSpinPanel::targetUpdated,
                   [&](const guide::SpinTarget&) { ++updates; });
  auto* iqSlider = currentPanel.findChild<QSlider*>(u"spinIqSlider"_s);
  Require(iqSlider, "missing current slider");
  iqSlider->setSliderDown(true);
  iqSlider->setValue(40);
  Require(updates == 1 && currentPanel.currentTarget().iqTargetA == 0.4,
          "running target updates must not wait for idle preview rendering");
  iqSlider->setSliderDown(false);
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
  GuideSpinPanel panel;
  panel.resize(1200, 760);
  panel.show();
  panel.setConnectionState(true, false, false, false, u"串口 COM9"_s);
  const QJsonObject status{{u"ok"_s, true},         {u"state"_s, u"idle"_s},
                           {u"pwm"_s, 0},           {u"armed"_s, 0},
                           {u"fault"_s, 0},         {u"board_fault"_s, 0},
                           {u"encoder_valid"_s, 1}, {u"outer_loop_mode"_s, 1}};
  const QJsonObject ready{
      {u"position"_s,
       QJsonObject{{u"ready"_s, true}, {u"reason"_s, u"ready"_s}}}};
  auto params = panel.currentTarget().parameters;
  params.insert(u"outer_loop_mode"_s, 1);
  params.insert(u"velocity_kp"_s, 0.6);
  params.insert(u"cascade_position_kp"_s, 18.0);
  params.insert(u"trajectory_velocity_turns_s"_s, 15.0);
  params.insert(u"torque_constant_nm_per_a"_s, 0.12);
  params.insert(u"torque_limit_nm"_s, 0.6);
  params.insert(u"velocity_limit_turns_s"_s, 20.0);
  panel.applyLoadedParameters(params);
  panel.setDeviceReadback({{u"fw"_s, 5}}, status, ready);
  panel.findChild<QPushButton*>(u"spinModeOuter"_s)->click();
  panel.findChild<QPushButton*>(u"spinOuterExciteSine"_s)->click();
  panel.findChild<QDoubleSpinBox*>(u"spinRefFreq"_s)->setValue(1.0);
  panel.findChild<QDoubleSpinBox*>(u"spinRefAmp"_s)->setValue(0.5);
  QApplication::processEvents();

  auto* ffBtn = panel.findChild<QPushButton*>(u"spinRefFfBtn"_s);
  auto* tagLbl = panel.findChild<QLabel*>(u"spinRefTag"_s);
  QList<QLabel*> metricPills =
      panel.findChildren<QLabel*>(u"spinRefMetricPill"_s);
  QLabel* satPill = nullptr;
  for (auto* lbl : panel.findChildren<QLabel*>(u"spinImpFbPill"_s)) {
    if (lbl->text().contains(u"触及限幅"_s)) {
      satPill = lbl;
      break;
    }
  }
  Require(ffBtn && tagLbl && satPill && metricPills.size() >= 4,
          "metrics reset test widgets missing");
  auto* peakLbl = metricPills[0];
  auto* lagLbl = metricPills[2];
  const auto positionPointCount = [&]() -> size_t {
    for (const auto* plot : panel.findChildren<QwtPlot*>()) {
      for (const auto* item : plot->itemList(QwtPlotItem::Rtti_PlotCurve)) {
        if (item->title().text() == u"实测位置"_s) {
          return static_cast<const QwtPlotCurve*>(item)->dataSize();
        }
      }
    }
    return 0;
  };

  // 启动运行并注入含饱和的前半段（前馈开，大误差 + 限幅）。
  panel.setSpinPhase(guide::SpinPhase::Running, u"运行中"_s);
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
    panel.appendTelemetry(pt);
  }
  Require(WaitUntil([&] {
            return tagLbl->text() == u"正弦 · 前馈开"_s &&
                   satPill->isVisibleTo(&panel) && positionPointCount() >= 81;
          }),
          "pre-toggle metrics must reflect feedforward on and saturation");

  // 运行中关闭前馈：保留已有波形点，重置指标与饱和锁存。
  const size_t preTogglePoints = positionPointCount();
  ffBtn->click();
  QApplication::processEvents();
  Require(tagLbl->text() == u"正弦 · 纯反馈"_s && !satPill->isVisibleTo(&panel),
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
    panel.appendTelemetry(pt);
  }
  Require(
      WaitUntil([&] {
        return peakLbl->text() == u"Peak ±0.000 rev"_s &&
               lagLbl->text().contains(u"+0.0°"_s) &&
               !satPill->isVisibleTo(&panel) && positionPointCount() >= 171;
      }),
      "post-toggle steady metrics must exclude pre-toggle and settle error");

  // 停机后再切换前馈按钮，不得篡改已完成试转的标签和指标。
  panel.setSpinPhase(guide::SpinPhase::Idle, u"待机"_s);
  QApplication::processEvents();
  const QString finishedPeak = peakLbl->text();
  ffBtn->click();
  QApplication::processEvents();
  Require(
      tagLbl->text() == u"正弦 · 纯反馈"_s && peakLbl->text() == finishedPeak,
      "idle ff toggle must not overwrite finished run tag or metrics");
}

void TestScopeHeaderOfflineRefFreezeAndClear() {
  GuideSpinPanel panel;
  panel.resize(1200, 760);
  panel.show();
  QApplication::processEvents();

  const auto curveNamed = [&](const QString& title) -> const QwtPlotCurve* {
    for (const auto* plot : panel.findChildren<QwtPlot*>()) {
      for (const auto* item : plot->itemList(QwtPlotItem::Rtti_PlotCurve)) {
        if (item->title().text() == title)
          return static_cast<const QwtPlotCurve*>(item);
      }
    }
    return nullptr;
  };
  auto* offlineHint = panel.findChild<QLabel*>(u"spinScopeOfflineHint"_s);
  auto* refBtn = panel.findChild<QPushButton*>(u"spinScopeRefBtn"_s);
  auto* freezeBtn = panel.findChild<QPushButton*>(u"spinScopeFreezeBtn"_s);
  auto* clearBtn = panel.findChild<QPushButton*>(u"spinScopeClearBtn"_s);
  auto* scopeTitle = panel.findChild<QLabel*>(u"spinScopeTitle"_s);
  auto* iqCurve = curveNamed(u"电流 Iq"_s);
  auto* iqRefCurve = curveNamed(u"电流参考"_s);
  Require(offlineHint && refBtn && freezeBtn && clearBtn && scopeTitle &&
              iqCurve && iqRefCurve,
          "missing new spin scope header controls");
  Require(offlineHint->isVisibleTo(&panel) && iqCurve->dataSize() == 0 &&
              iqRefCurve->dataSize() == 0,
          "offline spin scope must show centered hint without fake 0 trace");

  panel.setConnectionState(true, true, false, false, u"模拟"_s);
  QApplication::processEvents();
  Require(!offlineHint->isVisibleTo(&panel) && refBtn->isChecked() &&
              iqRefCurve->dataSize() >= 1 &&
              std::isfinite(iqRefCurve->sample(0).y()),
          "connected spin scope must hide offline hint and show reference");

  refBtn->click();
  QApplication::processEvents();
  bool anyFiniteRef = false;
  for (size_t i = 0; i < iqRefCurve->dataSize(); ++i) {
    if (std::isfinite(iqRefCurve->sample(i).y())) anyFiniteRef = true;
  }
  Require(!refBtn->isChecked() && !anyFiniteRef,
          "unchecking reference toggle must hide reference curves");
  refBtn->click();
  QApplication::processEvents();
  Require(refBtn->isChecked() && iqRefCurve->dataSize() >= 1 &&
              std::isfinite(iqRefCurve->sample(0).y()),
          "rechecking reference toggle must restore reference curves");

  panel.findChild<QPushButton*>(u"spinExciteStepBtn"_s)->click();
  QApplication::processEvents();
  Require(iqRefCurve->dataSize() > 2,
          "step excitation idle preview must generate square-wave corners");

  panel.setSpinPhase(guide::SpinPhase::Running);
  guide::SpinTelemetry first;
  first.timeSec = 1.0;
  first.elapsedSec = 1.0;
  first.iqA = 0.4;
  first.encoderValid = true;
  panel.appendTelemetry(first);
  Require(WaitUntil([&] {
            return iqCurve->dataSize() == 1 && iqCurve->sample(0).x() == 1.0;
          }),
          "first telemetry sample must render before freezing");

  freezeBtn->click();
  QApplication::processEvents();
  Require(freezeBtn->isChecked() && freezeBtn->text() == u"继续"_s &&
              scopeTitle->text().contains(u"已定格"_s),
          "freeze button must toggle label and scope title badge");

  guide::SpinTelemetry newer;
  newer.timeSec = 5.0;
  newer.elapsedSec = 5.0;
  newer.iqA = 1.5;
  newer.encoderValid = true;
  panel.appendTelemetry(newer);
  QApplication::processEvents();
  QEventLoop settle;
  QTimer::singleShot(60, &settle, &QEventLoop::quit);
  settle.exec();
  Require(
      iqCurve->dataSize() == 1 && iqCurve->sample(0).x() == 1.0,
      "frozen scope must retain the frozen snapshot while telemetry arrives");
  const auto labels = panel.findChildren<QLabel*>(u"summaryValue"_s);
  Require(
      std::any_of(labels.cbegin(), labels.cend(),
                  [](const QLabel* l) { return l->text() == u"+1.50 A"_s; }),
      "KPI cards must keep updating while scope is frozen");

  freezeBtn->click();
  Require(WaitUntil([&] {
            return iqCurve->dataSize() >= 2 &&
                   iqCurve->sample(iqCurve->dataSize() - 1).x() == 5.0;
          }),
          "unfreezing scope must catch up to live samples");

  panel.setSpinPhase(guide::SpinPhase::Idle);
  QApplication::processEvents();
  Require(clearBtn->isEnabled() && scopeTitle->text() == u"上次运行"_s,
          "clear button must enable for retained idle trace");
  clearBtn->click();
  QApplication::processEvents();
  Require(!clearBtn->isEnabled() && scopeTitle->text() == u"待机预览"_s,
          "clearing trace must restore idle preview and disable clear button");
}

}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  if (app.arguments().contains(u"--idle-preview"_s)) {
    TestIdlePreviewCoalescesEditing();
    return 0;
  }
  if (app.arguments().contains(u"--live-window"_s)) {
    TestLiveScopeUsesWindowAndRetainsHistory();
    return 0;
  }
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
  TestImpedancePanelAndIsolation();
  TestImpedanceRealProtocolAndStream();
  TestImpedanceSimulatedPhysicsAndPoke();
  TestRefCurveMathAndMetrics();
  TestRefCurvePanelAndErrorTrack();
  TestRefCurveRealProtocolAndLiveFf();
  TestRefCurveSimulatedPhysics();
  TestRefCurveMetricsResetOnLiveFfToggle();
  TestScopeHeaderOfflineRefFreezeAndClear();
  return 0;
}
