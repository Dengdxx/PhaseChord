/** @file position_filter.hpp
 *  @brief 实现无条件稳定的临界阻尼二阶位置参考滤波器（纯单精度、不依赖硬件）。
 */

#pragma once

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
   *  自然频率带宽 bandwidth_hz（> 0）与实际步长 dt（> 0）推演一拍。
   *  任一输入非有限或 bandwidth_hz/dt 非正时返回全零输出（settled=false）。 */
  static PositionFilterOutput Step(float remaining_turns,
                                   float velocity_turns_s, float bandwidth_hz,
                                   float dt) {
    if (!std::isfinite(remaining_turns) || !std::isfinite(velocity_turns_s) ||
        !std::isfinite(bandwidth_hz) || !std::isfinite(dt) ||
        !(bandwidth_hz > 0.0f && dt > 0.0f)) {
      return {};
    }
    const float omega = kTwoPi * bandwidth_hz;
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
};

}  // namespace phasechord
