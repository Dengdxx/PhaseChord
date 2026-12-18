/** @file position_filter.hpp
 *  @brief 实现无条件稳定的临界阻尼二阶位置参考滤波器（纯单精度、不依赖硬件）。
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace phasechord {

/** 二阶位置输入滤波器的单拍输出增量及平滑状态，不承诺 jerk 有界。 */
struct PositionFilterOutput {
  float delta_turns = 0.0f;
  float velocity_turns_s = 0.0f;
  float acceleration_turns_s2 = 0.0f;
  bool settled = false;
};

/** 临界阻尼（ζ = 1）二阶位置参考滤波器，按实际步长 dt 精确离散推演。
 *
 *  全程仅使用单精度浮点及内联多项式 ExpNeg（不调用 libm expf），
 *  由调用方串行化更新并维护目标位置与参考速度状态。
 */
class PositionInputFilter {
 public:
  static constexpr float kTwoPi = 6.2831853072f;
  static constexpr float kMaxBandwidthHz = 200.0f;

  /** 计算单精度近似 e^(-x)。
   *  非有限输入返回 0，有限且 x <= 0 返回 1，x >= 20 返回 0。 */
  static float ExpNeg(float x) {
    if (!std::isfinite(x)) {
      return 0.0f;
    }
    if (x <= 0.0f) {
      return 1.0f;
    }
    if (x >= 20.0f) {
      return 0.0f;
    }
    constexpr float kLog2E = 1.4426950409f;
    constexpr float kLn2 = 0.6931471806f;
    const int n = static_cast<int>(x * kLog2E);
    const float r = x - static_cast<float>(n) * kLn2;
    const float exp_neg_r =
        1.0f +
        r * (-1.0f +
             r * (0.5f +
                  r * (-0.16666667f +
                       r * (0.041666668f +
                            r * (-0.008333334f +
                                 r * (0.0013888889f - r * 0.0001984127f))))));
    const std::uint32_t bits = static_cast<std::uint32_t>(127 - n) << 23;
    float scale = 0.0f;
    std::memcpy(&scale, &bits, sizeof(scale));
    return exp_neg_r * scale;
  }

  /** 按当前剩余位移 remaining_turns（goal - target）、当前参考速度、
   *  自然频率带宽 bandwidth_hz（> 0）、实际步长 dt（> 0）与可选移动限速
   *  max_speed_turns_s（> 0 时生效，0 表示不限速）推演一拍。
   *  任一输入非有限、max_speed_turns_s < 0 或 bandwidth_hz/dt
   * 非正时返回全零输出 （settled=false）；限速启用且距目标超过
   * 2*max_speed_turns_s/ω 时平滑收敛到 巡航限速并保持零超调。 */
  static PositionFilterOutput Step(float remaining_turns,
                                   float velocity_turns_s, float bandwidth_hz,
                                   float dt, float max_speed_turns_s = 0.0f) {
    if (!std::isfinite(remaining_turns) || !std::isfinite(velocity_turns_s) ||
        !std::isfinite(bandwidth_hz) || !std::isfinite(dt) ||
        !std::isfinite(max_speed_turns_s) ||
        !(bandwidth_hz > 0.0f && dt > 0.0f) || max_speed_turns_s < 0.0f) {
      return {};
    }
    const float omega = kTwoPi * bandwidth_hz;
    if (!(max_speed_turns_s > 0.0f)) {
      return StepUnclamped(remaining_turns, velocity_turns_s, omega, dt);
    }
    const float sat_error = (2.0f * max_speed_turns_s) / omega;
    if (std::abs(remaining_turns) <= sat_error) {
      return StepUnclamped(remaining_turns, velocity_turns_s, omega, dt);
    }
    const float v_lim = std::copysign(max_speed_turns_s, remaining_turns);
    const auto sat = StepSaturated(velocity_turns_s, v_lim, omega, dt);
    const float rem_after = remaining_turns - sat.delta_turns;
    if (rem_after * remaining_turns > 0.0f &&
        std::abs(rem_after) >= sat_error) {
      return sat;
    }
    const float dist_to_edge = std::abs(remaining_turns) - sat_error;
    const float moved_toward = (sat.delta_turns * remaining_turns > 0.0f)
                                   ? std::abs(sat.delta_turns)
                                   : 0.0f;
    float t1 =
        moved_toward > 1e-12f ? dt * (dist_to_edge / moved_toward) : 0.0f;
    t1 = std::clamp(t1, 0.0f, dt);
    const auto phase1 =
        t1 > 0.0f ? StepSaturated(velocity_turns_s, v_lim, omega, t1)
                  : PositionFilterOutput{
                        0.0f, velocity_turns_s,
                        2.0f * omega * (v_lim - velocity_turns_s), false};
    const float t2 = dt - t1;
    if (!(t2 > 0.0f)) {
      return phase1;
    }
    const auto phase2 = StepUnclamped(remaining_turns - phase1.delta_turns,
                                      phase1.velocity_turns_s, omega, t2);
    return {phase1.delta_turns + phase2.delta_turns, phase2.velocity_turns_s,
            phase2.acceleration_turns_s2, phase2.settled};
  }

 private:
  static PositionFilterOutput StepUnclamped(float remaining_turns,
                                            float velocity_turns_s, float omega,
                                            float dt) {
    const float lambda = omega * dt;
    const float decay = ExpNeg(lambda);
    // λ 较小时直接用泰勒级数展开 1 - e^(-λ)(1 + λ)，消除 float32 接近 1
    // 相减丢精。
    const float step_gain =
        lambda < 0.1f
            ? (lambda * lambda) *
                  (0.5f +
                   lambda *
                       (-0.33333334f +
                        lambda * (0.125f + lambda * (-0.033333335f +
                                                     lambda * 0.0069444445f))))
            : (1.0f - decay * (1.0f + lambda));
    const float delta =
        step_gain * remaining_turns + decay * dt * velocity_turns_s;
    const float next_velocity = decay * ((1.0f - lambda) * velocity_turns_s +
                                         omega * lambda * remaining_turns);
    const float next_remaining = remaining_turns - delta;
    const float next_accel =
        omega * omega * next_remaining - 2.0f * omega * next_velocity;
    if (std::abs(next_remaining) <= 1e-6f && std::abs(next_velocity) <= 1e-5f &&
        std::abs(next_accel) <= 1e-3f) {
      return {remaining_turns, 0.0f, 0.0f, true};
    }
    return {delta, next_velocity, next_accel, false};
  }

  static PositionFilterOutput StepSaturated(float velocity_turns_s,
                                            float velocity_limit_turns_s,
                                            float omega, float dt) {
    const float mu = 2.0f * omega * dt;
    const float decay2 = ExpNeg(mu);
    const float phi1 =
        mu < 0.1f
            ? (1.0f +
               mu * (-0.5f + mu * (0.16666667f +
                                   mu * (-0.041666668f + mu * 0.008333334f))))
            : ((1.0f - decay2) / mu);
    const float dv = velocity_turns_s - velocity_limit_turns_s;
    const float delta = velocity_limit_turns_s * dt + dv * dt * phi1;
    const float next_velocity = velocity_limit_turns_s + dv * decay2;
    const float next_accel =
        2.0f * omega * (velocity_limit_turns_s - next_velocity);
    return {delta, next_velocity, next_accel, false};
  }
};

}  // namespace phasechord
