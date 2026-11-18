#pragma once

namespace phasechord {

enum class ServoMode { kDisabled, kCurrent, kPosition };

struct ServoCurrentGains {
  float kp_v_per_a = 0.0f;
  float ki_v_per_a_s = 0.0f;

  static ServoCurrentGains FromBandwidthHz(float phase_resistance_ohm,
                                           float phase_inductance_h,
                                           float bandwidth_hz);
};

struct ServoConfig {
  ServoCurrentGains d_gains{};
  ServoCurrentGains q_gains{};
  float max_current_a = 0.0f;
  float min_duty = 0.0f;  // Symmetric duty interval [min_duty, 1 - min_duty].
  float torque_constant_nm_per_a = 0.0f;
  float max_torque_nm = 0.0f;
  float position_kp = 0.0f;  // N·m / turn
  float position_ki = 0.0f;  // N·m / (turn · s)
  float position_kd = 0.0f;  // N·m / (turn / s)
  float position_integral_limit_nm = 0.0f;
  float deadtime_comp_v = 0.0f;
  float deadtime_blend_a = 0.1f;
  float phase_resistance_ohm = 0.0f;
  float phase_inductance_h = 0.0f;
  float back_emf_v_per_rad_s = 0.0f;  // Phase peak V per electrical rad/s.
  bool enable_resistance_feedforward = false;
  bool enable_inductance_feedforward = false;
  bool enable_back_emf_feedforward = false;
  float inertia_kg_m2 = 0.0f;
  float friction_positive_nm = 0.0f;
  float friction_negative_nm = 0.0f;
  float friction_blend_turns_s = 0.01f;
};

struct ServoSinCos {
  float sin_theta;
  float cos_theta;
};

struct ServoCurrentInput {
  float phase_a_a;
  float phase_b_a;  // The simultaneous third phase is -phase_a_a - phase_b_a.
  ServoSinCos sample_angle;
  ServoSinCos pwm_angle;
  float bus_voltage_v;
  float command_iq_a;
  float cogging_iq_a;
  float electrical_velocity_rad_s = 0.0f;
};

struct ServoPositionInput {
  float position_error_turns;  // Measured minus desired, on the motor axis.
  float measured_velocity_turns_s;
  float desired_velocity_turns_s;
  float feedforward_torque_nm;
  float desired_acceleration_turns_s2 = 0.0f;
};

struct ServoCurrentOutput {
  float id_a = 0.0f;
  float iq_a = 0.0f;
  float iq_target_a = 0.0f;
  float vd_v = 0.0f;
  float vq_v = 0.0f;
  float duty_a = 0.5f;
  float duty_b = 0.5f;
  float duty_c = 0.5f;
  bool current_limited = false;
  bool voltage_limited = false;
  bool valid = false;
};

class Servo {
 public:
  static constexpr float kCurrentPeriodS = 1.0f / 20000.0f;
  static constexpr float kPositionPeriodS = 1.0f / 1000.0f;

  explicit Servo(const ServoConfig& config);

  void SetMode(ServoMode mode);
  void Reset();  // Clears controller state and the held outer-loop target.

  // Tighten the configured Iq bounds, including cogging. Both bounds include zero.
  void SetCurrentLimits(float min_a, float max_a);

  // Call at 1 kHz in position mode, before its corresponding current step.
  bool StepOuter(const ServoPositionInput& input, float dt_s = kPositionPeriodS);

  // Call at 20 kHz with a fresh sample and both commutation angles.
  ServoCurrentOutput StepCurrent(const ServoCurrentInput& input, float dt_s = kCurrentPeriodS);

 private:
  ServoConfig config_;
  bool config_valid_;
  ServoMode mode_ = ServoMode::kDisabled;
  float d_integral_v_ = 0.0f;
  float q_integral_v_ = 0.0f;
  float position_integral_nm_ = 0.0f;
  float position_iq_a_ = 0.0f;
  float cogging_iq_a_ = 0.0f;
  float min_iq_a_;
  float max_iq_a_;
};

}  // namespace phasechord
