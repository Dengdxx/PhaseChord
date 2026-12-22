// Copyright 2023 mjbots Robotic Systems, LLC.  info@mjbots.com
// SPDX-License-Identifier: Apache-2.0
//
// Adapted from moteus for a C++17 two-shunt, two-angle single-axis servo.
// See docs/servo-source.md for the upstream revision and changes.

/** @file servo.cpp
 *  @brief 实现单轴位置 PID、串联外环、阻抗外环、dq 电流快环和双角度变换。
 */

#include "servo.hpp"

#include <algorithm>
#include <cmath>

namespace phasechord {
namespace {

// 幅值不变的 Clarke/Park 变换系数。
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
         std::isfinite(config.d_gains.kp_v_per_a) &&
         std::isfinite(config.d_gains.ki_v_per_a_s) &&
         std::isfinite(config.q_gains.kp_v_per_a) &&
         std::isfinite(config.q_gains.ki_v_per_a_s) &&
         std::isfinite(config.position_kp) &&
         std::isfinite(config.position_ki) &&
         std::isfinite(config.position_kd) &&
         std::isfinite(config.torque_constant_nm_per_a) &&
         config.deadtime_comp_v >= 0.0f &&
         std::isfinite(config.deadtime_comp_v) &&
         config.deadtime_blend_a > 0.0f &&
         std::isfinite(config.deadtime_blend_a) &&
         NonnegativeFinite(config.phase_resistance_ohm) &&
         NonnegativeFinite(config.phase_inductance_h) &&
         NonnegativeFinite(config.back_emf_v_per_rad_s) &&
         NonnegativeFinite(config.inertia_kg_m2) &&
         NonnegativeFinite(config.friction_positive_nm) &&
         NonnegativeFinite(config.friction_negative_nm) &&
         config.friction_blend_turns_s > 0.0f &&
         std::isfinite(config.friction_blend_turns_s) &&
         NonnegativeFinite(config.viscous_nm_s_per_turn) &&
         NonnegativeFinite(config.cascade_position_kp) &&
         NonnegativeFinite(config.velocity_kp) &&
         NonnegativeFinite(config.velocity_ki) &&
         NonnegativeFinite(config.velocity_integral_limit_nm);
}

// moteus simple PI 约定：误差为实测减目标，比例项由调用方给出，
// 输出取比例项与积分项之和的负值，单位 V。
float ApplyCurrentPi(float error_a, const ServoCurrentGains& gains,
                     float proportional_v, float& integral_v, float dt_s) {
  integral_v += error_a * gains.ki_v_per_a_s * dt_s;
  return -(proportional_v + integral_v);
}

// 限压时按 applied = feedforward - 比例 - 积分 反解积分，避免积分饱和。
// 无论本拍是否削顶，积分都不超过当前电压上限。
void TrackLimitedVoltage(float requested_v, float applied_v,
                         float proportional_v, float feedforward_v, float max_v,
                         float& integral_v) {
  if (applied_v != requested_v) {
    integral_v = feedforward_v - applied_v - proportional_v;
  }
  integral_v = std::clamp(integral_v, -max_v, max_v);
}

}  // namespace

ServoSinCos SoftwareSinCos(float radians) {
  return {std::sin(radians), std::cos(radians)};
}

ServoCurrentGains ServoCurrentGains::FromBandwidthHz(
    float phase_resistance_ohm, float phase_inductance_h, float bandwidth_hz) {
  const float omega_rad_s = kTwoPi * bandwidth_hz;
  return {phase_inductance_h * omega_rad_s, phase_resistance_ohm * omega_rad_s};
}

#if defined(__arm__)
__attribute__((noinline, minsize))
#endif
Servo::Servo(const ServoConfig& config)
    : config_(config),
      config_valid_(ValidConfig(config)),
      min_iq_a_(-config.max_current_a),
      max_iq_a_(config.max_current_a),
      inv_kt_(config.torque_constant_nm_per_a > 0.0f
                  ? 1.0f / config.torque_constant_nm_per_a
                  : 0.0f),
      inv_friction_blend_(config.friction_blend_turns_s > 0.0f
                              ? 1.0f / config.friction_blend_turns_s
                              : 0.0f) {
}

void Servo::SetMode(ServoMode mode) {
  if (mode != mode_) {
    Reset();
    mode_ = mode;
  }
}

#if defined(__arm__)
__attribute__((noinline, minsize))
#endif
void Servo::Reset() {
  d_integral_v_ = 0.0f;
  q_integral_v_ = 0.0f;
  outer_integral_nm_ = 0.0f;
  position_iq_a_ = 0.0f;
  outer_velocity_target_turns_s_ = 0.0f;
  cogging_iq_a_ = 0.0f;
  iq_voltage_limit_ = IqVoltageLimit::kNone;
}

void Servo::SetCurrentLimits(float min_a, float max_a) {
  if (!config_valid_) { return; }
  min_iq_a_ = std::clamp(min_a, -config_.max_current_a, 0.0f);
  max_iq_a_ = std::clamp(max_a, 0.0f, config_.max_current_a);
}

#if defined(__arm__)
__attribute__((noinline, minsize))
#endif
ServoOuterResult Servo::ComputeOuter(const ServoPositionInput& input,
                                     const ServoOuterSnapshot& snapshot,
                                     float dt_s) const {
  ServoOuterResult result{};
  const float kt = config_.torque_constant_nm_per_a;
  if (!config_valid_ || snapshot.mode != ServoMode::kPosition || !(kt > 0.0f)) {
    return result;
  }
  const bool track_position = !config_.use_cascade || input.track_position;
  if (!(dt_s > 0.0f && dt_s <= 0.1f) ||
      (track_position && !std::isfinite(input.position_error_turns)) ||
      !std::isfinite(input.measured_velocity_turns_s) ||
      !std::isfinite(input.desired_velocity_turns_s) ||
      !std::isfinite(input.feedforward_torque_nm) ||
      !std::isfinite(input.desired_acceleration_turns_s2) ||
      !std::isfinite(input.feedforward_scale) ||
      input.feedforward_scale < 0.0f || input.feedforward_scale > 1.0f ||
      (config_.use_cascade && track_position &&
       (!(input.velocity_limit_turns_s > 0.0f) ||
        !std::isfinite(input.velocity_limit_turns_s)))) {
    result.reset_required = true;
    return result;
  }

  // 误差统一为实测减目标；负反馈在合成力矩时取负号（见下方 torque_nm）。
  const float ff_scale = input.feedforward_scale;
  const float ff_velocity = ff_scale * input.desired_velocity_turns_s;
  float velocity_target = input.desired_velocity_turns_s;
  float proportional_nm;
  float integral_rate_nm_s;
  float integral_limit_nm;
  if (config_.use_cascade) {
    if (track_position) {
      velocity_target = std::clamp(ff_velocity - config_.cascade_position_kp *
                                                     input.position_error_turns,
                                   -input.velocity_limit_turns_s,
                                   input.velocity_limit_turns_s);
    }
    const float velocity_error =
        input.measured_velocity_turns_s - velocity_target;
    proportional_nm = config_.velocity_kp * velocity_error;
    integral_rate_nm_s = velocity_error * config_.velocity_ki;
    integral_limit_nm = config_.velocity_integral_limit_nm > 0.0f
                            ? std::min(config_.velocity_integral_limit_nm,
                                       config_.max_torque_nm)
                            : config_.max_torque_nm;
  } else {
    const float desired_vel =
        input.track_position ? ff_velocity : input.desired_velocity_turns_s;
    const float position_error = input.position_error_turns;
    const float velocity_error = input.measured_velocity_turns_s - desired_vel;
    proportional_nm = config_.position_kp * position_error +
                      config_.position_kd * velocity_error;
    integral_rate_nm_s = position_error * config_.position_ki;
    integral_limit_nm = config_.position_integral_limit_nm;
  }
  // 按目标速度方向选择摩擦幅值，并用光滑代数函数 u / sqrt(u² + 1) 过零过渡；
  // 同时按 feedforward_scale 缩放库仑摩擦、粘性阻尼与惯量前馈。
  float friction_nm = 0.0f;
  float viscous_nm = 0.0f;
  float inertia_nm = 0.0f;
  if (ff_scale > 0.0f) {
    if (config_.friction_positive_nm != 0.0f ||
        config_.friction_negative_nm != 0.0f) {
      const float u = input.desired_velocity_turns_s * inv_friction_blend_;
      const float friction_blend = u / std::sqrt(u * u + 1.0f);
      friction_nm = ff_scale * friction_blend *
                    (friction_blend >= 0.0f ? config_.friction_positive_nm
                                            : config_.friction_negative_nm);
    }
    if (config_.viscous_nm_s_per_turn != 0.0f) {
      viscous_nm = ff_scale * config_.viscous_nm_s_per_turn *
                   input.desired_velocity_turns_s;
    }
    if (config_.inertia_kg_m2 != 0.0f) {
      // 机械加速度乘 2π 从 turn/s² 换成 rad/s²，再乘惯量得到前馈力矩。
      inertia_nm = ff_scale * config_.inertia_kg_m2 * kTwoPi *
                   input.desired_acceleration_turns_s2;
    }
  }
  const float feedforward_nm =
      input.feedforward_torque_nm + friction_nm + viscous_nm + inertia_nm;
  const float next_integral_nm =
      std::clamp(snapshot.outer_integral_nm + integral_rate_nm_s * dt_s,
                 -integral_limit_nm, integral_limit_nm);
  const float previous_torque_nm =
      feedforward_nm - (proportional_nm + snapshot.outer_integral_nm);
  const float max_torque = config_.max_torque_nm;
  // 用上一电流拍的齿槽补偿预留电流余量，外环积分不应把加入补偿后的 Iq 推得更远。
  const float min_torque_nm =
      std::max(-max_torque, (snapshot.min_iq_a - snapshot.cogging_iq_a) * kt);
  const float max_torque_nm =
      std::min(max_torque, (snapshot.max_iq_a - snapshot.cogging_iq_a) * kt);

  // 积分不能把已受限的指令推得更远；补偿本身超限时也只允许减轻削顶。
  // torque_increment_nm 是积分量的反向增量：正值表示积分减小、反馈力矩增大。
  // Q 电压饱和且 Iq 未跟上时，速度积分也要停止向受限方向累积。
  const auto voltage_limit =
      static_cast<IqVoltageLimit>(snapshot.iq_voltage_limit);
  const float min_increment_nm =
      voltage_limit == IqVoltageLimit::kDecrease
          ? 0.0f
          : std::min(0.0f, min_torque_nm - previous_torque_nm);
  const float max_increment_nm =
      voltage_limit == IqVoltageLimit::kIncrease
          ? 0.0f
          : std::max(0.0f, max_torque_nm - previous_torque_nm);
  const float torque_increment_nm =
      std::clamp(snapshot.outer_integral_nm - next_integral_nm,
                 min_increment_nm, max_increment_nm);
  result.outer_integral_nm = snapshot.outer_integral_nm - torque_increment_nm;

  // 力矩先在 ±max_torque 内限幅，再按 dq 电流基准的 Kt 换算为 Iq。
  const float torque_nm =
      feedforward_nm - (proportional_nm + result.outer_integral_nm);
  result.position_iq_a =
      std::clamp(torque_nm, -max_torque, max_torque) * inv_kt_;
  result.outer_velocity_target_turns_s = velocity_target;
  result.update_velocity_target = true;
  result.valid = true;
  return result;
}

#if defined(__arm__)
__attribute__((noinline, minsize))
#endif
ServoOuterResult
Servo::ComputeImpedance(const ServoImpedanceInput& input,
                        const ServoOuterSnapshot& snapshot) const {
  ServoOuterResult result{};
  const float kt = config_.torque_constant_nm_per_a;
  if (!config_valid_ || snapshot.mode != ServoMode::kImpedance ||
      !(kt > 0.0f)) {
    return result;
  }
  if (!std::isfinite(input.position_error_rad) ||
      !std::isfinite(input.measured_velocity_rad_s) ||
      !std::isfinite(input.desired_velocity_rad_s) ||
      !NonnegativeFinite(input.stiffness_nm_per_rad) ||
      !NonnegativeFinite(input.damping_nm_s_per_rad) ||
      !std::isfinite(input.feedforward_torque_nm)) {
    result.reset_required = true;
    return result;
  }
  const float torque_nm =
      -input.stiffness_nm_per_rad * input.position_error_rad +
      input.damping_nm_s_per_rad *
          (input.desired_velocity_rad_s - input.measured_velocity_rad_s) +
      input.feedforward_torque_nm;
  result.position_iq_a =
      std::clamp(torque_nm, -config_.max_torque_nm, config_.max_torque_nm) *
      inv_kt_;
  result.valid = true;
  return result;
}

bool Servo::CommitOuterResult(const ServoOuterResult& result) {
  if (!result.valid) {
    if (result.reset_required) {
      Reset();
    }
    return false;
  }
  if (result.update_velocity_target) {
    outer_integral_nm_ = result.outer_integral_nm;
    outer_velocity_target_turns_s_ = result.outer_velocity_target_turns_s;
  }
  position_iq_a_ = result.position_iq_a;
  return true;
}

bool Servo::StepOuter(const ServoPositionInput& input, float dt_s) {
  return CommitOuterResult(ComputeOuter(input, CaptureOuterSnapshot(), dt_s));
}

#if defined(__arm__)
__attribute__((noinline))
#endif
bool Servo::StepImpedance(const ServoImpedanceInput& input) {
  return CommitOuterResult(ComputeImpedance(input, CaptureOuterSnapshot()));
}

// Release 的电流 PI 须融合进 SRAM 采样钩子；计算和保护判据仍与主机接口一致。
#if defined(PHASECHORD_RELEASE_FAST_LOOP) && defined(__clang__)
[[gnu::always_inline]]
#endif
ServoCurrentOutput Servo::StepCurrent(const ServoCurrentInput& input,
                                      float dt_s) {
  ServoCurrentOutput output{};
  if (!config_valid_ || mode_ == ServoMode::kDisabled ||
      ((mode_ == ServoMode::kPosition || mode_ == ServoMode::kImpedance) &&
       !(config_.torque_constant_nm_per_a > 0.0f))) {
    return output;
  }

  const float bus_v = input.bus_voltage_v;
  const auto& sample = input.sample_angle;
  const auto& pwm = input.pwm_angle;
  const float base_iq_a =
      mode_ == ServoMode::kPosition || mode_ == ServoMode::kImpedance
          ? position_iq_a_
          : input.command_iq_a;
  // 最坏情况下两相补偿符号相反，先预留 2 ×
  // deadtime_comp_v，避免后级占空比削顶绕过积分回算。
#if PHASECHORD_CACHE_MODULATION
  if (bus_v != modulation_bus_v_) {
    const float usable_span_v = (1.0f - 2.0f * config_.min_duty) * bus_v -
                                2.0f * config_.deadtime_comp_v;
    if (!(usable_span_v > 0.0f)) {
      Reset();
      return output;
    }
    modulation_inv_bus_v_ = 1.0f / bus_v;
    modulation_max_v_ = usable_span_v * kInvSqrt3;
    modulation_max_v_sq_ = modulation_max_v_ * modulation_max_v_;
    modulation_bus_v_ = bus_v;
  }
#else
  const float usable_span_v = (1.0f - 2.0f * config_.min_duty) * bus_v -
                              2.0f * config_.deadtime_comp_v;
  if (!(usable_span_v > 0.0f)) { Reset(); return output; }
#endif

  // 幅值不变 Clarke：Iα = Ia，Iβ = (Ia + 2Ib)/√3；Park 使用采样时刻角度。
  const float alpha_a = input.phase_a_a;
  const float beta_a = (input.phase_a_a + 2.0f * input.phase_b_a) * kInvSqrt3;
  output.id_a = sample.cos_theta * alpha_a + sample.sin_theta * beta_a;
  output.iq_a = sample.cos_theta * beta_a - sample.sin_theta * alpha_a;

  cogging_iq_a_ = mode_ == ServoMode::kImpedance ? 0.0f : input.cogging_iq_a;
  const float requested_iq_a = base_iq_a + cogging_iq_a_;
  output.iq_target_a = std::clamp(requested_iq_a, min_iq_a_, max_iq_a_);
  output.current_limited = requested_iq_a != output.iq_target_a;

  // 当前伺服固定 d 轴目标为零。
  const float d_error_a = output.id_a;
  const float q_error_a = output.iq_a - output.iq_target_a;
  const float d_p_v = config_.d_gains.kp_v_per_a * d_error_a;
  const float q_p_v = config_.q_gains.kp_v_per_a * q_error_a;
  float d_feedforward_v = 0.0f;
  float q_feedforward_v = 0.0f;
  // 电阻前馈用限幅后的 Iq 目标；电感交叉项用实测 dq 电流；反电势项用有符号 ωe。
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
  d_feedforward_v += input.injection_d_v;
  q_feedforward_v += input.injection_q_v;
  const float requested_d_v = d_feedforward_v +
      ApplyCurrentPi(d_error_a, config_.d_gains, d_p_v, d_integral_v_, dt_s);
  const float requested_q_v = q_feedforward_v +
      ApplyCurrentPi(q_error_a, config_.q_gains, q_p_v, q_integral_v_, dt_s);

  const float min_duty = config_.min_duty;
  // 幅值不变变换下，相电压幅值上限为上述余量 / √3。
#if PHASECHORD_CACHE_MODULATION
  const float max_v = modulation_max_v_;
  const float max_v_sq = modulation_max_v_sq_;
#else
  const float max_v = usable_span_v * kInvSqrt3;
  const float max_v_sq = max_v * max_v;
#endif
  output.vd_v = requested_d_v;
  output.vq_v = requested_q_v;
  // D 轴优先，Q 轴只能使用电压圆内的剩余额度。
  if (requested_d_v * requested_d_v + requested_q_v * requested_q_v >= max_v_sq) {
    output.vd_v = std::clamp(requested_d_v, -max_v, max_v);
    const float max_q_v = std::sqrt(std::max(0.0f, max_v_sq - output.vd_v * output.vd_v));
    output.vq_v = std::clamp(requested_q_v, -max_q_v, max_q_v);
  }
  output.voltage_limited = output.vd_v != requested_d_v || output.vq_v != requested_q_v;
  if (config_.use_cascade && mode_ == ServoMode::kPosition) {
    if (q_error_a < 0.0f && output.vq_v < requested_q_v) {
      iq_voltage_limit_ = IqVoltageLimit::kIncrease;
    } else if (q_error_a > 0.0f && output.vq_v > requested_q_v) {
      iq_voltage_limit_ = IqVoltageLimit::kDecrease;
    } else {
      iq_voltage_limit_ = IqVoltageLimit::kNone;
    }
  }
  // 这里只回算 dq 限压后的电压；后续每相补偿与最终占空比削顶不参与回算。
  TrackLimitedVoltage(requested_d_v, output.vd_v, d_p_v, d_feedforward_v, max_v, d_integral_v_);
  TrackLimitedVoltage(requested_q_v, output.vq_v, q_p_v, q_feedforward_v, max_v, q_integral_v_);

  const float alpha_v = pwm.cos_theta * output.vd_v - pwm.sin_theta * output.vq_v;
  const float beta_v = pwm.sin_theta * output.vd_v + pwm.cos_theta * output.vq_v;
#if PHASECHORD_CACHE_MODULATION
  const float inv_bus_v = modulation_inv_bus_v_;
#else
  const float inv_bus_v = 1.0f / bus_v;
#endif
  // 以死区电压幅值为渐近上限，过零连续，不用电流符号直接阶跃。
  const auto compensate = [&](float current) {
    if (config_.deadtime_comp_v == 0.0f) { return 0.0f; }
    return config_.deadtime_comp_v * current / (std::abs(current) + config_.deadtime_blend_a);
  };
  const float a = (alpha_v + compensate(input.phase_a_a)) * inv_bus_v;
  const float b = (-0.5f * alpha_v + kSqrt3Over2 * beta_v + compensate(input.phase_b_a)) * inv_bus_v;
  const float c = (-0.5f * alpha_v - kSqrt3Over2 * beta_v +
                   compensate(-input.phase_a_a - input.phase_b_a)) * inv_bus_v;
  // 注入共模偏置使三相占空比居中，最大化线性调制范围。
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
