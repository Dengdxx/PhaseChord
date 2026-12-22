/** @file calibration_refine.cpp
 *  @brief 实现无 PLL 滞后的 256 点非参数编码器高阶自由滑行精修（保留步骤 4 低阶
 *         1–4×，经锁相 8 点均匀起跳环与动能加权精修 ≥ 5× 残差）。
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

constexpr int kBinCounts = kCountsPerTurn / kEncoderBins;  // 64 counts/bin
constexpr float kInvBins = 1.0f / static_cast<float>(kEncoderBins);
constexpr float kDtQuantHz = 2.0e6f;  // 0.5 µs 量化分辨率，上限 32.77 ms/bin
constexpr float kDtQuantS = 1.0f / kDtQuantHz;
constexpr float kWeightScale = 1024.0f;
constexpr float kInvWeightScale = 1.0f / kWeightScale;

PHASECHORD_COLD_NOINLINE
bool EvalSinCos14(SinCosFunction sincos, unsigned bin, float out[8]) {
  const float th_c = (static_cast<float>(bin) + 0.5f) * kInvBins;
  const auto sc1 = sincos(kTwoPi * th_c);
  if (!std::isfinite(sc1.sin_theta) || !std::isfinite(sc1.cos_theta)) {
    return false;
  }
  const float c1 = sc1.cos_theta;
  const float s1 = sc1.sin_theta;
  const float c2 = c1 * c1 - s1 * s1;
  const float s2 = 2.0f * s1 * c1;
  const float c3 = c2 * c1 - s2 * s1;
  const float s3 = s2 * c1 + c2 * s1;
  const float c4 = c2 * c2 - s2 * s2;
  const float s4 = 2.0f * s2 * c2;
  out[0] = c1;
  out[1] = s1;
  out[2] = c2;
  out[3] = s2;
  out[4] = c3;
  out[5] = s3;
  out[6] = c4;
  out[7] = s4;
  return true;
}

PHASECHORD_COLD_NOINLINE
bool FactorSolve3(float g_tt[6], float cv[3]) {
  const float g00 = g_tt[0];
  const float g01 = g_tt[1];
  const float g02 = g_tt[2];
  const float g11 = g_tt[3];
  const float g12 = g_tt[4];
  const float g22 = g_tt[5];
  if (!(g00 > 1e-12f)) {
    return false;
  }
  const float inv_l00 = 1.0f / std::sqrt(g00);
  const float l10 = g01 * inv_l00;
  const float l20 = g02 * inv_l00;
  const float d11 = g11 - l10 * l10;
  if (!(d11 > 1e-12f)) {
    return false;
  }
  const float inv_l11 = 1.0f / std::sqrt(d11);
  const float l21 = (g12 - l20 * l10) * inv_l11;
  const float d22 = g22 - l20 * l20 - l21 * l21;
  if (!(d22 > 1e-12f)) {
    return false;
  }
  const float inv_l22 = 1.0f / std::sqrt(d22);

  const float z0 = cv[0] * inv_l00;
  const float z1 = (cv[1] - l10 * z0) * inv_l11;
  const float z2 = (cv[2] - l20 * z0 - l21 * z1) * inv_l22;
  const float c2 = z2 * inv_l22;
  const float c1 = (z1 - l21 * c2) * inv_l11;
  const float c0 = (z0 - l10 * c1 - l20 * c2) * inv_l00;
  if (!std::isfinite(c0) || !std::isfinite(c1) || !std::isfinite(c2)) {
    return false;
  }
  cv[0] = c0;
  cv[1] = c1;
  cv[2] = c2;
  return true;
}

inline unsigned RefineBinAt(std::uint16_t start_bin, bool reverse, unsigned k) {
  const int base = static_cast<int>(start_bin);
  const int idx =
      reverse ? (base - static_cast<int>(k)) : (base + static_cast<int>(k));
  return static_cast<unsigned>(idx & (kEncoderBins - 1));
}

}  // namespace

PHASECHORD_COLD_NOINLINE
float Calibration::InitEncoderTableAt(unsigned bin) const {
  if (refine_initial_table_ == nullptr ||
      !(refine_initial_scale_turns_ > 0.0f)) {
    return 0.0f;
  }
  return static_cast<float>(refine_initial_table_[bin & (kEncoderBins - 1U)]) *
         (refine_initial_scale_turns_ / 32767.0f);
}

PHASECHORD_COLD_NOINLINE
float Calibration::InitEncoderWidthAt(unsigned bin) const {
  return kInvBins + InitEncoderTableAt(bin + 1U) - InitEncoderTableAt(bin);
}

PHASECHORD_COLD_NOINLINE
void Calibration::StartRefineRamp(const PositionEstimate& position) {
  position_origin_turns_ = position.whole_turns;
  cogging_target_frac_ = position.fractional_turns;
  cogging_target_roundoff_ = 0.0f;
  ChangeStage(Stage::kRefineRamp);
}

PHASECHORD_COLD_NOINLINE
bool Calibration::StepFinalizeRefineCoast() {
  auto& sc = refine_scratch_;
  if (refine_substage_ == 0U) {
    if (refine_dt_count_ < 40U || !(refine_dt_total_s_ > 0.01f)) {
      return true;
    }
    sc = {};
    refine_t_acc_s_ = 0.0f;
    point_ = 0;
    refine_substage_ = 1U;
    return false;
  }

  const unsigned k = point_;
  const float dt_b =
      static_cast<float>(static_cast<std::uint16_t>(result_.cogging_table[k])) *
      kDtQuantS;
  const float t_mid = refine_t_acc_s_ + 0.5f * dt_b;
  refine_t_acc_s_ += dt_b;
  const float u = t_mid / refine_dt_total_s_;
  const float u2 = u * u;
  const float wt = dt_b;
  const unsigned bi = RefineBinAt(refine_dt_start_bin_, refine_reverse_, k);
  const float w_init = InitEncoderWidthAt(bi);

  if (refine_substage_ == 1U) {
    const float v_cur = w_init / dt_b;
    const float wtu = wt * u;
    const float wtu2 = wtu * u;
    sc.g_tt[0] += wt;
    sc.g_tt[1] += wtu;
    sc.g_tt[2] += wtu2;
    sc.g_tt[3] += wtu2;
    sc.g_tt[4] += wtu2 * u;
    sc.g_tt[5] += wtu2 * u2;
    sc.cv[0] += wt * v_cur;
    sc.cv[1] += wtu * v_cur;
    sc.cv[2] += wtu2 * v_cur;
    if (++point_ >= refine_dt_count_) {
      if (!FactorSolve3(sc.g_tt, sc.cv)) {
        return true;
      }
      refine_t_acc_s_ = 0.0f;
      point_ = 0;
      refine_substage_ = 2U;
    }
    return false;
  }

  // Substage 2：按动能权重累加 256 格非参数宽度残差，复用 table_ 与
  // encoder_table。
  const float v_sm = std::max(0.5f, sc.cv[0] + u * (sc.cv[1] + u * sc.cv[2]));
  const float r_k = v_sm * dt_b - w_init;
  const float v_base = settings_.refine_speed_turns_s;
  const float e_ratio = (v_sm * v_sm) / (v_base * v_base);
  const unsigned wv_q = static_cast<unsigned>(
      std::clamp(static_cast<long>(e_ratio * kWeightScale + 0.5f), 1L, 1024L));
  const unsigned cur_den =
      static_cast<std::uint16_t>(result_.encoder_table[bi]);
  if (cur_den <= 64000U) {
    table_[bi] += (static_cast<float>(wv_q) * kInvWeightScale) * r_k;
    result_.encoder_table[bi] =
        static_cast<std::int16_t>(static_cast<std::uint16_t>(cur_den + wv_q));
  }

  if (++point_ >= refine_dt_count_) {
    ++refine_valid_reps_[refine_reverse_ ? 1 : 0];
    return true;
  }
  return false;
}

PHASECHORD_COLD_NOINLINE
CalibrationAction Calibration::StepRefineApply(SinCosFunction sincos) {
  auto& acc = refine_scratch_.low_harm;
  if (refine_substage_ == 0U) {
    for (unsigned i = 0; i < 10U; ++i) {
      acc[i] = 0.0f;
    }
    point_ = 0;
    refine_substage_ = 1U;
    return {};
  }

  float basis[8];
  if (!EvalSinCos14(sincos, point_, basis)) {
    return Fail(CalibrationFailure::kInvalidSample);
  }

  if (refine_substage_ == 1U) {
    const unsigned den_q =
        static_cast<std::uint16_t>(result_.encoder_table[point_]);
    const float de =
        den_q > 0U
            ? (table_[point_] / (static_cast<float>(den_q) * kInvWeightScale))
            : 0.0f;
    table_[point_] = de;
    acc[0] += de;
    for (unsigned m = 0; m < 8U; ++m) {
      acc[1U + m] += de * basis[m];
    }
    if (++point_ >= kEncoderBins) {
      acc[0] *= kInvBins;
      for (unsigned m = 1; m < 9U; ++m) {
        acc[m] *= 2.0f * kInvBins;
      }
      acc[9] = 0.0f;
      point_ = 0;
      refine_substage_ = 2U;
    }
    return {};
  }

  // Substage 2：剔除 0×–4× 低阶分量以保留步骤 4 标定结果，仅积分 ≥ 5× 残差得到
  // e_high。
  float low = acc[0];
  for (unsigned m = 0; m < 8U; ++m) {
    low += acc[1U + m] * basis[m];
  }
  const float de_clean = table_[point_] - low;
  const float e_high = acc[9];
  acc[9] = e_high + de_clean;

  const float total = InitEncoderTableAt(point_) + e_high;
  table_[point_] = total;
  table_mean_ += total;

  if (++point_ >= kEncoderBins) {
    refine_initial_table_ = nullptr;
    table_mean_ *= kInvBins;
    point_ = 0;
    table_scale_ = 0.0f;
    ChangeStage(Stage::kReduce);
  }
  return {};
}

PHASECHORD_COLD_NOINLINE
CalibrationAction Calibration::StepEncoderRefine(
    const CalibrationInput& input) {
  const float dir = refine_reverse_ ? -1.0f : 1.0f;
  const float launch_speed = settings_.refine_speed_turns_s;
  switch (stage_) {
    case Stage::kBegin:
      point_ = 0;
      ChangeStage(Stage::kClear);
      return {};

    case Stage::kClear:
      // 关桥分拍清零累加器并保留 refine_initial_table_ 至 kRefineApply 完成。
      table_[point_] = 0.0f;
      result_.encoder_table[point_] = 0;
      if (++point_ >= kEncoderBins) {
        point_ = 0;
        StartRefineRamp(input.position);
      }
      return {};

    case Stage::kRefineRamp: {
      constexpr float kEnableHoldS = 0.005f;
      stage_s_ += input.dt_s;
      const float ramp_u =
          stage_s_ > kEnableHoldS
              ? std::clamp((stage_s_ - kEnableHoldS) / settings_.refine_ramp_s,
                           0.0f, 1.0f)
              : 0.0f;
      const float v_ref = dir * launch_speed * ramp_u;
      AdvanceCoggingTarget(v_ref * input.dt_s);
      if (stage_s_ >= kEnableHoldS + settings_.refine_ramp_s) {
        ChangeStage(Stage::kRefineHold);
      }
      return CoggingAction(v_ref, false, input.position.fractional_turns);
    }

    case Stage::kRefineHold: {
      stage_s_ += input.dt_s;
      const float v_ref = dir * launch_speed;
      AdvanceCoggingTarget(v_ref * input.dt_s);
      if (stage_s_ >= settings_.refine_hold_s) {
        if (dir * input.position.velocity_turns_s >= 0.75f * launch_speed) {
          // 锁相 8 点均匀起跳环，确保正反共 2*repeats 次滑行均匀抵消齿槽相位。
          const float target_ph = (static_cast<float>(refine_rep_) +
                                   (refine_reverse_ ? 0.5f : 0.0f)) /
                                  static_cast<float>(std::max<std::uint8_t>(
                                      1U, settings_.refine_repeats));
          float dph = input.position.fractional_turns - target_ph;
          if (dph > 0.5f) {
            dph -= 1.0f;
          } else if (dph < -0.5f) {
            dph += 1.0f;
          }
          const float phase_wait_cap =
              settings_.refine_hold_s + 1.0f / std::max(1.0f, launch_speed);
          if (std::abs(dph) < 0.03f || stage_s_ >= phase_wait_cap) {
            refine_raw_init_ = false;
            refine_coast_done_ = false;
            refine_dt_count_ = 0;
            refine_dt_total_s_ = 0.0f;
            refine_substage_ = 0;
            point_ = 0;
            ChangeStage(Stage::kRefineCoast);
            return {};
          }
        } else if (stage_s_ >= settings_.refine_hold_s + 0.5f) {
          return Fail(CalibrationFailure::kMotion);
        }
      }
      return CoggingAction(v_ref, false, input.position.fractional_turns);
    }

    case Stage::kRefineCoast: {
      stage_s_ += input.dt_s;
      if (!refine_coast_done_) {
        if (stage_s_ >= 0.012f) {
          const auto dir_raw = static_cast<std::uint16_t>(
              static_cast<std::uint32_t>(static_cast<int>(input.encoder_raw) *
                                         settings_.refine_direction) &
              static_cast<std::uint32_t>(kCountsPerTurn - 1));
          if (!refine_raw_init_) {
            refine_raw_init_ = true;
            refine_prev_dir_raw_ = dir_raw;
            refine_unwrapped_raw_ = static_cast<std::int32_t>(dir_raw);
            refine_t_acc_s_ = 0.0f;
            refine_t_roundoff_s_ = 0.0f;
            refine_prev_cross_t_ = -1.0f;
            if (!refine_reverse_) {
              refine_next_edge_ =
                  ((refine_unwrapped_raw_ / kBinCounts) + 1) * kBinCounts;
            } else {
              refine_next_edge_ =
                  refine_unwrapped_raw_ == 0
                      ? -kBinCounts
                      : ((refine_unwrapped_raw_ - 1) / kBinCounts) * kBinCounts;
            }
          } else {
            int delta = static_cast<int>(dir_raw) -
                        static_cast<int>(refine_prev_dir_raw_);
            if (delta >= kCountsPerTurn / 2) {
              delta -= kCountsPerTurn;
            } else if (delta < -(kCountsPerTurn / 2)) {
              delta += kCountsPerTurn;
            }
            refine_prev_dir_raw_ = dir_raw;
            const std::int32_t prev_unw = refine_unwrapped_raw_;
            refine_unwrapped_raw_ += delta;

            const float t_prev = refine_t_acc_s_;
            const float adj_dt = input.dt_s - refine_t_roundoff_s_;
            const float t_curr = t_prev + adj_dt;
            refine_t_roundoff_s_ = (t_curr - t_prev) - adj_dt;
            refine_t_acc_s_ = t_curr;

            const float dt_max_s =
                1.0f / (static_cast<float>(kEncoderBins) *
                        std::max(0.5f, 0.15f * launch_speed));
            if (delta != 0) {
              const float inv_delta = 1.0f / static_cast<float>(delta);
              while ((!refine_reverse_ &&
                      refine_unwrapped_raw_ >= refine_next_edge_) ||
                     (refine_reverse_ &&
                      refine_unwrapped_raw_ <= refine_next_edge_)) {
                const float frac =
                    static_cast<float>(refine_next_edge_ - prev_unw) *
                    inv_delta;
                const float t_cross = t_prev + frac * input.dt_s;
                const std::int32_t edge = refine_next_edge_;
                refine_next_edge_ += refine_reverse_ ? -kBinCounts : kBinCounts;
                if (refine_prev_cross_t_ < 0.0f) {
                  refine_prev_cross_t_ = t_cross;
                  continue;
                }
                const float dt_b = t_cross - refine_prev_cross_t_;
                refine_prev_cross_t_ = t_cross;
                if (!(dt_b > 0.0f) || dt_b > dt_max_s) {
                  refine_coast_done_ = true;
                  break;
                }
                const auto q = static_cast<std::uint16_t>(std::clamp(
                    static_cast<long>(dt_b * kDtQuantHz + 0.5f), 1L, 65535L));
                if (refine_dt_count_ == 0U) {
                  const int q_edge = edge / kBinCounts;
                  refine_dt_start_bin_ = static_cast<std::uint16_t>(WrapIndex(
                      refine_reverse_ ? q_edge : (q_edge - 1), kEncoderBins));
                }
                result_.cogging_table[refine_dt_count_++] =
                    static_cast<std::int16_t>(q);
                refine_dt_total_s_ += static_cast<float>(q) * kDtQuantS;
                if (refine_dt_count_ >= kEncoderBins) {
                  refine_coast_done_ = true;
                  break;
                }
              }
            }
          }
        }
        const bool too_slow = stage_s_ > 0.03f &&
                              std::abs(input.position.velocity_turns_s) < 0.5f;
        if (stage_s_ >= settings_.refine_max_coast_s || too_slow) {
          refine_coast_done_ = true;
        }
        if (refine_coast_done_) {
          refine_substage_ = 0;
          point_ = 0;
        }
      } else if (StepFinalizeRefineCoast()) {
        point_ = 0;
        ChangeStage(Stage::kRefineWaitStop);
      }
      return {};
    }

    case Stage::kRefineWaitStop:
      stage_s_ += input.dt_s;
      if (std::abs(input.position.velocity_turns_s) >= 0.4f &&
          stage_s_ < 0.8f) {
        return {};
      }
      if (++refine_rep_ < settings_.refine_repeats) {
        StartRefineRamp(input.position);
        return {};
      }
      if (!refine_reverse_) {
        refine_reverse_ = true;
        refine_rep_ = 0;
        StartRefineRamp(input.position);
        return {};
      }
      if (refine_valid_reps_[0] < 2U || refine_valid_reps_[1] < 2U) {
        return Fail(CalibrationFailure::kInsufficientResponse);
      }
      point_ = 0;
      refine_substage_ = 0;
      table_mean_ = 0.0f;
      ChangeStage(Stage::kRefineApply);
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
