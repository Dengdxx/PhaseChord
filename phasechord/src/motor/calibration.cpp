/** @file calibration.cpp
 *  @brief 执行相电阻、电感、换相、编码器校正和齿槽补偿标定。
 */

#include "calibration.hpp"

#include <algorithm>
#include <cmath>

namespace phasechord {
namespace {

constexpr int kEncoderBins = PositionEstimatorConfig::correction_size;
constexpr int kCountsPerTurn = PositionEstimatorConfig::counts_per_turn;
constexpr std::uint32_t kElectricalMotionLimitCounts = 4;
constexpr float kTwoPi = 6.28318530717958647692f;
// 正反向各扫 1.125 个机械圈。每次起步先走 1/16 圈，尾端留余量以采齐一圈节点。
constexpr float kLeadTurns = 1.0f / 16.0f;
constexpr float kSweepTurns = 1.0f + 2.0f * kLeadTurns;

bool Positive(float value) { return std::isfinite(value) && value > 0.0f; }

}  // namespace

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
      return Positive(settings.sweep_electrical_turns_s) ? nullptr : "calibration_speed";
    case CalibrationKind::kCogging:
      // 保持容差须小于半个分度，否则相邻节点的采集窗口会重叠。
      return Positive(settings.average_s) && Positive(settings.position_tolerance_turns) &&
             settings.position_tolerance_turns < 0.5f / kCoggingTableSize &&
             Positive(settings.velocity_tolerance_turns_s) ? nullptr : "calibration_timing";
    default:
      return "unknown_action";
  }
}

namespace {

// 反向扫转与跨零时网格号可能为负，归一到 [0, size)。
int WrapIndex(int grid, int size) {
  const int index = grid % size;
  return index < 0 ? index + size : index;
}

}  // namespace

float CoggingCurrent(const CoggingTable& table, float scale_a, float fractional_turns) {
  if (scale_a == 0.0f) {
    return 0.0f;
  }
  return CoggingCurrentFromCounts(table, scale_a / 32767.0f, fractional_turns);
}

bool Calibration::Start(CalibrationKind kind, const CalibrationSettings& settings) {
  if (state_ == CalibrationState::kRunning) {
    return false;
  }
  kind_ = kind;
  if (SettingsBlocker(kind, settings)) {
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
  failure_ = failure;
  state_ = CalibrationState::kFailed;
  return {};
}

void Calibration::Cancel() {
  if (state_ == CalibrationState::kRunning) {
    Fail(CalibrationFailure::kCancelled);
  }
}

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
  if (stage_ == Stage::kReduce || stage_ == Stage::kQuantize) {
    return StepTable();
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
      return StepEncoder(input, sincos);
    case CalibrationKind::kCogging: return StepCogging(input);
    default: return {};
  }
}

CalibrationAction Calibration::Voltage(float alpha_v, float beta_v) const {
  return {CalibrationDrive::kVoltage, alpha_v, beta_v};
}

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
  return Voltage(settings_.voltage_v * phase.cos_theta,
                 settings_.voltage_v * phase.sin_theta);
}

[[gnu::always_inline]] inline CalibrationAction Calibration::StepEncoder(
    const CalibrationInput& input, SinCosFunction sincos) {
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
    return Fail(CalibrationFailure::kMotion);
  }
  if (raw_delta > kCountsPerTurn / 2) {
    raw_delta -= kCountsPerTurn;
  } else if (raw_delta < -kCountsPerTurn / 2) {
    raw_delta += kCountsPerTurn;
  }
  const float old_raw = raw_turns_;
  raw_turns_ += static_cast<float>(raw_delta) / kCountsPerTurn;
  previous_raw_ = input.encoder_raw;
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
    if (!reverse) {
      // 正向起步阶段由原始计数决定方向；反向沿用已确定的方向。
      direction_ = raw_travel < 0.0f ? -1 : 1;
    }
    const float directed_travel = raw_travel * direction_ * (reverse ? -1.0f : 1.0f);
    // 先排除未起转或初始行程明显偏离的情况。
    if (directed_travel < 0.5f * travel || directed_travel > 1.5f * travel) {
      return Fail(CalibrationFailure::kMotion);
    }
    // 记下当前网格之后的第一个节点；正向取 floor+1，反向取 ceil-1。
    const float grid = raw_turns_ * direction_ * kEncoderBins;
    next_encoder_grid_ = reverse ? static_cast<int>(std::ceil(grid)) - 1
                                 : static_cast<int>(std::floor(grid)) + 1;
    capturing_encoder_ = true;
  } else if (capturing_encoder_ && captured_ < kEncoderBins) {
    const float grid_turns = static_cast<float>(next_encoder_grid_) / kEncoderBins;
    const float now_directed = raw_turns_ * direction_;
    const float old_directed = old_raw * direction_;
    // 单拍位移达到一个完整分度时无法可靠插值，采集条件不满足。
    if (std::abs(now_directed - old_directed) >= 1.0f / kEncoderBins) {
      return Fail(CalibrationFailure::kMotion);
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
          return Fail(CalibrationFailure::kMotion);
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
      return Fail(CalibrationFailure::kMotion);
    }
    if (reverse) {
      // 机械残差的整圈均值换算成电角偏置；周期校正表只保留去均值后的机械残差。
      table_mean_ /= kEncoderBins;
      result_.direction = direction_;
      const float offset_turns = table_mean_ * settings_.pole_pairs;
      result_.electrical_offset_rad = kTwoPi * (offset_turns - std::floor(offset_turns + 0.5f));
      if (kind_ == CalibrationKind::kCommutation) {
        state_ = CalibrationState::kComplete;
      } else {
        ChangeStage(Stage::kReduce);
      }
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

CalibrationAction Calibration::CoggingPosition() const {
  // 从起点前一格正向接近；到达最后一格后再走一格作为反向接近的准备点。
  // 正反向都在同一组展开坐标上采集，避免把跨零误当成一整圈的位置误差。
  int grid = cogging_start_grid_;
  switch (stage_) {
    case Stage::kSettle: --grid; break;
    case Stage::kSweep: grid += point_; break;
    case Stage::kReverseSettle: grid += kCoggingTableSize; break;
    case Stage::kReverseSweep: grid += kCoggingTableSize - 1 - point_; break;
    default: break;
  }
  // 目标拆成整数圈和小数圈；grid−index 补回跨零借位，避免大圈数下丢失单圈精度。
  const int index = WrapIndex(grid, kCoggingTableSize);
  return {CalibrationDrive::kPosition, 0.0f, 0.0f,
          position_origin_turns_ + (grid - index) / kCoggingTableSize,
          static_cast<float>(index) / kCoggingTableSize};
}

CalibrationAction Calibration::StepCogging(const CalibrationInput& input) {
  if (!std::isfinite(input.iq_a)) {
    return Fail(CalibrationFailure::kInvalidSample);
  }
  if (stage_ == Stage::kBegin) {
    // 记录标定起点的多圈坐标和起始网格；首个目标退一格，使正向从下方接近节点，反向从上方返回。
    position_origin_turns_ = input.position.whole_turns;
    cogging_start_grid_ = static_cast<int>(std::round(input.position.fractional_turns * kCoggingTableSize));
    ChangeStage(Stage::kSettle);
    return CoggingPosition();
  }

  const auto target = CoggingPosition();
  const float error = static_cast<float>(input.position.whole_turns - target.position_whole_turns) +
                      (input.position.fractional_turns - target.position_fractional_turns);
  // 偏离容差或仍在动就重新等待当前点；ChangeStage(stage_) 清空该点的计时与均值。
  if (std::abs(error) > settings_.position_tolerance_turns ||
      std::abs(input.position.velocity_turns_s) > settings_.velocity_tolerance_turns_s) {
    ChangeStage(stage_);
    return target;
  }
  if (stage_s_ < settings_.settle_s) {
    stage_s_ += input.dt_s;
    return target;
  }
  if (stage_ == Stage::kSettle || stage_ == Stage::kReverseSettle) {
    ChangeStage(stage_ == Stage::kSettle ? Stage::kSweep : Stage::kReverseSweep);
    return CoggingPosition();
  }

  // 位置和速度都稳定后才累计保持电流；移动与等待过程不计入均值。
  sum_ += input.iq_a * input.dt_s;
  measurement_s_ += input.dt_s;
  if (measurement_s_ < settings_.average_s) {
    return target;
  }

  const bool reverse = stage_ == Stage::kReverseSweep;
  const int index = static_cast<int>(target.position_fractional_turns * kCoggingTableSize);
  const float mean_current = sum_ / measurement_s_;
  if (reverse) {
    // 正反向同节点取均值，抵消随方向反号的摩擦；恒定负载留给整圈均值扣除。
    table_[index] = 0.5f * (table_[index] + mean_current);
    table_mean_ += table_[index];
  } else {
    table_[index] = mean_current;
  }
  ++point_;
  if (point_ < kCoggingTableSize) {
    ChangeStage(stage_);
    return CoggingPosition();
  }
  point_ = 0;
  if (!reverse) {
    ChangeStage(Stage::kReverseSettle);
    return CoggingPosition();
  }
  // 整圈均值包含恒定负载等与位置无关的分量，StepTable 会先减去它再求齿槽幅值。
  table_mean_ /= kCoggingTableSize;
  ChangeStage(Stage::kReduce);
  return {};
}

CalibrationAction Calibration::StepTable() {
  // 每拍只处理一个表项，256 项经 kReduce 与 kQuantize 共需 512 拍，期间轴保持关输出。
  const bool cogging = kind_ == CalibrationKind::kCogging;
  const int size = cogging ? kCoggingTableSize : kEncoderBins;
  // 先减去整圈均值：编码器表去掉换相偏置，齿槽表去掉恒定负载，只保留随位置变化的分量。
  const float centered = table_[point_] - table_mean_;
  if (stage_ == Stage::kReduce) {
    // 以最大绝对值作为满幅，编码器表映射到 ±127，齿槽表映射到 ±32767。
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
      table[point_] = static_cast<std::int8_t>(std::round(normalized * 127.0f));
      // 校正后单圈位置 = i/256 + scale·entry/127，必须逐项递增（含跨零），
      // 否则修正表会颠倒位置顺序，说明标定残差已不可信。
      const float scale = table_scale_ / 127.0f;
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

float Calibration::progress() const {
  if (state_ == CalibrationState::kComplete) {
    return 1.0f;
  }
  // 各阶段按固定权重拼接，仅用于界面显示；同一阶段内随扫转或表项推进。
  const bool cogging = kind_ == CalibrationKind::kCogging;
  const float point_fraction = static_cast<float>(point_) / (cogging ? kCoggingTableSize : kEncoderBins);
  switch (stage_) {
    case Stage::kReduce: return 0.9f + 0.05f * point_fraction;
    case Stage::kQuantize: return 0.95f + 0.05f * point_fraction;
    case Stage::kSweep: return 0.45f * (cogging ? point_fraction : sweep_turns_ / kSweepTurns);
    case Stage::kReverseSettle: return 0.45f;
    case Stage::kReverseSweep: return 0.45f + 0.45f * (cogging ? point_fraction : 1.0f - sweep_turns_ / kSweepTurns);
    case Stage::kMeasure:
      // R 有两个平台，各占测量阶段的一半；L 只有一段连续测量。
      return kind_ == CalibrationKind::kResistance
                 ? 0.5f * ((high_voltage_ ? 1.0f : 0.0f) + measurement_s_ / settings_.average_s)
                 : measurement_s_ / settings_.average_s;
    case Stage::kSettle: return kind_ == CalibrationKind::kResistance && high_voltage_ ? 0.5f : 0.0f;
    default: return 0.0f;
  }
}

}  // namespace phasechord
