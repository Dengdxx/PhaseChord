/** @file guide_spin_test.cpp
 *  @brief 电机试转面板安全性与控制器状态机、串口协议顺序及停机调参单元测试。
 */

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
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QPushButton>
#include <QScrollBar>
#include <QSemaphore>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <stdexcept>

#include "appearance/appearance.hpp"
#include "cli/cli.hpp"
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
  int infoOpenLoop = 1;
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
              {u"open_loop"_s, state_->infoOpenLoop},
              {u"fw"_s, 2},
              {u"board_uid"_s, u"TEST-BOARD"_s}};
    }
    if (command == u"status"_s) {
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
              {u"fresh"_s, 1},
              {u"fault"_s, state_->fault},
              {u"board_fault"_s, state_->boardFault},
              {u"encoder_valid"_s, 1},
              {u"current_limited"_s, 0},
              {u"voltage_limited"_s, 0},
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
    if (command == u"stop"_s || command == u"clear"_s) {
      if (command == u"stop"_s && state_->faultOnStop) {
        state_->state = u"fault"_s;
        state_->pwm = state_->armed = 0;
        state_->fault = 2;
        return {{u"ok"_s, true}};
      }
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
    if (!state_->throwOnStopConfirm) {
      state_->state = u"fault"_s;
      state_->pwm = 0;
      state_->armed = 0;
      state_->fault = 1;
    }
    return true;
  }

 private:
  std::shared_ptr<FakeBoardState> state_;
};

void TestPanelSafetyAndWavePlot() {
  GuideSpinPanel panel;
  panel.resize(1100, 760);
  panel.show();
  panel.setConnectionState(true, true, false, false, u"模拟 · 已标定"_s);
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
  auto* applyBtn = panel.findChild<QPushButton*>(u"spinApplyParams"_s);
  auto* resetBtn = panel.findChild<QPushButton*>(u"spinResetParams"_s);
  auto* dialogApply = panel.findChild<QPushButton*>(u"spinDialogApplyRam"_s);
  auto* banner = panel.findChild<QFrame*>(u"spinBanner"_s);
  auto* bannerAction = panel.findChild<QPushButton*>(u"spinBannerAction"_s);
  auto* scopeTitle = panel.findChild<QLabel*>(u"spinScopeTitle"_s);
  auto* paramsBadge = panel.findChild<QLabel*>(u"spinParamsSync"_s);
  auto* wavePlot =
      dynamic_cast<WavePlot*>(panel.findChild<QWidget*>(u"spinWavePlot"_s));
  Require(modeOpen && modeCur && modeOuter && confirm && startBtn && applyBtn &&
              resetBtn && dialogApply && banner && bannerAction && wavePlot &&
              scopeTitle && paramsBadge,
          "missing expected GuideSpinPanel widgets");
  Require(scopeTitle->text() == u"待机预览"_s,
          "idle preview must be distinct from captured telemetry");

  // 默认参数与部分写后读回都不能冒称已取得当前模式的完整 RAM 基线。
  Require(paramsBadge->text() == u"未读回"_s && resetBtn->isEnabled(),
          "default simulated parameters must stay usable without claiming "
          "readback");
  panel.applyLoadedParameters({{u"current_bandwidth_hz"_s, 200.0}});
  Require(paramsBadge->text() == u"未读回"_s,
          "partial parameter readback must remain incomplete");
  panel.findChild<QDoubleSpinBox*>(u"spinParam-deadtime_comp_v"_s)
      ->setValue(0.02);
  Require(paramsBadge->text() == u"待写入 RAM"_s,
          "draft edits must take precedence over incomplete readback");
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
  panel.setConnectionState(true, true, false, false, u"模拟 · 待标定"_s);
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
              !dialogApply->isEnabled(),
          "RAM apply/reset buttons must lock while running");

  panel.setSpinPhase(guide::SpinPhase::Stopping);
  for (auto* sp : panel.findChildren<QDoubleSpinBox*>()) {
    if (sp->objectName().startsWith(u"spinParam-"_s)) {
      Require(!sp->isEnabled(),
              "RAM param editor must stay locked while stopping");
    }
  }
  Require(!applyBtn->isEnabled() && !resetBtn->isEnabled() &&
              !dialogApply->isEnabled(),
          "RAM apply/reset buttons must stay locked while stopping");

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
      {{u"open_loop"_s, 1}}, {{u"state"_s, u"idle"_s}, {u"encoder_valid"_s, 1}},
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
  Require(startBtn->isEnabled(),
          "open loop should be startable when open_loop=1");

  // info.open_loop=0 时阻塞开环模式并给出告警条。
  panel.setDeviceReadback({{u"open_loop"_s, 0}},
                          {{u"state"_s, u"idle"_s}, {u"encoder_valid"_s, 1}},
                          {});
  Require(banner->isVisible() && banner->property("tone") == u"warning"_s &&
              !startBtn->isEnabled(),
          "open_loop=0 must warn and block open-loop start");

  // 三轨示波器接收遥测后，停机复查 refresh 不得清空已采集波形。
  panel.setDeviceReadback({{u"open_loop"_s, 1}},
                          {{u"state"_s, u"idle"_s}, {u"encoder_valid"_s, 1}},
                          {});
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
      if (ax.label.contains(u"(圈/s)"_s) && ax.maximum >= 12.0) hasRps = true;
      if (ax.label.contains(u"(圈)"_s) && ax.maximum >= 3.0) hasTurn = true;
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
  const auto verifySharedTimeAxis = [&](bool compact, qreal scale) {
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
      Require(plot->minimumHeight() ==
                      qRound((compact ? (visible ? 126 : 100) : 260) * scale) &&
                  plot->canvas()->minimumHeight() ==
                      qRound((compact ? 60 : 170) * scale),
              "shared-axis track metrics must retain their design scale");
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
  verifySharedTimeAxis(true, 1.0);
  wavePlot->setUiScale(0.75);
  wavePlot->setUiScale(0.75);
  verifySharedTimeAxis(true, 0.75);
  wavePlot->setCompact(false);
  verifySharedTimeAxis(false, 0.75);
  wavePlot->setCompact(true);
  wavePlot->setUiScale(1.0);
  verifySharedTimeAxis(true, 1.0);
  panel.setDeviceReadback({{u"open_loop"_s, 1}},
                          {{u"state"_s, u"idle"_s}, {u"encoder_valid"_s, 1}},
                          {});
  Require(verifyScopeAxes(),
          "post-stop setDeviceReadback must preserve captured spin trace");
  panel.applyLoadedParameters({{u"bus_voltage_v"_s, 12.4},
                               {u"current_limit_a"_s, 2.0},
                               {u"trip_current_a"_s, 3.0},
                               {u"pole_pairs"_s, 7}});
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
  panel.setDeviceReadback(
      {}, {{u"state"_s, u"idle"_s}, {u"pwm"_s, 0}, {u"armed"_s, 0}}, {});
  Require(resetBtn->isEnabled(),
          "verified bridge-off idle must allow RAM editing");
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
  for (const auto& mode : {u"Open"_s, u"Current"_s, u"Outer"_s}) {
    panel->findChild<QPushButton*>(u"spinMode"_s + mode)->click();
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
    Require(
        page.verticalScrollBar()->maximum() == 0,
        "spin controls and three waveform tracks must fit the default window");
  }
}

void TestControllerRealProtocols() {
  // 1. 固件不支持开环时拒绝启动。
  {
    auto board = std::make_shared<FakeBoardState>();
    board->infoOpenLoop = 0;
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
        "open_loop=0 check did not finish");
    Require(failCount >= 1 && !board->commands.contains(u"start open_loop"_s),
            "controller must refuse start open_loop when info.open_loop == 0");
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

}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  TestPanelSafetyAndWavePlot();
  TestStyledPanelLayout();
  TestControllerRealProtocols();
  TestLostStartReplyKeepsOutputUncertain();
  TestStopDuringPreflight();
  TestCancelWhileWaitingForStartReply();
  TestStoppedFaultAndSlowRamp();
  TestPartialParameterWriteReadback();
  TestEmergencyDuringStopRamp();
  TestSimulatedRunAndRunningWriteLock();
  return 0;
}
