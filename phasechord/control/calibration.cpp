#include "calibration.hpp"

#include <algorithm>
#include <cmath>

namespace phasechord {
namespace {

constexpr int kEncoderBins = PositionEstimatorConfig::correction_size;
constexpr int kCountsPerTurn = PositionEstimatorConfig::counts_per_turn;
constexpr float kTwoPi = 6.28318530717958647692f;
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
      if (!Positive(settings.average_s) || !Positive(settings.velocity_tolerance_turns_s)) {
        return "calibration_timing";
      }
      if (kind == CalibrationKind::kResistance) {
        if (settings.resistance_max_beta_ratio != 0.0f && !Positive(settings.resistance_max_beta_ratio)) {
          return "calibration_resistance_beta_ratio";
        }
        if (settings.resistance_target_a != 0.0f &&
            !(settings.resistance_target_a > 2.0f * settings.min_current_a &&
              settings.resistance_target_a < settings.max_current_a)) {
          return "calibration_resistance_target";
        }
      } else {
        if (!Positive(settings.phase_resistance_ohm)) { return "phase_resistance"; }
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
      return Positive(settings.average_s) && Positive(settings.position_tolerance_turns) &&
             settings.position_tolerance_turns < 0.5f / kCoggingTableSize &&
             Positive(settings.velocity_tolerance_turns_s) ? nullptr : "calibration_timing";
    default:
      return "unknown_action";
  }
}

namespace {

int WrapIndex(int grid, int size) {
  const int index = grid % size;
  return index < 0 ? index + size : index;
}

}  // namespace

float CoggingCurrent(const CoggingTable& table, float scale_a, float fractional_turns) {
  if (scale_a == 0.0f) {
    return 0.0f;
  }
  const float index = fractional_turns * kCoggingTableSize;
  const auto left = static_cast<unsigned int>(index);
  const auto right = (left + 1) % kCoggingTableSize;
  const float fraction = index - static_cast<float>(left);
  return scale_a / 32767.0f * (table[left] * (1.0f - fraction) + table[right] * fraction);
}

bool Calibration::Start(CalibrationKind kind, const CalibrationSettings& settings) {
  if (state_ == CalibrationState::kRunning) {
    return false;
  }
  kind_ = kind;
  if (SettingsBlocker(kind, settings)) {
    stage_ = Stage::kBegin;
    Fail(CalibrationFailure::kSettings);
    return false;
  }
  settings_ = settings;
  result_ = {};
  if (kind == CalibrationKind::kResistance) { resistance_diagnostics_ = {}; }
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

CalibrationAction Calibration::Step(const CalibrationInput& input) {
  if (state_ != CalibrationState::kRunning) {
    return {};
  }
  if (!Positive(input.dt_s) || !input.current_valid || !input.encoder_valid ||
      input.encoder_raw >= kCountsPerTurn || !input.position.valid ||
      !(input.position.fractional_turns >= 0.0f && input.position.fractional_turns < 1.0f) ||
      !std::isfinite(input.position.velocity_turns_s) ||
      !std::isfinite(input.phase_a_a) || !std::isfinite(input.phase_b_a)) {
    return Fail(CalibrationFailure::kInvalidSample);
  }

  // Carry the rounding error so a long cogging run still advances at fast-loop dt.
  const float adjusted_dt = input.dt_s - elapsed_roundoff_s_;
  const float next_elapsed = elapsed_s_ + adjusted_dt;
  elapsed_roundoff_s_ = (next_elapsed - elapsed_s_) - adjusted_dt;
  elapsed_s_ = next_elapsed;
  if (elapsed_s_ >= settings_.timeout_s) {
    return Fail(CalibrationFailure::kTimeout);
  }

  const float beta = (input.phase_a_a + 2.0f * input.phase_b_a) * 0.57735026919f;
  const float current_squared = input.phase_a_a * input.phase_a_a + beta * beta;
  if (current_squared > settings_.max_current_a * settings_.max_current_a) {
    return Fail(CalibrationFailure::kOvercurrent);
  }
  if (stage_ == Stage::kReduce || stage_ == Stage::kQuantize) {
    return StepTable();
  }
  switch (kind_) {
    case CalibrationKind::kResistance: return StepResistance(input, beta);
    case CalibrationKind::kInductance: return StepInductance(input);
    case CalibrationKind::kCommutation:
    case CalibrationKind::kEncoderCorrection: return StepEncoder(input);
    case CalibrationKind::kCogging: return StepCogging(input);
    default: return {};
  }
}

CalibrationAction Calibration::Voltage(float alpha_v, float beta_v) const {
  return {CalibrationDrive::kVoltage, alpha_v, beta_v};
}

CalibrationAction Calibration::StepResistance(const CalibrationInput& input, float beta_a) {
  const bool adaptive = settings_.resistance_target_a > 0.0f;
  const float low_voltage = 0.5f * settings_.voltage_v;
  if (stage_ == Stage::kBegin) {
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
  if (std::abs(input.position.velocity_turns_s) > settings_.velocity_tolerance_turns_s) {
    return Fail(CalibrationFailure::kMotion);
  }
  if (!input.applied_voltage_valid || !std::isfinite(input.applied_alpha_v)) {
    return Fail(CalibrationFailure::kInvalidSample);
  }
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
  auto& point = high_voltage_ ? resistance_diagnostics_.high : resistance_diagnostics_.low;
  point = {mean_current, mean_beta, mean_voltage, true};
  if (adaptive) {
    const float target = settings_.resistance_target_a;
    const float point_target = high_voltage_ ? target : 0.5f * target;
    const float tolerance = 0.5f * std::min({settings_.min_current_a,
      0.5f * target - settings_.min_current_a, settings_.max_current_a - target});
    if (std::abs(mean_current - point_target) > tolerance) {
      if (mean_current < point_target) {
        resistance_lower_voltage_v_ = resistance_voltage_v_;
      } else {
        resistance_upper_voltage_v_ = resistance_voltage_v_;
      }
      // Scale toward the target, at most doubling the voltage, or bisect a bracket.
      const float rise = point_target / std::max(mean_current, 0.5f * point_target);
      const float next_voltage = resistance_upper_voltage_v_ > 0.0f
          ? 0.5f * (resistance_lower_voltage_v_ + resistance_upper_voltage_v_)
          : std::min(rise * resistance_voltage_v_, settings_.voltage_v);
      if (next_voltage == resistance_voltage_v_) {
        return Fail(CalibrationFailure::kInsufficientResponse);
      }
      resistance_voltage_v_ = next_voltage;
      ChangeStage(Stage::kSettle);
      return Voltage(resistance_voltage_v_);
    }
  }
  if (settings_.resistance_max_beta_ratio > 0.0f &&
      (mean_current == 0.0f || std::abs(mean_beta) >
                              settings_.resistance_max_beta_ratio * std::abs(mean_current))) {
    return Fail(CalibrationFailure::kInsufficientResponse);
  }
  if (!high_voltage_) {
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
    ChangeStage(Stage::kSettle);
    return Voltage(low_voltage);
  }
  if (stage_ == Stage::kSettle) {
    stage_s_ += input.dt_s;
    if (stage_s_ >= settings_.settle_s) {
      previous_current_a_ = minimum_current_a_ = maximum_current_a_ = input.phase_a_a;
      high_voltage_ = true;
      ChangeStage(Stage::kMeasure);
    }
    return Voltage(high_voltage_ ? settings_.voltage_v : low_voltage);
  }
  if (std::abs(input.position.velocity_turns_s) > settings_.velocity_tolerance_turns_s) {
    return Fail(CalibrationFailure::kMotion);
  }
  if (!input.applied_voltage_valid || !std::isfinite(input.applied_alpha_v) || input.dt_s > settings_.pulse_s) {
    return Fail(CalibrationFailure::kInvalidSample);
  }

  // Fit V - R*I = L*dI/dt with sample-interval time weights and trapezoidal I.
  const float current_delta = input.phase_a_a - previous_current_a_;
  const float mean_current = 0.5f * (input.phase_a_a + previous_current_a_);
  sum_ += (input.applied_alpha_v - settings_.phase_resistance_ohm * mean_current) * current_delta;
  sum_square_ += current_delta * current_delta / input.dt_s;
  previous_current_a_ = input.phase_a_a;
  minimum_current_a_ = std::min(minimum_current_a_, input.phase_a_a);
  maximum_current_a_ = std::max(maximum_current_a_, input.phase_a_a);
  measurement_s_ += input.dt_s;
  if (measurement_s_ >= settings_.average_s) {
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
  stage_s_ += input.dt_s;
  if (stage_s_ >= settings_.pulse_s) {
    stage_s_ -= settings_.pulse_s;
    high_voltage_ = !high_voltage_;
  }
  return Voltage(high_voltage_ ? settings_.voltage_v : low_voltage);
}

CalibrationAction Calibration::SweepVoltage() const {
  const float electrical_turns = sweep_turns_ * settings_.pole_pairs;
  const float angle = kTwoPi * (electrical_turns - std::floor(electrical_turns));
  return Voltage(settings_.voltage_v * std::cos(angle), settings_.voltage_v * std::sin(angle));
}

CalibrationAction Calibration::StepEncoder(const CalibrationInput& input) {
  if (stage_ == Stage::kBegin) {
    sweep_turns_ = previous_sweep_turns_ = 0.0f;
    raw_turns_ = static_cast<float>(input.encoder_raw) / kCountsPerTurn;
    previous_raw_ = input.encoder_raw;
    ChangeStage(Stage::kSettle);
    return SweepVoltage();
  }
  int raw_delta = static_cast<int>(input.encoder_raw) - previous_raw_;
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
    stage_s_ += input.dt_s;
    if (stage_s_ >= settings_.settle_s) {
      sweep_raw_start_turns_ = raw_turns_;
      captured_ = 0;
      capturing_encoder_ = false;
      ChangeStage(stage_ == Stage::kSettle ? Stage::kSweep : Stage::kReverseSweep);
    }
    return SweepVoltage();
  }

  const bool reverse = stage_ == Stage::kReverseSweep;
  const float travel = reverse ? kSweepTurns - sweep_turns_ : sweep_turns_;
  if (travel >= kLeadTurns && !capturing_encoder_) {
    const float raw_travel = raw_turns_ - sweep_raw_start_turns_;
    if (!reverse) {
      direction_ = raw_travel < 0.0f ? -1 : 1;
    }
    const float directed_travel = raw_travel * direction_ * (reverse ? -1.0f : 1.0f);
    if (directed_travel < 0.5f * travel || directed_travel > 1.5f * travel) {
      return Fail(CalibrationFailure::kMotion);
    }
    const float grid = raw_turns_ * direction_ * kEncoderBins;
    next_encoder_grid_ = reverse ? static_cast<int>(std::ceil(grid)) - 1
                                 : static_cast<int>(std::floor(grid)) + 1;
    capturing_encoder_ = true;
  } else if (capturing_encoder_ && captured_ < kEncoderBins) {
    const float grid_turns = static_cast<float>(next_encoder_grid_) / kEncoderBins;
    const float now_directed = raw_turns_ * direction_;
    const float old_directed = old_raw * direction_;
    if (std::abs(now_directed - old_directed) >= 1.0f / kEncoderBins) {
      return Fail(CalibrationFailure::kMotion);
    }
    if (reverse ? now_directed <= grid_turns : now_directed >= grid_turns) {
      const float fraction = (grid_turns - old_directed) / (now_directed - old_directed);
      const float command_at_grid = previous_sweep_turns_ + fraction * (sweep_turns_ - previous_sweep_turns_);
      const float residual = command_at_grid - grid_turns;
      const auto index = WrapIndex(next_encoder_grid_, kEncoderBins);
      if (reverse) {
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
    if (captured_ != kEncoderBins || std::abs(raw_travel - travel) * settings_.pole_pairs > 0.25f) {
      return Fail(CalibrationFailure::kMotion);
    }
    if (reverse) {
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
    return SweepVoltage();
  }

  previous_sweep_turns_ = sweep_turns_;
  const float step = input.dt_s * settings_.sweep_electrical_turns_s / settings_.pole_pairs;
  sweep_turns_ = reverse ? std::max(0.0f, sweep_turns_ - step)
                        : std::min(kSweepTurns, sweep_turns_ + step);
  return SweepVoltage();
}

CalibrationAction Calibration::CoggingPosition() const {
  int grid = cogging_start_grid_;
  switch (stage_) {
    case Stage::kSettle: --grid; break;
    case Stage::kSweep: grid += point_; break;
    case Stage::kReverseSettle: grid += kCoggingTableSize; break;
    case Stage::kReverseSweep: grid += kCoggingTableSize - 1 - point_; break;
    default: break;
  }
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
    position_origin_turns_ = input.position.whole_turns;
    cogging_start_grid_ = static_cast<int>(std::round(input.position.fractional_turns * kCoggingTableSize));
    ChangeStage(Stage::kSettle);
    return CoggingPosition();
  }

  const auto target = CoggingPosition();
  const float error = static_cast<float>(input.position.whole_turns - target.position_whole_turns) +
                      (input.position.fractional_turns - target.position_fractional_turns);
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

  sum_ += input.iq_a * input.dt_s;
  measurement_s_ += input.dt_s;
  if (measurement_s_ < settings_.average_s) {
    return target;
  }

  const bool reverse = stage_ == Stage::kReverseSweep;
  const int index = static_cast<int>(target.position_fractional_turns * kCoggingTableSize);
  const float mean_current = sum_ / measurement_s_;
  if (reverse) {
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
  table_mean_ /= kCoggingTableSize;
  ChangeStage(Stage::kReduce);
  return {};
}

CalibrationAction Calibration::StepTable() {
  const bool cogging = kind_ == CalibrationKind::kCogging;
  const int size = cogging ? kCoggingTableSize : kEncoderBins;
  const float centered = table_[point_] - table_mean_;
  if (stage_ == Stage::kReduce) {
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
  const bool cogging = kind_ == CalibrationKind::kCogging;
  const float point_fraction = static_cast<float>(point_) / (cogging ? kCoggingTableSize : kEncoderBins);
  switch (stage_) {
    case Stage::kReduce: return 0.9f + 0.05f * point_fraction;
    case Stage::kQuantize: return 0.95f + 0.05f * point_fraction;
    case Stage::kSweep: return 0.45f * (cogging ? point_fraction : sweep_turns_ / kSweepTurns);
    case Stage::kReverseSettle: return 0.45f;
    case Stage::kReverseSweep: return 0.45f + 0.45f * (cogging ? point_fraction : 1.0f - sweep_turns_ / kSweepTurns);
    case Stage::kMeasure:
      return kind_ == CalibrationKind::kResistance
                 ? 0.5f * ((high_voltage_ ? 1.0f : 0.0f) + measurement_s_ / settings_.average_s)
                 : measurement_s_ / settings_.average_s;
    case Stage::kSettle: return kind_ == CalibrationKind::kResistance && high_voltage_ ? 0.5f : 0.0f;
    default: return 0.0f;
  }
}

}  // namespace phasechord
