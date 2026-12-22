/** @file calibration.cpp
 *  @brief 执行相电阻、电感、换相、编码器基础校正与通用表归约量化。
 */

#include <algorithm>
#include <cmath>

#include "motor/calibration_internal.hpp"

namespace phasechord {
namespace {

using calibration_detail::kCountsPerTurn;
using calibration_detail::kEncoderBins;
using calibration_detail::kTwoPi;
using calibration_detail::WrapIndex;

constexpr std::uint32_t kElectricalMotionLimitCounts = 4;
// 正反向各扫 1.125 个机械圈。每次起步先走 1/16 圈，尾端留余量以采齐一圈节点。
constexpr float kLeadTurns = 1.0f / 16.0f;
constexpr float kSweepTurns = 1.0f + 2.0f * kLeadTurns;

bool Positive(float value) { return std::isfinite(value) && value > 0.0f; }

}  // namespace

PHASECHORD_COLD_CAL
const char* Calibration::SettingsBlocker(CalibrationKind kind, const CalibrationSettings& settings) {
  if (!Positive(settings.max_current_a)) { return "calibration_current"; }
  if (!Positive(settings.settle_s)) { return "calibration_settle"; }
  if (!Positive(settings.timeout_s)) { return "calibration_timing"; }
  switch (kind) {
    case CalibrationKind::kResistance:
    case CalibrationKind::kInductance:
      if (!Positive(settings.voltage_v)) { return "calibration_voltage"; }
      if (!Positive(settings.min_current_a) || settings.min_current_a >= settings.max_current_a) {
        return "calibration_current";
      }
      if (!Positive(settings.average_s) ||
          settings.electrical_motion_window_samples == 0 ||
          settings.electrical_motion_window_samples >
              kMaxElectricalMotionWindowSamples) {
        return "calibration_timing";
      }
      if (kind == CalibrationKind::kResistance) {
        if (settings.resistance_max_beta_ratio != 0.0f && !Positive(settings.resistance_max_beta_ratio)) {
          return "calibration_resistance_beta_ratio";
        }
        // 两档目标相隔半个高档目标，须给最小 ΔI 留出搜寻容差。
        if (settings.resistance_target_a != 0.0f &&
            !(settings.resistance_target_a > 2.0f * settings.min_current_a &&
              settings.resistance_target_a < settings.max_current_a)) {
          return "calibration_resistance_target";
        }
      } else {
        if (!Positive(settings.phase_resistance_ohm)) { return "phase_resistance"; }
        // 测量窗口至少覆盖一个完整的高低电平周期，拟合才包含电流的升与降。
        if (!Positive(settings.pulse_s) || settings.average_s < 2.0f * settings.pulse_s) {
          return "calibration_timing";
        }
      }
      return nullptr;
    case CalibrationKind::kCommutation:
    case CalibrationKind::kEncoderCorrection:
      if (settings.pole_pairs == 0) { return "pole_pairs"; }
      if (!Positive(settings.voltage_v)) { return "calibration_voltage"; }
      if (kind == CalibrationKind::kEncoderCorrection &&
          settings.sweep_low_voltage_v != 0.0f &&
          (!Positive(settings.sweep_low_voltage_v) ||
           !(settings.sweep_low_voltage_v < settings.voltage_v))) {
        return "calibration_voltage";
      }
      return Positive(settings.sweep_electrical_turns_s) ? nullptr : "calibration_speed";
    case CalibrationKind::kEncoderRefine:
      if (!Positive(settings.cogging_current_limit_a) ||
          settings.cogging_current_limit_a > settings.max_current_a) {
        return "calibration_current";
      }
      if (!Positive(settings.pll_filter_hz)) {
        return "pll_filter_hz";
      }
      if (settings.refine_direction != 1 && settings.refine_direction != -1) {
        return "calibration_direction";
      }
      if (!std::isfinite(settings.refine_speed_turns_s) ||
          settings.refine_speed_turns_s < 4.0f) {
        return "calibration_speed";
      }
      return Positive(settings.refine_ramp_s) &&
                     Positive(settings.refine_hold_s) &&
                     Positive(settings.refine_max_coast_s) &&
                     settings.refine_repeats >= 2
                 ? nullptr
                 : "calibration_timing";
    case CalibrationKind::kCogging:
      if (!Positive(settings.cogging_current_limit_a) ||
          settings.cogging_current_limit_a > settings.max_current_a) {
        return "calibration_current";
      }
      if (!Positive(settings.cogging_speed_turns_s) ||
          !Positive(settings.cogging_start_speed_turns_s) ||
          settings.cogging_start_speed_turns_s <
              settings.cogging_speed_turns_s) {
        return "calibration_speed";
      }
      return Positive(settings.cogging_ramp_s) &&
                     std::isfinite(settings.cogging_coarse_s) &&
                     settings.cogging_coarse_s >= 0.0f &&
                     Positive(settings.cogging_fine_s) &&
                     Positive(settings.cogging_min_turns)
                 ? nullptr
                 : "calibration_timing";
    default:
      return "unknown_action";
  }
}


namespace {
// 按极对数自适应选取编码器校正保留阶数：至少覆盖 H1–H2（偏心与倾斜），
// 极对数充足时扩展至 H1–H4（吸收逆映射交叉项）并严格低于 pole_pairs - 1。
unsigned EncoderHarmonicOrder(std::uint16_t pole_pairs) {
  return pole_pairs <= 4 ? 2U : std::min<unsigned>(4U, pole_pairs - 2U);
}

bool EvalHarmonicCosSin(SinCosFunction sincos, unsigned point, unsigned order,
                        float (&cos_out)[4], float (&sin_out)[4]) {
  const auto phase =
      sincos(kTwoPi * (static_cast<float>(point) / kEncoderBins));
  if (!std::isfinite(phase.sin_theta) || !std::isfinite(phase.cos_theta)) {
    return false;
  }
  const float c1 = phase.cos_theta;
  const float s1 = phase.sin_theta;
  cos_out[0] = c1;
  sin_out[0] = s1;
  for (unsigned k = 1; k < order; ++k) {
    cos_out[k] = cos_out[k - 1U] * c1 - sin_out[k - 1U] * s1;
    sin_out[k] = sin_out[k - 1U] * c1 + cos_out[k - 1U] * s1;
  }
  return true;
}

}  // namespace

float CoggingCurrent(const CoggingTable& table, float scale_a, float fractional_turns) {
  if (scale_a == 0.0f) {
    return 0.0f;
  }
  return CoggingCurrentFromCounts(table, scale_a / 32767.0f, fractional_turns);
}

PHASECHORD_COLD_CAL
bool Calibration::Start(CalibrationKind kind,
                        const CalibrationSettings& settings,
                        const std::int16_t* initial_encoder_table,
                        float initial_encoder_scale_turns,
                        bool settings_validated) {
  if (state_ == CalibrationState::kRunning) {
    return false;
  }
  kind_ = kind;
  if (!settings_validated && SettingsBlocker(kind, settings)) {
    // 记录类型和失败原因，允许配置修正后直接重新 Start。
    stage_ = Stage::kBegin;
    Fail(CalibrationFailure::kSettings);
    return false;
  }
  settings_ = settings;
  // 表项在完成前逐拍覆盖，避免在控制锁内整块清零而阻塞采样。
  result_.phase_resistance_ohm = 0.0f;
  result_.phase_inductance_h = 0.0f;
  result_.direction = 0;
  result_.electrical_offset_rad = 0.0f;
  result_.encoder_scale_turns = 0.0f;
  result_.cogging_scale_a = 0.0f;
  if (kind == CalibrationKind::kResistance) { resistance_diagnostics_ = {}; }
  motion_diagnostics_ = {};
  if (kind == CalibrationKind::kResistance ||
      kind == CalibrationKind::kInductance) {
    motion_diagnostics_.position_limit_counts = kElectricalMotionLimitCounts;
    motion_next_ = 0;
    motion_sum_ = 0;
  }
  state_ = CalibrationState::kRunning;
  failure_ = CalibrationFailure::kNone;
  elapsed_s_ = 0.0f;
  elapsed_roundoff_s_ = 0.0f;
  point_ = 0;
  captured_ = 0;
  high_voltage_ = false;
  direction_ = 0;
  table_mean_ = 0.0f;
  table_scale_ = 0.0f;
  if (kind == CalibrationKind::kEncoderCorrection) {
    encoder_harmonic_cos_.fill(0.0f);
    encoder_harmonic_sin_.fill(0.0f);
    encoder_sweep_scratch_.current_sum_a_s = 0.0f;
    encoder_sweep_scratch_.current_time_s = 0.0f;
  }
  refine_initial_table_ = nullptr;
  refine_initial_scale_turns_ = 0.0f;
  refine_dt_total_s_ = 0.0f;
  refine_t_acc_s_ = 0.0f;
  refine_t_roundoff_s_ = 0.0f;
  refine_prev_cross_t_ = -1.0f;
  refine_unwrapped_raw_ = 0;
  refine_next_edge_ = 0;
  refine_prev_dir_raw_ = 0;
  refine_dt_start_bin_ = 0;
  refine_dt_count_ = 0;
  refine_rep_ = 0;
  refine_valid_reps_[0] = 0;
  refine_valid_reps_[1] = 0;
  refine_substage_ = 0;
  refine_reverse_ = false;
  refine_raw_init_ = false;
  refine_coast_done_ = false;
  encoder_second_pass_ = false;
  if (kind == CalibrationKind::kEncoderRefine) {
    // 累加器清零推迟到关桥后的 kClear 分拍完成，避免控制锁超期。
    // 基准表指针保留至 kRefineApply 结束（或 Fail/Cancel）。
    if (initial_encoder_table != nullptr &&
        Positive(initial_encoder_scale_turns)) {
      refine_initial_table_ = initial_encoder_table;
      refine_initial_scale_turns_ = initial_encoder_scale_turns;
    }
  }
  cogging_reverse_ = false;
  cogging_velocity_ref_ = 0.0f;
  cogging_forward_scale_ = 0.0f;
  cogging_target_frac_ = 0.0f;
  cogging_target_roundoff_ = 0.0f;
  cogging_travel_origin_whole_ = 0;
  cogging_travel_origin_frac_ = 0.0f;
  cogging_last_frac_ = 0.0f;
  cogging_last_frac_valid_ = false;
  cogging_fine_turns_ = 0.0f;
  ChangeStage(Stage::kBegin);
  return true;
}

void Calibration::ChangeStage(Stage stage) {
  // 同一阶段也可重进，例如齿槽保持偏离容差后须重新完成整段等待与采样。
  stage_ = stage;
  stage_s_ = 0.0f;
  measurement_s_ = 0.0f;
  sum_ = 0.0f;
  sum_square_ = 0.0f;
  other_sum_ = 0.0f;
  sum_beta_ = 0.0f;
}

CalibrationAction Calibration::Fail(CalibrationFailure failure) {
  refine_initial_table_ = nullptr;
  failure_ = failure;
  state_ = CalibrationState::kFailed;
  return {};
}

void Calibration::Cancel() {
  refine_initial_table_ = nullptr;
  if (state_ == CalibrationState::kRunning) {
    Fail(CalibrationFailure::kCancelled);
  }
}

PHASECHORD_COLD_CAL
CalibrationAction Calibration::Step(const CalibrationInput& input,
                                    SinCosFunction sincos) {
  if (state_ != CalibrationState::kRunning) {
    return {};
  }
  // 所有阶段共用样本校验、总时限和过流检查；关输出后处理表项时也不跳过。
  if (!Positive(input.dt_s) || !input.current_valid || !input.encoder_valid ||
      input.encoder_raw >= kCountsPerTurn || !input.position.valid ||
      !(input.position.fractional_turns >= 0.0f && input.position.fractional_turns < 1.0f) ||
      !std::isfinite(input.position.velocity_turns_s) ||
      !std::isfinite(input.phase_a_a) || !std::isfinite(input.phase_b_a)) {
    return Fail(CalibrationFailure::kInvalidSample);
  }

  // 逐拍扣除上次加法的舍入误差，使长时齿槽标定仍按快环 dt 推进总时限。
  const float adjusted_dt = input.dt_s - elapsed_roundoff_s_;
  const float next_elapsed = elapsed_s_ + adjusted_dt;
  elapsed_roundoff_s_ = (next_elapsed - elapsed_s_) - adjusted_dt;
  elapsed_s_ = next_elapsed;
  if (elapsed_s_ >= settings_.timeout_s) {
    return Fail(CalibrationFailure::kTimeout);
  }

  // β 由三相电流之和为零的约束重构，Ia²+Iβ² 即 αβ 电流矢量幅值的平方。
  const float beta = (input.phase_a_a + 2.0f * input.phase_b_a) * 0.57735026919f;
  const float current_squared = input.phase_a_a * input.phase_a_a + beta * beta;
  if (current_squared > settings_.max_current_a * settings_.max_current_a) {
    return Fail(CalibrationFailure::kOvercurrent);
  }
  if (stage_ == Stage::kCombine || stage_ == Stage::kHarmonicProject ||
      stage_ == Stage::kHarmonicReconstruct || stage_ == Stage::kRefineApply ||
      stage_ == Stage::kReduce || stage_ == Stage::kQuantize) {
    return StepTable(sincos);
  }
  switch (kind_) {
    case CalibrationKind::kResistance:
    case CalibrationKind::kInductance:
      if (!ObserveElectricalMotion(input)) {
        return Fail(CalibrationFailure::kMotion);
      }
      // 差模激励前先用中性 PWM 采满基准窗口，后续驻留和换档沿用同一位置范围。
      if (motion_diagnostics_.samples <
          settings_.electrical_motion_window_samples) {
        return Voltage(0.0f);
      }
      return kind_ == CalibrationKind::kResistance ? StepResistance(input, beta)
                                                   : StepInductance(input);
    case CalibrationKind::kCommutation:
    case CalibrationKind::kEncoderCorrection:
      return StepEncoder(input, current_squared, sincos);
    case CalibrationKind::kEncoderRefine:
      return StepEncoderRefine(input);
    case CalibrationKind::kCogging: return StepCogging(input);
    default: return {};
  }
}

CalibrationAction Calibration::Voltage(float alpha_v, float beta_v) const {
  return {CalibrationDrive::kVoltage, alpha_v, beta_v};
}

PHASECHORD_COLD_CAL
bool Calibration::ObserveElectricalMotion(const CalibrationInput& input) {
  auto& motion = motion_diagnostics_;
  if (motion.samples == 0) {
    motion.first_raw = input.encoder_raw;
  } else {
    // 驻留和采集都逐拍展开，以免跨零或换档时丢失滑移量。
    const int delta = input.encoder_raw - motion.last_raw;
    motion.delta_counts +=
        WrapIndex(delta + kCountsPerTurn / 2, kCountsPerTurn) -
        kCountsPerTurn / 2;
    motion.min_delta_counts =
        std::min(motion.min_delta_counts, motion.delta_counts);
    motion.max_delta_counts =
        std::max(motion.max_delta_counts, motion.delta_counts);
  }
  ++motion.samples;
  motion.last_raw = input.encoder_raw;
  motion.last_velocity_turns_s = input.position.velocity_turns_s;
  const float speed = std::abs(motion.last_velocity_turns_s);
  motion.peak_abs_velocity_turns_s =
      std::max(motion.peak_abs_velocity_turns_s, speed);

  const auto window = settings_.electrical_motion_window_samples;
  if (motion.samples > window) {
    motion_sum_ -= motion_window_[motion_next_];
  }
  motion_window_[motion_next_] = motion.delta_counts;
  motion_sum_ += motion.delta_counts;
  if (++motion_next_ == window) {
    motion_next_ = 0;
  }
  if (motion.samples == window) {
    motion_min_sum_ = motion_max_sum_ = motion_sum_;
  } else if (motion.samples > window &&
             (motion_sum_ < motion_min_sum_ || motion_sum_ > motion_max_sum_)) {
    motion_min_sum_ = std::min(motion_min_sum_, motion_sum_);
    motion_max_sum_ = std::max(motion_max_sum_, motion_sum_);
    // 用窗口内计数和保留不足一码的均值精度，比较范围时才还原为码。
    motion.position_span_counts =
        static_cast<std::uint32_t>(motion_max_sum_ - motion_min_sum_) / window;
  }
  return motion.position_span_counts < motion.position_limit_counts;
}

PHASECHORD_COLD_CAL
CalibrationAction Calibration::StepResistance(const CalibrationInput& input, float beta_a) {
  const bool adaptive = settings_.resistance_target_a > 0.0f;
  const float low_voltage = 0.5f * settings_.voltage_v;
  if (stage_ == Stage::kBegin) {
    // 自适应目标按单拍/建立时间的比例起步，避免低阻绕组一上来就撞电流上限；非自适应固定用半幅档。
    resistance_voltage_v_ = adaptive
        ? settings_.voltage_v * std::min(input.dt_s / settings_.settle_s, 1.0f)
        : low_voltage;
    resistance_lower_voltage_v_ = 0.0f;
    resistance_upper_voltage_v_ = 0.0f;
    ChangeStage(Stage::kSettle);
    return Voltage(resistance_voltage_v_);
  }
  if (stage_ == Stage::kSettle) {
    stage_s_ += input.dt_s;
    if (stage_s_ >= settings_.settle_s) {
      ChangeStage(Stage::kMeasure);
    }
    return Voltage(resistance_voltage_v_);
  }
  if (!input.applied_voltage_valid || !std::isfinite(input.applied_alpha_v)) {
    return Fail(CalibrationFailure::kInvalidSample);
  }
  // 电流与已生效电压都按区间时长加权，跨越 PWM 更新点的窗口也能正确配对。
  sum_ += input.phase_a_a * input.dt_s;
  sum_beta_ += beta_a * input.dt_s;
  other_sum_ += input.applied_alpha_v * input.dt_s;
  measurement_s_ += input.dt_s;
  if (measurement_s_ < settings_.average_s) {
    return Voltage(resistance_voltage_v_);
  }

  const float mean_current = sum_ / measurement_s_;
  const float mean_beta = sum_beta_ / measurement_s_;
  const float mean_voltage = other_sum_ / measurement_s_;
  // 每个完整窗口都记入对应档位；门限禁用或稍后失败时仍可用 cal status 回读。
  auto& point = high_voltage_ ? resistance_diagnostics_.high : resistance_diagnostics_.low;
  point = {mean_current, mean_beta, mean_voltage, true};
  if (adaptive) {
    const float target = settings_.resistance_target_a;
    const float point_target = high_voltage_ ? target : 0.5f * target;
    // 容差给最小 ΔI 和最大允许电流都留出余量。
    const float tolerance = 0.5f * std::min({settings_.min_current_a,
      0.5f * target - settings_.min_current_a, settings_.max_current_a - target});
    if (std::abs(mean_current - point_target) > tolerance) {
      // 低于目标抬高下界，高于目标压低上界，为二分维护包围区间。
      if (mean_current < point_target) {
        resistance_lower_voltage_v_ = resistance_voltage_v_;
      } else {
        resistance_upper_voltage_v_ = resistance_voltage_v_;
      }
      // 按电流比例逼近目标且最多升到配置上限；已有包围区间时改为二分。
      const float rise = point_target / std::max(mean_current, 0.5f * point_target);
      const float next_voltage = resistance_upper_voltage_v_ > 0.0f
          ? 0.5f * (resistance_lower_voltage_v_ + resistance_upper_voltage_v_)
          : std::min(rise * resistance_voltage_v_, settings_.voltage_v);
      // 电压已到上限或已无法再变，继续迭代也不会改善。
      if (next_voltage == resistance_voltage_v_) {
        return Fail(CalibrationFailure::kInsufficientResponse);
      }
      resistance_voltage_v_ = next_voltage;
      ChangeStage(Stage::kSettle);
      return Voltage(resistance_voltage_v_);
    }
  }
  // 用稳态 β/α 比值检查相序和增益；启用检查后，平均 Iα 为零也判为响应不足。
  if (settings_.resistance_max_beta_ratio > 0.0f &&
      (mean_current == 0.0f || std::abs(mean_beta) >
                              settings_.resistance_max_beta_ratio * std::abs(mean_current))) {
    return Fail(CalibrationFailure::kInsufficientResponse);
  }
  if (!high_voltage_) {
    // 第一档的实测均值作为差分基准；非自适应切到全幅，自适应从当前点重置包围区间。
    first_current_a_ = mean_current;
    first_voltage_v_ = mean_voltage;
    high_voltage_ = true;
    if (adaptive) {
      resistance_lower_voltage_v_ = resistance_voltage_v_;
      resistance_upper_voltage_v_ = 0.0f;
    } else {
      resistance_voltage_v_ = settings_.voltage_v;
    }
    ChangeStage(Stage::kSettle);
    return Voltage(resistance_voltage_v_);
  }
  // 两档差分消去恒定电压/电流偏差，要求 ΔI 可分辨且所得电阻为正。
  const float delta_current = mean_current - first_current_a_;
  if (delta_current < settings_.min_current_a) {
    return Fail(CalibrationFailure::kInsufficientResponse);
  }
  const float resistance = (mean_voltage - first_voltage_v_) / delta_current;
  if (!Positive(resistance)) {
    return Fail(CalibrationFailure::kInsufficientResponse);
  }
  result_.phase_resistance_ohm = resistance;
  state_ = CalibrationState::kComplete;
  return {};
}

PHASECHORD_COLD_CAL
CalibrationAction Calibration::StepInductance(const CalibrationInput& input) {
  const float low_voltage = 0.5f * settings_.voltage_v;
  if (stage_ == Stage::kBegin) {
    // 先用半幅电压建立电流，再进入全幅/半幅交替。
    ChangeStage(Stage::kSettle);
    return Voltage(low_voltage);
  }
  if (stage_ == Stage::kSettle) {
    stage_s_ += input.dt_s;
    if (stage_s_ >= settings_.settle_s) {
      // 以建立窗口末尾的电流作为第一次差分端点，随后切到全幅。
      previous_current_a_ = minimum_current_a_ = maximum_current_a_ = input.phase_a_a;
      high_voltage_ = true;
      ChangeStage(Stage::kMeasure);
    }
    return Voltage(high_voltage_ ? settings_.voltage_v : low_voltage);
  }
  // 每拍至多推进一次电平切换；区间跨越 PWM 生效点时，仍用调用方提供的加权 Vα。
  if (!input.applied_voltage_valid || !std::isfinite(input.applied_alpha_v) || input.dt_s > settings_.pulse_s) {
    return Fail(CalibrationFailure::kInvalidSample);
  }

  // 按采样间隔加权积分，拟合 V−R·I = L·dI/dt；电流取区间端点的梯形均值。
  const float current_delta = input.phase_a_a - previous_current_a_;
  const float mean_current = 0.5f * (input.phase_a_a + previous_current_a_);
  sum_ += (input.applied_alpha_v - settings_.phase_resistance_ohm * mean_current) * current_delta;
  sum_square_ += current_delta * current_delta / input.dt_s;
  previous_current_a_ = input.phase_a_a;
  minimum_current_a_ = std::min(minimum_current_a_, input.phase_a_a);
  maximum_current_a_ = std::max(maximum_current_a_, input.phase_a_a);
  measurement_s_ += input.dt_s;
  if (measurement_s_ >= settings_.average_s) {
    // 电流摆幅不足以压过采样噪声时，拟合结果不可信。
    if (maximum_current_a_ - minimum_current_a_ < settings_.min_current_a) {
      return Fail(CalibrationFailure::kInsufficientResponse);
    }
    const float inductance = sum_ / sum_square_;
    if (!Positive(inductance)) {
      return Fail(CalibrationFailure::kInsufficientResponse);
    }
    result_.phase_inductance_h = inductance;
    state_ = CalibrationState::kComplete;
    return {};
  }
  // 激励只在同极性的半幅与全幅电压间切换。
  stage_s_ += input.dt_s;
  if (stage_s_ >= settings_.pulse_s) {
    stage_s_ -= settings_.pulse_s;
    high_voltage_ = !high_voltage_;
  }
  return Voltage(high_voltage_ ? settings_.voltage_v : low_voltage);
}

float Calibration::ActiveSweepVoltage() const {
  return (kind_ == CalibrationKind::kEncoderCorrection &&
          encoder_second_pass_ && settings_.sweep_low_voltage_v > 0.0f)
             ? settings_.sweep_low_voltage_v
             : settings_.voltage_v;
}

CalibrationAction Calibration::FallbackToHighPass() {
  const auto& sc = encoder_sweep_scratch_;
  for (unsigned k = 0; k < kMaxEncoderHarmonics; ++k) {
    encoder_harmonic_cos_[k] = sc.high_cos[k];
    encoder_harmonic_sin_[k] = sc.high_sin[k];
  }
  table_mean_ = 0.0f;
  table_scale_ = 0.0f;
  point_ = 0;
  ChangeStage(Stage::kHarmonicReconstruct);
  return {};
}

[[gnu::always_inline]] inline CalibrationAction Calibration::SweepVoltage(
    SinCosFunction sincos) {
  // sweep_turns_ 是机械圈进度；乘极对数得到电气圈，取小数部分让电压矢量沿圆周连续旋转。
  const float electrical_turns = sweep_turns_ * settings_.pole_pairs;
  // 进度限于非负的 1.125 个机械圈，整数截断可直接取得整圈数。
  const float angle = kTwoPi * (electrical_turns -
                                static_cast<std::uint32_t>(electrical_turns));
  const auto phase = sincos(angle);
  if (!std::isfinite(phase.sin_theta) || !std::isfinite(phase.cos_theta)) {
    return Fail(CalibrationFailure::kInvalidSample);
  }
  const float voltage_v = ActiveSweepVoltage();
  return Voltage(voltage_v * phase.cos_theta, voltage_v * phase.sin_theta);
}

[[gnu::always_inline]] inline CalibrationAction Calibration::StepEncoder(
    const CalibrationInput& input, float current_squared,
    SinCosFunction sincos) {
  if (stage_ == Stage::kBegin) {
    // 以原始计数建立展开起点，之后只用增量累计，避免跨零跳变。
    sweep_turns_ = previous_sweep_turns_ = 0.0f;
    raw_turns_ = static_cast<float>(input.encoder_raw) / kCountsPerTurn;
    previous_raw_ = input.encoder_raw;
    ChangeStage(Stage::kSettle);
    return SweepVoltage(sincos);
  }
  int raw_delta = static_cast<int>(input.encoder_raw) - previous_raw_;
  // 恰好半圈无法判断转向，按失步处理；其余增量折回 ±半圈，实现单圈展开。
  if (std::abs(raw_delta) == kCountsPerTurn / 2) {
    return encoder_second_pass_ ? FallbackToHighPass()
                                : Fail(CalibrationFailure::kMotion);
  }
  if (raw_delta > kCountsPerTurn / 2) {
    raw_delta -= kCountsPerTurn;
  } else if (raw_delta < -kCountsPerTurn / 2) {
    raw_delta += kCountsPerTurn;
  }
  const float old_raw = raw_turns_;
  raw_turns_ += static_cast<float>(raw_delta) / kCountsPerTurn;
  previous_raw_ = input.encoder_raw;
  if (stage_ == Stage::kInterPassProject) {
    // 两趟之间保持低刚度电压锁定在零位，避免关桥后再开桥违反控制不变量。
    auto& sc = encoder_sweep_scratch_;
    const unsigned order = EncoderHarmonicOrder(settings_.pole_pairs);
    float cos_k[kMaxEncoderHarmonics];
    float sin_k[kMaxEncoderHarmonics];
    if (!EvalHarmonicCosSin(sincos, point_, order, cos_k, sin_k)) {
      return Fail(CalibrationFailure::kInvalidSample);
    }
    const float centered = table_[point_] - sc.high_mean;
    for (unsigned k = 0; k < order; ++k) {
      sc.high_cos[k] += centered * cos_k[k];
      sc.high_sin[k] += centered * sin_k[k];
    }
    if (++point_ == kEncoderBins) {
      constexpr float norm = 2.0f / static_cast<float>(kEncoderBins);
      for (unsigned k = 0; k < order; ++k) {
        sc.high_cos[k] *= norm;
        sc.high_sin[k] *= norm;
      }
      point_ = 0;
      captured_ = 0;
      capturing_encoder_ = false;
      table_mean_ = 0.0f;
      sc.current_sum_a_s = 0.0f;
      sc.current_time_s = 0.0f;
      sweep_turns_ = previous_sweep_turns_ = 0.0f;
      ChangeStage(Stage::kSettle);
    }
    return SweepVoltage(sincos);
  }
  if (stage_ == Stage::kSettle || stage_ == Stage::kReverseSettle) {
    // 等待跟随建立，期间不采集；结束后以当前原始位置作为本次扫转的起点。
    stage_s_ += input.dt_s;
    if (stage_s_ >= settings_.settle_s) {
      sweep_raw_start_turns_ = raw_turns_;
      captured_ = 0;
      capturing_encoder_ = false;
      ChangeStage(stage_ == Stage::kSettle ? Stage::kSweep : Stage::kReverseSweep);
    }
    return SweepVoltage(sincos);
  }

  // 反向扫转沿正向电压矢量轨迹返回；用距换向点的行程判断何时开始采集。
  const bool reverse = stage_ == Stage::kReverseSweep;
  const float travel = reverse ? kSweepTurns - sweep_turns_ : sweep_turns_;
  if (travel >= kLeadTurns && !capturing_encoder_) {
    const float raw_travel = raw_turns_ - sweep_raw_start_turns_;
    if (!reverse && !encoder_second_pass_) {
      // 首趟正向起步阶段由原始计数决定方向；反向和第二趟沿用已确定的方向。
      direction_ = raw_travel < 0.0f ? -1 : 1;
    }
    const float directed_travel = raw_travel * direction_ * (reverse ? -1.0f : 1.0f);
    // 先排除未起转或初始行程明显偏离的情况。
    if (directed_travel < 0.5f * travel || directed_travel > 1.5f * travel) {
      return encoder_second_pass_ ? FallbackToHighPass()
                                  : Fail(CalibrationFailure::kMotion);
    }
    // 记下当前网格之后的第一个节点；正向取 floor+1，反向取 ceil-1。
    const float grid = raw_turns_ * direction_ * kEncoderBins;
    next_encoder_grid_ = reverse ? static_cast<int>(std::ceil(grid)) - 1
                                 : static_cast<int>(std::floor(grid)) + 1;
    capturing_encoder_ = true;
  } else if (capturing_encoder_ && captured_ < kEncoderBins) {
    if (kind_ == CalibrationKind::kEncoderCorrection) {
      auto& sc = encoder_sweep_scratch_;
      sc.current_sum_a_s += std::sqrt(current_squared) * input.dt_s;
      sc.current_time_s += input.dt_s;
    }
    const float grid_turns = static_cast<float>(next_encoder_grid_) / kEncoderBins;
    const float now_directed = raw_turns_ * direction_;
    const float old_directed = old_raw * direction_;
    // 单拍位移达到一个完整分度时无法可靠插值，采集条件不满足。
    if (std::abs(now_directed - old_directed) >= 1.0f / kEncoderBins) {
      return encoder_second_pass_ ? FallbackToHighPass()
                                  : Fail(CalibrationFailure::kMotion);
    }
    if (reverse ? now_directed <= grid_turns : now_directed >= grid_turns) {
      // 在本拍内线性插值出编码器恰好经过节点时的磁场给定位置，残差即该处需要的角度修正。
      const float fraction = (grid_turns - old_directed) / (now_directed - old_directed);
      const float command_at_grid = previous_sweep_turns_ + fraction * (sweep_turns_ - previous_sweep_turns_);
      const float residual = command_at_grid - grid_turns;
      const auto index = WrapIndex(next_encoder_grid_, kEncoderBins);
      if (reverse) {
        // 正反向残差相差超过 1/4 电气圈说明开环跟随不可重复，结果不可用。
        if (std::abs(residual - table_[index]) * settings_.pole_pairs > 0.25f) {
          return encoder_second_pass_ ? FallbackToHighPass()
                                      : Fail(CalibrationFailure::kMotion);
        }
        table_[index] = 0.5f * (table_[index] + residual);
        table_mean_ += table_[index];
      } else {
        table_[index] = residual;
      }
      ++captured_;
      next_encoder_grid_ += reverse ? -1 : 1;
    }
  }

  if (travel >= kSweepTurns) {
    const float raw_travel = (raw_turns_ - sweep_raw_start_turns_) * direction_ * (reverse ? -1.0f : 1.0f);
    // 必须采满 256 个节点，且实际行程与给定行程相差不超过 1/4 电气圈。
    if (captured_ != kEncoderBins || std::abs(raw_travel - travel) * settings_.pole_pairs > 0.25f) {
      return encoder_second_pass_ ? FallbackToHighPass()
                                  : Fail(CalibrationFailure::kMotion);
    }
    if (reverse) {
      // 机械残差的整圈均值换算成电角偏置；周期校正表只保留去均值后的机械残差。
      table_mean_ /= kEncoderBins;
      if (!encoder_second_pass_) {
        result_.direction = direction_;
        const float offset_turns = table_mean_ * settings_.pole_pairs;
        result_.electrical_offset_rad =
            kTwoPi * (offset_turns - std::floor(offset_turns + 0.5f));
        if (kind_ == CalibrationKind::kCommutation) {
          state_ = CalibrationState::kComplete;
          return {};
        }
        auto& sc = encoder_sweep_scratch_;
        const float mean_current_a =
            sc.current_time_s > 0.0f ? sc.current_sum_a_s / sc.current_time_s
                                     : 0.0f;
        sc.high_mean = table_mean_;
        sc.high_current_a = mean_current_a;
        if (settings_.sweep_low_voltage_v > 0.0f &&
            settings_.sweep_low_voltage_v < settings_.voltage_v &&
            mean_current_a > 1e-3f) {
          for (unsigned k = 0; k < kMaxEncoderHarmonics; ++k) {
            sc.high_cos[k] = 0.0f;
            sc.high_sin[k] = 0.0f;
          }
          encoder_second_pass_ = true;
          point_ = 0;
          sweep_turns_ = previous_sweep_turns_ = 0.0f;
          ChangeStage(Stage::kInterPassProject);
          return SweepVoltage(sincos);
        }
        ChangeStage(Stage::kHarmonicProject);
        return {};
      }
      auto& sc = encoder_sweep_scratch_;
      sc.low_current_a = sc.current_time_s > 0.0f
                             ? sc.current_sum_a_s / sc.current_time_s
                             : 0.0f;
      if (!(sc.low_current_a > 1e-3f &&
            sc.high_current_a > 1.35f * sc.low_current_a)) {
        return FallbackToHighPass();
      }
      point_ = 0;
      ChangeStage(Stage::kHarmonicProject);
      return {};
    }
    ChangeStage(Stage::kReverseSettle);
    return SweepVoltage(sincos);
  }

  previous_sweep_turns_ = sweep_turns_;
  // 扫转按固定电气转速推进，换算成每拍机械圈数；两端限幅，不越出预留行程。
  const float step = input.dt_s * settings_.sweep_electrical_turns_s / settings_.pole_pairs;
  sweep_turns_ = reverse ? std::max(0.0f, sweep_turns_ - step)
                        : std::min(kSweepTurns, sweep_turns_ + step);
  return SweepVoltage(sincos);
}

PHASECHORD_COLD_CAL
CalibrationAction Calibration::StepTable(SinCosFunction sincos) {
  // 每拍只处理一个表项，256 项经
  // kCombine/kHarmonicProject/kHarmonicReconstruct/ kReduce/kQuantize
  // 分拍执行，期间轴保持关输出。
  const bool cogging = kind_ == CalibrationKind::kCogging;
  const int size = cogging ? kCoggingTableSize : kEncoderBins;
  if (stage_ == Stage::kCombine) {
    // 正反向同位置取均值抵消方向摩擦与环路相位滞后，同时累计整圈直流偏置。
    const float forward = static_cast<float>(result_.cogging_table[point_]) *
                          (cogging_forward_scale_ / 32767.0f);
    table_[point_] = 0.5f * (forward + table_[point_]);
    table_mean_ += table_[point_];
    ++point_;
    if (point_ >= size) {
      table_mean_ /= size;
      point_ = 0;
      ChangeStage(Stage::kReduce);
    }
    return {};
  }
  if (stage_ == Stage::kRefineApply) {
    return StepRefineApply(sincos);
  }
  if (stage_ == Stage::kHarmonicProject) {
    const unsigned order = EncoderHarmonicOrder(settings_.pole_pairs);
    float cos_k[kMaxEncoderHarmonics];
    float sin_k[kMaxEncoderHarmonics];
    if (!EvalHarmonicCosSin(sincos, point_, order, cos_k, sin_k)) {
      return Fail(CalibrationFailure::kInvalidSample);
    }
    const float centered = table_[point_] - table_mean_;
    for (unsigned k = 0; k < order; ++k) {
      encoder_harmonic_cos_[k] += centered * cos_k[k];
      encoder_harmonic_sin_[k] += centered * sin_k[k];
    }
    if (++point_ == size) {
      constexpr float norm = 2.0f / static_cast<float>(kEncoderBins);
      for (unsigned k = 0; k < order; ++k) {
        encoder_harmonic_cos_[k] *= norm;
        encoder_harmonic_sin_[k] *= norm;
      }
      if (encoder_second_pass_) {
        // 按实测电流比 1/I -> 0 外推，抵消两趟间温升导致的 R 漂移与弹性偏转。
        const auto& sc = encoder_sweep_scratch_;
        const float beta =
            sc.low_current_a / (sc.high_current_a - sc.low_current_a);
        for (unsigned k = 0; k < order; ++k) {
          encoder_harmonic_cos_[k] =
              sc.high_cos[k] +
              beta * (sc.high_cos[k] - encoder_harmonic_cos_[k]);
          encoder_harmonic_sin_[k] =
              sc.high_sin[k] +
              beta * (sc.high_sin[k] - encoder_harmonic_sin_[k]);
        }
        const float high_off_turns = sc.high_mean * settings_.pole_pairs;
        const float low_off_turns = table_mean_ * settings_.pole_pairs;
        float diff_off_turns = high_off_turns - low_off_turns;
        diff_off_turns -= std::floor(diff_off_turns + 0.5f);
        const float extrap_off_turns = high_off_turns + beta * diff_off_turns;
        result_.electrical_offset_rad =
            kTwoPi * (extrap_off_turns - std::floor(extrap_off_turns + 0.5f));
      }
      point_ = 0;
      // 重构表由纯交流谐波合成，精确均值为零；清零以免 kReduce/kQuantize
      // 重复扣均值。
      table_mean_ = 0.0f;
      ChangeStage(Stage::kHarmonicReconstruct);
    }
    return {};
  }
  if (stage_ == Stage::kHarmonicReconstruct) {
    const unsigned order = EncoderHarmonicOrder(settings_.pole_pairs);
    float cos_k[kMaxEncoderHarmonics];
    float sin_k[kMaxEncoderHarmonics];
    if (!EvalHarmonicCosSin(sincos, point_, order, cos_k, sin_k)) {
      return Fail(CalibrationFailure::kInvalidSample);
    }
    float smoothed = 0.0f;
    for (unsigned k = 0; k < order; ++k) {
      smoothed += encoder_harmonic_cos_[k] * cos_k[k] +
                  encoder_harmonic_sin_[k] * sin_k[k];
    }
    table_[point_] = smoothed;
    if (++point_ == size) {
      point_ = 0;
      ChangeStage(Stage::kReduce);
    }
    return {};
  }
  // 先减去整圈均值：编码器表去掉换相偏置，齿槽表去掉恒定负载，只保留随位置变化的分量。
  const float centered = table_[point_] - table_mean_;
  if (stage_ == Stage::kReduce) {
    // 以最大绝对值作为满幅，编码器表与齿槽表均映射到 ±32767。
    table_scale_ = std::max(table_scale_, std::abs(centered));
    if (++point_ == size) {
      point_ = 0;
      if (cogging) {
        result_.cogging_scale_a = table_scale_;
      } else {
        result_.encoder_scale_turns = table_scale_;
      }
      ChangeStage(Stage::kQuantize);
    }
  } else {
    const float normalized = table_scale_ > 0.0f ? centered / table_scale_ : 0.0f;
    if (cogging) {
      result_.cogging_table[point_] = static_cast<std::int16_t>(std::round(normalized * 32767.0f));
    } else {
      auto& table = result_.encoder_table;
      table[point_] =
          static_cast<std::int16_t>(std::round(normalized * 32767.0f));
      // 校正后单圈位置 = i/256 + scale·entry/32767，必须逐项递增（含跨零），
      // 否则修正表会颠倒位置顺序，说明标定残差已不可信。
      const float scale = table_scale_ / 32767.0f;
      if ((point_ > 0 && 1.0f / kEncoderBins + scale * (table[point_] - table[point_ - 1]) <= 0.0f) ||
          (point_ == size - 1 && 1.0f / kEncoderBins + scale * (table.front() - table.back()) <= 0.0f)) {
        return Fail(CalibrationFailure::kMotion);
      }
    }
    if (++point_ == size) {
      state_ = CalibrationState::kComplete;
    }
  }
  return {};
}

PHASECHORD_COLD_CAL
float Calibration::progress() const {
  if (state_ == CalibrationState::kComplete) {
    return 1.0f;
  }
  // 各阶段按固定权重拼接，仅用于界面显示；同一阶段内随扫转或表项推进。
  const bool cogging = kind_ == CalibrationKind::kCogging;
  const float point_fraction =
      static_cast<float>(point_) / (cogging ? kCoggingTableSize : kEncoderBins);
  if (cogging) {
    const float base = cogging_reverse_ ? 0.45f : 0.0f;
    const float ramp_total = settings_.cogging_ramp_s + settings_.settle_s;
    const bool has_coarse = settings_.cogging_coarse_s > 0.0f;
    switch (stage_) {
      case Stage::kBegin:
      case Stage::kClear:
        return 0.0f;
      case Stage::kRampUp:
        return base +
               0.03f * (ramp_total > 0.0f
                            ? std::clamp(stage_s_ / ramp_total, 0.0f, 1.0f)
                            : 1.0f);
      case Stage::kCoarse:
        return base + 0.03f +
               0.19f * std::clamp(stage_s_ / settings_.cogging_coarse_s, 0.0f,
                                  1.0f);
      case Stage::kFine: {
        const float start = has_coarse ? 0.22f : 0.03f;
        const float span = has_coarse ? 0.22f : 0.41f;
        return base + start +
               span *
                   std::clamp(stage_s_ / settings_.cogging_fine_s, 0.0f, 1.0f);
      }
      case Stage::kForwardScale:
        return 0.44f + 0.002f * point_fraction;
      case Stage::kForwardPack:
        return 0.442f + 0.003f * point_fraction;
      case Stage::kReverseSettle:
        return 0.445f +
               0.005f * std::clamp(stage_s_ / settings_.settle_s, 0.0f, 1.0f);
      case Stage::kCombine:
        return 0.89f + 0.01f * point_fraction;
      case Stage::kReduce:
        return 0.90f + 0.05f * point_fraction;
      case Stage::kQuantize:
        return 0.95f + 0.05f * point_fraction;
      default:
        return 0.0f;
    }
  }
  if (kind_ == CalibrationKind::kEncoderRefine) {
    const float total_reps = 2.0f * static_cast<float>(std::max<std::uint8_t>(
                                        1, settings_.refine_repeats));
    const float done_reps = static_cast<float>(
        (refine_reverse_ ? settings_.refine_repeats : 0U) + refine_rep_);
    const float rep_span = 0.90f / total_reps;
    switch (stage_) {
      case Stage::kBegin:
      case Stage::kClear:
        return 0.0f;
      case Stage::kRefineRamp:
        return done_reps * rep_span + 0.15f * rep_span;
      case Stage::kRefineHold:
        return done_reps * rep_span + 0.30f * rep_span;
      case Stage::kRefineCoast:
        return done_reps * rep_span + 0.70f * rep_span;
      case Stage::kRefineWaitStop:
        return done_reps * rep_span + 0.95f * rep_span;
      case Stage::kRefineApply:
        return 0.90f + 0.04f * point_fraction;
      case Stage::kReduce:
        return 0.94f + 0.02f * point_fraction;
      case Stage::kQuantize:
        return 0.96f + 0.04f * point_fraction;
      default:
        return 0.0f;
    }
  }
  const bool dual_encoder = kind_ == CalibrationKind::kEncoderCorrection &&
                            settings_.sweep_low_voltage_v > 0.0f;
  switch (stage_) {
    case Stage::kHarmonicProject:
      return 0.90f + 0.02f * point_fraction;
    case Stage::kHarmonicReconstruct:
      return 0.92f + 0.02f * point_fraction;
    case Stage::kReduce:
      return 0.94f + 0.02f * point_fraction;
    case Stage::kQuantize:
      return 0.96f + 0.04f * point_fraction;
    case Stage::kInterPassProject:
      return 0.44f + 0.01f * point_fraction;
    case Stage::kSweep:
      return dual_encoder ? (encoder_second_pass_ ? 0.45f : 0.0f) +
                                0.22f * (sweep_turns_ / kSweepTurns)
                          : 0.45f * (sweep_turns_ / kSweepTurns);
    case Stage::kReverseSettle:
      return dual_encoder ? (encoder_second_pass_ ? 0.67f : 0.22f) : 0.45f;
    case Stage::kReverseSweep:
      return dual_encoder ? (encoder_second_pass_ ? 0.67f : 0.22f) +
                                0.22f * (1.0f - sweep_turns_ / kSweepTurns)
                          : 0.45f + 0.45f * (1.0f - sweep_turns_ / kSweepTurns);
    case Stage::kMeasure:
      // R 有两个平台，各占测量阶段的一半；L 只有一段连续测量。
      return kind_ == CalibrationKind::kResistance
                 ? 0.5f * ((high_voltage_ ? 1.0f : 0.0f) + measurement_s_ / settings_.average_s)
                 : measurement_s_ / settings_.average_s;
    case Stage::kSettle:
      if (dual_encoder) {
        return encoder_second_pass_ ? 0.45f : 0.0f;
      }
      return kind_ == CalibrationKind::kResistance && high_voltage_ ? 0.5f
                                                                    : 0.0f;
    default: return 0.0f;
  }
}

}  // namespace phasechord
