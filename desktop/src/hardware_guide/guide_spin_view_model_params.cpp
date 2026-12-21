/** @file guide_spin_view_model_params.cpp
 *  @brief 实现电机试转视图模型的参数账本、写回反馈、就绪判定与安全提示横幅。
 */

#include <QVariantMap>
#include <algorithm>
#include <cmath>

#include "device/status_readback.hpp"
#include "hardware_guide/guide_spin_view_model_impl.hpp"

using namespace Qt::StringLiterals;
using namespace guide::spin_vm_detail;

bool GuideSpinViewModel::supportsCascade() const {
  return is_simulation_ || readback_keys_.contains(u"outer_loop_mode"_s);
}

bool GuideSpinViewModel::deviceCascade() const {
  return supportsCascade() &&
         applied_params_.value(u"outer_loop_mode"_s).toInt() == 1;
}

bool GuideSpinViewModel::canEditRam() const {
  if (phase_ != guide::SpinPhase::Idle || !conn_available_ || ext_busy_ ||
      write_pending_ || statusUnknown() || statusFaulted() ||
      isRemoteActive()) {
    return false;
  }
  if (is_simulation_ && status_reply_.isEmpty()) return true;
  return status_reply_.value(u"state"_s) == u"idle"_s &&
         (is_simulation_ || device::hasConfirmedProtection(status_reply_)) &&
         !TruthFlag(status_reply_, u"pwm"_s) &&
         !TruthFlag(status_reply_, u"armed"_s);
}

void GuideSpinViewModel::setBenchDialogOpen(bool open) {
  if (bench_dialog_open_ == open) return;
  bench_dialog_open_ = open;
  refreshParamBadges();
  if (open) emit paramValuesChanged();
  emit paramsUiChanged();
}

double GuideSpinViewModel::paramDraftValue(const QString& key) const {
  return draftValue(key, 0.0);
}

void GuideSpinViewModel::setParamDraftValue(const QString& key, double val) {
  if (!std::isfinite(val)) return;
  if (SameValue(draftValue(key, val), val) && !write_pending_ &&
      !write_confirmed_ && write_message_.isEmpty()) {
    return;
  }
  clearWriteFeedback();
  draft_params_.insert(key, val);
  refreshParamBadges();
  emit paramValuesChanged();
  emit paramsUiChanged();
}

bool GuideSpinViewModel::paramCellDisabled(const QString& key) const {
  const bool lock_all = !canEditRam();
  return lock_all ||
         (velDirectActive() && (key == u"cascade_position_kp"_s ||
                                key == u"trajectory_velocity_turns_s"_s));
}

bool GuideSpinViewModel::feedforwardEnabled(int idx) const {
  if (idx < 0 || idx >= static_cast<int>(kFfKeys.size())) return false;
  return draftValue(QString::fromLatin1(kFfKeys[idx]), 0.0) != 0.0;
}

void GuideSpinViewModel::setFeedforwardEnabled(int idx, bool enabled) {
  if (idx < 0 || idx >= static_cast<int>(kFfKeys.size())) return;
  clearWriteFeedback();
  draft_params_.insert(QString::fromLatin1(kFfKeys[idx]), enabled ? 1 : 0);
  refreshParamBadges();
  emit paramsUiChanged();
}

void GuideSpinViewModel::resetActiveParams() {
  if (!canEditRam()) return;
  clearWriteFeedback();
  for (const auto& k : activeParamKeys()) {
    draft_params_.insert(k, applied_params_.value(k));
  }
  emit paramValuesChanged();
  refreshAll();
}

void GuideSpinViewModel::applyActiveParams() {
  if (!canEditRam()) return;
  const QJsonObject diff = dirtyValues(activeParamKeys());
  if (!diff.isEmpty()) emit writeParametersRequested(diff);
}

void GuideSpinViewModel::applyBenchParams() {
  if (!canEditRam()) return;
  QStringList bench_keys;
  for (const auto& s : kBenchSpecs) bench_keys << QString::fromLatin1(s.key);
  const QJsonObject diff = dirtyValues(bench_keys);
  if (!diff.isEmpty()) emit writeParametersRequested(diff);
}

void GuideSpinViewModel::openBenchDialog() { setBenchDialogOpen(true); }

void GuideSpinViewModel::requestSaveToFlash() {
  QStringList bench_keys;
  for (const auto& s : kBenchSpecs) bench_keys << QString::fromLatin1(s.key);
  if (!canEditRam() || !dirtyValues(activeParamKeys()).isEmpty() ||
      !dirtyValues(bench_keys).isEmpty()) {
    return;
  }
  save_flash_confirm_open_ = true;
  emit paramsUiChanged();
}

void GuideSpinViewModel::confirmSaveToFlash() {
  if (!save_flash_confirm_open_) return;
  save_flash_confirm_open_ = false;
  emit paramsUiChanged();
  emit saveToFlashRequested();
}

void GuideSpinViewModel::cancelSaveToFlash() {
  if (!save_flash_confirm_open_) return;
  save_flash_confirm_open_ = false;
  emit paramsUiChanged();
}

void GuideSpinViewModel::applyLoadedParameters(const QJsonObject& parameters) {
  if (parameters.isEmpty()) return;
  const QString mode_key = u"outer_loop_mode"_s;
  const bool had_outer_mode = readback_keys_.contains(mode_key);
  const bool prior_device_cascade = deviceCascade();
  const auto pending = dirtyValues(parameters.keys());
  bool changed = false;
  bool draft_updated = false;
  for (auto it = parameters.constBegin(); it != parameters.constEnd(); ++it) {
    const bool follow_readback =
        it.key() == mode_key || !pending.contains(it.key());
    if (readback_keys_.contains(it.key()) &&
        applied_params_.value(it.key()) == it.value() &&
        (!follow_readback || draft_params_.value(it.key()) == it.value())) {
      continue;
    }
    changed = true;
    applied_params_.insert(it.key(), it.value());
    if (follow_readback) {
      draft_params_.insert(it.key(), it.value());
      draft_updated = true;
    }
    readback_keys_.insert(it.key());
  }
  if (!changed) return;
  if (parameters.contains(mode_key) && outer_view_ != OuterView::Impedance &&
      (!had_outer_mode || prior_device_cascade != deviceCascade())) {
    outer_view_ = deviceCascade() ? OuterView::Cascade : OuterView::Single;
  }
  if (draft_updated) emit paramValuesChanged();
  refreshTargetBounds();
  refreshIdleScopePreview();
  refreshAll(false);
}

void GuideSpinViewModel::setParameterWritePending() {
  clearWriteFeedback();
  write_from_bench_ = bench_dialog_open_;
  write_origin_keys_ = activeParamKeys();
  write_pending_ = true;
  write_feedback_timer_->start(250);
  refreshOperationalUi();
  emit stateChanged();
  emit targetUiChanged();
  emit paramsUiChanged();
  emit telemetryChanged();
}

void GuideSpinViewModel::notifyParameterWriteFailed(
    const QString& summary, bool verification_uncertain) {
  clearWriteFeedback();
  write_message_ = summary;
  write_uncertain_ = verification_uncertain;
  refreshOperationalUi();
  if (inlineWriteFeedback(activeParamKeys())) progress_text_ = summary;
  emit stateChanged();
  emit targetUiChanged();
  emit paramsUiChanged();
  emit telemetryChanged();
}

void GuideSpinViewModel::notifyParametersWritten(const QJsonObject& parameters,
                                                 const QString& summary) {
  const QString mode_key = u"outer_loop_mode"_s;
  const bool prior_device_cascade = deviceCascade();
  for (auto it = parameters.constBegin(); it != parameters.constEnd(); ++it) {
    applied_params_.insert(it.key(), it.value());
    draft_params_.insert(it.key(), it.value());
    readback_keys_.insert(it.key());
  }
  if (parameters.contains(mode_key) && outer_view_ != OuterView::Impedance &&
      (prior_device_cascade != deviceCascade() || outerViewMismatch())) {
    outer_view_ = deviceCascade() ? OuterView::Cascade : OuterView::Single;
  }
  const QString pos_reason = readiness_reply_.value(u"position"_s)
                                 .toObject()
                                 .value(u"reason"_s)
                                 .toString();
  if (parameters.contains(mode_key) || parameters.contains(u"velocity_kp"_s) ||
      parameters.contains(u"cascade_position_kp"_s) ||
      IsOuterParamReason(pos_reason)) {
    readiness_reply_.remove(u"position"_s);
  }
  const QString imp_reason = readiness_reply_.value(u"impedance"_s)
                                 .toObject()
                                 .value(u"reason"_s)
                                 .toString();
  if (parameters.contains(mode_key) || parameters.contains(u"pole_pairs"_s) ||
      parameters.contains(u"pll_filter_hz"_s) ||
      parameters.contains(u"torque_constant_nm_per_a"_s) ||
      parameters.contains(u"torque_limit_nm"_s) ||
      parameters.contains(u"velocity_limit_turns_s"_s) ||
      IsImpParamReason(imp_reason)) {
    readiness_reply_.remove(u"impedance"_s);
  }
  const bool confirm_write = write_pending_;
  clearWriteFeedback();
  write_confirmed_ = confirm_write;
  if (confirm_write) write_message_ = summary;
  emit paramValuesChanged();
  refreshTargetBounds();
  refreshIdleScopePreview();
  if (parameters.contains(mode_key)) {
    refreshAll(false);
  } else {
    refreshImpedanceUi();
    syncRefCurveUi();
    refreshOpenLoopTargetLabels();
    refreshVelocityTargetLabels();
    refreshOperationalUi();
    emit stateChanged();
    emit targetUiChanged();
    emit paramsUiChanged();
    emit telemetryChanged();
  }
}

double GuideSpinViewModel::appliedValue(const QString& key,
                                        double fallback) const {
  const auto v = applied_params_.value(key);
  return v.isDouble() && std::isfinite(v.toDouble()) ? v.toDouble() : fallback;
}

double GuideSpinViewModel::draftValue(const QString& key,
                                      double fallback) const {
  const auto v = draft_params_.value(key);
  return v.isDouble() && std::isfinite(v.toDouble()) ? v.toDouble() : fallback;
}

int GuideSpinViewModel::activePolePairs() const {
  return std::clamp(int(std::lround(appliedValue(u"pole_pairs"_s, 7.0))), 1,
                    30);
}

void GuideSpinViewModel::clearWriteFeedback() {
  write_feedback_timer_->stop();
  write_pending_ = false;
  if (!write_confirmed_ && !write_message_.isEmpty() &&
      progress_text_ == write_message_) {
    progress_text_.clear();
  }
  write_confirmed_ = false;
  write_message_.clear();
  write_uncertain_ = false;
}

bool GuideSpinViewModel::encoderValid() const {
  if (status_reply_.isEmpty() || !status_reply_.contains(u"encoder_valid"_s)) {
    return true;
  }
  return TruthFlag(status_reply_, u"encoder_valid"_s);
}

guide::RefCurveValidation GuideSpinViewModel::currentCurveValidation() const {
  const auto kind = guide::curveKindFromExcitation(excitation_)
                        .value_or(guide::RefCurveKind::Sine);
  return guide::validateRefCurve(
      kind, outer_cmd_ == guide::SpinOuterCmd::Velocity, applied_params_,
      deviceCascade(), duration_sec_, ref_curve_);
}

QString GuideSpinViewModel::curveBlockerReason() const {
  if (!isCurveModeActive()) return {};
  const bool vel_cmd = outer_cmd_ == guide::SpinOuterCmd::Velocity;
  if (deviceCascade()) {
    if ((is_simulation_ || readback_keys_.contains(u"velocity_kp"_s)) &&
        appliedValue(u"velocity_kp"_s, 0.0) <= 0.0) {
      return u"velocity_kp"_s;
    }
    if (!vel_cmd) {
      if ((is_simulation_ ||
           readback_keys_.contains(u"cascade_position_kp"_s)) &&
          appliedValue(u"cascade_position_kp"_s, 0.0) <= 0.0) {
        return u"cascade_position_kp"_s;
      }
      const double traj = appliedValue(u"trajectory_velocity_turns_s"_s, 0.0);
      const double hard = appliedValue(u"velocity_limit_turns_s"_s, 0.0);
      if ((is_simulation_ ||
           readback_keys_.contains(u"trajectory_velocity_turns_s"_s)) &&
          (traj <= 0.0 || (hard > 0.0 && traj >= hard))) {
        return u"trajectory_velocity_turns_s"_s;
      }
    }
  }
  const auto v = currentCurveValidation();
  return v.ok ? QString{} : v.code;
}

bool GuideSpinViewModel::outerViewMismatch() const {
  if (mode_ != guide::SpinMode::Outer || !supportsCascade()) return false;
  const auto view = effectiveOuterView();
  if (view == OuterView::Impedance) return false;
  return (view == OuterView::Cascade) != deviceCascade();
}

bool GuideSpinViewModel::impedanceUnsupported() const {
  return isImpedanceView() && !is_simulation_ && !info_reply_.isEmpty() &&
         info_reply_.value(u"fw"_s).toInt(0) < 5;
}

guide::ImpedanceValidation GuideSpinViewModel::currentImpedanceValidation()
    const {
  const double pos_rad = has_latest_telemetry_ && latest_telemetry_.encoderValid
                             ? latest_telemetry_.posTurns * kTwoPi
                             : 0.0;
  const double vel_rad_s =
      has_latest_telemetry_ && latest_telemetry_.encoderValid
          ? latest_telemetry_.speedRps * kTwoPi
          : 0.0;
  return guide::validateImpedanceTarget(impTargetDraft(), applied_params_,
                                        pos_rad, vel_rad_s);
}

QStringList GuideSpinViewModel::collectImpedanceMissingParams(
    const QString& fw_reason, bool& missing_kt) const {
  QStringList missing;
  missing_kt = false;
  auto is_missing = [&](const QString& key, const QString& reason_name) {
    if (!fw_reason.isEmpty() && fw_reason == reason_name) return true;
    return (is_simulation_ || readback_keys_.contains(key)) &&
           appliedValue(key, 0.0) <= 0.0;
  };
  if (is_missing(u"torque_constant_nm_per_a"_s, u"torque_constant"_s)) {
    missing << u"力矩常数 Kt"_s;
    missing_kt = true;
  }
  if (is_missing(u"torque_limit_nm"_s, u"torque_limit"_s)) {
    missing << u"力矩上限"_s;
  }
  if (is_missing(u"velocity_limit_turns_s"_s, u"velocity_limit"_s)) {
    missing << u"超速保护阈值"_s;
  }
  return missing;
}

bool GuideSpinViewModel::impReadinessBlocked(
    const guide::ImpedanceValidation* pre_imp) const {
  const auto entry = readiness_reply_.value(u"impedance"_s).toObject();
  if (!entry.isEmpty() && entry.contains(u"ready"_s)) {
    if (!entry.value(u"ready"_s).toBool()) return true;
  } else {
    if (applied_params_.contains(u"commutation_calibrated"_s) &&
        applied_params_.value(u"commutation_calibrated"_s).toInt() == 0) {
      return true;
    }
    if (!encoderValid()) return true;
    bool unused_kt = false;
    if (!collectImpedanceMissingParams({}, unused_kt).isEmpty()) return true;
  }
  return !(pre_imp ? pre_imp->ok : currentImpedanceValidation().ok);
}

QStringList GuideSpinViewModel::collectOuterMissingParams(
    bool cascade, guide::SpinOuterCmd cmd, const QString& fw_reason,
    bool& missing_kt) const {
  QStringList missing;
  missing_kt = false;
  auto is_missing = [&](const QString& key, const QString& reason_name) {
    if (!fw_reason.isEmpty() && fw_reason == reason_name) return true;
    return (is_simulation_ || readback_keys_.contains(key)) &&
           appliedValue(key, 0.0) <= 0.0;
  };
  if (is_missing(u"torque_constant_nm_per_a"_s, u"torque_constant"_s)) {
    missing << u"力矩常数 Kt"_s;
    missing_kt = true;
  }
  if (is_missing(u"torque_limit_nm"_s, u"torque_limit"_s)) {
    missing << u"力矩上限"_s;
  }
  if (is_missing(u"velocity_limit_turns_s"_s, u"velocity_limit"_s)) {
    missing << u"超速保护阈值"_s;
  }
  if (cascade) {
    if (is_missing(u"velocity_kp"_s, u"velocity_kp"_s)) {
      missing << u"速度 Kp"_s;
    }
    if (cmd == guide::SpinOuterCmd::Position &&
        is_missing(u"cascade_position_kp"_s, u"cascade_position_kp"_s)) {
      missing << u"位置 Kp"_s;
    }
  } else if (is_missing(u"position_kp"_s, u"position_kp"_s)) {
    missing << u"Kp"_s;
  }
  return missing;
}

bool GuideSpinViewModel::closedLoopBlocked(
    const guide::ImpedanceValidation* pre_imp) const {
  if (mode_ == guide::SpinMode::OpenLoop) return false;
  if (isImpedanceView()) {
    return impedanceUnsupported() || impReadinessBlocked(pre_imp);
  }
  const QString key =
      mode_ == guide::SpinMode::Current ? u"current"_s : u"position"_s;
  const auto entry = readiness_reply_.value(key).toObject();
  if (mode_ == guide::SpinMode::Outer && outerViewMismatch()) return true;
  const QString blocker =
      isCurveModeActive() ? curveBlockerReason() : cascadeBlocker(outer_cmd_);
  if (!entry.isEmpty() && entry.contains(u"ready"_s)) {
    if (!entry.value(u"ready"_s).toBool()) return true;
    return !blocker.isEmpty();
  }
  if (applied_params_.contains(u"commutation_calibrated"_s) &&
      applied_params_.value(u"commutation_calibrated"_s).toInt() == 0) {
    return true;
  }
  if (!encoderValid()) return true;
  if (mode_ == guide::SpinMode::Outer) {
    bool unused_kt = false;
    if (!collectOuterMissingParams(deviceCascade(), outer_cmd_, {}, unused_kt)
             .isEmpty()) {
      return true;
    }
    return !blocker.isEmpty();
  }
  return false;
}

bool GuideSpinViewModel::openLoopUnsupported() const {
  return mode_ == guide::SpinMode::OpenLoop && !info_reply_.isEmpty() &&
         info_reply_.value(u"fw"_s).toInt(0) < 5;
}

QString GuideSpinViewModel::cascadeBlocker(guide::SpinOuterCmd command) const {
  if (mode_ != guide::SpinMode::Outer || !deviceCascade()) return {};
  const auto unconfigured = [this](const QString& key) {
    return (is_simulation_ || readback_keys_.contains(key)) &&
           appliedValue(key, 0.0) <= 0.0;
  };
  if (unconfigured(u"velocity_kp"_s)) return u"velocity_kp"_s;
  QJsonObject motion;
  for (const auto& key :
       {u"velocity_limit_turns_s"_s, u"trajectory_velocity_turns_s"_s,
        u"cascade_position_kp"_s}) {
    if (is_simulation_ || readback_keys_.contains(key)) {
      motion.insert(key, applied_params_.value(key));
    }
  }
  return guide::cascadeMotionBlocker(command, vel_speed_rps_, motion);
}

QStringList GuideSpinViewModel::activeParamKeys() const {
  QStringList keys;
  if (mode_ == guide::SpinMode::OpenLoop) {
    for (const auto& s : kBenchSpecs) keys << QString::fromLatin1(s.key);
  } else if (mode_ == guide::SpinMode::Current) {
    for (const auto& s : kInnerSpecs) keys << QString::fromLatin1(s.key);
    keys << u"current_limit_a"_s << u"resistance_feedforward_enabled"_s
         << u"inductance_feedforward_enabled"_s
         << u"back_emf_feedforward_enabled"_s;
  } else if (effectiveOuterView() == OuterView::Impedance) {
    keys << u"torque_limit_nm"_s << u"velocity_limit_turns_s"_s;
  } else {
    if (effectiveOuterView() == OuterView::Cascade) {
      for (const auto& s : kCascadeSpecs) keys << QString::fromLatin1(s.key);
    } else {
      for (const auto& s : kSingleSpecs) keys << QString::fromLatin1(s.key);
    }
    for (const auto& s : kSharedOuterSpecs) keys << QString::fromLatin1(s.key);
  }
  return keys;
}

QJsonObject GuideSpinViewModel::dirtyValues(const QStringList& keys) const {
  QJsonObject diff;
  for (const auto& key : keys) {
    const double d = draftValue(key, 0.0);
    const double a = appliedValue(key, d);
    if (!SameValue(d, a)) diff.insert(key, d);
  }
  return diff;
}

bool GuideSpinViewModel::inlineWriteFeedback(const QStringList& keys) const {
  return !write_from_bench_ && write_origin_keys_ == keys;
}

QString GuideSpinViewModel::parameterReadbackLabel(const QStringList& keys,
                                                   bool dirty,
                                                   bool write_here) const {
  if (statusUnknown()) return u"输出状态未知"_s;
  if (conn_available_ && statusFaulted()) return u"设备故障"_s;
  if (write_here) {
    if (write_pending_ && !write_feedback_timer_->isActive()) {
      return u"写入中…"_s;
    }
    if (!write_confirmed_ && !write_message_.isEmpty()) {
      return write_uncertain_ ? u"读回未确认"_s : u"写入失败"_s;
    }
    if (write_confirmed_ && !dirty) return u"已写入 RAM"_s;
  }
  if (dirty) return u"待写入 RAM"_s;
  const bool complete = std::all_of(
      keys.begin(), keys.end(),
      [this](const QString& key) { return readback_keys_.contains(key); });
  return complete ? u"RAM 已读回"_s : u"未读回"_s;
}

void GuideSpinViewModel::refreshProtection() {
  protect_meta_text_ = !conn_available_ || statusUnknown() ? u"保护 未知"_s
                       : statusFaulted()                   ? u"保护 故障"_s
                       : device::hasConfirmedProtection(status_reply_)
                           ? u"保护 正常"_s
                           : u"保护 未知"_s;
}

void GuideSpinViewModel::refreshParamBadges() {
  const QStringList active_keys = activeParamKeys();
  const bool has_dirty = !dirtyValues(active_keys).isEmpty();
  const bool inline_write = inlineWriteFeedback(active_keys);
  params_sync_text_ =
      parameterReadbackLabel(active_keys, has_dirty, inline_write);
  params_sync_attention_ = has_dirty || (inline_write && !write_confirmed_ &&
                                         !write_message_.isEmpty());
  params_sync_tooltip_ = inline_write ? write_message_ : QString{};

  QStringList bench_keys;
  for (const auto& s : kBenchSpecs) bench_keys << QString::fromLatin1(s.key);
  const bool bench_dirty = !dirtyValues(bench_keys).isEmpty();
  dialog_sync_text_ =
      parameterReadbackLabel(bench_keys, bench_dirty, write_from_bench_);
  dialog_sync_attention_ =
      bench_dirty ||
      (write_from_bench_ && !write_confirmed_ && !write_message_.isEmpty());
  dialog_sync_tooltip_ = write_from_bench_ ? write_message_ : QString{};
  const QString bench_error =
      write_from_bench_ && !write_confirmed_ ? write_message_ : QString{};
  dialog_note_text_ =
      bench_error.isEmpty()
          ? u"停机状态下可写入 RAM 调参；停机斜坡与看门狗为固件保护项。"_s
          : bench_error;

  if (!inline_write && !write_confirmed_ && !write_message_.isEmpty() &&
      progress_text_ == write_message_) {
    progress_text_.clear();
  }

  const bool editable = canEditRam();
  const bool any_dirty = has_dirty || bench_dirty;
  can_apply_bench_ = editable && bench_dirty;
  can_apply_params_ = editable && has_dirty;
  can_save_flash_ = editable && !any_dirty;
  save_flash_tooltip_ =
      any_dirty ? u"存在待写入 RAM 的修改，请先写入 RAM 后再保存到 Flash。"_s
                : u"将当前设备 RAM 的全部配置和补偿表保存到 Flash。"_s;

  const double vbus = appliedValue(u"bus_voltage_v"_s, 12.4);
  const double ilim = appliedValue(u"current_limit_a"_s, 2.0);
  const double itrip = appliedValue(u"trip_current_a"_s, 3.0);
  const double kt = appliedValue(u"torque_constant_nm_per_a"_s, 0.12);
  const QString suffix = bench_dirty ? u"（待写入）"_s : QString{};
  if (mode_ == guide::SpinMode::Current) {
    bench_summary_text_ =
        u"台架 %1 V · 跳闸 %2 A · %3 pp%4"_s.arg(vbus, 0, 'f', 1)
            .arg(itrip, 0, 'f', 1)
            .arg(activePolePairs())
            .arg(suffix);
  } else {
    bench_summary_text_ =
        u"台架 %1 V · 限流 %2 A · 跳闸 %3 A · %4 pp · Kt %5 N·m/A%6"_s
            .arg(vbus, 0, 'f', 1)
            .arg(ilim, 0, 'f', 1)
            .arg(itrip, 0, 'f', 1)
            .arg(activePolePairs())
            .arg(QString::number(kt, 'g', 4))
            .arg(suffix);
  }
  limit_meta_text_ = u"%1 A 限流 / %2 A 跳闸"_s.arg(
      QString::number(ilim, 'g', 4), QString::number(itrip, 'g', 4));
  readonly_ramp_text_ =
      u"%1 A/s"_s.arg(appliedValue(u"stop_ramp_a_s"_s, 1.0), 0, 'f', 1);
  readonly_watchdog_text_ = u"%1 ms"_s.arg(
      int(std::lround(appliedValue(u"command_timeout_ms"_s, 500.0))));
}

void GuideSpinViewModel::refreshBanner(
    const guide::ImpedanceValidation* pre_imp) {
  blocker_action_id_.clear();
  QString tone = u"info"_s;
  QString msg;
  QString act_label;

  if (unknown_out_) {
    tone = u"danger"_s;
    msg = u"历史输出状态未知：请独立断电并在状态核对后人工恢复。"_s;
  } else if (!conn_available_) {
    tone = u"warning"_s;
    msg = u"尚未连接设备：请在上方连接串口或 CAN，或切换到「模拟」"_s;
  } else if (phase_ == guide::SpinPhase::Uncertain) {
    tone = u"warning"_s;
    msg = phase_detail_.isEmpty()
              ? u"指令或停机确认超时，输出状态未知，请读取状态或急停。"_s
              : phase_detail_;
    blocker_action_id_ = u"reprobe"_s;
    act_label = u"读取状态"_s;
  } else if (statusFaulted()) {
    tone = u"danger"_s;
    msg = phase_detail_.isEmpty()
              ? u"设备故障锁存，排查异常后可点击清除故障。"_s
              : phase_detail_;
    blocker_action_id_ = u"clear-fault"_s;
    act_label = u"清除故障"_s;
  } else if (isRemoteActive()) {
    msg = u"检测到远端正在控制输出：当前仅可监视遥测或触发急停。"_s;
  } else if (ext_busy_ && !quiet_operation_) {
    tone = u"warning"_s;
    msg = u"其他调试任务正在占用连接，请等待当前流程结束。"_s;
  } else if (openLoopUnsupported()) {
    tone = u"warning"_s;
    msg =
        u"当前固件不支持开环模式（需要固件协议 fw≥5），请升级固件或切换闭环模式。"_s;
  } else if (impedanceUnsupported()) {
    tone = u"warning"_s;
    msg =
        u"当前固件不支持串口阻抗控制（需要固件协议 fw≥5），请升级固件或切换控制模式。"_s;
  } else if (curveUnsupported()) {
    tone = u"warning"_s;
    msg =
        u"当前固件不支持板载参考曲线（需要固件协议 fw≥5），请升级固件或切回恒定/往复。"_s;
  } else if (mode_ != guide::SpinMode::OpenLoop && closedLoopBlocked(pre_imp)) {
    tone = u"warning"_s;
    const QString action =
        isImpedanceView() ? u"impedance"_s
                          : (mode_ == guide::SpinMode::Current ? u"current"_s
                                                               : u"position"_s);
    const QJsonObject entry = readiness_reply_.value(action).toObject();
    const bool fw_has_ready = !entry.isEmpty() && entry.contains(u"ready"_s) &&
                              entry.value(u"ready"_s).isBool();
    const bool fw_blocked = fw_has_ready && !entry.value(u"ready"_s).toBool();
    const QString reason =
        fw_blocked ? entry.value(u"reason"_s).toString() : QString{};
    const bool can_try_open =
        reason == u"commutation"_s || reason == u"phase_resistance"_s ||
        reason == u"phase_inductance"_s || reason == u"encoder_sample"_s;
    const bool calib_missing =
        can_try_open || !encoderValid() ||
        (applied_params_.contains(u"commutation_calibrated"_s) &&
         applied_params_.value(u"commutation_calibrated"_s).toInt() == 0);

    if (calib_missing) {
      msg = reason.isEmpty()
                ? (!encoderValid()
                       ? u"无编码器反馈：请查看设备详情，核对编码器采样状态。"_s
                       : u"未满足闭环就绪条件，请查看设备详情中的具体原因。"_s)
                : u"未就绪：%1"_s.arg(ReadinessMessage(reason));
      blocker_action_id_ = can_try_open ? u"switch-open"_s : u"details"_s;
      act_label = can_try_open ? u"切到开环"_s : u"查看详情"_s;
    } else if (isImpedanceView()) {
      if (fw_blocked && reason == u"position_reference"_s) {
        msg =
            u"未建立机械参考 · 阻抗启动前须在空闲关桥态设置机械参考（reference）。"_s;
        blocker_action_id_ = u"imp-set-ref"_s;
        act_label = u"当前位置设 0 rad"_s;
      } else if (fw_blocked && !IsImpParamReason(reason) &&
                 reason != u"ready"_s) {
        msg = u"未就绪：%1"_s.arg(ReadinessMessage(reason));
        blocker_action_id_ = u"details"_s;
        act_label = u"查看详情"_s;
      } else {
        bool missing_kt = false;
        const QStringList missing =
            (fw_blocked || !fw_has_ready)
                ? collectImpedanceMissingParams(
                      IsImpParamReason(reason) ? reason : QString{}, missing_kt)
                : QStringList{};
        if (!missing.isEmpty()) {
          msg = u"未就绪：缺 %1 项 · 阻抗需配置 %2，与位置/速度增益无关。"_s
                    .arg(missing.size())
                    .arg(missing.join(u"、"_s));
          if (missing_kt) {
            blocker_action_id_ = u"open-bench"_s;
            act_label = u"台架参数…"_s;
          }
        } else {
          const auto imp_val =
              pre_imp ? *pre_imp : currentImpedanceValidation();
          if (!imp_val.ok) {
            tone = u"danger"_s;
            msg =
                u"设定预检未通过：%1（不发送本条指令，保持上一合法目标）"_s.arg(
                    imp_val.message);
          } else if (!reason.isEmpty()) {
            msg = u"未就绪：%1"_s.arg(ReadinessMessage(reason));
            blocker_action_id_ = u"details"_s;
            act_label = u"查看详情"_s;
          }
        }
      }
    } else if (mode_ == guide::SpinMode::Outer && outerViewMismatch()) {
      const QString current_label = deviceCascade() ? u"串联"_s : u"单环"_s;
      const QString target_label =
          effectiveOuterView() == OuterView::Cascade ? u"串联"_s : u"单环"_s;
      msg = u"设备当前使用%1 · 切换会重配轴控制器，原有机械参考失效。"_s.arg(
          current_label);
      blocker_action_id_ = u"switch-controller"_s;
      act_label = u"切换到%1"_s.arg(target_label);
    } else if (mode_ == guide::SpinMode::Outer && fw_blocked &&
               !IsOuterParamReason(reason)) {
      msg = reason.isEmpty()
                ? u"未满足闭环就绪条件，请查看设备详情中的具体原因。"_s
                : u"未就绪：%1"_s.arg(ReadinessMessage(reason));
      blocker_action_id_ = u"details"_s;
      act_label = u"查看详情"_s;
    } else if (mode_ == guide::SpinMode::Outer) {
      bool missing_kt = false;
      const QStringList missing =
          (fw_blocked || !fw_has_ready)
              ? collectOuterMissingParams(
                    deviceCascade(), outer_cmd_,
                    IsOuterParamReason(reason) ? reason : QString{}, missing_kt)
              : QStringList{};
      if (!missing.isEmpty()) {
        msg =
            u"未就绪：缺 %1 项 · 需配置 %2，再写入 RAM。"_s.arg(missing.size())
                .arg(missing.join(u"、"_s));
        if (missing_kt) {
          blocker_action_id_ = u"open-bench"_s;
          act_label = u"台架参数…"_s;
        }
      } else if (isCurveModeActive()) {
        const QString cb = curveBlockerReason();
        const auto curve_val = currentCurveValidation();
        if (cb == u"trajectory_velocity_turns_s"_s && curve_val.ok) {
          msg =
              u"未就绪：移动限速 · 串联位移的移动限速须大于 0，且低于超速保护阈值。"_s;
        } else if (!curve_val.ok && cb != curve_val.code) {
          msg = u"未就绪：%1"_s.arg(ReadinessMessage(cb));
        } else if (!curve_val.ok) {
          tone = u"danger"_s;
          msg = u"设定预检未通过：%1"_s.arg(curve_val.message);
        } else if (!cb.isEmpty()) {
          msg = u"未就绪：%1"_s.arg(ReadinessMessage(cb));
        } else if (!reason.isEmpty()) {
          msg = u"未就绪：%1"_s.arg(ReadinessMessage(reason));
          blocker_action_id_ = u"details"_s;
          act_label = u"查看详情"_s;
        } else {
          msg = u"未满足闭环就绪条件，请查看设备详情中的具体原因。"_s;
          blocker_action_id_ = u"details"_s;
          act_label = u"查看详情"_s;
        }
      } else {
        const QString cb = cascadeBlocker(outer_cmd_);
        if (cb == u"trajectory_velocity_turns_s"_s) {
          msg =
              u"未就绪：移动限速 · 串联位移的移动限速须大于 0，且低于超速保护阈值。"_s;
        } else if (cb == u"velocity_target"_s) {
          msg =
              u"定速目标超出范围 · 串联定速的目标速度绝对值须低于超速保护阈值。"_s;
        } else if (!cb.isEmpty()) {
          msg = u"未就绪：%1"_s.arg(ReadinessMessage(cb));
        } else if (!reason.isEmpty()) {
          msg = u"未就绪：%1"_s.arg(ReadinessMessage(reason));
          blocker_action_id_ = u"details"_s;
          act_label = u"查看详情"_s;
        } else {
          msg = u"未满足闭环就绪条件，请查看设备详情中的具体原因。"_s;
          blocker_action_id_ = u"details"_s;
          act_label = u"查看详情"_s;
        }
      }
    } else {
      msg = reason.isEmpty()
                ? u"未满足闭环就绪条件，请查看设备详情中的具体原因。"_s
                : u"未就绪：%1"_s.arg(ReadinessMessage(reason));
      blocker_action_id_ = u"details"_s;
      act_label = u"查看详情"_s;
    }
  } else if (phase_ == guide::SpinPhase::Stopping) {
    tone = u"info"_s;
    msg = phase_detail_.isEmpty() ? u"正在停机并确认关桥…"_s : phase_detail_;
  } else if (mode_ == guide::SpinMode::OpenLoop && !encoderValid()) {
    tone = u"info"_s;
    msg = u"无编码器反馈：开环电压矢量仍可正常运行，仅转速与位置波形留空。"_s;
  }

  banner_tone_ = tone;
  banner_text_ = msg;
  banner_action_label_ = act_label;
  banner_action_enabled_ =
      blocker_action_id_ != u"clear-fault"_s ||
      (!isBusy() && !ext_busy_ && !write_pending_ && !isRemoteActive() &&
       (is_simulation_ || device::hasConfirmedProtection(status_reply_)) &&
       !TruthFlag(status_reply_, u"pwm"_s) &&
       !TruthFlag(status_reply_, u"armed"_s));
}

void GuideSpinViewModel::refreshButtons(
    const guide::ImpedanceValidation* pre_imp) {
  refreshStartButtonState(pre_imp);
}

void GuideSpinViewModel::refreshStartButtonState(
    const guide::ImpedanceValidation* pre_imp) {
  const bool busy = isBusy();
  const bool locked = !conn_available_ || ext_busy_ || write_pending_ ||
                      unknown_out_ || isRemoteActive();
  const bool status_blocks_start =
      !is_simulation_ && (!device::hasConfirmedProtection(status_reply_) ||
                          TruthFlag(status_reply_, u"pwm"_s) ||
                          TruthFlag(status_reply_, u"armed"_s));
  const bool blocked = busy || locked || statusUnknown() || statusFaulted() ||
                       status_blocks_start || closedLoopBlocked(pre_imp) ||
                       openLoopUnsupported() || impedanceUnsupported() ||
                       curveUnsupported() || outerViewMismatch();
  can_start_ = !blocked && confirm_checked_;
  can_estop_ = conn_available_ || phase_ == guide::SpinPhase::Running ||
               phase_ == guide::SpinPhase::Stopping;
}
