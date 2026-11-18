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

#include "position_estimator.hpp"

#include <algorithm>
#include <cmath>

namespace phasechord {
namespace {

constexpr float two_pi = 6.28318530717958647692f;
constexpr float turns_per_count = 1.0f / PositionEstimatorConfig::counts_per_turn;
constexpr std::uint32_t half_tick_range = std::uint32_t{1} << 31;

float wrap_turns(float turns) {
    const float wrapped = turns - std::floor(turns);
    return wrapped < 1.0f ? wrapped : 0.0f;
}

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
    const float natural_frequency = (config.pll_filter_hz / 2.48f) * two_pi;
    const float ki = natural_frequency * natural_frequency;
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
    correction_per_entry_turns_ = config.correction_scale_turns / 127.0f;
    electrical_offset_turns_ = std::fmod(config.electrical_offset_rad, two_pi) / two_pi;
    return true;
}

void PositionEstimator::invalidate() {
    estimate_ = {};
    measured_whole_turns_ = 0;
    measured_fractional_turns_ = 0.0f;
    propagation_velocity_turns_s_ = 0.0f;
}

bool PositionEstimator::update(std::uint16_t raw_count, std::uint32_t angle_tick, bool sample_valid) {
    if (!configured_ || !sample_valid || raw_count >= PositionEstimatorConfig::counts_per_turn) {
        invalidate();
        return false;
    }

    float measured = wrap_turns(static_cast<float>(raw_count * config_.direction) * turns_per_count);
    if (correction_per_entry_turns_ != 0.0f) {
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
    if (ticks == 0 || ticks >= half_tick_range || dt * pll_kp_ >= 1.0f ||
        std::abs(measured_delta) == 0.5f) {
        invalidate();
        return false;
    }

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

    // Propagate with the previous rate to this sample before applying its PLL correction.
    estimate_.fractional_turns = wrap_turns(estimate_.fractional_turns +
                                           dt * propagation_velocity_turns_s_);
    float error = measured - estimate_.fractional_turns;
    if (error >= 0.5f) {
        error -= 1.0f;
        ++estimate_.whole_turns;
    } else if (error < -0.5f) {
        error += 1.0f;
        --estimate_.whole_turns;
    }

    const float integral = estimate_.velocity_turns_s + dt * pll_ki_ * error;
    const float speed_limit = 0.125f / dt;
    propagation_velocity_turns_s_ = std::clamp(integral + pll_kp_ * error, -speed_limit, speed_limit);
    estimate_.velocity_turns_s = std::clamp(integral, -speed_limit, speed_limit);
    return true;
}

ElectricalAngles PositionEstimator::predict(std::uint32_t current_tick, std::uint32_t pwm_tick) const {
    if (!estimate_.valid || config_.pole_pairs == 0 ||
        current_tick - estimate_.angle_tick == half_tick_range ||
        pwm_tick - estimate_.angle_tick == half_tick_range) {
        return {};
    }

    const float phase = wrap_turns(estimate_.fractional_turns * config_.pole_pairs + electrical_offset_turns_);
    const float electrical_turns_s = propagation_velocity_turns_s_ * config_.pole_pairs;
    const float current_dt = elapsed_seconds(current_tick, estimate_.angle_tick, seconds_per_tick_);
    const float pwm_dt = elapsed_seconds(pwm_tick, estimate_.angle_tick, seconds_per_tick_);
    return {true,
            two_pi * wrap_turns(phase + current_dt * electrical_turns_s),
            two_pi * wrap_turns(phase + pwm_dt * electrical_turns_s),
            two_pi * electrical_turns_s};
}

}  // namespace phasechord
