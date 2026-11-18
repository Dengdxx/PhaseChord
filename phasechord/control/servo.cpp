// Copyright 2023 mjbots Robotic Systems, LLC.  info@mjbots.com
// SPDX-License-Identifier: Apache-2.0
//
// Adapted from moteus for a C++17 two-shunt, two-angle single-axis servo.
// See docs/servo-source.md for the upstream revision and changes.

#include "servo.hpp"

#include <algorithm>
#include <cmath>

namespace phasechord {
namespace {

constexpr float kInvSqrt3 = 0.5773502692f;
constexpr float kSqrt3Over2 = 0.8660254038f;
constexpr float kTwoPi = 6.2831853072f;

bool NonnegativeFinite(float value) {
  return value >= 0.0f && std::isfinite(value);
}

bool ValidConfig(const ServoConfig& config) {
  return config.max_current_a >= 0.0f && std::isfinite(config.max_current_a) &&
         config.min_duty >= 0.0f && config.min_duty < 0.5f &&
         config.max_torque_nm >= 0.0f && std::isfinite(config.max_torque_nm) &&
         config.position_integral_limit_nm >= 0.0f &&
         std::isfinite(config.position_integral_limit_nm) &&
         std::isfinite(config.d_gains.kp_v_per_a) && std::isfinite(config.d_gains.ki_v_per_a_s) &&
         std::isfinite(config.q_gains.kp_v_per_a) && std::isfinite(config.q_gains.ki_v_per_a_s) &&
         std::isfinite(config.position_kp) && std::isfinite(config.position_ki) &&
         std::isfinite(config.position_kd) && std::isfinite(config.torque_constant_nm_per_a) &&
         config.deadtime_comp_v >= 0.0f && std::isfinite(config.deadtime_comp_v) &&
         config.deadtime_blend_a > 0.0f && std::isfinite(config.deadtime_blend_a) &&
         NonnegativeFinite(config.phase_resistance_ohm) &&
         NonnegativeFinite(config.phase_inductance_h) &&
         NonnegativeFinite(config.back_emf_v_per_rad_s) &&
         NonnegativeFinite(config.inertia_kg_m2) &&
         NonnegativeFinite(config.friction_positive_nm) &&
         NonnegativeFinite(config.friction_negative_nm) &&
         config.friction_blend_turns_s > 0.0f && std::isfinite(config.friction_blend_turns_s);
}

float ApplyCurrentPi(float error_a, const ServoCurrentGains& gains,
                     float proportional_v, float& integral_v, float dt_s) {
  integral_v += error_a * gains.ki_v_per_a_s * dt_s;
  return -(proportional_v + integral_v);
}

void TrackLimitedVoltage(float requested_v, float applied_v,
                         float proportional_v, float feedforward_v, float max_v,
                         float& integral_v) {
  if (applied_v != requested_v) {
    integral_v = feedforward_v - applied_v - proportional_v;
  }
  integral_v = std::clamp(integral_v, -max_v, max_v);
}

}  // namespace

ServoCurrentGains ServoCurrentGains::FromBandwidthHz(
    float phase_resistance_ohm, float phase_inductance_h, float bandwidth_hz) {
  const float omega_rad_s = kTwoPi * bandwidth_hz;
  return {phase_inductance_h * omega_rad_s, phase_resistance_ohm * omega_rad_s};
}

Servo::Servo(const ServoConfig& config)
    : config_(config), config_valid_(ValidConfig(config)),
      min_iq_a_(-config.max_current_a), max_iq_a_(config.max_current_a) {}

void Servo::SetMode(ServoMode mode) {
  if (mode != mode_) {
    Reset();
    mode_ = mode;
  }
}

void Servo::Reset() {
  d_integral_v_ = 0.0f;
  q_integral_v_ = 0.0f;
  position_integral_nm_ = 0.0f;
  position_iq_a_ = 0.0f;
  cogging_iq_a_ = 0.0f;
}

void Servo::SetCurrentLimits(float min_a, float max_a) {
  if (!config_valid_) { return; }
  min_iq_a_ = std::clamp(min_a, -config_.max_current_a, 0.0f);
  max_iq_a_ = std::clamp(max_a, 0.0f, config_.max_current_a);
}

bool Servo::StepOuter(const ServoPositionInput& input, float dt_s) {
  const float kt = config_.torque_constant_nm_per_a;
  if (!config_valid_ || mode_ != ServoMode::kPosition || !(kt > 0.0f)) {
    return false;
  }
  if (!(dt_s > 0.0f && dt_s <= 0.1f) || !std::isfinite(input.position_error_turns) ||
      !std::isfinite(input.measured_velocity_turns_s) ||
      !std::isfinite(input.desired_velocity_turns_s) ||
      !std::isfinite(input.feedforward_torque_nm) ||
      !std::isfinite(input.desired_acceleration_turns_s2)) {
    Reset();
    return false;
  }

  const float position_error = input.position_error_turns;
  const float velocity_error =
      input.measured_velocity_turns_s - input.desired_velocity_turns_s;
  const float pd_nm =
      config_.position_kp * position_error + config_.position_kd * velocity_error;
  const float friction_blend = std::clamp(
      input.desired_velocity_turns_s / config_.friction_blend_turns_s, -1.0f, 1.0f);
  const float friction_nm = friction_blend *
      (friction_blend >= 0.0f ? config_.friction_positive_nm : config_.friction_negative_nm);
  const float feedforward_nm = input.feedforward_torque_nm + friction_nm +
      config_.inertia_kg_m2 * kTwoPi * input.desired_acceleration_turns_s2;
  const float integral_limit = config_.position_integral_limit_nm;
  const float next_integral_nm = std::clamp(
      position_integral_nm_ + position_error * config_.position_ki * dt_s,
      -integral_limit, integral_limit);
  const float previous_torque_nm = feedforward_nm - (pd_nm + position_integral_nm_);
  const float max_torque = config_.max_torque_nm;
  const float min_torque_nm = std::max(-max_torque, (min_iq_a_ - cogging_iq_a_) * kt);
  const float max_torque_nm = std::min(max_torque, (max_iq_a_ - cogging_iq_a_) * kt);

  // Integrate up to the torque and compensated current limits. Allow updates
  // that move the command towards the allowed range while already limited.
  const float torque_increment_nm = std::clamp(
      position_integral_nm_ - next_integral_nm,
      std::min(0.0f, min_torque_nm - previous_torque_nm),
      std::max(0.0f, max_torque_nm - previous_torque_nm));
  position_integral_nm_ -= torque_increment_nm;

  const float torque_nm = feedforward_nm - (pd_nm + position_integral_nm_);
  position_iq_a_ = std::clamp(torque_nm, -max_torque, max_torque) / kt;
  return true;
}

ServoCurrentOutput Servo::StepCurrent(const ServoCurrentInput& input, float dt_s) {
  ServoCurrentOutput output{};
  if (!config_valid_ || mode_ == ServoMode::kDisabled ||
      (mode_ == ServoMode::kPosition && !(config_.torque_constant_nm_per_a > 0.0f))) {
    return output;
  }

  const float bus_v = input.bus_voltage_v;
  const auto& sample = input.sample_angle;
  const auto& pwm = input.pwm_angle;
  const float base_iq_a =
      mode_ == ServoMode::kPosition ? position_iq_a_ : input.command_iq_a;
  if (!(dt_s > 0.0f && dt_s <= 0.01f) || !(bus_v > 0.0f) || !std::isfinite(bus_v) ||
      !std::isfinite(input.phase_a_a) || !std::isfinite(input.phase_b_a) ||
      !std::isfinite(sample.sin_theta) || !std::isfinite(sample.cos_theta) ||
      !std::isfinite(pwm.sin_theta) || !std::isfinite(pwm.cos_theta) ||
      !std::isfinite(base_iq_a) || !std::isfinite(input.cogging_iq_a) ||
      ((config_.enable_inductance_feedforward || config_.enable_back_emf_feedforward) &&
       !std::isfinite(input.electrical_velocity_rad_s))) {
    Reset();
    return output;
  }
  const float usable_span_v = (1.0f - 2.0f * config_.min_duty) * bus_v -
                              2.0f * config_.deadtime_comp_v;
  if (!(usable_span_v > 0.0f)) { Reset(); return output; }

  const float alpha_a = input.phase_a_a;
  const float beta_a = (input.phase_a_a + 2.0f * input.phase_b_a) * kInvSqrt3;
  output.id_a = sample.cos_theta * alpha_a + sample.sin_theta * beta_a;
  output.iq_a = sample.cos_theta * beta_a - sample.sin_theta * alpha_a;

  cogging_iq_a_ = input.cogging_iq_a;
  const float requested_iq_a = base_iq_a + cogging_iq_a_;
  output.iq_target_a = std::clamp(requested_iq_a, min_iq_a_, max_iq_a_);
  output.current_limited = requested_iq_a != output.iq_target_a;

  // The initial servo uses a zero d-axis current target.
  const float d_error_a = output.id_a;
  const float q_error_a = output.iq_a - output.iq_target_a;
  const float d_p_v = config_.d_gains.kp_v_per_a * d_error_a;
  const float q_p_v = config_.q_gains.kp_v_per_a * q_error_a;
  float d_feedforward_v = 0.0f;
  float q_feedforward_v = 0.0f;
  if (config_.enable_resistance_feedforward) {
    q_feedforward_v = config_.phase_resistance_ohm * output.iq_target_a;
  }
  if (config_.enable_inductance_feedforward) {
    const float omega_l = input.electrical_velocity_rad_s * config_.phase_inductance_h;
    d_feedforward_v = -omega_l * output.iq_a;
    q_feedforward_v += omega_l * output.id_a;
  }
  if (config_.enable_back_emf_feedforward) {
    q_feedforward_v += input.electrical_velocity_rad_s * config_.back_emf_v_per_rad_s;
  }
  const float requested_d_v = d_feedforward_v +
      ApplyCurrentPi(d_error_a, config_.d_gains, d_p_v, d_integral_v_, dt_s);
  const float requested_q_v = q_feedforward_v +
      ApplyCurrentPi(q_error_a, config_.q_gains, q_p_v, q_integral_v_, dt_s);

  const float min_duty = config_.min_duty;
  // The phase-to-phase correction can consume twice the compensation voltage.
  // Reserve it before PI limiting so final duty clipping cannot bypass anti-windup.
  const float max_v = usable_span_v * kInvSqrt3;
  const float max_v_sq = max_v * max_v;
  output.vd_v = requested_d_v;
  output.vq_v = requested_q_v;
  if (requested_d_v * requested_d_v + requested_q_v * requested_q_v >= max_v_sq) {
    output.vd_v = std::clamp(requested_d_v, -max_v, max_v);
    const float max_q_v = std::sqrt(std::max(0.0f, max_v_sq - output.vd_v * output.vd_v));
    output.vq_v = std::clamp(requested_q_v, -max_q_v, max_q_v);
  }
  output.voltage_limited = output.vd_v != requested_d_v || output.vq_v != requested_q_v;
  TrackLimitedVoltage(requested_d_v, output.vd_v, d_p_v, d_feedforward_v, max_v, d_integral_v_);
  TrackLimitedVoltage(requested_q_v, output.vq_v, q_p_v, q_feedforward_v, max_v, q_integral_v_);

  const float alpha_v = pwm.cos_theta * output.vd_v - pwm.sin_theta * output.vq_v;
  const float beta_v = pwm.sin_theta * output.vd_v + pwm.cos_theta * output.vq_v;
  const float inv_bus_v = 1.0f / bus_v;
  const auto compensate = [&](float current) {
    if (config_.deadtime_comp_v == 0.0f) { return 0.0f; }
    return config_.deadtime_comp_v * current / (std::abs(current) + config_.deadtime_blend_a);
  };
  const float a = (alpha_v + compensate(input.phase_a_a)) * inv_bus_v;
  const float b = (-0.5f * alpha_v + kSqrt3Over2 * beta_v + compensate(input.phase_b_a)) * inv_bus_v;
  const float c = (-0.5f * alpha_v - kSqrt3Over2 * beta_v +
                   compensate(-input.phase_a_a - input.phase_b_a)) * inv_bus_v;
  const float offset = 0.5f - 0.5f * (std::min({a, b, c}) + std::max({a, b, c}));
  output.duty_a = std::clamp(a + offset, min_duty, 1.0f - min_duty);
  output.duty_b = std::clamp(b + offset, min_duty, 1.0f - min_duty);
  output.duty_c = std::clamp(c + offset, min_duty, 1.0f - min_duty);
  output.voltage_limited |= output.duty_a != a + offset || output.duty_b != b + offset ||
                            output.duty_c != c + offset;
  output.valid = true;
  return output;
}

}  // namespace phasechord
