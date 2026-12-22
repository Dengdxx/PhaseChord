/** @file guide_spin_view_model.cpp
 *  @brief 实现电机试转视图模型的生命周期、目标控制、状态迁移与全量刷新编排。
 */

#include <QFile>
#include <QJsonDocument>
#include <QVariantMap>
#include <algorithm>
#include <cmath>
#include <utility>

#include "appearance/appearance.hpp"
#include "device/status_readback.hpp"
#include "hardware_guide/guide_spin_view_model_impl.hpp"
#include "hardware_guide/task_execution.hpp"

namespace guide::spin_vm_detail {

QString ReadinessMessage(const QString& reason) {
  static const QJsonObject hints = [] {
    QFile file(u":/ready-hints.zh.json"_s);
    if (!file.open(QIODevice::ReadOnly)) return QJsonObject{};
    return QJsonDocument::fromJson(file.readAll()).object();
  }();
  const QString hint = hints.value(reason).toString();
  return hint.isEmpty() ? reason : u"%1 · %2"_s.arg(reason, hint);
}

QJsonObject DefaultSpinParameters() {
  QJsonObject obj;
  for (const auto& s : kBenchSpecs) {
    obj.insert(QString::fromLatin1(s.key), s.default_val);
  }
  for (const auto& s : kInnerSpecs) {
    obj.insert(QString::fromLatin1(s.key), s.default_val);
  }
  for (const auto& s : kSingleSpecs) {
    obj.insert(QString::fromLatin1(s.key), s.default_val);
  }
  for (const auto& s : kCascadeSpecs) {
    obj.insert(QString::fromLatin1(s.key), s.default_val);
  }
  for (const auto& s : kSharedOuterSpecs) {
    obj.insert(QString::fromLatin1(s.key), s.default_val);
  }
  obj.insert(u"outer_loop_mode"_s, 1);
  obj.insert(u"resistance_feedforward_enabled"_s, 0);
  obj.insert(u"inductance_feedforward_enabled"_s, 0);
  obj.insert(u"back_emf_feedforward_enabled"_s, 0);
  obj.insert(u"stop_ramp_a_s"_s, 1.0);
  obj.insert(u"command_timeout_ms"_s, 500);
  obj.insert(u"min_duty"_s, 0.15);
  return obj;
}

}  // namespace guide::spin_vm_detail

using namespace Qt::StringLiterals;
using namespace guide::spin_vm_detail;

GuideSpinViewModel::GuideSpinViewModel(QObject* parent)
    : QObject(parent),
      d_(std::make_unique<Impl>()),
      applied_params_(DefaultSpinParameters()),
      draft_params_(applied_params_),
      write_feedback_timer_(new QTimer(this)),
      redraw_timer_(new QTimer(this)),
      idle_preview_timer_(new QTimer(this)),
      target_notify_timer_(new QTimer(this)) {
  scope_plot_.setCompact(true);
  scope_plot_.setShowLegend(false);
  connect(&scope_plot_, &WavePlotController::viewChanged, this, [this] {
    const bool can_reset = scope_plot_.hasManualView();
    if (cached_can_reset_view_ != can_reset) {
      cached_can_reset_view_ = can_reset;
      emit scopeUiChanged();
    }
  });

  bench_specs_ = BuildSpecList(kBenchSpecs);
  inner_specs_ = BuildSpecList(kInnerSpecs);
  single_specs_ = BuildSpecList(kSingleSpecs);
  cascade_specs_ = BuildSpecList(kCascadeSpecs);
  shared_outer_specs_ = BuildSpecList(kSharedOuterSpecs);

  imp_field_specs_.reserve(static_cast<qsizetype>(kImpFieldSpecs.size()));
  for (int i = 0; i < static_cast<int>(kImpFieldSpecs.size()); ++i) {
    const auto& s = kImpFieldSpecs[i];
    imp_field_specs_.append(QVariantMap{
        {u"index"_s, i},
        {u"key"_s, QString::fromLatin1(s.key)},
        {u"objectName"_s, u"spinImp-"_s + QString::fromLatin1(s.key)},
        {u"sliderObjectName"_s,
         u"spinImpSlider-"_s + QString::fromLatin1(s.key)},
        {u"symbol"_s, QString::fromUtf16(s.symbol)},
        {u"unit"_s, QString::fromUtf16(s.unit)},
        {u"name"_s, QString::fromUtf16(s.name)},
        {u"minVal"_s, s.min_val},
        {u"maxVal"_s, s.max_val},
        {u"step"_s, s.step},
        {u"decimals"_s, s.decimals},
        {u"sliderMin"_s, s.slider_min / s.slider_scale},
        {u"sliderMax"_s, s.slider_max / s.slider_scale},
        {u"sliderStep"_s, 1.0 / s.slider_scale},
        {u"defaultVal"_s, s.default_val},
    });
  }

  imp_presets_.reserve(static_cast<qsizetype>(kImpPresets.size()));
  for (int i = 0; i < static_cast<int>(kImpPresets.size()); ++i) {
    const auto& p = kImpPresets[i];
    imp_presets_.append(QVariantMap{
        {u"index"_s, i},
        {u"id"_s, QString::fromLatin1(p.id)},
        {u"objectName"_s, u"spinImpPreset-"_s + QString::fromLatin1(p.id)},
        {u"label"_s, QString::fromUtf16(p.label)},
        {u"tip"_s, QString::fromUtf16(p.tip)},
    });
  }

  setAppearance(AppearanceTheme{});

  write_feedback_timer_->setSingleShot(true);
  connect(write_feedback_timer_, &QTimer::timeout, this, [this] {
    refreshParamBadges();
    emit paramsUiChanged();
  });

  redraw_timer_->setSingleShot(true);
  redraw_timer_->setTimerType(Qt::PreciseTimer);
  connect(redraw_timer_, &QTimer::timeout, this, [this] {
    if (page_active_) flushTelemetryUi();
  });

  idle_preview_timer_->setSingleShot(true);
  connect(idle_preview_timer_, &QTimer::timeout, this,
          [this] { flushIdleScopePreview(); });

  target_notify_timer_->setSingleShot(true);
  connect(target_notify_timer_, &QTimer::timeout, this,
          [this] { flushTargetNotify(); });

  refreshTargetBounds();
  updateWavePlot(false);
  refreshAll(false);
}

GuideSpinViewModel::~GuideSpinViewModel() = default;

QString GuideSpinViewModel::modeTagText() const {
  return mode_ == guide::SpinMode::OpenLoop ? u"电压矢量"_s : u"电流内环"_s;
}

int GuideSpinViewModel::excitation() const {
  return excitation_ == guide::SpinExcitation::Step       ? 1
         : excitation_ == guide::SpinExcitation::Sine     ? 2
         : excitation_ == guide::SpinExcitation::Triangle ? 3
         : excitation_ == guide::SpinExcitation::Chirp    ? 4
                                                          : 0;
}

bool GuideSpinViewModel::isImpedanceView() const {
  return mode_ == guide::SpinMode::Outer &&
         effectiveOuterView() == OuterView::Impedance;
}

bool GuideSpinViewModel::controlsLocked() const {
  return isBusy() || !conn_available_ || ext_busy_ || write_pending_ ||
         unknown_out_ || isRemoteActive();
}

bool GuideSpinViewModel::targetLocked() const {
  const bool locked = !conn_available_ || ext_busy_ || write_pending_ ||
                      unknown_out_ || isRemoteActive();
  return phase_ == guide::SpinPhase::Stopping || locked;
}

bool GuideSpinViewModel::canSwitchOuterCmd() const {
  if (targetLocked()) return false;
  if (phase_ != guide::SpinPhase::Running) return true;
  if (isCurveModeActive()) return false;
  return true;
}

void GuideSpinViewModel::syncPresetLists() {
  const double vbus = std::max(6.0, appliedValue(u"bus_voltage_v"_s, 12.4));
  const double min_duty =
      std::clamp(appliedValue(u"min_duty"_s, 0.15), 0.0001, 0.49);
  const double vmax = (1.0 - 2.0 * min_duty) * vbus / std::sqrt(3.0);
  const double ilim = std::max(0.2, appliedValue(u"current_limit_a"_s, 2.0));
  const bool locked = targetLocked();

  if (!presets_initialized_ || !SameValue(cached_ol_vmax_, vmax) ||
      cached_ol_locked_ != locked) {
    QVariantList next_ol;
    next_ol.reserve(static_cast<qsizetype>(kOlVoltagePresets.size()));
    for (double vp : kOlVoltagePresets) {
      next_ol.append(QVariantMap{
          {u"value"_s, vp},
          {u"label"_s, u"%1 V"_s.arg(vp, 0, 'f', 1)},
          {u"enabled"_s, !locked && vp <= vmax + 1e-4},
      });
    }
    ol_voltage_preset_states_ = std::move(next_ol);
    cached_ol_vmax_ = vmax;
    cached_ol_locked_ = locked;
    emit olVoltagePresetsChanged();
  }

  if (!presets_initialized_ || !SameValue(cached_iq_ilim_, ilim) ||
      cached_iq_locked_ != locked) {
    QVariantList next_iq;
    next_iq.reserve(static_cast<qsizetype>(kIqPresets.size()));
    for (double val : kIqPresets) {
      next_iq.append(QVariantMap{
          {u"value"_s, val},
          {u"label"_s,
           u"%1 A"_s.arg(val > 0 ? u"+"_s + QString::number(val, 'f', 1)
                                 : QString::number(val, 'f', 1))},
          {u"visible"_s, std::abs(val) <= ilim + 1e-4},
          {u"enabled"_s, !locked},
      });
    }
    iq_preset_states_ = std::move(next_iq);
    cached_iq_ilim_ = ilim;
    cached_iq_locked_ = locked;
    emit iqPresetsChanged();
  }

  presets_initialized_ = true;
}

bool GuideSpinViewModel::sendMoveVisible() const {
  return !isCurveModeActive() && outer_cmd_ == guide::SpinOuterCmd::Position &&
         phase_ == guide::SpinPhase::Running;
}

bool GuideSpinViewModel::refFfEnabled() const {
  const bool locked = !conn_available_ || ext_busy_ || write_pending_ ||
                      unknown_out_ || isRemoteActive();
  return isCurveModeActive() && !locked && phase_ != guide::SpinPhase::Stopping;
}

bool GuideSpinViewModel::impPokeEnabled() const {
  const bool locked = !conn_available_ || ext_busy_ || write_pending_ ||
                      unknown_out_ || isRemoteActive();
  return is_simulation_ && phase_ == guide::SpinPhase::Running && !locked;
}

QString GuideSpinViewModel::stepPeriodText() const {
  return u"%1s"_s.arg(step_period_sec_, 0, 'f', 0);
}

bool GuideSpinViewModel::sharedStepPeriodVisible() const {
  return mode_ != guide::SpinMode::Outer &&
         excitation_ == guide::SpinExcitation::Step;
}

bool GuideSpinViewModel::outerStepPeriodVisible() const {
  return excitation_ == guide::SpinExcitation::Step;
}

bool GuideSpinViewModel::velDirectActive() const {
  return mode_ == guide::SpinMode::Outer &&
         outer_cmd_ == guide::SpinOuterCmd::Velocity;
}

bool GuideSpinViewModel::cascadeVisible() const {
  return effectiveOuterView() == OuterView::Cascade;
}

bool GuideSpinViewModel::singleVisible() const {
  return effectiveOuterView() == OuterView::Single;
}

void GuideSpinViewModel::setPageActive(bool active) {
  if (page_active_ == active) return;
  page_active_ = active;
  if (page_active_ && pending_redraw_) {
    redraw_timer_->start(0);
  }
}

void GuideSpinViewModel::setMode(int mode_val) {
  if (isBusy()) return;
  if (mode_val < 0 || mode_val > 2) return;
  const auto next = static_cast<guide::SpinMode>(mode_val);
  if (next == mode_) return;
  mode_ = next;
  has_run_trace_ = false;
  last_run_was_curve_ = false;
  clearFreezeState();
  if (mode_ != guide::SpinMode::Outer &&
      guide::isCurveExcitation(excitation_)) {
    excitation_ = guide::SpinExcitation::Constant;
  }
  confirm_checked_ = false;
  resetIdleScopePreview();
  refreshAll(false);
}

void GuideSpinViewModel::setOuterView(int view_id) {
  if (isBusy()) return;
  OuterView next = OuterView::Single;
  if (view_id == 0 && supportsCascade()) {
    next = OuterView::Cascade;
  } else if (view_id == 2) {
    next = OuterView::Impedance;
  }
  if (next == outer_view_) return;
  outer_view_ = next;
  if (next == OuterView::Impedance) {
    last_run_was_curve_ = false;
    if (guide::isCurveExcitation(excitation_)) {
      excitation_ = guide::SpinExcitation::Constant;
    }
  }
  confirm_checked_ = false;
  refreshTargetBounds();
  if (!has_run_trace_) {
    resetIdleScopePreview();
  } else {
    updateWavePlot(false);
  }
  refreshAll(false);
}

void GuideSpinViewModel::setOuterCmd(int cmd) {
  if (isBusy() && isCurveModeActive()) return;
  if (phase_ == guide::SpinPhase::Running &&
      !cascadeBlocker(cmd == 0 ? guide::SpinOuterCmd::Position
                               : guide::SpinOuterCmd::Velocity)
           .isEmpty()) {
    return;
  }
  const auto next =
      cmd == 0 ? guide::SpinOuterCmd::Position : guide::SpinOuterCmd::Velocity;
  if (outer_cmd_ == next) return;
  outer_cmd_ = next;
  const bool plot_updated = !isBusy() && !has_run_trace_;
  if (plot_updated) resetIdleScopePreview();
  refreshAll(!plot_updated);
  notifyTargetChange();
}

void GuideSpinViewModel::setExcitation(int excite) {
  if (isBusy()) return;
  static constexpr std::array<guide::SpinExcitation, 5> kOrder{{
      guide::SpinExcitation::Constant,
      guide::SpinExcitation::Step,
      guide::SpinExcitation::Sine,
      guide::SpinExcitation::Triangle,
      guide::SpinExcitation::Chirp,
  }};
  if (excite < 0 || excite >= static_cast<int>(kOrder.size())) return;
  const auto next = kOrder[excite];
  if (mode_ != guide::SpinMode::Outer && guide::isCurveExcitation(next)) return;
  if (next == excitation_) return;
  const bool was_curve = guide::isCurveExcitation(excitation_);
  const bool will_curve = guide::isCurveExcitation(next);
  excitation_ = next;
  has_run_trace_ = false;
  if (!will_curve) last_run_was_curve_ = false;
  if (!was_curve && will_curve) {
    scope_window_sec_ = 10.0;
    if (duration_sec_ < 8.0) {
      duration_sec_ = next == guide::SpinExcitation::Chirp ? 10.0 : 8.0;
      emit targetSpinsChanged();
    }
  } else if (next == guide::SpinExcitation::Chirp && duration_sec_ < 8.0) {
    duration_sec_ = 10.0;
    emit targetSpinsChanged();
  }
  if (next == guide::SpinExcitation::Chirp && ref_preset_id_ != u"std"_s &&
      ref_preset_id_ != u"wide"_s) {
    const auto presets = guide::refCurvePresetsFor(
        guide::RefCurveKind::Chirp, outer_cmd_ == guide::SpinOuterCmd::Velocity,
        ref_curve_);
    if (!presets.isEmpty()) {
      ref_preset_id_ = presets.front().id;
      const bool keep_ff = ref_curve_.feedforward;
      ref_curve_ = presets.front().values;
      ref_curve_.feedforward = keep_ff;
    }
  }
  resetIdleScopePreview();
  refreshAll(false);
}

void GuideSpinViewModel::cycleStepPeriod() {
  if (isBusy()) return;
  auto it =
      std::find(kStepPeriods.begin(), kStepPeriods.end(), step_period_sec_);
  const size_t next =
      it == kStepPeriods.end()
          ? 0
          : size_t((it - kStepPeriods.begin() + 1) % kStepPeriods.size());
  step_period_sec_ = kStepPeriods[next];
  const bool plot_updated = !isBusy() && !has_run_trace_ && !scope_frozen_;
  if (plot_updated) resetIdleScopePreview();
  refreshAll(!plot_updated);
}

void GuideSpinViewModel::setDurationMode(int dmode) {
  if (isBusy()) return;
  const auto next = dmode == 0 ? guide::SpinDurationMode::Timed
                               : guide::SpinDurationMode::Continuous;
  if (duration_mode_ == next) return;
  duration_mode_ = next;
  refreshAll();
}

void GuideSpinViewModel::setDurationSec(double sec) {
  if (!std::isfinite(sec)) return;
  const double clamped = std::clamp(sec, 0.5, 60.0);
  if (SameValue(duration_sec_, clamped)) return;
  duration_sec_ = clamped;
  if (isCurveModeActive()) {
    syncRefCurveUi();
    requestIdleScopePreview(false);
    refreshOperationalUi();
    emit targetUiChanged();
    emit paramsUiChanged();
  } else if (!isBusy() && !has_run_trace_) {
    refreshIdleStatus();
  }
  emit stateChanged();
}

void GuideSpinViewModel::setOlVoltage(double volts, bool from_slider) {
  if (!std::isfinite(volts)) return;
  const double clamped = std::clamp(volts, 0.0, ol_voltage_max_);
  if (SameValue(ol_voltage_, clamped)) return;
  ol_voltage_ = clamped;
  if (from_slider) {
    emit targetSpinsChanged();
  } else {
    emit targetSlidersChanged();
  }
  if (!isBusy() && !has_run_trace_) refreshIdleStatus();
  notifyTargetChange();
  emit targetUiChanged();
}

void GuideSpinViewModel::setOlUnit(int unit_idx) {
  if (unit_idx < 0 || unit_idx > 2) return;
  const auto next = static_cast<SpeedUnit>(unit_idx);
  if (ol_unit_ == next) return;
  ol_unit_ = next;
  refreshTargetBounds();
  refreshAll();
}

void GuideSpinViewModel::toggleOlDir() {
  if (phase_ == guide::SpinPhase::Stopping) return;
  ol_dir_ = ol_dir_ > 0 ? -1 : 1;
  if (!isBusy() && !has_run_trace_) resetIdleScopePreview();
  refreshOpenLoopTargetLabels();
  notifyTargetChange();
  emit targetUiChanged();
}

void GuideSpinViewModel::setOlSpeedDisplay(double val, bool from_slider) {
  if (!std::isfinite(val)) return;
  const double clamped = std::clamp(val, ol_speed_min_, ol_speed_max_);
  ol_speed_display_ = clamped;
  ol_speed_rps_ = std::clamp(speedRpsFromUnit(clamped, ol_unit_), 0.1, 200.0);
  if (from_slider) {
    emit targetSpinsChanged();
  } else {
    emit targetSlidersChanged();
  }
  requestIdleScopePreview(from_slider);
  refreshOpenLoopTargetLabels();
  notifyTargetChange();
  emit targetUiChanged();
}

void GuideSpinViewModel::setIqTarget(double amps, bool from_slider) {
  if (!std::isfinite(amps)) return;
  const double clamped = std::clamp(amps, -iq_limit_max_, iq_limit_max_);
  if (SameValue(iq_target_, clamped)) return;
  iq_target_ = clamped;
  if (from_slider) {
    emit targetSpinsChanged();
  } else {
    emit targetSlidersChanged();
  }
  if (!isBusy() && !has_run_trace_) {
    requestIdleScopePreview(from_slider);
    refreshIdleStatus();
  }
  notifyTargetChange();
  emit targetUiChanged();
}

void GuideSpinViewModel::setPosMove(double turns, bool from_slider) {
  if (!std::isfinite(turns)) return;
  const double clamped = std::clamp(turns, -20.0, 20.0);
  if (SameValue(pos_move_, clamped)) return;
  pos_move_ = clamped;
  if (from_slider) {
    emit targetSpinsChanged();
  } else {
    emit targetSlidersChanged();
  }
  requestIdleScopePreview(from_slider);
  emit targetUiChanged();
}

void GuideSpinViewModel::sendRelativeMove() {
  if (phase_ == guide::SpinPhase::Running) {
    emit relativeMoveRequested(pos_move_);
  }
}

void GuideSpinViewModel::setVelUnit(int unit_idx) {
  const auto next = unit_idx == 0 ? SpeedUnit::Rps : SpeedUnit::Rpm;
  if (vel_unit_ == next) return;
  vel_unit_ = next;
  refreshTargetBounds();
  refreshAll();
}

void GuideSpinViewModel::toggleVelDir() {
  if (phase_ == guide::SpinPhase::Stopping) return;
  vel_dir_ = vel_dir_ > 0 ? -1 : 1;
  if (!isBusy() && !has_run_trace_) resetIdleScopePreview();
  refreshVelocityTargetLabels();
  notifyTargetChange();
  emit targetUiChanged();
}

void GuideSpinViewModel::setVelSpeedDisplay(double val, bool from_slider) {
  if (!std::isfinite(val)) return;
  const double clamped = std::clamp(val, vel_speed_min_, vel_speed_max_);
  const QString previous_blocker =
      cascadeBlocker(guide::SpinOuterCmd::Velocity);
  vel_speed_display_ = clamped;
  vel_speed_rps_ = speedRpsFromUnit(clamped, vel_unit_);
  if (from_slider) {
    emit targetSpinsChanged();
  } else {
    emit targetSlidersChanged();
  }
  requestIdleScopePreview(from_slider);
  refreshVelocityTargetLabels();
  const bool blocker_changed =
      cascadeBlocker(guide::SpinOuterCmd::Velocity) != previous_blocker;
  if (blocker_changed) {
    refreshBanner();
    refreshButtons();
    emit stateChanged();
  }
  notifyTargetChange();
  emit targetUiChanged();
}

double GuideSpinViewModel::refFieldValue(RefFieldRole role) const {
  switch (role) {
    case RefFieldRole::PosAmp:
      return ref_curve_.posAmpTurns;
    case RefFieldRole::VelAmp:
      return ref_curve_.velAmpRps;
    case RefFieldRole::Freq:
      return ref_curve_.freqHz;
    case RefFieldRole::ChirpStart:
      return ref_curve_.chirpStartHz;
    case RefFieldRole::ChirpEnd:
      return ref_curve_.chirpEndHz;
    case RefFieldRole::VelBias:
      return ref_curve_.velBiasRps;
    case RefFieldRole::None:
      return 0.0;
  }
  return 0.0;
}

QVariantMap GuideSpinViewModel::refSlotMeta(int slot) const {
  if (slot < 0 || slot >= 4) return {};
  const auto role = ref_roles_[slot];
  const bool active = role != RefFieldRole::None;
  const double hard_vel = appliedValue(u"velocity_limit_turns_s"_s, 20.0);
  const auto meta = Impl::GetRefFieldMeta(role, hard_vel);
  return QVariantMap{
      {u"slot"_s, slot},
      {u"active"_s, active},
      {u"objectName"_s,
       QString::fromLatin1(Impl::RefFieldSpinObjectName(role, slot))},
      {u"title"_s, QString::fromUtf16(meta.label)},
      {u"unit"_s, QString::fromUtf16(meta.unit)},
      {u"minVal"_s, meta.min_val},
      {u"maxVal"_s, meta.max_val},
      {u"step"_s, meta.step},
      {u"decimals"_s, meta.decimals},
      {u"sliderMin"_s, meta.slider_min},
      {u"sliderMax"_s, meta.slider_max},
      {u"sliderStep"_s, 1.0 / meta.slider_scale},
      {u"invalid"_s, ref_invalid_[slot]},
  };
}

double GuideSpinViewModel::refSlotValue(int slot) const {
  if (slot < 0 || slot >= 4) return 0.0;
  return refFieldValue(ref_roles_[slot]);
}

double GuideSpinViewModel::refSlotSliderMax(int slot) const {
  if (slot < 0 || slot >= 4) return 1.0;
  const double hard_vel = appliedValue(u"velocity_limit_turns_s"_s, 20.0);
  return Impl::GetRefFieldMeta(ref_roles_[slot], hard_vel).slider_max;
}

void GuideSpinViewModel::setRefSlotValue(int slot, double val,
                                         bool from_slider) {
  if (slot < 0 || slot >= 4 || !std::isfinite(val)) return;
  const auto role = ref_roles_[slot];
  if (role == RefFieldRole::None) return;
  const double hard_vel = appliedValue(u"velocity_limit_turns_s"_s, 20.0);
  const auto meta = Impl::GetRefFieldMeta(role, hard_vel);
  const double clamped = std::clamp(val, meta.min_val, meta.max_val);

  switch (role) {
    case RefFieldRole::PosAmp:
      ref_curve_.posAmpTurns = clamped;
      break;
    case RefFieldRole::VelAmp:
      ref_curve_.velAmpRps = clamped;
      break;
    case RefFieldRole::Freq:
      ref_curve_.freqHz = clamped;
      break;
    case RefFieldRole::ChirpStart:
      ref_curve_.chirpStartHz = clamped;
      break;
    case RefFieldRole::ChirpEnd:
      ref_curve_.chirpEndHz = clamped;
      break;
    case RefFieldRole::VelBias:
      ref_curve_.velBiasRps = clamped;
      break;
    case RefFieldRole::None:
      return;
  }
  ref_preset_id_.clear();
  if (from_slider) {
    emit targetSpinsChanged();
  } else {
    emit targetSlidersChanged();
  }
  syncRefCurveUi(false);
  requestIdleScopePreview(from_slider);
  refreshBanner();
  refreshStartButtonState();
  emit stateChanged();
  emit targetUiChanged();
}

void GuideSpinViewModel::applyRefPreset(const QString& preset_id) {
  if (isBusy()) return;
  const auto kind = guide::curveKindFromExcitation(excitation_);
  if (!kind) return;
  const auto presets = guide::refCurvePresetsFor(
      *kind, outer_cmd_ == guide::SpinOuterCmd::Velocity, ref_curve_);
  for (const auto& p : presets) {
    if (p.id == preset_id) {
      ref_preset_id_ = p.id;
      const bool keep_ff = ref_curve_.feedforward;
      ref_curve_ = p.values;
      ref_curve_.feedforward = keep_ff;
      if (!has_run_trace_) resetIdleScopePreview();
      refreshAll(has_run_trace_);
      emit targetSpinsChanged();
      emit targetSlidersChanged();
      return;
    }
  }
}

void GuideSpinViewModel::setRefFeedforward(bool on) {
  if (ref_curve_.feedforward == on) return;
  ref_curve_.feedforward = on;
  if (isBusy() && run_was_curve_) {
    run_curve_feedforward_ = on;
    // 从当前末尾之后重新统计指标，保留切换前的波形但排除切换前样本。
    run_metrics_start_sec_ =
        d_->scope_history.isEmpty() ? 0.0 : (d_->scope_history.last().t + 1e-6);
  }
  curve_metrics_timer_.invalidate();
  syncRefCurveUi();
  refreshCurveMetrics();
  notifyTargetChange();
  emit stateChanged();
  emit targetUiChanged();
  emit telemetryChanged();
}

double GuideSpinViewModel::impFieldValue(int index) const {
  if (index < 0 || index >= static_cast<int>(imp_values_.size())) return 0.0;
  return imp_values_[index];
}

QVariantMap GuideSpinViewModel::impFieldUiState(int index) const {
  if (index < 0 || index >= static_cast<int>(kImpFieldSpecs.size())) return {};
  const auto& s = kImpFieldSpecs[index];
  double sl_min = s.slider_min / s.slider_scale;
  double sl_max = s.slider_max / s.slider_scale;
  if (index == 4) {
    const double ff_bound =
        std::clamp(appliedValue(u"torque_limit_nm"_s, 0.6), 0.1, 5.0);
    sl_min = -ff_bound;
    sl_max = ff_bound;
  }
  return QVariantMap{
      {u"invalid"_s, imp_invalid_[index]},
      {u"badge"_s, imp_badges_[index]},
      {u"sliderMin"_s, sl_min},
      {u"sliderMax"_s, sl_max},
      {u"sliderStep"_s, 1.0 / s.slider_scale},
  };
}

void GuideSpinViewModel::setImpFieldValue(int index, double val,
                                          bool from_slider) {
  if (index < 0 || index >= static_cast<int>(kImpFieldSpecs.size()) ||
      !std::isfinite(val)) {
    return;
  }
  const auto& spec = kImpFieldSpecs[index];
  const double clamped = std::clamp(val, spec.min_val, spec.max_val);
  if (SameValue(imp_values_[index], clamped)) return;
  imp_values_[index] = clamped;
  imp_preset_id_.clear();
  if (from_slider) {
    emit targetSpinsChanged();
  } else {
    emit targetSlidersChanged();
  }
  requestIdleScopePreview(from_slider);
  const auto validation = currentImpedanceValidation();
  refreshImpedanceUi(&validation);
  refreshBanner(&validation);
  refreshStartButtonState(&validation);
  if (!isBusy() && !has_run_trace_) refreshIdleStatus();
  requestTargetChange(from_slider, &validation);
  emit stateChanged();
  emit targetUiChanged();
  emit telemetryChanged();
}

void GuideSpinViewModel::applyImpedancePreset(int index) {
  if (phase_ == guide::SpinPhase::Stopping) return;
  if (index < 0 || index >= static_cast<int>(kImpPresets.size())) return;
  const auto& preset = kImpPresets[index];
  imp_preset_id_ = QString::fromLatin1(preset.id);
  if (!isBusy()) {
    excitation_ = preset.excitation;
  }
  for (int i = 0; i < 5; ++i) {
    imp_values_[i] = preset.values[i];
  }
  emit targetSpinsChanged();
  emit targetSlidersChanged();
  const bool plot_updated = !isBusy() && !has_run_trace_;
  if (plot_updated) resetIdleScopePreview();
  refreshAll(!plot_updated);
  notifyTargetChange();
}

void GuideSpinViewModel::alignImpedancePosition() {
  if (phase_ == guide::SpinPhase::Stopping) return;
  const double meas_q = has_latest_telemetry_ && latest_telemetry_.encoderValid
                            ? latest_telemetry_.posTurns * kTwoPi
                            : 0.0;
  imp_preset_id_.clear();
  imp_values_[0] = std::round(meas_q * 10000.0) / 10000.0;
  emit targetSpinsChanged();
  emit targetSlidersChanged();
  requestIdleScopePreview(false);
  const auto val = currentImpedanceValidation();
  refreshImpedanceUi(&val);
  refreshBanner(&val);
  refreshStartButtonState(&val);
  if (!isBusy() && !has_run_trace_) refreshIdleStatus();
  notifyTargetChange(&val);
  emit stateChanged();
  emit targetUiChanged();
  emit telemetryChanged();
}

void GuideSpinViewModel::triggerSimulationDisturbance() {
  if (is_simulation_ && phase_ == guide::SpinPhase::Running) {
    emit simulationDisturbanceRequested(0.08);
  }
}

void GuideSpinViewModel::setImpRenewHz(int hz) {
  if (phase_ == guide::SpinPhase::Stopping) return;
  const int clamped = std::clamp(hz, 20, 100);
  if (imp_renew_hz_ == clamped) return;
  imp_renew_hz_ = clamped;
  refreshAll();
  notifyTargetChange();
}

void GuideSpinViewModel::commitIdlePreviewAndTarget(bool) {
  flushIdleScopePreview();
  flushTargetNotify();
}

void GuideSpinViewModel::setConfirmChecked(bool checked) {
  if (confirm_checked_ == checked) return;
  confirm_checked_ = checked;
  refreshButtons();
  emit stateChanged();
}

void GuideSpinViewModel::requestStart() {
  if (!can_start_) return;
  emit startSpinRequested(buildTarget());
}

void GuideSpinViewModel::requestStop() { emit stopSpinRequested(); }

void GuideSpinViewModel::requestEmergencyStop() {
  emit emergencyStopRequested();
}

void GuideSpinViewModel::triggerBannerAction() {
  const QString act = blocker_action_id_;
  if (act == u"switch-open"_s) {
    if (!isBusy()) {
      mode_ = guide::SpinMode::OpenLoop;
      has_run_trace_ = false;
      confirm_checked_ = false;
      resetIdleScopePreview();
      refreshAll(false);
    }
  } else if (act == u"switch-controller"_s) {
    if (!canEditRam() || !supportsCascade()) return;
    confirm_checked_ = false;
    const int target_ctrl = effectiveOuterView() == OuterView::Cascade ? 1 : 0;
    emit stateChanged();
    emit writeParametersRequested({{u"outer_loop_mode"_s, target_ctrl}});
  } else if (act == u"open-bench"_s) {
    openBenchDialog();
  } else if (act == u"imp-set-ref"_s) {
    if (canEditRam()) emit setPositionReferenceRequested(0.0);
  } else if (act == u"clear-fault"_s) {
    emit clearFaultRequested();
  } else if (act == u"reprobe"_s) {
    emit reprobeRequested();
  } else if (act == u"details"_s) {
    emit statusDetailsRequested();
  }
}

void GuideSpinViewModel::requestStatusDetails() {
  emit statusDetailsRequested();
}

void GuideSpinViewModel::selectMode(guide::SpinMode m) {
  setMode(static_cast<int>(m));
}

void GuideSpinViewModel::setAppearance(const AppearanceTheme& theme) {
  scope_plot_.setAppearance(theme);
  live_dot_color_ = theme.statusSuccessInk();
  const QColor canvas = theme.plotCanvas();
  const QColor muted = theme.panelMuted(QColor(u"#716456"_s));
  static constexpr std::array<int, 5> kIndices{{4, 3, 6, -1, 5}};
  for (size_t i = 0; i < legend_colors_.size(); ++i) {
    legend_colors_[i] =
        kIndices[i] >= 0
            ? theme.semanticInk(wavePlotChannelColor(kIndices[i]), canvas, 3.0)
            : muted;
  }
  emit stateChanged();
  emit scopeUiChanged();
}

void GuideSpinViewModel::setConnectionState(bool available, bool simulation,
                                            bool external_busy,
                                            bool unknown_output,
                                            const QString& link_label,
                                            bool status_or_local_write) {
  const bool conn_changed =
      (available != conn_available_) || (simulation != is_simulation_);
  const bool source_changed =
      simulation != is_simulation_ ||
      (!link_label.isEmpty() && link_label != link_text_);
  if (!conn_changed && !source_changed && external_busy == ext_busy_ &&
      unknown_output == unknown_out_ &&
      status_or_local_write == quiet_operation_) {
    return;
  }
  const bool unknown_changed = unknown_output != unknown_out_;
  if (source_changed) {
    info_reply_ = {};
    readiness_reply_ = {};
    applied_params_ = DefaultSpinParameters();
    draft_params_ = applied_params_;
    emit paramValuesChanged();
  }
  if (conn_changed || source_changed) {
    clearWriteFeedback();
    readback_keys_.clear();
    status_reply_ = {};
    has_latest_telemetry_ = false;
    telemetry_faulted_ = false;
    active_sample_rate_hz_ = 0;
    active_uart_stream_ = false;
    save_flash_confirm_open_ = false;
  }
  conn_available_ = available;
  is_simulation_ = simulation;
  if (source_changed) {
    outer_view_ = deviceCascade() ? OuterView::Cascade : OuterView::Single;
  }
  ext_busy_ = external_busy;
  quiet_operation_ = status_or_local_write;
  unknown_out_ = unknown_output;
  if (!link_label.isEmpty()) link_text_ = link_label;
  if (conn_changed) {
    confirm_checked_ = false;
  }
  if (conn_changed || source_changed) {
    refreshTargetBounds();
    refreshIdleScopePreview();
  }
  if (conn_changed || source_changed || unknown_changed) {
    refreshAll();
  } else {
    refreshOperationalUi();
    emit stateChanged();
    emit targetUiChanged();
    emit paramsUiChanged();
    emit telemetryChanged();
  }
}

void GuideSpinViewModel::setDeviceReadback(const QJsonObject& info,
                                           const QJsonObject& status,
                                           const QJsonObject& readiness) {
  const bool clear_tel_fault =
      telemetry_faulted_ && !isBusy() && device::hasConfirmedProtection(status);
  const bool readback_reset =
      info.isEmpty() && status.isEmpty() && readiness.isEmpty();
  if (!readback_reset && !clear_tel_fault && info == info_reply_ &&
      status == status_reply_ && readiness == readiness_reply_) {
    return;
  }
  const auto uid = info.value(u"board_uid"_s);
  const auto previous_uid = info_reply_.value(u"board_uid"_s);
  const bool source_changed =
      readback_reset ||
      (previous_uid.isString() && uid.isString() && uid != previous_uid);
  const bool prior_encoder_valid = encoderValid();
  const bool prior_device_cascade = deviceCascade();
  const bool prior_cascade_support = supportsCascade();
  const auto prior_outer_view = effectiveOuterView();
  if (source_changed) {
    clearWriteFeedback();
    readback_keys_.clear();
    applied_params_ = DefaultSpinParameters();
    draft_params_ = applied_params_;
    emit paramValuesChanged();
    outer_view_ = deviceCascade() ? OuterView::Cascade : OuterView::Single;
    telemetry_faulted_ = false;
    confirm_checked_ = false;
  }
  const QString key = u"outer_loop_mode"_s;
  const bool had_outer_mode = readback_keys_.contains(key);
  info_reply_ = info;
  status_reply_ = status;
  readiness_reply_ = readiness;
  if (clear_tel_fault) telemetry_faulted_ = false;
  if (!is_simulation_ && status.value(key).isDouble()) {
    const auto actual = status.value(key);
    draft_params_.insert(key, actual);
    applied_params_.insert(key, actual);
    readback_keys_.insert(key);
    if (outer_view_ != OuterView::Impedance &&
        (!had_outer_mode || prior_device_cascade != deviceCascade())) {
      outer_view_ = deviceCascade() ? OuterView::Cascade : OuterView::Single;
    }
  } else if (!is_simulation_ && status.value(u"state"_s).isString()) {
    readback_keys_.remove(key);
    if (outer_view_ != OuterView::Impedance && !supportsCascade()) {
      outer_view_ = OuterView::Single;
    }
  }
  const bool cascade_changed = prior_device_cascade != deviceCascade();
  if (source_changed || cascade_changed) refreshTargetBounds();
  if (source_changed || cascade_changed ||
      prior_encoder_valid != encoderValid()) {
    refreshIdleScopePreview();
  }
  if (source_changed || cascade_changed ||
      prior_cascade_support != supportsCascade() ||
      prior_outer_view != effectiveOuterView()) {
    refreshAll(false);
  } else {
    refreshOperationalUi();
    if (!isBusy() && !has_run_trace_) refreshIdleStatus();
    emit stateChanged();
    emit targetUiChanged();
    emit paramsUiChanged();
    emit telemetryChanged();
  }
}

void GuideSpinViewModel::setSpinPhase(guide::SpinPhase phase,
                                      const QString& detail) {
  phase_ = phase;
  phase_detail_ = detail;
  if (phase != guide::SpinPhase::Running) {
    target_notify_timer_->stop();
    pending_target_notify_ = false;
  }
  if (phase == guide::SpinPhase::Idle || phase == guide::SpinPhase::Fault ||
      phase == guide::SpinPhase::Uncertain) {
    confirm_checked_ = false;
    if (pending_redraw_) {
      flushTelemetryUi();
    } else {
      updateWavePlot(false);
    }
  } else if (phase == guide::SpinPhase::Running) {
    redraw_timer_->stop();
    pending_redraw_ = false;
    clearFreezeState();
    active_sample_rate_hz_ = 0;
    active_uart_stream_ = false;
    has_latest_telemetry_ = false;
    has_run_trace_ = true;
    run_was_curve_ = isCurveModeActive();
    last_run_was_curve_ = run_was_curve_;
    run_curve_kind_ = guide::curveKindFromExcitation(excitation_)
                          .value_or(guide::RefCurveKind::Sine);
    run_outer_cmd_vel_ = outer_cmd_ == guide::SpinOuterCmd::Velocity;
    run_curve_freq_hz_ = ref_curve_.freqHz;
    run_curve_feedforward_ = ref_curve_.feedforward;
    run_metrics_start_sec_ = 0.0;
    if (mode_ == guide::SpinMode::OpenLoop) {
      run_export_label_ = u"spin_open_loop"_s;
    } else if (mode_ == guide::SpinMode::Current) {
      run_export_label_ = u"spin_current"_s;
    } else if (isImpedanceView()) {
      run_export_label_ = u"spin_impedance"_s;
    } else {
      run_export_label_ = run_outer_cmd_vel_ ? u"spin_outer_velocity"_s
                                             : u"spin_outer_position"_s;
      if (run_was_curve_) {
        run_export_label_ +=
            run_curve_kind_ == guide::RefCurveKind::Triangle ? u"_triangle"_s
            : run_curve_kind_ == guide::RefCurveKind::Chirp  ? u"_chirp"_s
                                                             : u"_sine"_s;
      }
    }
    curve_metrics_timer_.invalidate();
    d_->scope_history.clear();
  }
  kpi_vals_[3] = phase == guide::SpinPhase::Running     ? u"输出中"_s
                 : phase == guide::SpinPhase::Stopping  ? u"停机中"_s
                 : phase == guide::SpinPhase::Fault     ? u"故障锁存"_s
                 : phase == guide::SpinPhase::Uncertain ? u"状态未知"_s
                                                        : u"待机"_s;
  if (!detail.isEmpty()) progress_text_ = detail;
  refreshAll();
}

guide::SpinTarget GuideSpinViewModel::currentTarget() const {
  return buildTarget();
}

bool GuideSpinViewModel::isBusy() const {
  return phase_ == guide::SpinPhase::Running ||
         phase_ == guide::SpinPhase::Stopping;
}

bool GuideSpinViewModel::isRemoteActive() const {
  if (isBusy() || status_reply_.isEmpty()) return false;
  const QString st = status_reply_.value(u"state"_s).toString();
  return !st.isEmpty() && st != u"idle"_s && st != u"fault"_s;
}

bool GuideSpinViewModel::statusFaulted() const {
  return phase_ == guide::SpinPhase::Fault || telemetry_faulted_ ||
         device::reportsFault(status_reply_);
}

bool GuideSpinViewModel::statusUnknown() const {
  return unknown_out_ || phase_ == guide::SpinPhase::Uncertain;
}

GuideSpinViewModel::OuterView GuideSpinViewModel::effectiveOuterView() const {
  if (outer_view_ == OuterView::Impedance) return OuterView::Impedance;
  return supportsCascade() ? outer_view_ : OuterView::Single;
}

bool GuideSpinViewModel::isCurveModeActive() const {
  return mode_ == guide::SpinMode::Outer && !isImpedanceView() &&
         guide::isCurveExcitation(excitation_);
}

bool GuideSpinViewModel::showsCurveMetricsBar() const {
  return mode_ == guide::SpinMode::Outer && !isImpedanceView() &&
         (guide::isCurveExcitation(excitation_) || last_run_was_curve_);
}

bool GuideSpinViewModel::curveUnsupported() const {
  return isCurveModeActive() && !is_simulation_ && !info_reply_.isEmpty() &&
         info_reply_.value(u"fw"_s).toInt(0) < 5;
}

guide::SpinImpedanceTarget GuideSpinViewModel::impTargetDraft() const {
  guide::SpinImpedanceTarget imp;
  imp.qRefRad = imp_values_[0];
  imp.omegaRefRadS = imp_values_[1];
  imp.kpNmPerRad = imp_values_[2];
  imp.kdNmSPerRad = imp_values_[3];
  imp.tauFfNm = imp_values_[4];
  imp.renewHz = imp_renew_hz_;
  return imp;
}

double GuideSpinViewModel::speedRpsFromUnit(double display_val,
                                            SpeedUnit unit) const {
  if (unit == SpeedUnit::Rpm) return display_val / 60.0;
  if (unit == SpeedUnit::Hz) return display_val / activePolePairs();
  return display_val;
}

double GuideSpinViewModel::speedToUnit(double rps, SpeedUnit unit) const {
  if (unit == SpeedUnit::Rpm) return rps * 60.0;
  if (unit == SpeedUnit::Hz) return rps * activePolePairs();
  return rps;
}

guide::SpinTarget GuideSpinViewModel::buildTarget() const {
  guide::SpinTarget t;
  t.mode = mode_;
  t.outerLoop = isImpedanceView() ? guide::SpinOuterLoop::Impedance
                                  : guide::SpinOuterLoop::Position;
  t.outerCmd = outer_cmd_;
  t.excitation = excitation_;
  t.stepPeriodSec = step_period_sec_;
  t.durationMode =
      isImpedanceView() ? guide::SpinDurationMode::Continuous : duration_mode_;
  t.durationSec = duration_sec_;
  t.iqTargetA = iq_target_;
  t.olVoltageV = ol_voltage_;
  t.olDir = ol_dir_;
  t.olUseElecHz = (ol_unit_ == SpeedUnit::Hz);
  t.olSpeedRps = ol_speed_rps_;
  t.olElecHz = speedToUnit(ol_speed_rps_, SpeedUnit::Hz);
  t.velDir = vel_dir_;
  t.velSpeedRps = vel_speed_rps_;
  t.posMoveTurns = pos_move_;
  t.refCurve = ref_curve_;
  t.impedance = impTargetDraft();
  t.streamRateHz = stream_rate_hz_;
  t.parameters = applied_params_;
  if (!supportsCascade()) {
    t.parameters.remove(u"outer_loop_mode"_s);
    for (const auto& s : kCascadeSpecs) {
      t.parameters.remove(QString::fromLatin1(s.key));
    }
  }
  return t;
}

void GuideSpinViewModel::requestTargetChange(
    bool from_slider, const guide::ImpedanceValidation* pre_imp) {
  if (phase_ != guide::SpinPhase::Running) return;
  if (from_slider) {
    pending_target_notify_ = true;
    if (!target_notify_timer_->isActive()) {
      target_notify_timer_->start(kUiRedrawIntervalMs);
    }
    return;
  }
  pending_target_notify_ = false;
  target_notify_timer_->stop();
  notifyTargetChange(pre_imp);
}

void GuideSpinViewModel::notifyTargetChange(
    const guide::ImpedanceValidation* pre_imp) {
  if (phase_ != guide::SpinPhase::Running) return;
  if (isImpedanceView() &&
      !(pre_imp ? pre_imp->ok : currentImpedanceValidation().ok)) {
    return;
  }
  if (isCurveModeActive() && !currentCurveValidation().ok) return;
  emit targetUpdated(buildTarget());
}

void GuideSpinViewModel::flushTargetNotify() {
  if (!pending_target_notify_) return;
  target_notify_timer_->stop();
  pending_target_notify_ = false;
  notifyTargetChange();
}

void GuideSpinViewModel::refreshTargetBounds() {
  const double vbus = std::max(6.0, appliedValue(u"bus_voltage_v"_s, 12.4));
  const double min_duty =
      std::clamp(appliedValue(u"min_duty"_s, 0.15), 0.0001, 0.49);
  ol_voltage_max_ =
      std::max(0.5, (1.0 - 2.0 * min_duty) * vbus / std::sqrt(3.0));
  ol_voltage_ = std::clamp(ol_voltage_, 0.0, ol_voltage_max_);

  iq_limit_max_ = std::max(0.2, appliedValue(u"current_limit_a"_s, 2.0));
  iq_target_ = std::clamp(iq_target_, -iq_limit_max_, iq_limit_max_);
  iq_min_label_ = u"-%1 A"_s.arg(iq_limit_max_, 0, 'f', 1);
  iq_max_label_ = u"+%1 A"_s.arg(iq_limit_max_, 0, 'f', 1);

  const int pp = activePolePairs();
  if (ol_unit_ == SpeedUnit::Rpm) {
    ol_speed_min_ = 30.0;
    ol_speed_max_ = 3000.0;
    ol_speed_step_ = 30.0;
    ol_speed_unit_text_ = u"RPM"_s;
  } else if (ol_unit_ == SpeedUnit::Hz) {
    ol_speed_min_ = 1.0;
    ol_speed_max_ = 50.0 * pp;
    ol_speed_step_ = 1.0;
    ol_speed_unit_text_ = u"eHz"_s;
  } else {
    ol_speed_min_ = 0.5;
    ol_speed_max_ = 50.0;
    ol_speed_step_ = 0.5;
    ol_speed_unit_text_ = u"rev/s"_s;
  }
  ol_speed_display_ = std::clamp(speedToUnit(ol_speed_rps_, ol_unit_),
                                 ol_speed_min_, ol_speed_max_);
  ol_speed_rps_ = speedRpsFromUnit(ol_speed_display_, ol_unit_);

  const double max_spd = appliedValue(u"velocity_limit_turns_s"_s, 20.0);
  const double min_spd = deviceCascade() ? 0.0 : std::min(0.2, max_spd);
  if (vel_unit_ == SpeedUnit::Rpm) {
    vel_speed_min_ = min_spd * 60.0;
    vel_speed_max_ = max_spd * 60.0;
    vel_speed_step_ = 30.0;
    vel_unit_text_ = u"RPM"_s;
  } else {
    vel_speed_min_ = min_spd;
    vel_speed_max_ = max_spd;
    vel_speed_step_ = 0.5;
    vel_unit_text_ = u"rev/s"_s;
  }
  vel_speed_display_ = std::clamp(speedToUnit(vel_speed_rps_, vel_unit_),
                                  vel_speed_min_, vel_speed_max_);
  vel_speed_rps_ = speedRpsFromUnit(vel_speed_display_, vel_unit_);

  emit targetSpinsChanged();
  emit targetSlidersChanged();
}

void GuideSpinViewModel::refreshOpenLoopTargetLabels() {
  const int pp = activePolePairs();
  const double sr = ol_dir_ * ol_speed_rps_;
  ol_equiv_text_ =
      u"= %1 rev/s · %2 RPM · %3 eHz（%4 pp）"_s.arg(FormatSigned(sr, 1))
          .arg(int(std::lround(sr * 60.0)))
          .arg(FormatSigned(sr * pp, 1))
          .arg(pp);
}

void GuideSpinViewModel::refreshVelocityTargetLabels() {
  vel_equiv_text_ =
      u"= %1 rev/s · %2 RPM（超速保护阈值 %3 rev/s）"_s
          .arg(FormatSigned(vel_dir_ * vel_speed_rps_, 1))
          .arg(int(std::lround(vel_dir_ * vel_speed_rps_ * 60.0)))
          .arg(appliedValue(u"velocity_limit_turns_s"_s, 20.0), 0, 'f', 1);
}

void GuideSpinViewModel::refreshOperationalUi(
    const guide::ImpedanceValidation* pre_imp) {
  refreshBanner(pre_imp);
  refreshProtection();
  refreshParamBadges();
  refreshButtons(pre_imp);
  syncPresetLists();
}

void GuideSpinViewModel::refreshAll(bool refresh_overlays) {
  const bool imp = isImpedanceView();
  params_title_ = mode_ == guide::SpinMode::OpenLoop           ? u"台架参数"_s
                  : mode_ == guide::SpinMode::Current          ? u"电流环参数"_s
                  : imp                                        ? u"阻抗边界"_s
                  : effectiveOuterView() == OuterView::Cascade ? u"串联参数"_s
                                                               : u"单环参数"_s;

  refreshImpedanceUi();
  syncRefCurveUi();
  if (refresh_overlays) refreshCurveMetrics();
  refreshOpenLoopTargetLabels();
  refreshVelocityTargetLabels();
  refreshOperationalUi();

  QString title = !conn_available_ ? (has_run_trace_ ? u"连接断开 · 保留记录"_s
                                                     : u"未连接"_s)
                  : unknown_out_ || phase_ == guide::SpinPhase::Uncertain
                      ? u"输出未知 · 保留记录"_s
                  : isBusy()       ? u"运行记录"_s
                  : has_run_trace_ ? u"上次运行"_s
                                   : u"待机预览"_s;
  if (scope_frozen_) title += u" · 已定格"_s;
  scope_title_ = title;
  run_progress_visible_ =
      !imp && duration_mode_ == guide::SpinDurationMode::Timed;
  refreshScopeSampleText();
  if (!isBusy() && !has_run_trace_) refreshIdleStatus();
  if (refresh_overlays) refreshScopeOverlays();
  show_offline_hint_ = !conn_available_ && !has_run_trace_ && !scope_frozen_ &&
                       d_->scope_history.isEmpty();
  cached_can_reset_view_ = scope_plot_.hasManualView();
  cached_can_export_scope_ = canExportScope();

  emit stateChanged();
  emit targetUiChanged();
  emit paramsUiChanged();
  emit scopeUiChanged();
  emit telemetryChanged();
}
