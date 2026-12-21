/** @file calibration_cogging.cpp
 *  @brief 实现闭环齿槽补偿标定与空间迭代学习更新。
 */

#include <algorithm>
#include <cmath>

#include "motor/calibration_internal.hpp"

namespace phasechord {

using calibration_detail::GaussianWeight;
using calibration_detail::WrapIndex;

void Calibration::AdvanceCoggingTarget(float delta_turns) {
  // 整数圈与分数圈分离推进并补偿浮点舍入，确保低速恒速斜坡长期无偏。
  const float step = delta_turns + cogging_target_roundoff_;
  const float value = cogging_target_frac_ + step;
  float integer = std::floor(value);
  cogging_target_roundoff_ = step - (value - cogging_target_frac_);
  cogging_target_frac_ = value - integer;
  if (cogging_target_frac_ >= 1.0f) {
    integer += 1.0f;
    cogging_target_frac_ -= 1.0f;
  } else if (cogging_target_frac_ < 0.0f) {
    integer -= 1.0f;
    cogging_target_frac_ += 1.0f;
  }
  position_origin_turns_ += static_cast<std::int64_t>(integer);
  cogging_target_roundoff_ += value - (cogging_target_frac_ + integer);
}

CalibrationAction Calibration::CoggingAction(float velocity_turns_s,
                                             bool inject_feedforward,
                                             float fractional_turns) const {
  return {
      CalibrationDrive::kPosition,
      0.0f,
      0.0f,
      position_origin_turns_,
      cogging_target_frac_,
      velocity_turns_s,
      inject_feedforward ? InterpolateWorkingTable(fractional_turns) : 0.0f};
}

PHASECHORD_COLD_CAL
CalibrationAction Calibration::StepCogging(const CalibrationInput& input) {
  if (!std::isfinite(input.iq_a)) {
    return Fail(CalibrationFailure::kInvalidSample);
  }
  const float dir = cogging_reverse_ ? -1.0f : 1.0f;
  switch (stage_) {
    case Stage::kBegin:
      position_origin_turns_ = input.position.whole_turns;
      cogging_target_frac_ = input.position.fractional_turns;
      cogging_target_roundoff_ = 0.0f;
      cogging_reverse_ = false;
      cogging_velocity_ref_ = 0.0f;
      cogging_forward_scale_ = 0.0f;
      point_ = 0;
      ChangeStage(Stage::kClear);
      return CoggingAction(0.0f, false, input.position.fractional_turns);

    case Stage::kClear:
      // 在开桥保持零速下分拍清零工作表，避免在控制锁内批量写内存。
      table_[point_] = 0.0f;
      ++point_;
      cogging_velocity_ref_ = 0.0f;
      if (point_ >= kCoggingTableSize) {
        point_ = 0;
        ChangeStage(Stage::kRampUp);
      }
      return CoggingAction(0.0f, false, input.position.fractional_turns);

    case Stage::kRampUp: {
      stage_s_ += input.dt_s;
      const float ramp_u =
          std::clamp(stage_s_ / settings_.cogging_ramp_s, 0.0f, 1.0f);
      const float v_ref = dir * settings_.cogging_start_speed_turns_s * ramp_u;
      AdvanceCoggingTarget(v_ref * input.dt_s);
      cogging_velocity_ref_ = v_ref;
      if (stage_s_ >= settings_.cogging_ramp_s + settings_.settle_s) {
        cogging_travel_origin_whole_ = input.position.whole_turns;
        cogging_travel_origin_frac_ = input.position.fractional_turns;
        cogging_last_frac_ = input.position.fractional_turns;
        cogging_last_frac_valid_ = true;
        cogging_fine_turns_ = 0.0f;
        ChangeStage(settings_.cogging_coarse_s > 0.0f ? Stage::kCoarse
                                                      : Stage::kFine);
      }
      return CoggingAction(v_ref, false, input.position.fractional_turns);
    }

    case Stage::kCoarse: {
      stage_s_ += input.dt_s;
      const float u =
          settings_.cogging_coarse_s > 0.0f
              ? std::clamp(stage_s_ / settings_.cogging_coarse_s, 0.0f, 1.0f)
              : 1.0f;
      const float s = u * u * (3.0f - 2.0f * u);
      const float speed = settings_.cogging_start_speed_turns_s +
                          (settings_.cogging_speed_turns_s -
                           settings_.cogging_start_speed_turns_s) *
                              s;
      const float v_ref = dir * speed;
      AdvanceCoggingTarget(v_ref * input.dt_s);
      cogging_velocity_ref_ = v_ref;
      if (stage_s_ >= settings_.cogging_coarse_s) {
        cogging_fine_turns_ = 0.0f;
        ChangeStage(Stage::kFine);
      }
      return CoggingAction(v_ref, true, input.position.fractional_turns);
    }

    case Stage::kFine: {
      stage_s_ += input.dt_s;
      const float v_ref = dir * settings_.cogging_speed_turns_s;
      AdvanceCoggingTarget(v_ref * input.dt_s);
      cogging_velocity_ref_ = v_ref;
      if (stage_s_ >= settings_.cogging_fine_s) {
        const float travel =
            dir *
            (static_cast<float>(input.position.whole_turns -
                                cogging_travel_origin_whole_) +
             (input.position.fractional_turns - cogging_travel_origin_frac_));
        if (!(travel >= settings_.cogging_min_turns)) {
          return Fail(CalibrationFailure::kMotion);
        }
        cogging_velocity_ref_ = 0.0f;
        cogging_last_frac_valid_ = false;
        point_ = 0;
        if (!cogging_reverse_) {
          cogging_forward_scale_ = 0.0f;
          ChangeStage(Stage::kForwardScale);
          return CoggingAction(0.0f, false, input.position.fractional_turns);
        }
        table_mean_ = 0.0f;
        ChangeStage(Stage::kCombine);
        return {};
      }
      return CoggingAction(v_ref, true, input.position.fractional_turns);
    }

    case Stage::kForwardScale:
      cogging_velocity_ref_ = 0.0f;
      cogging_forward_scale_ =
          std::max(cogging_forward_scale_, std::abs(table_[point_]));
      ++point_;
      if (point_ >= kCoggingTableSize) {
        point_ = 0;
        ChangeStage(Stage::kForwardPack);
      }
      return CoggingAction(0.0f, false, input.position.fractional_turns);

    case Stage::kForwardPack: {
      // 借用尚未启用的 result_.cogging_table 暂存正向结果，省去额外的 1 KB
      // 浮点缓存。
      cogging_velocity_ref_ = 0.0f;
      const float normalized =
          cogging_forward_scale_ > 0.0f
              ? std::clamp(table_[point_] / cogging_forward_scale_, -1.0f, 1.0f)
              : 0.0f;
      result_.cogging_table[point_] =
          static_cast<std::int16_t>(std::round(normalized * 32767.0f));
      table_[point_] = 0.0f;
      ++point_;
      if (point_ >= kCoggingTableSize) {
        point_ = 0;
        ChangeStage(Stage::kReverseSettle);
      }
      return CoggingAction(0.0f, false, input.position.fractional_turns);
    }

    case Stage::kReverseSettle:
      stage_s_ += input.dt_s;
      cogging_velocity_ref_ = 0.0f;
      if (stage_s_ >= settings_.settle_s) {
        position_origin_turns_ = input.position.whole_turns;
        cogging_target_frac_ = input.position.fractional_turns;
        cogging_target_roundoff_ = 0.0f;
        cogging_reverse_ = true;
        ChangeStage(Stage::kRampUp);
      }
      return CoggingAction(0.0f, false, input.position.fractional_turns);

    default:
      return {};
  }
}

#if defined(__arm__)
__attribute__((noinline))
#endif
PHASECHORD_COLD_CAL void Calibration::StepCoggingLearning(
    float fractional_turns, float measured_velocity_turns_s, float outer_iq_a,
    float dt_s) {
  if (state_ != CalibrationState::kRunning ||
      kind_ != CalibrationKind::kCogging ||
      (stage_ != Stage::kCoarse && stage_ != Stage::kFine) ||
      !(dt_s > 0.0f && std::isfinite(dt_s)) ||
      !std::isfinite(measured_velocity_turns_s) || !std::isfinite(outer_iq_a) ||
      !(fractional_turns >= 0.0f && fractional_turns < 1.0f)) {
    return;
  }
  const float abs_vel = std::abs(cogging_velocity_ref_);
  if (!(abs_vel > 0.0f)) {
    return;
  }
  if (!cogging_last_frac_valid_) {
    cogging_last_frac_ = fractional_turns;
    cogging_last_frac_valid_ = true;
    return;
  }
  float delta_turns = fractional_turns - cogging_last_frac_;
  if (delta_turns > 0.5f) {
    delta_turns -= 1.0f;
  } else if (delta_turns < -0.5f) {
    delta_turns += 1.0f;
  }
  cogging_last_frac_ = fractional_turns;
  const float dir = cogging_reverse_ ? -1.0f : 1.0f;
  const float forward_bins = dir * delta_turns * kCoggingTableSize;
  const float forward_vel = dir * measured_velocity_turns_s;
  // 按真实正向位移加权，并在堵转、反转或超调回弹时冻结更新，避免原地堆出虚拟刚度墙。
  if (!(forward_bins > 0.0f) ||
      !(forward_vel >= 0.25f * abs_vel && forward_vel <= 4.0f * abs_vel)) {
    return;
  }
  const float clamped_bins = std::min(forward_bins, 4.0f);
  if (stage_ == Stage::kFine) {
    cogging_fine_turns_ += clamped_bins * (1.0f / kCoggingTableSize);
  }
  // 无量纲单圈学习率：精调段随实际学得圈数按 Robbins-Monro
  // 衰减，抑噪而不丢失低频跟踪。
  constexpr float kBaseRho = 0.75f;
  constexpr float kFineDecayTurns = 3.0f;
  constexpr float kSqrtTwoPi = 2.5066282746f;
  const float rho =
      stage_ == Stage::kFine
          ? kBaseRho / (1.0f + cogging_fine_turns_ / kFineDecayTurns)
          : kBaseRho;
  const float sigma_bins =
      std::max(0.512f, abs_vel * 0.01f * kCoggingTableSize);
  const float scale =
      rho * outer_iq_a * clamped_bins / (kSqrtTwoPi * sigma_bins);
  const float center = fractional_turns * kCoggingTableSize;
  const int center_bin = static_cast<int>(std::floor(center + 0.5f));
  const int half_width =
      std::min(32, static_cast<int>(std::ceil(3.0f * sigma_bins)));
  const float inv_sigma = 1.0f / sigma_bins;
  const float limit = settings_.cogging_current_limit_a;
  for (int offset = -half_width; offset <= half_width; ++offset) {
    const int bin = center_bin + offset;
    const float z = std::abs(static_cast<float>(bin) - center) * inv_sigma;
    if (z >= 3.0f) {
      continue;
    }
    const int idx = WrapIndex(bin, kCoggingTableSize);
    table_[idx] =
        std::clamp(table_[idx] + scale * GaussianWeight(z), -limit, limit);
  }
}

}  // namespace phasechord
