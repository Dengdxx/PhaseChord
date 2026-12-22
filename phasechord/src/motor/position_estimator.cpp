// Copyright 2023 mjbots Robotic Systems, LLC.  info@mjbots.com
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//
// Adapted for PhaseChord from moteus motor_position.h. The single MT6816
// estimator uses turns, split multi-turn position and TIM2 timestamps.

/** @file position_estimator.cpp
 *  @brief 实现单圈编码器校正、多圈位置展开和电角度预测。
 */

#include "position_estimator.hpp"

#include <algorithm>
#include <cmath>

namespace phasechord {
namespace {

constexpr float two_pi = 6.28318530717958647692f;
constexpr float turns_per_count = 1.0f / PositionEstimatorConfig::counts_per_turn;
// TIM2 时间戳可跨 32 位回绕，半量程处正向和反向的模差相同。
constexpr std::uint32_t half_tick_range = std::uint32_t{1} << 31;

// 归一化有限圈数到 [0, 1)；浮点舍入得到 1.0 时归零。
float wrap_turns(float turns) {
    if (turns >= 0.0f && turns < 1.0f) { return turns + 0.0f; }  // 将负零归一化为正零。
    if (turns >= 1.0f && turns < 2.0f) { return turns - 1.0f; }
    if (turns < 0.0f && turns >= -1.0f) {
        const float wrapped = turns + 1.0f;
        return wrapped < 1.0f ? wrapped : 0.0f;
    }
    const float wrapped = turns - std::floor(turns);
    return wrapped < 1.0f ? wrapped : 0.0f;
}

// 按模 2³² 差值计算有符号经过时间；仅当差值绝对值小于半量程时方向无歧义。
float elapsed_seconds(std::uint32_t tick, std::uint32_t origin, float seconds_per_tick) {
    const std::uint32_t forward_ticks = tick - origin;
    if (forward_ticks < half_tick_range) {
        return static_cast<float>(forward_ticks) * seconds_per_tick;
    }
    return -static_cast<float>(origin - tick) * seconds_per_tick;
}

}  // namespace

bool PositionEstimator::configure(const PositionEstimatorConfig& config) {
    invalidate();
    // 沿用 moteus 的 PLL 整定：ωn = 2π × f / 2.48，kp = 2ωn，ki = ωn²。
    const float natural_frequency = (config.pll_filter_hz / 2.48f) * two_pi;
    const float ki = natural_frequency * natural_frequency;
    // 这里只检查校正满幅，不验证相邻节点校正后的顺序。
    configured_ = config.tick_hz != 0 &&
                  (config.direction == 1 || config.direction == -1) &&
                  config.pll_filter_hz >= 0.0f && std::isfinite(ki) &&
                  std::isfinite(config.electrical_offset_rad) &&
                  config.correction_scale_turns >= 0.0f && config.correction_scale_turns <= 0.5f;
    if (!configured_) {
        return false;
    }

    config_ = config;
    seconds_per_tick_ = 1.0f / static_cast<float>(config.tick_hz);
    pll_kp_ = 2.0f * natural_frequency;
    pll_ki_ = ki;
    correction_per_entry_turns_ = config.correction_scale_turns / 32767.0f;
    // 零偏先按 2π 取模再换算为 turn，避免大角度参与后续乘加；负零偏保持负号。
    electrical_offset_turns_ = std::fmod(config.electrical_offset_rad, two_pi) / two_pi;
    return true;
}

void PositionEstimator::invalidate() {
    estimate_ = {};
    measured_whole_turns_ = 0;
    measured_fractional_turns_ = 0.0f;
    propagation_velocity_turns_s_ = 0.0f;
}

// Release 将每拍位置与速度更新融合进快环，避免经 Flash 长跳转。
#if defined(PHASECHORD_RELEASE_FAST_LOOP) && defined(__clang__)
[[gnu::always_inline]]
#endif
bool PositionEstimator::update(std::uint16_t raw_count, std::uint32_t angle_tick, bool sample_valid) {
    // 单圈传感器无法补回失效期间漏掉的整圈，轴层须另外重建机械参考。
    if (!configured_ || !sample_valid || raw_count >= PositionEstimatorConfig::counts_per_turn) {
        invalidate();
        return false;
    }

    // 先应用方向，再用定向后的单圈位置索引校正表。
    const auto directed_count =
        static_cast<std::uint32_t>(raw_count * config_.direction) &
        (PositionEstimatorConfig::counts_per_turn - 1u);
    float measured = static_cast<float>(directed_count) * turns_per_count;
    if (correction_per_entry_turns_ != 0.0f) {
        // 跨零时把最后一个节点与第一个节点连起来。
        const float index = measured * PositionEstimatorConfig::correction_size;
        const auto left = static_cast<std::uint16_t>(index);
        const auto right = (left + 1) % PositionEstimatorConfig::correction_size;
        const float fraction = index - left;
        const float correction = config_.correction_table[left] * (1.0f - fraction) +
                                 config_.correction_table[right] * fraction;
        measured = wrap_turns(measured + correction_per_entry_turns_ * correction);
    }

    if (!estimate_.valid) {
        measured_fractional_turns_ = measured;
        estimate_ = {true, 0, measured, 0.0f, angle_tick};
        return true;
    }

    const std::uint32_t ticks = angle_tick - estimate_.angle_tick;
    const float dt = static_cast<float>(ticks) * seconds_per_tick_;
    const float measured_delta = measured - measured_fractional_turns_;
    // 恰差半圈时有两条等长路径，无法判定跨零方向。
    if (ticks == 0 || ticks >= half_tick_range || dt * pll_kp_ >= 1.0f ||
        std::abs(measured_delta) == 0.5f) {
        invalidate();
        return false;
    }

    // 按最短路径把单圈测量展开为连续多圈：跨零时调整整圈计数。
    if (measured_delta > 0.5f) {
        --measured_whole_turns_;
    } else if (measured_delta < -0.5f) {
        ++measured_whole_turns_;
    }
    measured_fractional_turns_ = measured;

    estimate_.angle_tick = angle_tick;
    estimate_.whole_turns = measured_whole_turns_;
    if (pll_kp_ == 0.0f) {
        estimate_.fractional_turns = measured;
        return true;
    }

    // 用上一拍的传播速度将位置推到本次采样时刻；本拍残差更新下一拍的传播速度。
    estimate_.fractional_turns = wrap_turns(estimate_.fractional_turns +
                                           dt * propagation_velocity_turns_s_);
    float error = measured - estimate_.fractional_turns;
    // 跨零时调整估计的整圈数，使 PLL 位置落在离展开观测最近的一圈。
    if (error >= 0.5f) {
        error -= 1.0f;
        ++estimate_.whole_turns;
    } else if (error < -0.5f) {
        error += 1.0f;
        --estimate_.whole_turns;
    }

    const float integral = estimate_.velocity_turns_s + dt * pll_ki_ * error;
    // 限制 PLL 速度，使按本次间隔计算的传播量不超过 1/8 圈；观测本身不受此限。
    const float speed_limit = 0.125f / dt;
    // 位置与电角度预测共用含比例修正的传播速度；机械速度报告只取积分项。
    propagation_velocity_turns_s_ = std::clamp(integral + pll_kp_ * error, -speed_limit, speed_limit);
    estimate_.velocity_turns_s = std::clamp(integral, -speed_limit, speed_limit);
    return true;
}

// Release 的两个时刻电角预测须融合进 SRAM 采样钩子，避免 Flash 独立热调用。
#if defined(PHASECHORD_RELEASE_FAST_LOOP) && defined(__clang__)
[[gnu::always_inline]]
#endif
ElectricalAngles PositionEstimator::predict(std::uint32_t current_tick,
                                            std::uint32_t pwm_tick) const {
  if (!estimate_.valid || config_.pole_pairs == 0 ||
      current_tick - estimate_.angle_tick == half_tick_range ||
      pwm_tick - estimate_.angle_tick == half_tick_range) {
    return {};
  }

  // 机械单圈位置、16 位极对数和取模后的零偏把基准电角限制在 [-1,
  // 65536]，可直接截断整圈。
  const float base_phase = estimate_.fractional_turns * config_.pole_pairs +
                           electrical_offset_turns_;
  const float fraction = base_phase - static_cast<std::int32_t>(base_phase);
  const float wrapped = fraction < 0.0f ? fraction + 1.0f : fraction + 0.0f;
  const float phase = wrapped < 1.0f ? wrapped : 0.0f;
  // 对两个时刻分别应用同一传播速度；电流采样可能早于编码器采样，时差可以为负。
  const float electrical_turns_s =
      propagation_velocity_turns_s_ * config_.pole_pairs;
  const float current_dt =
      elapsed_seconds(current_tick, estimate_.angle_tick, seconds_per_tick_);
  const float pwm_dt =
      elapsed_seconds(pwm_tick, estimate_.angle_tick, seconds_per_tick_);
  return {true, two_pi * wrap_turns(phase + current_dt * electrical_turns_s),
          two_pi * wrap_turns(phase + pwm_dt * electrical_turns_s),
          two_pi * electrical_turns_s};
}

}  // namespace phasechord
