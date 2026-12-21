/** @file axis_controller_audio.cpp
 *  @brief 实现轴控制器的单音与实时音频流前台预检、状态快照及启动冷路径。
 */

#include "motor/axis_controller_internal.hpp"

#if PHASECHORD_AUDIO
#include <algorithm>
#include <cmath>

#include "motor/audio_budget.hpp"
#include "motor/tone_sequence.hpp"

namespace phasechord {

float AxisController::CurrentElecFrequencyHz() const {
  return status_.position.valid
             ? std::abs(status_.position.velocity_turns_s) * config_.pole_pairs
             : 0.0f;
}

AxisController::TonePreflightSnapshot AxisController::ToneSnapshot() const {
  // 逐字段赋值，避免聚合清零生成逐字节 bzero 拉长控制锁持有时间。
  TonePreflightSnapshot snap;
  for (unsigned i = 0; i < ToneGenerator::kChannels; ++i) {
    snap.amplitude_v[i] = tone_.amplitude_v(i);
    snap.frequency_hz[i] = tone_.frequency_hz(i);
  }
  snap.audio_v = audio_.amplitude_v();
  snap.audio_min_hz = audio_min_hz_;
  snap.elec_speed_hz = CurrentElecFrequencyHz();
  snap.idle_exclusive =
      status_.state == AxisState::kIdle || status_.state == AxisState::kTone;
  snap.state_allows_overlay = status_.state == AxisState::kCurrent ||
                              status_.state == AxisState::kPosition ||
                              status_.state == AxisState::kTone;
  return snap;
}

PHASECHORD_COLD_CTRL
AxisController::AudioStatusSnapshot AxisController::AudioSnapshot() const {
  AudioStatusSnapshot snap{};
  snap.active = audio_.active();
  snap.state = audio_.state();
  snap.buffered_samples = static_cast<std::uint16_t>(audio_.buffered_samples());
  snap.last_seq = audio_.last_seq();
  snap.rx_packets = audio_.rx_packets();
  snap.underruns = audio_.underruns();
  snap.drops = audio_.drops();
  snap.d_axis = audio_.d_axis();
  snap.thermal_limited = audio_.thermal_limited();
  snap.voltage_limited = status_.current.voltage_limited;
  snap.thermal_scale = audio_.thermal_scale();
  return snap;
}

PHASECHORD_COLD_CTRL
float AxisController::ToneRippleA(float frequency_hz, float amplitude_v,
                                  float elec_speed_hz) const {
  return EstimateAudioRippleA<float>(frequency_hz, amplitude_v,
                                     config_.phase_resistance_ohm,
                                     config_.phase_inductance_h, elec_speed_hz);
}

PHASECHORD_COLD_CTRL
const char* AxisController::ToneMelodyBlocker(
    const ToneMelody& melody, float volts,
    const TonePreflightSnapshot& snapshot) const {
  for (unsigned i = 0; i < melody.count; ++i) {
    AxisRequest request{AxisRequestKind::kTone};
    request.tone_channel = ToneSequencer::kChannel;
    request.tone_hz = melody.notes[i].hz;
    request.tone_v = volts;
    request.duration_ms =
        melody.notes[i].ms +
        (i + 1 == melody.count ? 0U : ToneSequencer::kOverlapMs);
    if (const char* blocker = ToneParameterBlocker(request, snapshot)) {
      return blocker;
    }
  }
  return nullptr;
}

PHASECHORD_COLD_CTRL
const char* AxisController::ToneMelodyBlocker(const ToneMelody& melody,
                                              float volts) const {
  return ToneMelodyBlocker(melody, volts, ToneSnapshot());
}

// 闭环或已在空闲发声时可直接叠加；空闲时要求与电流模式启动相同的前提。
const char* AxisController::ToneStateBlocker(const G431_Snapshot& s) const {
  if (status_.state == AxisState::kCurrent ||
      status_.state == AxisState::kPosition ||
      status_.state == AxisState::kTone) {
    return nullptr;
  }
  if (!idle()) {
    return "tone_state";
  }
  if (const char* blocker = DriveBlocker(s, true, false)) {
    return blocker;
  }
  return SoftTravelEnabled() && !status_.position_reference_valid
             ? "position_reference"
             : nullptr;
}

PHASECHORD_COLD_CTRL
const char* AxisController::AudioBudgetBlocker(
    float extra_v, float extra_ripple_a,
    const TonePreflightSnapshot& snap) const {
  float total_v = extra_v;
  float total_ripple_a = extra_ripple_a;
  for (unsigned i = 0; i < ToneGenerator::kChannels; ++i) {
    if (snap.amplitude_v[i] > 0.0f) {
      total_v += snap.amplitude_v[i];
      total_ripple_a += ToneRippleA(snap.frequency_hz[i], snap.amplitude_v[i],
                                    snap.elec_speed_hz);
    }
  }
  const auto budget = ComputeAudioBudget<float>(
      {config_.bus_voltage_v, config_.min_duty, config_.deadtime_comp_v,
       config_.current_limit_a, config_.trip_current_a},
      snap.idle_exclusive);
  if (!(total_v <= budget.max_volts)) {
    return "tone_voltage";
  }
  if (!(total_ripple_a <= budget.max_ripple_a)) {
    return "tone_current";
  }
  return nullptr;
}

PHASECHORD_COLD_CTRL
const char* AxisController::ToneParameterBlocker(
    const AxisRequest& r, const TonePreflightSnapshot& snap) const {
  if (r.tone_channel >= ToneGenerator::kChannels) {
    return "tone_channel";
  }
  if (!(r.tone_hz >= 100.0f && r.tone_hz <= config_.pwm_hz * 0.25f)) {
    return "tone_frequency";
  }
  if (r.duration_ms == 0 || r.duration_ms > 10000) {
    return "tone_duration";
  }
  if (!(r.tone_v > 0.0f)) {
    return "tone_voltage";
  }
  TonePreflightSnapshot merged = snap;
  merged.amplitude_v[r.tone_channel] =
      std::max(r.tone_v, snap.amplitude_v[r.tone_channel]);
  merged.frequency_hz[r.tone_channel] = r.tone_hz;
  const float audio_ripple =
      snap.audio_v > 0.0f
          ? ToneRippleA(snap.audio_min_hz, snap.audio_v, snap.elec_speed_hz)
          : 0.0f;
  return AudioBudgetBlocker(snap.audio_v, audio_ripple, merged);
}

PHASECHORD_COLD_CTRL
const char* AxisController::ToneParameterBlocker(const AxisRequest& r) const {
  return ToneParameterBlocker(r, ToneSnapshot());
}

PHASECHORD_COLD_CTRL
const char* AxisController::PrepareTone(const AxisRequest& r,
                                        const TonePreflightSnapshot& snap,
                                        PreparedTone& out) const {
  out.valid = false;
  if (const char* reason = ToneParameterBlocker(r, snap)) {
    return reason;
  }
  out.tone = ToneGenerator::Prepare(r.tone_hz, r.tone_v, r.duration_ms,
                                    static_cast<float>(config_.pwm_hz));
  out.elec_speed_hz = snap.elec_speed_hz;
  out.idle_exclusive = snap.idle_exclusive;
  out.valid = true;
  return nullptr;
}

PHASECHORD_COLD_CTRL
const char* AxisController::AudioParameterBlocker(const AxisRequest& r) const {
  if (!(r.audio_sample_hz >= 4000.0f &&
        r.audio_sample_hz <= static_cast<float>(config_.pwm_hz))) {
    return "audio_sample_rate";
  }
  if (!(r.tone_hz >= 100.0f && r.tone_hz <= config_.pwm_hz * 0.25f)) {
    return "audio_frequency";
  }
  if (!(r.tone_v > 0.0f)) {
    return "tone_voltage";
  }
  const auto snap = ToneSnapshot();
  return AudioBudgetBlocker(
      r.tone_v, ToneRippleA(r.tone_hz, r.tone_v, snap.elec_speed_hz), snap);
}

#if defined(__arm__)
[[gnu::noinline]]
#endif
PHASECHORD_COLD_CTRL bool AxisController::StartTone(const AxisRequest& r,
                                                    const G431_Snapshot& s,
                                                    const char** blocker) {
  const char* reason = ToneStateBlocker(s);
  const bool idle_exclusive = idle() || status_.state == AxisState::kTone;
  const bool prepared_usable =
      !reason && r.prepared_tone != nullptr && r.prepared_tone->valid &&
      r.prepared_tone->idle_exclusive == idle_exclusive &&
      std::abs(CurrentElecFrequencyHz() - r.prepared_tone->elec_speed_hz) <=
          1.0f;
  if (!reason && !prepared_usable) {
    reason = ToneParameterBlocker(r);
  }
  if (reason) {
    if (blocker) {
      *blocker = reason;
    }
    return false;
  }
  if (idle()) {
    // 空闲发声：零 Iq 目标的本地电流环，不受远程命令时限约束，
    // 音播完自动关桥。
    ResetDrive();
    RestoreStartupServo();
    status_.state = AxisState::kTone;
    servo_.SetMode(ServoMode::kCurrent);
  }
  if (prepared_usable) {
    tone_.ApplyPrepared(r.tone_channel, r.prepared_tone->tone);
  } else {
    tone_.Start(r.tone_channel, r.tone_hz, r.tone_v, r.duration_ms,
                static_cast<float>(config_.pwm_hz));
  }
  status_.tone_active = true;
  return true;
}

#if defined(__arm__)
[[gnu::noinline]]
#endif
PHASECHORD_COLD_CTRL bool AxisController::StartAudio(const AxisRequest& r,
                                                     const G431_Snapshot& s,
                                                     const char** blocker) {
  const char* reason = ToneStateBlocker(s);
  if (!reason) {
    reason = AudioParameterBlocker(r);
  }
  if (reason) {
    if (blocker) {
      *blocker = reason;
    }
    return false;
  }
  if (idle()) {
    ResetDrive();
    RestoreStartupServo();
    status_.state = AxisState::kTone;
    servo_.SetMode(ServoMode::kCurrent);
  }
  const float elec_hz = CurrentElecFrequencyHz();
  const float peak_ripple_a = ToneRippleA(r.tone_hz, r.tone_v, elec_hz);
  const float continuous_ripple_a =
      std::max(0.05f, 0.5f * config_.current_limit_a);
  const float ratio = peak_ripple_a > continuous_ripple_a
                          ? (continuous_ripple_a / peak_ripple_a)
                          : 1.0f;
  const float target_rms2 = std::clamp(ratio * ratio, 0.04f, 1.0f);
  audio_min_hz_ = r.tone_hz;
  audio_.Start(r.audio_sample_hz, r.tone_v, static_cast<float>(config_.pwm_hz),
               r.audio_d_axis, target_rms2);
  status_.audio_active = true;
  return true;
}

}  // namespace phasechord
#endif  // PHASECHORD_AUDIO
