/** @file guide_spin_view_model_scope.cpp
 *  @brief
 * 实现电机试转视图模型的示波缓存、待机预览、实时遥测与曲线/阻抗指标刷新。
 */

#include <QDir>
#include <QFileInfo>
#include <QSaveFile>
#include <QVariantMap>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>

#include "device/status_readback.hpp"
#include "hardware_guide/guide_spin_view_model_impl.hpp"

using namespace Qt::StringLiterals;
using namespace guide::spin_vm_detail;

bool GuideSpinViewModel::canFreeze() const {
  return isBusy() || has_run_trace_ || scope_frozen_ ||
         !d_->scope_history.isEmpty();
}

bool GuideSpinViewModel::canClearScope() const {
  return !isBusy() && (has_run_trace_ || scope_frozen_);
}

bool GuideSpinViewModel::canResetScopeView() const {
  return scope_plot_.hasManualView();
}

bool GuideSpinViewModel::canExportScope() const {
  const auto& history =
      scope_frozen_ ? d_->frozen_scope_history : d_->scope_history;
  return !isBusy() && has_run_trace_ && !history.isEmpty();
}

bool GuideSpinViewModel::canEditStreamRate() const {
  if (is_simulation_ || link_text_.startsWith(u"CAN"_s) ||
      phase_ == guide::SpinPhase::Stopping) {
    return false;
  }
  if (conn_available_ && !info_reply_.isEmpty() &&
      info_reply_.value(u"fw"_s).toInt(0) < 5) {
    return false;
  }
  return true;
}

QString GuideSpinViewModel::streamRateTooltip() const {
  if (is_simulation_) {
    return u"演练模式使用固定 5 Hz 仿真抽样，不启用串口推流"_s;
  }
  if (link_text_.startsWith(u"CAN"_s)) {
    return u"CAN 链路不使用串口精简推流，由设备连接栏的「周期状态」或阻抗问答控制"_s;
  }
  if (conn_available_ && !info_reply_.isEmpty() &&
      info_reply_.value(u"fw"_s).toInt(0) < 5) {
    return u"当前固件协议低于 fw 5，不支持串口精简推流（stream on）"_s;
  }
  return u"串口精简遥测推流频率（1–500 Hz，默认 200 Hz）；支持运行中在线调整"_s;
}

void GuideSpinViewModel::setScopeWindowSec(int sec) {
  if (sec != 5 && sec != 10 && sec != 30) return;
  scope_window_sec_ = double(sec);
  curve_metrics_timer_.invalidate();
  refreshScopeSampleText();
  if (!isBusy() && !has_run_trace_ && !scope_frozen_ &&
      (isCurveModeActive() || excitation_ == guide::SpinExcitation::Step)) {
    resetIdleScopePreview();
  } else {
    updateWavePlot(isBusy());
  }
  emit scopeUiChanged();
  emit telemetryChanged();
}

void GuideSpinViewModel::setStreamRateHz(int hz) {
  const int clamped = std::clamp(hz, 1, 500);
  if (stream_rate_hz_ == clamped) return;
  stream_rate_hz_ = clamped;
  refreshScopeSampleText();
  emit streamRateHzChanged(stream_rate_hz_);
  emit scopeUiChanged();
  emit telemetryChanged();
}

void GuideSpinViewModel::setShowRefTraces(bool on) {
  if (show_ref_traces_ == on) return;
  show_ref_traces_ = on;
  updateWavePlot(isBusy());
  emit scopeUiChanged();
}

void GuideSpinViewModel::setScopeFrozen(bool on) {
  if (scope_frozen_ == on) return;
  if (on) {
    scope_frozen_ = true;
    d_->frozen_scope_history = d_->scope_history;
  } else {
    scope_frozen_ = false;
    d_->frozen_scope_history.clear();
  }
  refreshAll();
  updateWavePlot(isBusy());
}

void GuideSpinViewModel::clearScopeTrace() {
  if (isBusy()) return;
  has_run_trace_ = false;
  last_run_was_curve_ = false;
  active_sample_rate_hz_ = 0;
  active_uart_stream_ = false;
  clearFreezeState();
  resetIdleScopePreview();
  refreshAll(false);
}

void GuideSpinViewModel::resetScopeView() { scope_plot_.resetView(); }

bool GuideSpinViewModel::exportScopeCsvUrl(const QUrl& url) {
  const QString path = url.isLocalFile() ? url.toLocalFile() : url.toString();
  return exportScopeCsvPath(path);
}

bool GuideSpinViewModel::exportScopeCsvPath(const QString& path) {
  const ScopeExportResult res = exportScopeCsv(path);
  if (res.ok) {
    showMessage(u"已导出 %1 点遥测至 %2"_s.arg(res.samples).arg(res.path));
    return true;
  }
  showMessage(u"导出失败：%1"_s.arg(res.error));
  return false;
}

GuideSpinViewModel::ScopeExportResult GuideSpinViewModel::exportScopeCsv(
    const QString& path) const {
  ScopeExportResult res;
  res.frozen = scope_frozen_;
  res.sampleRateHz = active_sample_rate_hz_;
  res.label = run_export_label_.isEmpty() ? u"spin"_s : run_export_label_;
  const auto& history =
      scope_frozen_ ? d_->frozen_scope_history : d_->scope_history;
  if (!has_run_trace_ || history.isEmpty()) {
    res.error = u"当前没有可导出的试转遥测记录，请先运行电机试转。"_s;
    return res;
  }
  const QString trimmed = path.trimmed();
  if (trimmed.isEmpty()) {
    res.error = u"导出文件路径不能为空。"_s;
    return res;
  }
  const QFileInfo info(trimmed);
  const QString abs_path = info.absoluteFilePath();
  QDir parent = info.dir();
  if (!parent.exists() && !QDir().mkpath(parent.absolutePath())) {
    res.error = u"无法创建导出目录：%1"_s.arg(parent.absolutePath());
    return res;
  }

  constexpr double kDefaultTickHz = 170000000.0;
  const double t0 = history.front().t;
  const double t_end = history.last().t;
  const auto fmt_num = [](double value) -> QByteArray {
    return std::isfinite(value) ? QByteArray::number(value, 'g', 9)
                                : QByteArray{};
  };

  QSaveFile file(abs_path);
  if (!file.open(QIODevice::WriteOnly)) {
    res.error = file.errorString();
    return res;
  }
  file.write(
      "label,sample,tick,time_s,iq,iq_ref,id,vq,velocity,velocity_ref,"
      "position,position_ref,position_error,current_limited,voltage_limited\n");
  const QByteArray label_bytes = res.label.toUtf8();
  const int count = history.size();
  for (int i = 0; i < count; ++i) {
    const ScopePoint pt = history.at(i);
    const double dt = std::max(0.0, pt.t - t0);
    const auto tick = static_cast<std::uint32_t>(
        static_cast<std::uint64_t>(std::llround(dt * kDefaultTickHz)) &
        0xFFFFFFFFULL);
    const double pos_err = (std::isfinite(pt.pos) && std::isfinite(pt.pos_ref))
                               ? (pt.pos - pt.pos_ref)
                               : std::numeric_limits<double>::quiet_NaN();
    QByteArray line;
    line.reserve(160);
    line += label_bytes;
    line += ',';
    line += QByteArray::number(i);
    line += ',';
    line += QByteArray::number(tick);
    line += ',';
    line += QByteArray::number(pt.t, 'g', 12);
    line += ',';
    line += fmt_num(pt.iq);
    line += ',';
    line += fmt_num(pt.iq_ref);
    line += ',';
    line += fmt_num(pt.id);
    line += ',';
    line += fmt_num(pt.vq);
    line += ',';
    line += fmt_num(pt.spd);
    line += ',';
    line += fmt_num(pt.spd_ref);
    line += ',';
    line += fmt_num(pt.pos);
    line += ',';
    line += fmt_num(pt.pos_ref);
    line += ',';
    line += fmt_num(pos_err);
    line += ',';
    line += pt.current_limited ? '1' : '0';
    line += ',';
    line += pt.voltage_limited ? '1' : '0';
    line += '\n';
    if (file.write(line) != line.size()) {
      res.error = file.errorString();
      file.cancelWriting();
      return res;
    }
  }
  if (!file.commit()) {
    res.error = file.errorString();
    return res;
  }
  res.ok = true;
  res.path = abs_path;
  res.samples = count;
  res.durationSec = std::max(0.0, t_end - t0);
  return res;
}

void GuideSpinViewModel::setShowErrorTrack(bool on) {
  if (show_error_track_ == on) return;
  show_error_track_ = on;
  updateWavePlot(isBusy());
  emit scopeUiChanged();
}

void GuideSpinViewModel::appendTelemetry(const guide::SpinTelemetry& sample) {
  bool fault_changed = false;
  ingestTelemetrySample(sample, fault_changed);
  if (fault_changed) {
    refreshOperationalUi();
    emit stateChanged();
    emit paramsUiChanged();
    emit targetUiChanged();
  }
  if (!isBusy()) {
    flushTelemetryUi();
  } else {
    pending_redraw_ = true;
    if (page_active_ && !redraw_timer_->isActive()) {
      redraw_timer_->start(kScopeRedrawIntervalMs);
    }
  }
}

void GuideSpinViewModel::appendTelemetryBatch(
    const QList<guide::SpinTelemetry>& samples) {
  if (samples.isEmpty()) return;
  bool fault_changed = false;
  for (const auto& sample : samples) {
    ingestTelemetrySample(sample, fault_changed);
  }
  if (fault_changed) {
    refreshOperationalUi();
    emit stateChanged();
    emit paramsUiChanged();
    emit targetUiChanged();
  }
  if (!isBusy()) {
    flushTelemetryUi();
  } else {
    pending_redraw_ = true;
    if (page_active_ && !redraw_timer_->isActive()) {
      redraw_timer_->start(kScopeRedrawIntervalMs);
    }
  }
}

void GuideSpinViewModel::showMessage(const QString& message) {
  if (message.isEmpty() || progress_text_ == message) return;
  progress_text_ = message;
  emit telemetryChanged();
}

void GuideSpinViewModel::appendScopePoint(double t, double iq, double iq_ref,
                                          double spd, double spd_ref,
                                          double pos, double pos_ref,
                                          bool limited, double id, double vq,
                                          bool current_limited,
                                          bool voltage_limited) {
  ScopePoint pt{t,       iq,  iq_ref,          spd,
                spd_ref, pos, pos_ref,         limited,
                id,      vq,  current_limited, voltage_limited};
  if (!d_->scope_history.isEmpty()) {
    const double last_t = d_->scope_history.last().t;
    if (pt.t <= last_t) pt.t = last_t + 1e-4;
  }
  d_->scope_history.appendRaw(pt);
  d_->scope_history.trimToWindow();
}

void GuideSpinViewModel::clearFreezeState() {
  scope_frozen_ = false;
  d_->frozen_scope_history.clear();
}

void GuideSpinViewModel::requestIdleScopePreview(bool from_slider) {
  if (isBusy() || has_run_trace_) return;
  idle_preview_from_slider_ = from_slider;
  pending_idle_preview_ = true;
  if (!idle_preview_timer_->isActive()) {
    idle_preview_timer_->start(kUiRedrawIntervalMs);
  }
}

void GuideSpinViewModel::flushIdleScopePreview() {
  if (!pending_idle_preview_) return;
  idle_preview_timer_->stop();
  pending_idle_preview_ = false;
  if (!isBusy() && !has_run_trace_) resetIdleScopePreview();
}

void GuideSpinViewModel::rebuildIdleScopePreview(bool skip_if_unchanged) {
  idle_preview_timer_->stop();
  pending_idle_preview_ = false;
  const double qnan = std::numeric_limits<double>::quiet_NaN();
  const bool enc = encoderValid();
  const bool imp = isImpedanceView();
  const auto imp_draft = impTargetDraft();

  if (!conn_available_ && !has_run_trace_ && !scope_frozen_) {
    d_->scope_history.clear();
    updateWavePlot(false);
    return;
  }

  QVector<ScopePoint> next;
  if (isCurveModeActive()) {
    const double span = scope_window_sec_;
    const auto kind = guide::curveKindFromExcitation(excitation_)
                          .value_or(guide::RefCurveKind::Sine);
    const bool is_vel = outer_cmd_ == guide::SpinOuterCmd::Velocity;
    const double dur = duration_sec_;
    const double peak_hz =
        kind == guide::RefCurveKind::Chirp
            ? std::max({0.05, ref_curve_.chirpStartHz, ref_curve_.chirpEndHz})
            : std::max(0.05, ref_curve_.freqHz);
    const int count = std::clamp(int(std::ceil(span * peak_hz * 32.0)) + 1, 240,
                                 kMaxScopeSamples);
    next.reserve(count);
    for (int i = 0; i < count; ++i) {
      const double t = (span * i) / (count - 1);
      const auto ref =
          guide::evaluateRefCurve(kind, is_vel, t, dur, ref_curve_);
      next.push_back({t, 0.0, qnan, enc ? 0.0 : qnan, enc ? ref.velRps : qnan,
                      enc ? 0.0 : qnan,
                      (enc && ref.posTurns.has_value()) ? *ref.posTurns : qnan,
                      false});
    }
  } else if (excitation_ == guide::SpinExcitation::Step) {
    const double span = scope_window_sec_;
    const double period = std::max(0.5, step_period_sec_);
    const double half = period * 0.5;
    const double iq_base =
        mode_ == guide::SpinMode::Current ? iq_target_ : qnan;
    const double spd_base =
        mode_ == guide::SpinMode::OpenLoop ? ol_dir_ * ol_speed_rps_
        : imp ? imp_draft.omegaRefRadS / kTwoPi
              : (mode_ == guide::SpinMode::Outer &&
                         outer_cmd_ == guide::SpinOuterCmd::Velocity
                     ? vel_dir_ * vel_speed_rps_
                     : qnan);
    const double pos_base = imp ? imp_draft.qRefRad / kTwoPi
                                : ((mode_ == guide::SpinMode::Outer &&
                                    outer_cmd_ == guide::SpinOuterCmd::Position)
                                       ? pos_move_
                                       : qnan);
    const int steps = std::min(128, int(std::ceil(span / half)));
    const double eps = 1e-4;
    for (int k = 0; k < steps; ++k) {
      const double t0 = k * half;
      if (t0 > span) break;
      const double t1 = std::min(span, (k + 1) * half);
      const double sign = (k % 2 == 0) ? 1.0 : -1.0;
      const double iq_r = std::isfinite(iq_base) ? iq_base * sign : qnan;
      const double spd_r =
          enc && std::isfinite(spd_base) ? spd_base * sign : qnan;
      const double pos_r =
          enc && std::isfinite(pos_base) ? pos_base * sign : qnan;
      if (k > 0 && t0 > 0.0) {
        next.push_back({t0 - eps, 0.0, iq_r, enc ? 0.0 : qnan, spd_r,
                        enc ? 0.0 : qnan, pos_r, false});
      }
      next.push_back({t0, 0.0, iq_r, enc ? 0.0 : qnan, spd_r, enc ? 0.0 : qnan,
                      pos_r, false});
      if (t1 > t0 + eps) {
        next.push_back({t1 - eps, 0.0, iq_r, enc ? 0.0 : qnan, spd_r,
                        enc ? 0.0 : qnan, pos_r, false});
      }
    }
  } else {
    const double iq_ref = mode_ == guide::SpinMode::Current ? iq_target_ : qnan;
    const double spd_ref =
        mode_ == guide::SpinMode::OpenLoop ? ol_dir_ * ol_speed_rps_
        : imp ? imp_draft.omegaRefRadS / kTwoPi
              : (mode_ == guide::SpinMode::Outer &&
                         outer_cmd_ == guide::SpinOuterCmd::Velocity
                     ? vel_dir_ * vel_speed_rps_
                     : qnan);
    const double pos_ref = imp ? imp_draft.qRefRad / kTwoPi
                               : ((mode_ == guide::SpinMode::Outer &&
                                   outer_cmd_ == guide::SpinOuterCmd::Position)
                                      ? pos_move_
                                      : qnan);
    next.push_back({0.0, 0.0, iq_ref, enc ? 0.0 : qnan, enc ? spd_ref : qnan,
                    enc ? 0.0 : qnan, enc ? pos_ref : qnan, false});
  }

  if (skip_if_unchanged && SameScopeHistory(d_->scope_history, next)) {
    return;
  }
  d_->scope_history.assign(next);
  updateWavePlot(false);
}

void GuideSpinViewModel::resetIdleScopePreview() {
  rebuildIdleScopePreview(false);
}

void GuideSpinViewModel::refreshIdleScopePreview() {
  if (isBusy() || has_run_trace_ || scope_frozen_) return;
  rebuildIdleScopePreview(true);
}

void GuideSpinViewModel::updateWavePlot(bool running) {
  const auto& render_history =
      scope_frozen_ ? d_->frozen_scope_history : d_->scope_history;
  const bool render_running = running && !scope_frozen_;
  const bool imp = isImpedanceView();
  const double spd_scale = imp ? kTwoPi : 1.0;
  const double pos_scale = imp ? kTwoPi : 1.0;
  const QString spd_unit = imp ? u"rad/s"_s : u"rev/s"_s;
  const QString pos_unit = imp ? u"rad"_s : u"rev"_s;
  const bool curve_bar_visible = showsCurveMetricsBar();
  const bool show_err = curve_bar_visible && show_error_track_;
  const bool err_vel = (isBusy() || has_run_trace_)
                           ? run_outer_cmd_vel_
                           : (outer_cmd_ == guide::SpinOuterCmd::Velocity);
  const double win_span = scope_window_sec_;
  const double end_s = render_history.isEmpty()
                           ? win_span
                           : std::max(win_span, render_history.last().t);
  const double start_s = std::max(0.0, end_s - win_span);
  int first_index = 0;
  if (render_running) {
    first_index = render_history.lowerBoundTime(
        scope_plot_.liveDataStart(start_s, end_s));
    if (first_index > 0) --first_index;
  }
  auto win = render_history.window(first_index, render_history.size());
  const auto make_channel =
      [&](const QString& name, const QString& unit, int sig, double scale,
          int color_idx, bool reference, const QString& track_group = {}) {
        WavePlotChannel ch;
        ch.name = name;
        ch.unit = unit;
        ch.colorIndex = color_idx;
        ch.reference = reference;
        ch.trackGroup = track_group;
        if (!reference || show_ref_traces_) {
          ch.liveSeries = std::make_shared<SpinLiveSeries>(win, sig, scale);
          if (render_running) {
            ch.liveBounds = render_history.fullBounds(sig, scale);
          }
        }
        return ch;
      };
  QVector<WavePlotChannel> channels{
      make_channel(u"电流 Iq"_s, u"A"_s, SigIq, 1.0, 4, false),
      make_channel(u"电流参考"_s, u"A"_s, SigIqRef, 1.0, 4, true),
      make_channel(u"实测转速"_s, spd_unit, SigSpd, spd_scale, 3, false),
      make_channel(u"目标转速"_s, spd_unit, SigSpdRef, spd_scale, 3, true),
      make_channel(u"实测位置"_s, pos_unit, SigPos, pos_scale, 6, false),
      make_channel(u"参考位置"_s, pos_unit, SigPosRef, pos_scale, 6, true),
  };
  if (show_err) {
    channels.append(make_channel(
        err_vel ? u"速度误差"_s : u"位置误差"_s, err_vel ? spd_unit : pos_unit,
        err_vel ? SigSpdErr : SigPosErr, 1.0, 5, false, u"error"_s));
  }
  if (show_err_legend_ != show_err) {
    show_err_legend_ = show_err;
    emit scopeUiChanged();
  }
  refreshScopeOverlays(false);
  constexpr qint64 kLiveMetricsIntervalMs = 100;
  if (!running || !curve_metrics_timer_.isValid() ||
      curve_metrics_timer_.elapsed() >= kLiveMetricsIntervalMs) {
    refreshCurveMetrics();
    curve_metrics_timer_.start();
  }
  scope_plot_.setLiveWindow(std::move(channels), start_s, end_s,
                            render_running);
  const bool next_offline_hint = !conn_available_ && !has_run_trace_ &&
                                 !scope_frozen_ && d_->scope_history.isEmpty();
  const bool next_can_export = canExportScope();
  if (show_offline_hint_ != next_offline_hint ||
      cached_can_export_scope_ != next_can_export) {
    show_offline_hint_ = next_offline_hint;
    cached_can_export_scope_ = next_can_export;
    emit scopeUiChanged();
  }
}

void GuideSpinViewModel::refreshScopeOverlays(bool replot) {
  const auto& render_history =
      scope_frozen_ ? d_->frozen_scope_history : d_->scope_history;
  const std::optional<ScopePoint> latest =
      render_history.isEmpty()
          ? std::nullopt
          : std::optional<ScopePoint>(render_history.last());
  const bool valid = (conn_available_ || scope_frozen_) && latest.has_value();
  const bool imp = isImpedanceView();
  const QString iq_readout = valid && std::isfinite(latest->iq)
                                 ? u"%1 A"_s.arg(latest->iq, 0, 'f', 2)
                                 : u"--"_s;
  const QString spd_readout =
      valid && std::isfinite(latest->spd)
          ? (imp ? u"%1 rad/s"_s.arg(latest->spd * kTwoPi, 0, 'f', 2)
                 : u"%1 rev/s"_s.arg(latest->spd, 0, 'f', 1))
          : u"--"_s;
  const QString pos_readout =
      valid && std::isfinite(latest->pos)
          ? (imp ? u"%1 rad"_s.arg(latest->pos * kTwoPi, 0, 'f', 3)
                 : u"%1 rev"_s.arg(latest->pos, 0, 'f', 2))
          : u"--"_s;
  QVector<WavePlotTrackOverlay> overlays{
      {u"电流 Iq / 参考 (A)"_s, iq_readout, 4},
      {imp ? u"转速 (rad/s)"_s : u"转速 (rev/s)"_s, spd_readout, 3},
      {imp ? u"位置 (rad)"_s : u"位置 (rev)"_s, pos_readout, 6},
  };
  if (showsCurveMetricsBar() && show_error_track_) {
    const bool err_vel = (isBusy() || has_run_trace_)
                             ? run_outer_cmd_vel_
                             : (outer_cmd_ == guide::SpinOuterCmd::Velocity);
    double err_val = std::numeric_limits<double>::quiet_NaN();
    if (valid) {
      const double v = err_vel ? latest->spd : latest->pos;
      const double r = err_vel ? latest->spd_ref : latest->pos_ref;
      if (std::isfinite(v) && std::isfinite(r)) err_val = v - r;
    }
    const QString err_readout =
        std::isfinite(err_val)
            ? (err_vel ? u"%1 rev/s"_s.arg(FormatSigned(err_val, 2))
                       : u"%1 rev"_s.arg(FormatSigned(err_val, 3)))
            : u"--"_s;
    overlays.append({err_vel ? u"速度误差 (rev/s)"_s : u"位置误差 (rev)"_s,
                     err_readout, 5});
  }
  scope_plot_.setTrackOverlays(overlays, replot);
}

void GuideSpinViewModel::ingestTelemetrySample(
    const guide::SpinTelemetry& sample, bool& fault_changed) {
  const double qnan = std::numeric_limits<double>::quiet_NaN();
  const double iq_ref_curve =
      mode_ == guide::SpinMode::OpenLoop ? qnan : sample.iqRefA;
  const double spd_plot = sample.encoderValid ? sample.speedRps : qnan;
  const double spd_ref_plot = sample.encoderValid ? sample.speedRefRps : qnan;
  const double pos_plot = sample.encoderValid ? sample.posTurns : qnan;
  const double pos_ref_plot = sample.encoderValid ? sample.posRefTurns : qnan;
  appendScopePoint(sample.timeSec, sample.iqA, iq_ref_curve, spd_plot,
                   spd_ref_plot, pos_plot, pos_ref_plot,
                   sample.currentLimited || sample.voltageLimited, sample.idA,
                   sample.vqV, sample.currentLimited, sample.voltageLimited);
  if (sample.sampleRateHz > 0) {
    active_sample_rate_hz_ = sample.sampleRateHz;
    active_uart_stream_ = sample.uartStream || !sample.isImpedance;
  }
  const bool was_faulted = statusFaulted();
  latest_telemetry_ = sample;
  has_latest_telemetry_ = true;
  telemetry_faulted_ = sample.axisState == u"fault"_s || sample.fault != 0 ||
                       sample.boardFault != 0;
  if (was_faulted != statusFaulted()) fault_changed = true;
}

void GuideSpinViewModel::flushTelemetryUi() {
  redraw_timer_->stop();
  pending_redraw_ = false;
  updateWavePlot(isBusy());
  if (has_latest_telemetry_) {
    updateTelemetryWidgets(latest_telemetry_);
  }
  refreshScopeSampleText();
  emit telemetryChanged();
}

void GuideSpinViewModel::updateTelemetryWidgets(
    const guide::SpinTelemetry& sample) {
  const bool imp = isImpedanceView();
  kpi_vals_[0] = u"%1 A"_s.arg(FormatSigned(sample.iqA, 2));
  kpi_subs_[0] = mode_ == guide::SpinMode::OpenLoop
                     ? u"Vq %1 V"_s.arg(FormatSigned(sample.vqV, 2))
                     : u"参考 %1 A"_s.arg(FormatSigned(sample.iqRefA, 2));

  if (!sample.encoderValid) {
    kpi_vals_[1] = u"无编码器"_s;
    kpi_subs_[1] = u"无反馈"_s;
    kpi_vals_[2] = u"无编码器"_s;
    kpi_subs_[2] = u"无反馈"_s;
  } else if (imp) {
    kpi_vals_[1] = u"%1 rad/s"_s.arg(FormatSigned(sample.speedRps * kTwoPi, 2));
    kpi_subs_[1] =
        std::isfinite(sample.speedRefRps)
            ? u"参考 %1 rad/s"_s.arg(
                  FormatSigned(sample.speedRefRps * kTwoPi, 2))
            : u"%1 RPM"_s.arg(int(std::lround(sample.speedRps * 60.0)));
    kpi_vals_[2] = u"%1 rad"_s.arg(FormatSigned(sample.posTurns * kTwoPi, 3));
    kpi_subs_[2] =
        std::isfinite(sample.posRefTurns)
            ? u"参考 %1 rad"_s.arg(FormatSigned(sample.posRefTurns * kTwoPi, 3))
            : u"机械参考"_s;
  } else {
    kpi_vals_[1] = u"%1 rev/s"_s.arg(FormatSigned(sample.speedRps, 1));
    kpi_subs_[1] = u"%1 RPM"_s.arg(int(std::lround(sample.speedRps * 60.0)));
    kpi_vals_[2] = u"%1 rev"_s.arg(FormatSigned(sample.posTurns, 2));
    kpi_subs_[2] =
        run_was_curve_
            ? (std::isfinite(sample.posRefTurns)
                   ? u"参考 %1 rev"_s.arg(FormatSigned(sample.posRefTurns, 2))
                   : u"多圈累计"_s)
            : (std::isfinite(sample.posGoalTurns) &&
                       mode_ == guide::SpinMode::Outer &&
                       outer_cmd_ == guide::SpinOuterCmd::Position
                   ? u"目标 %1 rev"_s.arg(FormatSigned(sample.posGoalTurns, 2))
                   : u"多圈累计"_s);
  }

  kpi_subs_[3] =
      phase_ == guide::SpinPhase::Running
          ? ((imp || duration_mode_ == guide::SpinDurationMode::Continuous)
                 ? (imp ? u"%1 s · 续期 %2"_s.arg(sample.elapsedSec, 0, 'f', 1)
                              .arg(sample.heartbeatCount)
                        : u"%1 s · 心跳 %2"_s.arg(sample.elapsedSec, 0, 'f', 1)
                              .arg(sample.heartbeatCount))
                 : u"%1 / %2 s"_s.arg(sample.elapsedSec, 0, 'f', 1)
                       .arg(duration_sec_, 0, 'f', 1))
          : (phase_ == guide::SpinPhase::Stopping ? u"降流关桥中"_s
                                                  : u"待机"_s);

  const double trip = std::max(0.5, appliedValue(u"trip_current_a"_s, 3.0));
  const double lim = std::max(0.2, appliedValue(u"current_limit_a"_s, 2.0));
  const double abs_iq = std::abs(sample.iqA);
  iq_meter_ratio_ = std::clamp(abs_iq / trip, 0.0, 1.0);
  iq_meter_text_ = u"%1 / %2 A"_s.arg(abs_iq, 0, 'f', 2).arg(lim, 0, 'f', 1);
  iq_meter_level_ = abs_iq >= trip        ? u"over"_s
                    : abs_iq > lim * 0.85 ? u"warn"_s
                                          : u"ok"_s;

  if (mode_ == guide::SpinMode::Outer) {
    const double t_lim =
        std::max(0.05, appliedValue(u"torque_limit_nm"_s, 0.6));
    aux_meter_label_ = u"力矩占比"_s;
    aux_meter_ratio_ = std::clamp(sample.torqueNm / t_lim, 0.0, 1.0);
    aux_meter_text_ =
        u"%1 / %2 N·m"_s.arg(sample.torqueNm, 0, 'f', 2).arg(t_lim, 0, 'f', 2);
    aux_meter_level_ = aux_meter_ratio_ >= 0.98  ? u"over"_s
                       : aux_meter_ratio_ >= 0.8 ? u"warn"_s
                                                 : u"ok"_s;
  } else {
    const double vbus = std::max(6.0, sample.busVoltageV);
    const double abs_vq = std::abs(sample.vqV);
    const double ratio = std::clamp(abs_vq / vbus, 0.0, 1.0);
    aux_meter_label_ = u"调制深度"_s;
    aux_meter_ratio_ = ratio;
    aux_meter_text_ = u"%1% · %2 V"_s.arg(int(std::lround(ratio * 100.0)))
                          .arg(abs_vq, 0, 'f', 1);
    aux_meter_level_ = ratio >= 0.9 ? u"warn"_s : u"ok"_s;
  }

  run_progress_ratio_ =
      phase_ == guide::SpinPhase::Running && !imp &&
              duration_mode_ == guide::SpinDurationMode::Timed
          ? std::clamp(sample.elapsedSec / std::max(0.5, duration_sec_), 0.0,
                       1.0)
          : 0.0;

  if (imp) {
    const int timeout_ms = std::max(
        50, int(std::lround(appliedValue(u"command_timeout_ms"_s, 500.0))));
    if (phase_ == guide::SpinPhase::Running && sample.isImpedance) {
      imp_watchdog_text_ =
          u"余量 %1ms"_s.arg(sample.impedance.watchdogRemainMs);
      progress_text_ =
          u"运行中 · %1 Hz 续期 · 看门狗余量 %2 ms"_s.arg(imp_renew_hz_)
              .arg(sample.impedance.watchdogRemainMs);
    } else {
      imp_watchdog_text_ = u"超时 %1ms"_s.arg(timeout_ms);
    }
    updateImpFeedbackBar(currentImpedanceValidation());
  }

  axis_meta_text_ = u"状态 %1"_s.arg(sample.axisState);
  bus_id_meta_text_ =
      u"母线/Id %1 V · Id %2 A"_s.arg(sample.busVoltageV, 0, 'f', 1)
          .arg(FormatSigned(sample.idA, 2));
  refreshProtection();
  link_meta_text_ = u"链路 %1 · %2"_s.arg(
      link_text_, sample.encoderValid ? u"编码有效"_s : u"无编码"_s);
}

void GuideSpinViewModel::refreshImpedanceUi(
    const guide::ImpedanceValidation* pre_imp) {
  const auto val = pre_imp ? *pre_imp : currentImpedanceValidation();
  for (int i = 0; i < static_cast<int>(kImpFieldSpecs.size()); ++i) {
    const auto& spec = kImpFieldSpecs[i];
    const bool negative = !spec.signed_field && imp_values_[i] < 0.0;
    const bool field_err =
        !val.ok && val.field == QString::fromLatin1(spec.key);
    imp_invalid_[i] = negative || field_err;
    imp_badges_[i] =
        negative ? u"→负值"_s : (field_err ? u"→超限"_s : QString{});
  }
  if (val.ok) {
    imp_pred_torque_text_ =
        u"τ %1 N·m"_s.arg(FormatSigned(val.predictedTorqueNm, 3));
    imp_pred_iq_text_ = u"Iq_cmd %1 A"_s.arg(FormatSigned(val.predictedIqA, 2));
  } else {
    imp_pred_torque_text_ = u"设定超限"_s;
    imp_pred_iq_text_ = u"不下发 · 保持上值"_s;
  }
  imp_wire_proto_text_ = link_text_.startsWith(u"CAN"_s) ? u"CAN"_s : u"UART"_s;
  imp_wire_text_ = val.wireText;
  imp_wire_pill_text_ =
      val.ok ? (val.torqueClamped ? u"预检通过 · 已限幅"_s : u"合法可发"_s)
             : u"拦截 · 保留上值"_s;
  imp_wire_pill_tone_ =
      val.ok ? (val.torqueClamped ? u"warn"_s : u"ok"_s) : u"danger"_s;

  const int timeout_ms = std::max(
      50, int(std::lround(appliedValue(u"command_timeout_ms"_s, 500.0))));
  if (phase_ == guide::SpinPhase::Running && has_latest_telemetry_ &&
      latest_telemetry_.isImpedance) {
    imp_watchdog_text_ =
        u"余量 %1ms"_s.arg(latest_telemetry_.impedance.watchdogRemainMs);
  } else {
    imp_watchdog_text_ = u"超时 %1ms"_s.arg(timeout_ms);
  }
  updateImpFeedbackBar(val);
}

void GuideSpinViewModel::updateImpFeedbackBar(
    const guide::ImpedanceValidation& val) {
  if (!isImpedanceView()) return;
  const bool has_live = has_latest_telemetry_ && latest_telemetry_.isImpedance;
  imp_fb_transport_ =
      is_simulation_
          ? u"演练 · 5 Hz 仿真"_s
          : (link_text_.startsWith(u"CAN"_s)
                 ? u"CAN ISO-TP · %1Hz"_s.arg(imp_renew_hz_)
                 : (active_uart_stream_ && active_sample_rate_hz_ > 0
                        ? u"921600 · stream %1Hz"_s.arg(active_sample_rate_hz_)
                        : u"921600 · %1Hz 问答"_s.arg(imp_renew_hz_)));

  const bool accepted =
      has_live ? latest_telemetry_.impedance.accepted : val.ok;
  const bool q_ok =
      has_live ? latest_telemetry_.impedance.qValid : encoderValid();
  const bool w_ok =
      has_live ? latest_telemetry_.impedance.omegaValid : encoderValid();
  const bool iq_ok = has_live ? latest_telemetry_.impedance.iqValid : true;

  imp_fb_accept_text_ = accepted ? u"ok=true"_s : u"ok=false 拒收"_s;
  imp_fb_accept_tone_ = accepted ? u"ok"_s : u"danger"_s;
  imp_fb_q_text_ = q_ok ? u"q 有效"_s : u"q 无效"_s;
  imp_fb_q_tone_ = q_ok ? u"ok"_s : u"warn"_s;
  imp_fb_w_text_ = w_ok ? u"ω 有效"_s : u"ω 无效"_s;
  imp_fb_w_tone_ = w_ok ? u"ok"_s : u"warn"_s;
  imp_fb_iq_text_ = iq_ok ? u"Iq 有效"_s : u"Iq 无效"_s;
  imp_fb_iq_tone_ = iq_ok ? u"ok"_s : u"warn"_s;

  const double kt =
      std::max(0.01, appliedValue(u"torque_constant_nm_per_a"_s, 0.12));
  const double cmd_tau = has_live ? latest_telemetry_.impedance.commandTorqueNm
                                  : (val.ok ? val.predictedTorqueNm : 0.0);
  const double meas_tau = has_live ? latest_telemetry_.iqA * kt : 0.0;
  imp_fb_torque_text_ = u"τ_cmd %1 · Kt·Iq %2 N·m"_s.arg(
      FormatSigned(cmd_tau, 3), FormatSigned(meas_tau, 3));
}

void GuideSpinViewModel::syncRefCurveUi(bool sync_metadata) {
  const auto kind = guide::curveKindFromExcitation(excitation_)
                        .value_or(guide::RefCurveKind::Sine);
  const bool is_vel = outer_cmd_ == guide::SpinOuterCmd::Velocity;
  const bool is_chirp = kind == guide::RefCurveKind::Chirp;
  int count = 0;
  if (sync_metadata) {
    if (is_chirp && is_vel) {
      ref_roles_ = {RefFieldRole::VelAmp, RefFieldRole::ChirpStart,
                    RefFieldRole::ChirpEnd, RefFieldRole::VelBias};
      count = 4;
    } else if (is_chirp) {
      ref_roles_ = {RefFieldRole::PosAmp, RefFieldRole::ChirpStart,
                    RefFieldRole::ChirpEnd, RefFieldRole::None};
      count = 3;
    } else if (is_vel) {
      ref_roles_ = {RefFieldRole::VelAmp, RefFieldRole::Freq,
                    RefFieldRole::VelBias, RefFieldRole::None};
      count = 3;
    } else {
      ref_roles_ = {RefFieldRole::PosAmp, RefFieldRole::Freq,
                    RefFieldRole::None, RefFieldRole::None};
      count = 2;
    }
  } else {
    for (auto role : ref_roles_) {
      if (role != RefFieldRole::None) ++count;
    }
  }

  const auto val =
      guide::validateRefCurve(kind, is_vel, applied_params_, deviceCascade(),
                              duration_sec_, ref_curve_);
  for (int i = 0; i < 4; ++i) {
    const QString rkey =
        QString::fromLatin1(Impl::RefFieldRoleKey(ref_roles_[i]));
    ref_invalid_[i] = ref_roles_[i] != RefFieldRole::None && !val.ok &&
                      !rkey.isEmpty() && val.field == rkey;
  }

  ref_summary_visible_ = count < 3;
  if (ref_summary_visible_) {
    ref_peak_vel_text_ = u"v_pk %1 rev/s"_s.arg(val.peakVel, 0, 'f', 2);
    ref_peak_acc_text_ = u"a_pk %1 rev/s²"_s.arg(val.peakAcc, 0, 'f', 1);
  }
  ref_wire_text_ = val.commandText;
  if (!ref_summary_visible_) {
    ref_wire_peaks_text_ = u"v_pk %1 · a_pk %2"_s.arg(val.peakVel, 0, 'f', 1)
                               .arg(val.peakAcc, 0, 'f', 0);
  }
  ref_wire_pill_text_ =
      !val.ok ? u"拦截 · 超限"_s
              : (!val.warning.isEmpty() ? u"留意加速度"_s : u"合法可发"_s);
  ref_wire_pill_tooltip_ = val.ok ? val.warning : val.message;
  ref_wire_pill_tone_ =
      !val.ok ? u"danger"_s : (!val.warning.isEmpty() ? u"warn"_s : u"ok"_s);

  const auto presets = guide::refCurvePresetsFor(kind, is_vel, ref_curve_);
  QVariantList next_ref_presets;
  for (int i = 0; i < presets.size() && i < 3; ++i) {
    next_ref_presets.append(QVariantMap{
        {u"objectName"_s, u"spinRefPreset-%1"_s.arg(i)},
        {u"id"_s, presets[i].id},
        {u"label"_s, presets[i].label},
        {u"tooltip"_s, presets[i].tooltip},
        {u"active"_s, sync_metadata && presets[i].id == ref_preset_id_},
    });
  }
  if (next_ref_presets != ref_preset_list_) {
    ref_preset_list_ = std::move(next_ref_presets);
    emit refPresetsChanged();
  }
}

void GuideSpinViewModel::refreshCurveMetrics() {
  const bool show_bar = showsCurveMetricsBar();
  if (!show_bar) return;

  const bool use_run = isBusy() || has_run_trace_;
  const auto kind = use_run ? run_curve_kind_
                            : guide::curveKindFromExcitation(excitation_)
                                  .value_or(guide::RefCurveKind::Sine);
  const bool is_vel = use_run ? run_outer_cmd_vel_
                              : (outer_cmd_ == guide::SpinOuterCmd::Velocity);
  const double freq_hz = use_run ? run_curve_freq_hz_ : ref_curve_.freqHz;
  const QString type_name = kind == guide::RefCurveKind::Triangle ? u"三角"_s
                            : kind == guide::RefCurveKind::Chirp  ? u"扫频"_s
                                                                  : u"正弦"_s;
  const bool ff_on = use_run ? run_curve_feedforward_ : ref_curve_.feedforward;
  ref_tag_text_ =
      u"%1 · %2"_s.arg(type_name, ff_on ? u"前馈开"_s : u"纯反馈"_s);

  guide::RefCurveMetrics m;
  const auto& active_hist =
      scope_frozen_ ? d_->frozen_scope_history : d_->scope_history;
  if (use_run && !active_hist.isEmpty()) {
    const double win_span = scope_window_sec_;
    const double end_s = std::max(win_span, active_hist.last().t);
    const double start_s = std::max(0.0, end_s - win_span);
    const double sample_floor = std::max(start_s, run_metrics_start_sec_);
    constexpr double kFfToggleSettleSec = 0.25;
    const double steady_floor =
        run_metrics_start_sec_ > 0.0
            ? (run_metrics_start_sec_ + kFfToggleSettleSec)
            : ref_curve_.rampSec;
    const int first_sample = active_hist.lowerBoundTime(sample_floor - 1e-9);
    QVector<guide::RefCurveSample> samples;
    samples.reserve(std::max(0, active_hist.size() - first_sample));
    for (int i = first_sample; i < active_hist.size(); ++i) {
      const auto pt = active_hist.at(i);
      if (pt.t < sample_floor - 1e-9) continue;
      samples.push_back({pt.t, is_vel ? pt.spd : pt.pos,
                         is_vel ? pt.spd_ref : pt.pos_ref, pt.limited});
    }
    m = guide::computeRefCurveMetrics(samples, kind, freq_hz, steady_floor);
  }

  const QString unit = is_vel ? u"rev/s"_s : u"rev"_s;
  const int digits = is_vel ? 2 : 3;
  if (m.hasData) {
    ref_peak_text_ = u"Peak ±%1 %2"_s.arg(m.peakErr, 0, 'f', digits).arg(unit);
    ref_rms_text_ = u"RMS %1 %2"_s.arg(m.rmsErr, 0, 'f', digits).arg(unit);
    ref_sat_visible_ = m.saturated;
  } else {
    ref_peak_text_ = u"Peak --"_s;
    ref_rms_text_ = u"RMS --"_s;
    ref_sat_visible_ = false;
  }

  ref_is_sine_ = kind == guide::RefCurveKind::Sine;
  if (ref_is_sine_) {
    ref_lag_text_ =
        m.hasHarmonic && m.phaseLagDeg.has_value() && m.phaseLagMs.has_value()
            ? u"滞后 %1%2° (%3 ms)"_s
                  .arg(*m.phaseLagDeg >= 0 ? u"+"_s : QString{})
                  .arg(*m.phaseLagDeg, 0, 'f', 1)
                  .arg(*m.phaseLagMs, 0, 'f', 0)
            : u"滞后 --"_s;
    ref_amp_text_ = m.hasHarmonic && m.ampRatioPct.has_value()
                        ? u"幅比 %1%"_s.arg(*m.ampRatioPct, 0, 'f', 1)
                        : u"幅比 --"_s;
  }
}

void GuideSpinViewModel::refreshScopeSampleText() {
  const int win_sec = int(std::lround(scope_window_sec_));
  if (is_simulation_) {
    scope_sample_text_ = u"%1 s · 5 Hz 演练状态"_s.arg(win_sec);
  } else if (active_sample_rate_hz_ > 0) {
    scope_sample_text_ = active_uart_stream_
                             ? u"%1 s · %2 Hz 串口推流"_s.arg(win_sec).arg(
                                   active_sample_rate_hz_)
                             : u"%1 s · %2 Hz 阻抗问答"_s.arg(win_sec).arg(
                                   active_sample_rate_hz_);
  } else if (conn_available_ && canEditStreamRate()) {
    scope_sample_text_ =
        u"%1 s · %2 Hz 串口推流"_s.arg(win_sec).arg(stream_rate_hz_);
  } else {
    scope_sample_text_ = u"%1 s · 5 Hz 状态抽样"_s.arg(win_sec);
  }
}

void GuideSpinViewModel::refreshIdleStatus() {
  const bool imp = isImpedanceView();
  const auto imp_draft = impTargetDraft();
  const QString dur_sub =
      imp ? u"连续 %1 Hz 续期"_s.arg(imp_renew_hz_)
          : (duration_mode_ == guide::SpinDurationMode::Timed
                 ? u"%1 s 定时"_s.arg(QString::number(duration_sec_, 'g', 4))
                 : u"连续运行"_s);
  const QString iq_ref_sub =
      mode_ == guide::SpinMode::OpenLoop
          ? u"Vq %1 V"_s.arg(FormatSigned(ol_voltage_, 2))
      : mode_ == guide::SpinMode::Current
          ? u"参考 %1 A"_s.arg(FormatSigned(iq_target_, 2))
          : u"外环参考 0.00 A"_s;
  const QString pos_sub =
      imp ? u"参考 %1 rad"_s.arg(FormatSigned(imp_draft.qRefRad, 3))
          : (mode_ == guide::SpinMode::Outer &&
                     outer_cmd_ == guide::SpinOuterCmd::Position
                 ? u"目标 %1 rev"_s.arg(FormatSigned(pos_move_, 2))
                 : (conn_available_ ? u"多圈累计"_s : u"待机"_s));

  if (!conn_available_) {
    kpi_vals_ = {{u"--"_s, u"--"_s, u"--"_s, u"未连接"_s}};
    kpi_subs_ = {{iq_ref_sub, u"待机"_s, u"待机"_s, dur_sub}};
    axis_meta_text_ = u"状态 未连接"_s;
    bus_id_meta_text_ = u"母线/Id --"_s;
    link_meta_text_ = u"链路 %1 · 未连接"_s.arg(link_text_);
  } else {
    kpi_vals_[0] = u"0.00 A"_s;
    kpi_subs_[0] = iq_ref_sub;
    if (imp) {
      kpi_vals_[1] = encoderValid() ? u"0.00 rad/s"_s : u"无编码器"_s;
      kpi_subs_[1] =
          encoderValid()
              ? u"参考 %1 rad/s"_s.arg(FormatSigned(imp_draft.omegaRefRadS, 2))
              : u"无反馈"_s;
      kpi_vals_[2] = encoderValid() ? u"0.000 rad"_s : u"无编码器"_s;
      kpi_subs_[2] = encoderValid() ? pos_sub : u"无反馈"_s;
    } else {
      kpi_vals_[1] = encoderValid() ? u"0.0 rev/s"_s : u"无编码器"_s;
      kpi_subs_[1] = encoderValid() ? u"0 RPM"_s : u"无反馈"_s;
      kpi_vals_[2] = encoderValid() ? u"0.00 rev"_s : u"无编码器"_s;
      kpi_subs_[2] = encoderValid() ? pos_sub : u"无反馈"_s;
    }
    kpi_vals_[3] = phase_ == guide::SpinPhase::Fault       ? u"故障锁存"_s
                   : phase_ == guide::SpinPhase::Uncertain ? u"状态未知"_s
                                                           : u"待机"_s;
    kpi_subs_[3] = dur_sub;
    const QString st = status_reply_.value(u"state"_s).toString();
    const QString bridge = status_reply_.value(u"pwm_enabled"_s).toInt() != 0
                               ? u"已使能"_s
                               : u"已关桥"_s;
    axis_meta_text_ = u"状态 %1 · %2"_s.arg(
        st.isEmpty() || st == u"idle"_s ? u"待机"_s : st, bridge);
    const double vbus = appliedValue(u"bus_voltage_v"_s, 12.4);
    bus_id_meta_text_ = u"母线/Id %1 V · Id 0.00 A"_s.arg(vbus, 0, 'f', 1);
    link_meta_text_ = u"链路 %1 · %2"_s.arg(
        link_text_, encoderValid() ? u"编码有效"_s : u"无编码"_s);
  }
  if (!isBusy() && phase_ == guide::SpinPhase::Idle) {
    if (!write_confirmed_ && !write_message_.isEmpty() &&
        inlineWriteFeedback(activeParamKeys())) {
      progress_text_ = write_message_;
      return;
    }
    if (imp) {
      const int timeout_ms = std::max(
          50, int(std::lround(appliedValue(u"command_timeout_ms"_s, 500.0))));
      progress_text_ =
          u"待机 · 连续续期 %1 Hz（看门狗 %2 ms）"_s.arg(imp_renew_hz_)
              .arg(timeout_ms);
    } else {
      progress_text_ = duration_mode_ == guide::SpinDurationMode::Timed
                           ? u"待机 · 定时 %1 s"_s.arg(
                                 QString::number(duration_sec_, 'g', 4))
                           : u"待机 · 连续运行"_s;
    }
  }
}
