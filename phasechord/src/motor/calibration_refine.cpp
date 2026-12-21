/** @file calibration_refine.cpp
 *  @brief 实现编码器高阶谐波自由滑行精修与工作表插值。
 */

#include <algorithm>
#include <cmath>

#include "motor/calibration_internal.hpp"

namespace phasechord {

using calibration_detail::kEncoderBins;
using calibration_detail::kTwoPi;

PHASECHORD_COLD_NOINLINE
void Calibration::ResetRefineSegment() {
  refine_v_lpf_init_ = false;
  refine_last_frac_valid_ = false;
  refine_coast_done_ = false;
  refine_pending_harmonic_ = kRefineHarmonicCount;
  refine_sample_acc_ = 0.0f;
  refine_first_t_ = 0.0f;
  refine_last_t_ = 0.0f;
  refine_v_lpf_ = 0.0f;
  refine_coast_turns_ = 0.0f;
  refine_last_frac_ = 0.0f;
  refine_sample_t_ = 0.0f;
  refine_sample_theta_ = 0.0f;
  refine_sample_v_ = 0.0f;
  refine_sample_vlpf_ = 0.0f;
  refine_s0_ = 0.0f;
  refine_st_ = 0.0f;
  refine_st2_ = 0.0f;
  refine_st3_ = 0.0f;
  refine_st4_ = 0.0f;
  refine_sv_ = 0.0f;
  refine_stv_ = 0.0f;
  refine_st2v_ = 0.0f;
  // 显式循环清零，避免 minsize 将连续 fill 折叠为间接调用 memset（blx）。
  for (unsigned m = 0; m < kRefineHarmonicCount; ++m) {
    refine_pv_c_[m] = 0.0f;
    refine_pv_s_[m] = 0.0f;
    refine_p1_c_[m] = 0.0f;
    refine_p1_s_[m] = 0.0f;
    refine_pt_c_[m] = 0.0f;
    refine_pt_s_[m] = 0.0f;
    refine_pt2_c_[m] = 0.0f;
    refine_pt2_s_[m] = 0.0f;
    refine_norm_[m] = 0.0f;
  }
}

PHASECHORD_COLD_NOINLINE
void Calibration::FinalizeRefineCoastSegment() {
  if (refine_s0_ < 40.0f || std::abs(refine_coast_turns_) < 0.4f ||
      !(refine_last_t_ > 0.02f)) {
    return;
  }
  // 将时间归一化到 [0, 1] 后用带部分主元的 3×3 高斯消元拟合二次减速趋势。
  const float inv_t = 1.0f / refine_last_t_;
  const float inv_t2 = inv_t * inv_t;
  const float inv_t3 = inv_t2 * inv_t;
  const float inv_t4 = inv_t2 * inv_t2;
  float a[3][4] = {
      {refine_s0_, refine_st_ * inv_t, refine_st2_ * inv_t2, refine_sv_},
      {refine_st_ * inv_t, refine_st2_ * inv_t2, refine_st3_ * inv_t3,
       refine_stv_ * inv_t},
      {refine_st2_ * inv_t2, refine_st3_ * inv_t3, refine_st4_ * inv_t4,
       refine_st2v_ * inv_t2},
  };
  for (int col = 0; col < 3; ++col) {
    int pivot = col;
    float best = std::abs(a[col][col]);
    for (int row = col + 1; row < 3; ++row) {
      const float candidate = std::abs(a[row][col]);
      if (candidate > best) {
        best = candidate;
        pivot = row;
      }
    }
    if (!(best > 1e-6f)) {
      return;
    }
    if (pivot != col) {
      for (int k = col; k < 4; ++k) {
        std::swap(a[col][k], a[pivot][k]);
      }
    }
    const float inv_piv = 1.0f / a[col][col];
    for (int row = col + 1; row < 3; ++row) {
      const float factor = a[row][col] * inv_piv;
      for (int k = col; k < 4; ++k) {
        a[row][k] -= factor * a[col][k];
      }
    }
  }
  float x[3]{};
  for (int row = 2; row >= 0; --row) {
    float rhs = a[row][3];
    for (int k = row + 1; k < 3; ++k) {
      rhs -= a[row][k] * x[k];
    }
    x[row] = rhs / a[row][row];
  }
  if (!std::isfinite(x[0]) || !std::isfinite(x[1]) || !std::isfinite(x[2])) {
    return;
  }
  const float c0 = x[0];
  const float c1 = x[1] * inv_t;
  const float c2 = x[2] * inv_t2;
  const int dir_idx = refine_reverse_ ? 1 : 0;
  for (unsigned m = 0; m < kRefineHarmonicCount; ++m) {
    if (!(refine_norm_[m] > 1e-3f)) {
      continue;
    }
    const float num_c =
        refine_pv_c_[m] -
        (c0 * refine_p1_c_[m] + c1 * refine_pt_c_[m] + c2 * refine_pt2_c_[m]);
    const float num_s =
        refine_pv_s_[m] -
        (c0 * refine_p1_s_[m] + c1 * refine_pt_s_[m] + c2 * refine_pt2_s_[m]);
    refine_dir_num_c_[dir_idx][m] += num_c;
    refine_dir_num_s_[dir_idx][m] += num_s;
    refine_dir_den_[dir_idx][m] += refine_norm_[m];
  }
  ++refine_valid_reps_[dir_idx];
}

PHASECHORD_COLD_NOINLINE
void Calibration::SelectRefineHarmonics() {
  // 至少 0.015° 且正反向相位差 < 60°（cos Δ∠ > 0.5），拒绝随机噪声与反相扰动。
  constexpr float kMinAmpTurns = 0.015f / 360.0f;
  constexpr float kMinAmpSq = kMinAmpTurns * kMinAmpTurns;
  refine_active_mask_ = 0;
  for (unsigned m = 0; m < kRefineHarmonicCount; ++m) {
    if (!(refine_dir_den_[0][m] > 1e-3f && refine_dir_den_[1][m] > 1e-3f)) {
      continue;
    }
    const float ap = refine_dir_num_c_[0][m] / refine_dir_den_[0][m];
    const float bp = refine_dir_num_s_[0][m] / refine_dir_den_[0][m];
    const float an = refine_dir_num_c_[1][m] / refine_dir_den_[1][m];
    const float bn = refine_dir_num_s_[1][m] / refine_dir_den_[1][m];
    const float a = 0.5f * (ap + an);
    const float b = 0.5f * (bp + bn);
    const float dot = ap * an + bp * bn;
    const float mag2_p = ap * ap + bp * bp;
    const float mag2_n = an * an + bn * bn;
    if ((a * a + b * b) >= kMinAmpSq && dot > 0.0f &&
        4.0f * dot * dot > mag2_p * mag2_n) {
      refine_coeff_a_[m] = a;
      refine_coeff_b_[m] = b;
      refine_active_mask_ |= static_cast<std::uint16_t>(1U << m);
    }
  }
}

PHASECHORD_COLD_NOINLINE
CalibrationAction Calibration::StepEncoderRefine(const CalibrationInput& input,
                                                 SinCosFunction sincos) {
  const float dir = refine_reverse_ ? -1.0f : 1.0f;
  switch (stage_) {
    case Stage::kBegin:
      point_ = 0;
      ChangeStage(Stage::kClear);
      return {};

    case Stage::kClear:
      // 关桥分拍清零高阶累加器并展开初始校正表到工作缓冲，避免在控制锁内整块拷贝。
      if (point_ < kRefineHarmonicCount) {
        refine_dir_num_c_[0][point_] = refine_dir_num_c_[1][point_] = 0.0f;
        refine_dir_num_s_[0][point_] = refine_dir_num_s_[1][point_] = 0.0f;
        refine_dir_den_[0][point_] = refine_dir_den_[1][point_] = 0.0f;
        refine_coeff_a_[point_] = refine_coeff_b_[point_] = 0.0f;
      }
      table_[point_] = (refine_initial_table_ != nullptr &&
                        refine_initial_scale_turns_ > 0.0f)
                           ? static_cast<float>(refine_initial_table_[point_]) *
                                 (refine_initial_scale_turns_ / 127.0f)
                           : 0.0f;
      if (++point_ >= kEncoderBins) {
        refine_initial_table_ = nullptr;
        point_ = 0;
        position_origin_turns_ = input.position.whole_turns;
        cogging_target_frac_ = input.position.fractional_turns;
        cogging_target_roundoff_ = 0.0f;
        ChangeStage(Stage::kRefineRamp);
      }
      return {};

    case Stage::kRefineRamp: {
      // 前 5 ms 保持零速，吸收关桥重使能瞬态后再线性拉至滑行起跳速度。
      constexpr float kEnableHoldS = 0.005f;
      stage_s_ += input.dt_s;
      const float ramp_u =
          stage_s_ > kEnableHoldS
              ? std::clamp((stage_s_ - kEnableHoldS) / settings_.refine_ramp_s,
                           0.0f, 1.0f)
              : 0.0f;
      const float v_ref = dir * settings_.refine_speed_turns_s * ramp_u;
      AdvanceCoggingTarget(v_ref * input.dt_s);
      if (stage_s_ >= kEnableHoldS + settings_.refine_ramp_s) {
        ChangeStage(Stage::kRefineHold);
      }
      return CoggingAction(v_ref, false, input.position.fractional_turns);
    }

    case Stage::kRefineHold: {
      stage_s_ += input.dt_s;
      const float v_ref = dir * settings_.refine_speed_turns_s;
      AdvanceCoggingTarget(v_ref * input.dt_s);
      if (stage_s_ >= settings_.refine_hold_s) {
        if (dir * input.position.velocity_turns_s >=
            0.75f * settings_.refine_speed_turns_s) {
          ResetRefineSegment();
          ChangeStage(Stage::kRefineCoast);
          // 瞬时返回 kOff 直接进入零电流自由滑行，不经过 kStopping 主动制动。
          return {};
        }
        if (stage_s_ >= settings_.refine_hold_s + 0.5f) {
          return Fail(CalibrationFailure::kMotion);
        }
      }
      return CoggingAction(v_ref, false, input.position.fractional_turns);
    }

    case Stage::kRefineCoast: {
      stage_s_ += input.dt_s;
      // 每 20 kHz 拍分摊处理 1 阶谐波（1 次
      // CORDIC），保证快环耗时恒定且零缓冲。
      if (refine_pending_harmonic_ < kRefineHarmonicCount) {
        const unsigned m = refine_pending_harmonic_;
        const unsigned order = kRefineMinOrder + m;
        const float omega =
            kTwoPi * static_cast<float>(order) * refine_sample_vlpf_;
        const float r = omega / refine_omega_n_;
        const float den_re = 1.0f - r * r;
        const float den_im = 2.0f * r;
        const float inv_den_sq = 1.0f / (den_re * den_re + den_im * den_im);
        const float hv_re = omega * den_im * inv_den_sq;
        const float hv_im = omega * den_re * inv_den_sq;
        float phase_turns = static_cast<float>(order) * refine_sample_theta_;
        phase_turns -= std::floor(phase_turns);
        const auto phase = sincos(kTwoPi * phase_turns);
        if (!std::isfinite(phase.sin_theta) ||
            !std::isfinite(phase.cos_theta)) {
          return Fail(CalibrationFailure::kInvalidSample);
        }
        const float bc = hv_re * phase.cos_theta - hv_im * phase.sin_theta;
        const float bs = hv_re * phase.sin_theta + hv_im * phase.cos_theta;
        const float tr = refine_sample_t_;
        const float tr2 = tr * tr;
        refine_pv_c_[m] += refine_sample_v_ * bc;
        refine_pv_s_[m] += refine_sample_v_ * bs;
        refine_p1_c_[m] += bc;
        refine_p1_s_[m] += bs;
        refine_pt_c_[m] += tr * bc;
        refine_pt_s_[m] += tr * bs;
        refine_pt2_c_[m] += tr2 * bc;
        refine_pt2_s_[m] += tr2 * bs;
        refine_norm_[m] += 0.5f * (bc * bc + bs * bs);
        ++refine_pending_harmonic_;
      }

      if (!refine_coast_done_) {
        const float v = input.position.velocity_turns_s;
        if (stage_s_ >= 0.012f) {
          refine_sample_acc_ += input.dt_s;
          if (refine_sample_acc_ >= 0.001f &&
              refine_pending_harmonic_ == kRefineHarmonicCount) {
            refine_sample_acc_ = std::min(refine_sample_acc_ - 0.001f, 0.001f);
            if (!refine_v_lpf_init_) {
              refine_v_lpf_ = v;
              refine_v_lpf_init_ = true;
            } else {
              // 取 ~4 ms 短时间常数，在抑制 8× 瞬时波动的同时把减速跟踪滞后压至
              // ~0.1 t/s。
              refine_v_lpf_ += 0.25f * (v - refine_v_lpf_);
            }
            const float frac = input.position.fractional_turns;
            if (refine_last_frac_valid_) {
              float d = frac - refine_last_frac_;
              if (d > 0.5f) {
                d -= 1.0f;
              } else if (d < -0.5f) {
                d += 1.0f;
              }
              refine_coast_turns_ += d;
            }
            refine_last_frac_ = frac;
            refine_last_frac_valid_ = true;

            const float dir_vlpf = dir * refine_v_lpf_;
            if (dir_vlpf >= 0.20f * settings_.refine_speed_turns_s &&
                dir_vlpf <= 0.95f * settings_.refine_speed_turns_s) {
              if (refine_s0_ == 0.0f) {
                refine_first_t_ = stage_s_;
              }
              const float tr = stage_s_ - refine_first_t_;
              const float tr2 = tr * tr;
              refine_last_t_ = tr;
              refine_s0_ += 1.0f;
              refine_st_ += tr;
              refine_st2_ += tr2;
              refine_st3_ += tr2 * tr;
              refine_st4_ += tr2 * tr2;
              refine_sv_ += v;
              refine_stv_ += tr * v;
              refine_st2v_ += tr2 * v;
              refine_sample_t_ = tr;
              refine_sample_theta_ = frac;
              refine_sample_v_ = v;
              refine_sample_vlpf_ = refine_v_lpf_;
              refine_pending_harmonic_ = 0;
            }
          }
        }
        const bool too_slow =
            stage_s_ > 0.03f &&
            ((refine_v_lpf_init_ &&
              dir * refine_v_lpf_ < 0.20f * settings_.refine_speed_turns_s) ||
             std::abs(v) < 0.5f);
        if (stage_s_ >= settings_.refine_max_coast_s || too_slow) {
          refine_coast_done_ = true;
        }
      }

      if (refine_coast_done_ &&
          refine_pending_harmonic_ == kRefineHarmonicCount) {
        FinalizeRefineCoastSegment();
        ChangeStage(Stage::kRefineWaitStop);
      }
      return {};
    }

    case Stage::kRefineWaitStop:
      stage_s_ += input.dt_s;
      if (std::abs(input.position.velocity_turns_s) < 0.4f ||
          stage_s_ >= 0.8f) {
        if (++refine_rep_ < settings_.refine_repeats) {
          position_origin_turns_ = input.position.whole_turns;
          cogging_target_frac_ = input.position.fractional_turns;
          cogging_target_roundoff_ = 0.0f;
          ChangeStage(Stage::kRefineRamp);
        } else if (!refine_reverse_) {
          refine_reverse_ = true;
          refine_rep_ = 0;
          position_origin_turns_ = input.position.whole_turns;
          cogging_target_frac_ = input.position.fractional_turns;
          cogging_target_roundoff_ = 0.0f;
          ChangeStage(Stage::kRefineRamp);
        } else {
          if (refine_valid_reps_[0] < 2 || refine_valid_reps_[1] < 2) {
            return Fail(CalibrationFailure::kInsufficientResponse);
          }
          SelectRefineHarmonics();
          point_ = 0;
          table_mean_ = 0.0f;
          ChangeStage(Stage::kRefineApply);
        }
      }
      return {};

    default:
      return {};
  }
}

float Calibration::InterpolateWorkingTable(float fractional_turns) const {
  // 与 CoggingCurrentFromCounts 一致的单圈线性插值；对截断下标取模以防贴近 1
  // 处舍入到 256。
  const float index = fractional_turns * kCoggingTableSize;
  const auto raw_left = static_cast<unsigned int>(index);
  const float fraction = index - static_cast<float>(raw_left);
  const auto left = raw_left % kCoggingTableSize;
  const auto right = (left + 1U) % kCoggingTableSize;
  return table_[left] * (1.0f - fraction) + table_[right] * fraction;
}

}  // namespace phasechord
