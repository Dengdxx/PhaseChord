/** @file axis_controller_calibration.cpp
 *  @brief 实现轴控制器的校准准入、参数构建、启动、进度更新与结果写回冷路径。
 */

#include <algorithm>

#include "motor/axis_controller_internal.hpp"

namespace phasechord {
namespace {

using axis_detail::kInvSqrt3;
using axis_detail::kTwoPi;
using axis_detail::UsesServoCalibration;

PHASECHORD_COLD_CTRL
void BuildCalibrationSettings(const AxisConfig& config, float pwm_dt,
                              CalibrationKind kind, float available_v,
                              CalibrationSettings& settings) {
  const bool cogging = kind == CalibrationKind::kCogging;
  const bool refine = kind == CalibrationKind::kEncoderRefine;
  const bool servo_cal = UsesServoCalibration(kind);
  settings.voltage_v = config.calibration_voltage_v;
  const float current_limit =
      std::min(config.calibration_current_a, config.current_limit_a);
  settings.cogging_current_limit_a = current_limit;
  // 齿槽闭环与编码器滑行精修拉速可能触及 calibration_current_a 限幅，
  // 硬过流中止改用 trip_current_a 留出采样余量。
  settings.max_current_a = servo_cal ? config.trip_current_a : current_limit;
  settings.min_current_a = settings.max_current_a * 0.1f;
  settings.phase_resistance_ohm = config.phase_resistance_ohm;
  settings.resistance_max_beta_ratio =
      config.calibration_resistance_max_beta_ratio;
  settings.resistance_target_a = config.calibration_resistance_target_a;
  settings.settle_s = config.calibration_settle_s;
  settings.average_s = std::max(0.02f, settings.settle_s);
  // 电感标定的电压脉冲至少跨 4 个 PWM 周期，且不短于 0.5 ms。
  settings.pulse_s = std::max(0.0005f, 4.0f * pwm_dt);
  settings.electrical_motion_window_samples = config.pwm_hz / 1000;
  settings.sweep_electrical_turns_s =
      config.calibration_speed_turns_s * config.pole_pairs;
  settings.pole_pairs = static_cast<uint16_t>(config.pole_pairs);
  if (cogging) {
    const float v_end = config.calibration_speed_turns_s;
    const float v_start = std::max(
        v_end,
        std::min({5.0f * v_end, 1.0f, 0.5f * config.velocity_limit_turns_s}));
    settings.cogging_speed_turns_s = v_end;
    settings.cogging_start_speed_turns_s = v_start;
    settings.cogging_ramp_s = std::max(0.5f, settings.settle_s);
    settings.cogging_coarse_s =
        std::clamp(1.5f / (0.5f * (v_start + v_end)), 2.0f, 12.0f);
    settings.cogging_fine_s = std::clamp(2.0f / v_end, 2.0f, 30.0f);
    settings.cogging_min_turns = 1.0f;
    settings.timeout_s =
        2.0f * (settings.cogging_ramp_s + settings.settle_s +
                settings.cogging_coarse_s + settings.cogging_fine_s) +
        15.0f;
  } else if (refine) {
    // 机械反电势系数 Ke(turns) = (2π × 2/3) × Kt，限制起跳速度不超过母线余量的
    // 40%。
    const float ke_turns =
        (kTwoPi * (2.0f / 3.0f)) * config.torque_constant_nm_per_a;
    const float v_bus_cap =
        ke_turns > 1e-4f ? (0.4f * available_v / ke_turns) : 12.0f;
    settings.pll_filter_hz = config.pll_filter_hz;
    settings.refine_direction = static_cast<std::int8_t>(config.direction);
    settings.refine_speed_turns_s =
        std::min({12.0f, 0.5f * config.velocity_limit_turns_s, v_bus_cap});
    settings.refine_ramp_s = 0.35f;
    settings.refine_hold_s = 0.25f;
    settings.refine_max_coast_s = 3.0f;
    settings.refine_repeats = 4;
    settings.timeout_s = 2.0f * static_cast<float>(settings.refine_repeats) *
                             (settings.refine_ramp_s + settings.refine_hold_s +
                              settings.refine_max_coast_s + 0.8f) +
                         10.0f;
  } else if (kind == CalibrationKind::kEncoderCorrection) {
    // 已知相电阻时抬高高刚度档电压至安全限流的 70%，低刚度档取其一半用于
    // 1/I -> 0 零力矩外推，消除磁阻力矩与偏载引起的低阶弹性偏转。
    if (config.phase_resistance_ohm > 0.0f &&
        config.calibration_voltage_v <= available_v) {
      const float target_v =
          0.70f * current_limit * config.phase_resistance_ohm;
      settings.voltage_v = std::max(config.calibration_voltage_v,
                                    std::min(0.90f * available_v, target_v));
    }
    settings.sweep_low_voltage_v = 0.50f * settings.voltage_v;
    settings.timeout_s =
        8.0f / std::max(0.01f, config.calibration_speed_turns_s) +
        12.0f * settings.settle_s + 15.0f;
  } else {
    // 扫转按 2 圈电气/机械行程加建立与换向余量估算总时限。
    settings.timeout_s =
        4.0f / std::max(0.01f, config.calibration_speed_turns_s) +
        8.0f * settings.settle_s + 10.0f;
  }
}

}  // namespace

PHASECHORD_COLD_CTRL
const char* AxisController::CalibrationFastBlocker(
    CalibrationKind kind, const G431_Snapshot& sample) const {
  if (kind == CalibrationKind::kNone) {
    return "unknown_action";
  }
  const bool cogging = kind == CalibrationKind::kCogging;
  const bool refine = kind == CalibrationKind::kEncoderRefine;
  const bool servo_cal = UsesServoCalibration(kind);
  if (const char* blocker = DriveBlocker(sample, servo_cal, servo_cal)) {
    return blocker;
  }
  if (servo_cal) {
    if (const char* blocker = CascadePositionBlocker()) {
      return blocker;
    }
  }
  if (SoftTravelEnabled()) {
    return "soft_travel";
  }
  if (cogging &&
      (!(config_.calibration_speed_turns_s > 0.0f) ||
       config_.calibration_speed_turns_s >= config_.velocity_limit_turns_s)) {
    return "calibration_speed";
  }
  if (refine && !(config_.pll_filter_hz > 0.0f)) {
    return "pll_filter_hz";
  }
  return nullptr;
}

PHASECHORD_COLD_CTRL
const char* AxisController::PrepareCalibration(
    CalibrationKind kind, float pwm_dt, CalibrationSettings& settings) const {
  if (kind == CalibrationKind::kNone) {
    return "unknown_action";
  }
  const bool refine = kind == CalibrationKind::kEncoderRefine;
  // 对称占空比上下限内可合成的 alpha-beta 电压幅值上限。
  const float available =
      (1.0f - 2.0f * config_.min_duty) * kInvSqrt3 * config_.bus_voltage_v;
  if (!refine && config_.calibration_voltage_v > available) {
    return "calibration_voltage_headroom";
  }
  BuildCalibrationSettings(config_, pwm_dt, kind, available, settings);
  if (!refine && settings.voltage_v > available) {
    return "calibration_voltage_headroom";
  }
  return Calibration::SettingsBlocker(kind, settings);
}

PHASECHORD_COLD_CTRL
const char* AxisController::CalibrationBlocker(
    CalibrationKind kind, const G431_Snapshot& sample,
    CalibrationSettings& settings) const {
  if (const char* blocker = CalibrationFastBlocker(kind, sample)) {
    return blocker;
  }
  return PrepareCalibration(kind, sample.pwm_dt, settings);
}

bool AxisController::StartCalibration(CalibrationKind kind,
                                      const G431_Snapshot& sample,
                                      const CalibrationSettings* prepared,
                                      const char** blocker) {
  CalibrationSettings local_settings;
  const CalibrationSettings* active = prepared;
  const char* reason = active != nullptr
                           ? CalibrationFastBlocker(kind, sample)
                           : CalibrationBlocker(kind, sample, local_settings);
  if (reason) {
    if (blocker) {
      *blocker = reason;
    }
    return false;
  }
  if (active == nullptr) {
    active = &local_settings;
  }
  const std::int16_t* init_ptr = (kind == CalibrationKind::kEncoderRefine &&
                                  config_.encoder_correction_enabled != 0)
                                     ? config_.encoder_correction
                                     : nullptr;
  const float init_scale =
      init_ptr != nullptr ? config_.encoder_correction_scale_turns : 0.0f;
  if (!calibration_.Start(kind, *active, init_ptr, init_scale, true)) {
    return false;
  }
  ResetDrive();
  status_.calibration_progress = 0.0f;
  status_.calibration_failure = CalibrationFailure::kNone;
  calibration_pending_ = false;
  // kEncoderRefine 在 kBegin/kClear 关桥分拍展开基准表，启动时即保持关桥。
  calibration_output_off_ = (kind == CalibrationKind::kEncoderRefine);
  status_.state = AxisState::kCalibration;
  if (UsesServoCalibration(kind)) {
    // 复用预构造伺服模板，避免在轴锁内重算带宽增益；保留外环积分并按标定限流、禁用摩擦与惯量前馈。
    RestoreStartupServo();
    servo_.ConfigureForCoggingCalibration(active->cogging_current_limit_a);
    servo_config_dirty_ = true;
    servo_.SetMode(ServoMode::kPosition);
    direct_velocity_ = config_.outer_loop_mode == AxisConfig::kOuterLoopCascade;
    target_ = MeasuredPosition();
  }
  return true;
}

PHASECHORD_COLD_FLASH PHASECHORD_COLD_CTRL void
AxisController::UpdateCalibrationProgress() {
  status_.calibration_progress = calibration_.progress();
}

bool AxisController::ConsumeCalibration(AxisConfig& config) {
  if (!calibration_pending_ || !idle()) {
    return false;
  }
  const auto* result = calibration_.result();
  if (!result) {
    return false;
  }
  switch (calibration_.kind()) {
    case CalibrationKind::kResistance:
      config.phase_resistance_ohm = result->phase_resistance_ohm;
      break;
    case CalibrationKind::kInductance:
      config.phase_inductance_h = result->phase_inductance_h;
      break;
    case CalibrationKind::kCommutation:
      // 换相标定重建相位基准，停用旧编码器表和齿槽表，等待重新标定。
      config.direction = result->direction;
      config.electrical_offset_rad = result->electrical_offset_rad;
      config.commutation_calibrated = 1;
      config.encoder_correction_enabled = 0;
      config.cogging_enabled = 0;
      break;
    case CalibrationKind::kEncoderCorrection:
      // 编码器表同时刷新方向与换相偏置，并关闭齿槽表等待重新标定。
      std::copy(result->encoder_table.begin(), result->encoder_table.end(),
                config.encoder_correction);
      config.encoder_correction_scale_turns = result->encoder_scale_turns;
      config.direction = result->direction;
      config.electrical_offset_rad = result->electrical_offset_rad;
      config.commutation_calibrated = 1;
      config.encoder_correction_enabled = 1;
      config.cogging_enabled = 0;
      break;
    case CalibrationKind::kEncoderRefine:
      // 高阶滑行精修仅更新校正表并停用旧齿槽表，保留原有方向与换相偏置。
      std::copy(result->encoder_table.begin(), result->encoder_table.end(),
                config.encoder_correction);
      config.encoder_correction_scale_turns = result->encoder_scale_turns;
      config.encoder_correction_enabled = 1;
      config.cogging_enabled = 0;
      break;
    case CalibrationKind::kCogging:
      std::copy(result->cogging_table.begin(), result->cogging_table.end(),
                config.cogging);
      config.cogging_scale_a = result->cogging_scale_a;
      config.cogging_enabled = 1;
      break;
    default:
      return false;
  }
  calibration_pending_ = false;
  return true;
}

}  // namespace phasechord
