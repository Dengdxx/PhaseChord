/** @file servo_test.cpp
 *  @brief 验证 dq 变换、电流 PI、前馈、q 轴电压注入、位置
 * PID、串联外环、阻抗外环及输入校验。
 */

#include "motor/servo.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace {

constexpr float kSqrt3 = 1.7320508076f;

using phasechord::Servo;
using phasechord::ServoConfig;
using phasechord::ServoCurrentInput;
using phasechord::ServoImpedanceInput;
using phasechord::ServoMode;
using phasechord::ServoPositionInput;

void Check(bool condition, const char* description) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", description);
    std::exit(EXIT_FAILURE);
  }
}

void Near(float value, float expected, const char* description) {
  if (!(std::abs(value - expected) <= 3e-5f)) {
    std::fprintf(stderr, "%s: got %.8g, expected %.8g\n", description,
                 static_cast<double>(value), static_cast<double>(expected));
    std::exit(EXIT_FAILURE);
  }
}

ServoCurrentInput CurrentInput(float bus_v) {
  return {0.0f, 0.0f, {0.0f, 1.0f}, {0.0f, 1.0f}, bus_v, 0.0f, 0.0f};
}

void TestUpstreamCurrentEquations() {
  ServoConfig config{};
  config.d_gains = {2.0f, 600.0f};
  config.q_gains = {1.5f, 3400.0f};
  config.max_current_a = 6.0f;
  config.min_duty = 0.1f;
  Servo servo(config);
  servo.SetMode(ServoMode::kCurrent);

  ServoCurrentInput samples[] = {
      {0.4f, -0.1f, {0.6f, 0.8f}, {0.0f, 1.0f}, 24.0f, 1.5f, 0.0f},
      {1.2f, 1.1f, {0.0f, 1.0f}, {0.6f, 0.8f}, 7.0f, 5.0f, 0.0f},
      {3.0f, -1.5f, {0.0f, 1.0f}, {0.6f, 0.8f}, 7.0f, 5.0f, 0.0f},
      {0.1f, 0.2f, {-0.8f, 0.6f}, {0.0f, 1.0f}, 9.0f, -2.0f, 0.0f},
  };

  float d_integral = 0.0f;
  float q_integral = 0.0f;
  for (const auto& sample : samples) {
    // moteus DqTransform 按三相电流展开乘积。
    const float a = sample.phase_a_a;
    const float b = sample.phase_b_a;
    const float c = -a - b;
    const float s = sample.sample_angle.sin_theta;
    const float co = sample.sample_angle.cos_theta;
    const float d = (2.0f / 3.0f) *
        (a * co + (kSqrt3 * 0.5f * s - 0.5f * co) * b +
         (-kSqrt3 * 0.5f * s - 0.5f * co) * c);
    const float q = (2.0f / 3.0f) *
        (-a * s - (-kSqrt3 * 0.5f * co - 0.5f * s) * b -
         (kSqrt3 * 0.5f * co - 0.5f * s) * c);

    // 简化 SimplePI 与 ISR_DoCurrent，上游电压前馈置零。
    const float q_error = q - sample.command_iq_a;
    // 与 Servo::StepCurrent 的默认周期一致，按 20 kHz 积分。
    d_integral += d * config.d_gains.ki_v_per_a_s / 20000.0f;
    q_integral += q_error * config.q_gains.ki_v_per_a_s / 20000.0f;
    const float d_p = d * config.d_gains.kp_v_per_a;
    const float q_p = q_error * config.q_gains.kp_v_per_a;
    const float vd_request = -d_p - d_integral;
    const float vq_request = -q_p - q_integral;
    const float max_v = (0.5f - config.min_duty) * (2.0f / kSqrt3) *
        sample.bus_voltage_v;
    const float vd = std::clamp(vd_request, -max_v, max_v);
    // D 轴饱和时因子精确为零，避免平方差的 FMA 舍入残差被开方放大。
    const float max_q = std::sqrt((max_v - vd) * (max_v + vd));
    const float vq = std::clamp(vq_request, -max_q, max_q);
    if (vd != vd_request) { d_integral = -vd - d_p; }
    if (vq != vq_request) { q_integral = -vq - q_p; }
    d_integral = std::clamp(d_integral, -max_v, max_v);
    q_integral = std::clamp(q_integral, -max_v, max_v);

    const auto output = servo.StepCurrent(sample);
    Check(output.valid, "current step valid");
    Near(output.id_a, d, "measured Id");
    Near(output.iq_a, q, "measured Iq");
    Near(output.vd_v, vd, "D-axis first voltage limit and PI");
    Near(output.vq_v, vq, "Q-axis uses remaining voltage headroom");
    Check(output.voltage_limited == (vd_request != vd || vq_request != vq),
          "actual voltage clipping reported");
  }
}

void TestModulationAndDualAngle() {
  // 采样角与 PWM 角分离：测量用采样时刻角度，调制用 PWM 中点角度。
  ServoConfig config{};
  config.q_gains.kp_v_per_a = 1.0f;
  config.max_current_a = 100.0f;
  config.min_duty = 0.1f;
  Servo servo(config);
  servo.SetMode(ServoMode::kCurrent);
  auto input = CurrentInput(15.0f);
  input.phase_a_a = 2.0f;
  input.phase_b_a = -1.0f;
  input.sample_angle = {1.0f, 0.0f};
  auto output = servo.StepCurrent(input);
  Near(output.id_a, 0.0f, "sampling angle rotates current out of D");
  Near(output.iq_a, -2.0f, "sampling angle gives negative Q current");
  Near(output.vq_v, 2.0f, "negative measured Q produces positive Q voltage");
  Near(output.duty_a, 0.5f, "zero PWM angle puts Q voltage on phases B/C");
  Near((output.duty_b - output.duty_c) * input.bus_voltage_v,
       2.0f * kSqrt3, "line voltage in volts");

  input.pwm_angle = {1.0f, 0.0f};
  output = servo.StepCurrent(input);
  Near(output.iq_a, -2.0f, "changing output angle preserves measured current");
  Near((output.duty_a - output.duty_b) * input.bus_voltage_v,
       -3.0f, "positive PWM rotation maps Q onto negative phase A");
  Near(output.duty_b, output.duty_c, "equal line voltages in phases B and C");

  input.pwm_angle = {0.0f, 1.0f};
  input.command_iq_a = 20.0f;
  output = servo.StepCurrent(input);
  Near(output.vq_v, 12.0f / kSqrt3, "duty margin defines voltage headroom");
  Near(output.duty_b, 0.9f, "upper duty endpoint");
  Near(output.duty_c, 0.1f, "lower duty endpoint");
}

void TestCurrentRecovery() {
  // 电压饱和后，反算积分项使下一步能立即退出饱和。
  ServoConfig config{};
  config.q_gains = {1.0f, 5000.0f};
  config.max_current_a = 10.0f;
  Servo servo(config);
  servo.SetMode(ServoMode::kCurrent);
  auto input = CurrentInput(4.0f * kSqrt3);
  input.command_iq_a = 1.0f;
  for (int i = 0; i < 100; ++i) {
    servo.StepCurrent(input);
  }
  Near(servo.StepCurrent(input).vq_v, 4.0f, "steady saturated Q voltage");
  input.command_iq_a = 0.0f;
  Near(servo.StepCurrent(input).vq_v, 3.0f, "saturation back-calculates the I term");
  input.command_iq_a = -1.0f;
  for (int i = 0; i < 7; ++i) {
    servo.StepCurrent(input);
  }
  const auto reversed = servo.StepCurrent(input);
  Near(reversed.vq_v, 0.0f, "PI unwinds after an error reversal");
  Near(servo.StepCurrent(input).vq_v, -0.25f, "Q voltage follows the reversal");
}

void TestVoltageFeedforward() {
  ServoConfig config{};
  config.max_current_a = 5.0f;
  config.phase_resistance_ohm = 0.5f;
  config.phase_inductance_h = 0.005f;
  config.back_emf_v_per_rad_s = 0.01f;
  auto input = CurrentInput(24.0f);
  input.phase_a_a = 2.0f;
  input.phase_b_a = 0.5f * kSqrt3 - 1.0f;  // 注入 Id = 2 A、Iq = 1 A。
  input.command_iq_a = 4.0f;
  input.cogging_iq_a = 0.5f;
  input.electrical_velocity_rad_s = 100.0f;

  Servo baseline(config);
  baseline.SetMode(ServoMode::kCurrent);
  Near(baseline.StepCurrent(input).vq_v, 0.0f, "voltage feedforward defaults off");

  config.enable_resistance_feedforward = true;
  config.enable_inductance_feedforward = true;
  config.enable_back_emf_feedforward = true;
  Servo servo(config);
  servo.SetMode(ServoMode::kCurrent);
  servo.SetCurrentLimits(-5.0f, 3.0f);
  auto output = servo.StepCurrent(input);
  Near(output.iq_target_a, 3.0f, "directional limit applies after cogging");
  Near(output.vd_v, -0.5f, "D cross-coupling uses measured Iq");
  Near(output.vq_v, 3.5f, "Q feedforward combines limited target, measured Id and back-EMF");
  input.electrical_velocity_rad_s = -100.0f;
  output = servo.StepCurrent(input);
  Near(output.vd_v, 0.5f, "D cross-coupling reverses with speed");
  Near(output.vq_v, -0.5f, "speed-dependent Q terms reverse independently of resistive drop");
  input.electrical_velocity_rad_s = std::numeric_limits<float>::quiet_NaN();
  Check(!servo.StepCurrent(input).valid, "speed-dependent feedforward requires valid electrical velocity");

  config.phase_resistance_ohm = 3.0f;
  config.q_gains = {1.0f, 5000.0f};
  Servo saturated(config);
  saturated.SetMode(ServoMode::kCurrent);
  input = CurrentInput(4.0f * kSqrt3);
  input.command_iq_a = 1.0f;
  output = saturated.StepCurrent(input);
  Near(output.vq_v, 4.0f, "PI plus feedforward share the voltage limit");
  Check(output.voltage_limited, "combined clipping is reported");
  input.command_iq_a = 0.0f;
  Near(saturated.StepCurrent(input).vq_v, 0.0f, "back calculation accounts for feedforward voltage");
}

void TestPositionAndModeReset() {
  // 模式切换只清控制器状态；同一模式的重复设置保留积分。
  ServoConfig config{};
  config.q_gains.ki_v_per_a_s = 1000.0f;
  config.max_current_a = 4.0f;
  config.max_torque_nm = 3.0f;
  config.torque_constant_nm_per_a = 0.5f;
  config.position_kp = 4.0f;
  config.position_ki = 10.0f;
  config.position_kd = 0.5f;
  config.position_integral_limit_nm = 0.5f;
  Servo servo(config);
  auto input = CurrentInput(24.0f);
  Check(!servo.StepCurrent(input).valid, "disabled mode returns neutral invalid output");

  servo.SetMode(ServoMode::kPosition);
  servo.StepOuter({-0.25f, 0.5f, 1.5f, 0.2f});
  input.command_iq_a = 100.0f;
  input.cogging_iq_a = 0.25f;
  auto output = servo.StepCurrent(input);
  Near(output.iq_target_a, (1.0f + 0.5f + 0.0025f + 0.2f) / 0.5f + 0.25f,
       "position PD, velocity command, integral, feedforward and Kt");
  const float first_vq = output.vq_v;
  servo.SetMode(ServoMode::kPosition);
  Near(servo.StepCurrent(input).vq_v, 2.0f * first_vq, "same mode preserves current integral");

  servo.SetMode(ServoMode::kCurrent);
  input.command_iq_a = 5.0f;
  input.cogging_iq_a = -2.0f;
  output = servo.StepCurrent(input);
  Near(output.iq_target_a, 3.0f, "cogging is added once before the current clamp");
  Near(output.vq_v, 0.15f, "mode change clears previous current integral");
  input.cogging_iq_a = 2.0f;
  output = servo.StepCurrent(input);
  Near(output.iq_target_a, 4.0f, "combined Iq is limited");
  Check(output.current_limited, "current clipping reported");

  servo.SetMode(ServoMode::kPosition);
  input.cogging_iq_a = 0.0f;
  Near(servo.StepCurrent(input).iq_target_a, 0.0f, "mode change clears held position target");
  servo.StepOuter({0.0f, 0.0f, 0.0f, 0.0f});
  output = servo.StepCurrent(input);
  Near(output.iq_target_a, 0.0f, "mode change clears position integral");
  Near(output.vq_v, 0.0f, "mode change clears Q voltage integral");
}

void TestPositionLimits() {
  // 位置积分在力矩/电流预算内累积，超限时冻结或回退。
  ServoConfig config{};
  config.max_current_a = 4.0f;
  config.max_torque_nm = 1.0f;
  config.torque_constant_nm_per_a = 0.5f;
  config.position_ki = 2000.0f;
  config.position_integral_limit_nm = 10.0f;
  Servo servo(config);
  servo.SetMode(ServoMode::kPosition);
  auto input = CurrentInput(24.0f);
  for (int i = 0; i < 4; ++i) {
    servo.StepOuter({-1.0f, 0.0f, 0.0f, 0.0f});
    Near(servo.StepCurrent(input).iq_target_a, 2.0f, "outer integration reaches the torque limit");
  }
  servo.StepOuter({0.25f, 0.0f, 0.0f, 0.0f});
  Near(servo.StepCurrent(input).iq_target_a, 1.0f, "torque-limited integral unwinds");

  servo.Reset();
  input.cogging_iq_a = 3.5f;
  servo.StepCurrent(input);
  for (int i = 0; i < 4; ++i) {
    servo.StepOuter({-1.0f, 0.0f, 0.0f, 0.0f});
    Near(servo.StepCurrent(input).iq_target_a, 4.0f, "cogging uses the same current budget");
  }
  servo.StepOuter({0.25f, 0.0f, 0.0f, 0.0f});
  Near(servo.StepCurrent(input).iq_target_a, 3.0f, "cogging-limited integral unwinds");

  servo.Reset();
  input.cogging_iq_a = 7.0f;
  servo.StepCurrent(input);
  servo.StepOuter({-1.0f, 0.0f, 0.0f, 0.0f});
  const auto oversized_cogging = servo.StepCurrent(input);
  Near(oversized_cogging.iq_target_a, 4.0f, "oversized cogging is limited without torque headroom");
  Check(oversized_cogging.current_limited, "oversized cogging reports clipping");
  input.cogging_iq_a = 0.0f;
  Near(servo.StepCurrent(input).iq_target_a, 0.0f, "positive integral stayed frozen");

  input.cogging_iq_a = 7.0f;
  servo.StepCurrent(input);
  servo.StepOuter({0.25f, 0.0f, 0.0f, 0.0f});
  input.cogging_iq_a = 0.0f;
  Near(servo.StepCurrent(input).iq_target_a, -1.0f, "negative integral reduces saturation");
}

void TestPositionFeedforwardAndDirectionalLimits() {
  // 惯量前馈使用机械角加速度：N·m = J × 2π × accel(turn/s²)。
  ServoConfig config{};
  config.max_current_a = 5.0f;
  config.max_torque_nm = 3.0f;
  config.torque_constant_nm_per_a = 0.5f;
  config.inertia_kg_m2 = 0.1f;
  config.friction_positive_nm = 0.15f;
  config.friction_negative_nm = 0.3f;
  config.friction_blend_turns_s = 0.02f;
  config.position_ki = 2000.0f;
  config.position_integral_limit_nm = 3.0f;
  Servo servo(config);
  servo.SetMode(ServoMode::kPosition);
  auto input = CurrentInput(24.0f);
  servo.StepOuter({0.0f, 0.0f, 1.0f, 0.1f, 2.0f});
  Near(servo.StepCurrent(input).iq_target_a, (0.1f + 0.15f + 0.4f * 3.141592654f) / 0.5f,
       "inertia uses mechanical radians and sums with friction and external torque");
  servo.StepOuter({0.0f, 0.0f, -0.01f, 0.0f});
  Near(servo.StepCurrent(input).iq_target_a, -0.3f, "negative friction blends through zero");
  servo.StepOuter({0.0f, 0.0f, 0.01f, 0.0f});
  Near(servo.StepCurrent(input).iq_target_a, 0.15f, "positive friction blends through zero");
  servo.StepOuter({0.0f, 0.0f, 0.0f, 0.0f});
  Near(servo.StepCurrent(input).iq_target_a, 0.0f, "no friction feedforward at rest");

  servo.SetCurrentLimits(-0.5f, 0.0f);
  input.cogging_iq_a = 0.2f;
  Check(servo.StepCurrent(input).current_limited, "directional clamp includes cogging at zero allowance");
  for (int i = 0; i < 4; ++i) {
    servo.StepOuter({1.0f, 0.0f, 0.0f, 0.0f});
    Near(servo.StepCurrent(input).iq_target_a, -0.5f, "outer integration uses directional current limit");
  }
  servo.SetCurrentLimits(-5.0f, 5.0f);
  servo.StepOuter({0.0f, 0.0f, 0.0f, 0.0f});
  Near(servo.StepCurrent(input).iq_target_a, -0.5f, "restored limit reveals no outer windup");
}

void TestCascadePositionAndVelocity() {
  ServoConfig config{};
  config.max_current_a = 4.0f;
  config.max_torque_nm = 1.0f;
  config.torque_constant_nm_per_a = 0.5f;
  config.use_cascade = true;
  config.cascade_position_kp = 4.0f;
  config.velocity_kp = 0.1f;
  config.velocity_ki = 10.0f;
  Servo servo(config);
  servo.SetMode(ServoMode::kPosition);
  auto current = CurrentInput(24.0f);
  ServoPositionInput outer{-0.5f, 0.25f, 0.5f, 0.05f, 0.0f, true, 1.0f};
  Check(servo.StepOuter(outer), "accept cascade position reference");
  Near(servo.StepCurrent(current).iq_target_a, 0.265f,
       "position plus planner velocity feeds bounded velocity PI");
  Near(servo.outer_velocity_target_turns_s(), 1.0f,
       "outer target reports velocity after position correction and limiting");

  servo.Reset();
  Near(servo.outer_velocity_target_turns_s(), 0.0f,
       "reset clears the effective velocity target");
  outer.position_error_turns = std::numeric_limits<float>::quiet_NaN();
  outer.track_position = false;
  outer.velocity_limit_turns_s = 0.0f;
  Check(servo.StepOuter(outer),
        "accept direct velocity without position input");
  Near(servo.StepCurrent(current).iq_target_a, 0.155f,
       "direct velocity bypasses position correction and keeps feedforward");
  Near(servo.outer_velocity_target_turns_s(), 0.5f,
       "direct velocity exposes the planner reference to the velocity PI");

  outer.measured_velocity_turns_s = outer.desired_velocity_turns_s =
      outer.feedforward_torque_nm = 0.0f;
  Check(servo.StepOuter(outer), "accept a zero velocity command");
  Near(servo.StepCurrent(current).iq_target_a, 0.005f,
       "zero velocity preserves the previously accumulated PI term");
  servo.SetMode(ServoMode::kCurrent);
  servo.SetMode(ServoMode::kPosition);
  Check(servo.StepOuter(outer), "restart the cascade after changing mode");
  Near(servo.StepCurrent(current).iq_target_a, 0.0f,
       "mode change clears the velocity integral");

  outer.track_position = true;
  outer.position_error_turns = -0.5f;
  Check(!servo.StepOuter(outer), "position cascade requires a velocity limit");
  Near(servo.StepCurrent(current).iq_target_a, 0.0f,
       "invalid position cascade clears the held current target");
  Near(servo.outer_velocity_target_turns_s(), 0.0f,
       "invalid outer input clears the previous velocity target");
}

void TestCascadeAntiWindup() {
  ServoConfig config{};
  config.max_current_a = 8.0f;
  config.max_torque_nm = 2.0f;
  config.torque_constant_nm_per_a = 0.5f;
  config.use_cascade = true;
  config.velocity_kp = 0.4f;
  config.velocity_ki = 1000.0f;
  Servo servo(config);
  servo.SetMode(ServoMode::kPosition);
  servo.SetCurrentLimits(-3.0f, 1.0f);
  auto current = CurrentInput(24.0f);
  current.cogging_iq_a = 0.75f;
  servo.StepCurrent(current);
  ServoPositionInput outer{0.0f, 0.0f, 1.0f, 0.0f, 0.0f, false};
  for (int i = 0; i < 10; ++i) {
    Check(servo.StepOuter(outer), "update the current-limited velocity PI");
    const auto output = servo.StepCurrent(current);
    Near(output.iq_target_a, 1.0f,
         "cogging shares the directional current limit");
    Check(output.current_limited,
          "preserve shared current clipping indication");
  }

  current.cogging_iq_a = 0.0f;
  servo.StepCurrent(current);
  outer.desired_velocity_turns_s = 0.0f;
  Check(servo.StepOuter(outer), "release the saturated velocity command");
  Near(servo.StepCurrent(current).iq_target_a, 0.0f,
       "velocity integral stays frozen with no remaining current headroom");
  outer.desired_velocity_turns_s = -0.5f;
  Check(servo.StepOuter(outer), "reverse the velocity command");
  Near(servo.StepCurrent(current).iq_target_a, -1.4f,
       "current request follows the reversed velocity without windup");

  servo.Reset();
  servo.SetCurrentLimits(-8.0f, 8.0f);
  outer.desired_velocity_turns_s = 10.0f;
  Check(servo.StepOuter(outer), "update the torque-limited velocity PI");
  Near(servo.StepCurrent(current).iq_target_a, 4.0f,
       "velocity PI output obeys the separate torque limit");
  outer.desired_velocity_turns_s = 0.0f;
  Check(servo.StepOuter(outer), "release the torque-limited velocity command");
  Near(servo.StepCurrent(current).iq_target_a, 0.0f,
       "torque clipping freezes the velocity integral");
}

ServoConfig CascadeVoltageLimitConfig() {
  ServoConfig config{};
  config.max_current_a = 8.0f;
  config.max_torque_nm = 2.0f;
  config.torque_constant_nm_per_a = 0.5f;
  config.use_cascade = true;
  config.velocity_kp = 0.1f;
  config.velocity_ki = 10.0f;
  config.q_gains.kp_v_per_a = 20.0f;
  return config;
}

void TestCascadeVoltageAntiWindup() {
  for (const float direction : {1.0f, -1.0f}) {
    Servo servo(CascadeVoltageLimitConfig());
    servo.SetMode(ServoMode::kPosition);
    auto current = CurrentInput(1.0f);
    ServoPositionInput outer{0.0f, 0.0f, direction, 0.0f, 0.0f, false};
    Check(servo.StepOuter(outer), "request torque before Q voltage clips");
    const auto first = servo.StepCurrent(current);
    Check(first.voltage_limited && !first.current_limited,
          "the Q voltage limit binds before the Iq limit");
    Near(first.iq_target_a, direction * 0.22f, "initial Iq request");

    for (int i = 0; i < 10; ++i) {
      Check(servo.StepOuter(outer), "run the voltage-limited outer loop");
      const auto output = servo.StepCurrent(current);
      Check(output.voltage_limited && !output.current_limited,
            "current limit stays inactive while Q voltage clips");
      Near(output.iq_target_a, first.iq_target_a,
           "Q clipping blocks integration deeper into saturation");
    }
    outer.desired_velocity_turns_s = -direction * 0.5f;
    Check(servo.StepOuter(outer), "reverse while Q voltage is limited");
    Near(servo.StepCurrent(current).iq_target_a, -direction * 0.09f,
         "reversal can unwind the saturated velocity integral");

    servo.Reset();
    Check(servo.StepOuter(outer), "update after resetting old Q limit");
    Near(servo.StepCurrent(current).iq_target_a, -direction * 0.11f,
         "reset clears voltage saturation history");

    current.bus_voltage_v = 24.0f;
    Check(!servo.StepCurrent(current).voltage_limited,
          "the restored bus voltage releases the Q limit");
    Check(servo.StepOuter(outer), "update after voltage headroom returns");
    Near(servo.StepCurrent(current).iq_target_a, -direction * 0.12f,
         "velocity integration resumes once Q stops clipping");
  }
}

void TestCascadeVelocityIntegralLimit() {
  struct Case {
    float limit_nm;
    float expected_iq_a;
    const char* name;
  };
  const Case cases[]{
      {0.4f, 0.8f, "velocity integral stops at velocity_integral_limit_nm"},
      {0.0f, 2.0f, "zero velocity integral limit falls back to torque_limit"},
      {2.5f, 2.0f,
       "velocity integral limit above torque_limit clamps to torque_limit"},
  };
  for (const auto& c : cases) {
    ServoConfig config{};
    config.max_current_a = 8.0f;
    config.max_torque_nm = 1.0f;
    config.torque_constant_nm_per_a = 0.5f;
    config.use_cascade = true;
    config.velocity_kp = 0.0f;
    config.velocity_ki = 1000.0f;
    config.velocity_integral_limit_nm = c.limit_nm;
    Servo servo(config);
    servo.SetMode(ServoMode::kPosition);
    const auto current = CurrentInput(24.0f);
    ServoPositionInput outer{0.0f, 0.0f, 1.0f, 0.0f, 0.0f, false};
    for (int i = 0; i < 5; ++i) {
      Check(servo.StepOuter(outer), "saturate cascade velocity integral");
      servo.StepCurrent(current);
    }
    outer.desired_velocity_turns_s = 0.0f;
    Check(servo.StepOuter(outer), "read held velocity integral torque");
    Near(servo.StepCurrent(current).iq_target_a, c.expected_iq_a, c.name);
  }
}

void TestCascadeIgnoresUnrelatedVoltageLimit() {
  auto config = CascadeVoltageLimitConfig();
  config.d_gains.kp_v_per_a = 2.0f;
  config.q_gains = {};
  Servo d_limited(config);
  d_limited.SetMode(ServoMode::kPosition);
  auto current = CurrentInput(1.0f);
  current.phase_a_a = 0.5f;
  current.phase_b_a = -0.25f;
  ServoPositionInput outer{0.0f, 0.0f, 1.0f, 0.0f, 0.0f, false};
  Check(d_limited.StepOuter(outer), "request Iq with D-only limiting");
  const auto first_d = d_limited.StepCurrent(current);
  Check(first_d.voltage_limited && first_d.vq_v == 0.0f,
        "voltage clipping affects only the D request");
  Check(d_limited.StepOuter(outer), "update under D-only clipping");
  Near(d_limited.StepCurrent(current).iq_target_a, 0.24f,
       "D-only clipping does not freeze the velocity integral");

  config.enable_back_emf_feedforward = true;
  config.back_emf_v_per_rad_s = 1.0f;
  Servo following_iq(config);
  following_iq.SetMode(ServoMode::kPosition);
  current = CurrentInput(1.0f);
  current.electrical_velocity_rad_s = 1.0f;
  const auto first_q = following_iq.StepCurrent(current);
  Check(first_q.voltage_limited && first_q.iq_a == first_q.iq_target_a,
        "Q feedforward clips with no Iq tracking error");
  Check(following_iq.StepOuter(outer), "new torque command after Q limiting");
  Near(following_iq.StepCurrent(current).iq_target_a, 0.22f,
       "Q clipping with the Iq target met does not freeze integration");
}

void TestInvalidInputs() {
  // 非法输入返回无效输出并清空积分，恢复后从零重新积分。
  ServoConfig config{};
  config.max_current_a = 5.0f;
  config.q_gains.ki_v_per_a_s = 1000.0f;
  Servo servo(config);
  servo.SetMode(ServoMode::kCurrent);
  auto input = CurrentInput(24.0f);
  input.command_iq_a = 1.0f;
  Near(servo.StepCurrent(input).vq_v, 0.05f, "first Q integral update");
  Near(servo.StepCurrent(input).vq_v, 0.1f, "second Q integral update");
  input.phase_a_a = std::numeric_limits<float>::quiet_NaN();
  const auto invalid_current = servo.StepCurrent(input);
  Check(!invalid_current.valid, "reject nonfinite phase current");
  Near(invalid_current.duty_a, 0.5f, "invalid current returns neutral duty");
  input.phase_a_a = 0.0f;
  Near(servo.StepCurrent(input).vq_v, 0.05f, "recover after bad current with reset integral");
  input.command_iq_a = std::numeric_limits<float>::quiet_NaN();
  Check(!servo.StepCurrent(input).valid, "reject nonfinite current command");
  input.command_iq_a = 1.0f;
  Near(servo.StepCurrent(input).vq_v, 0.05f, "recover after bad command with reset integral");

  servo.SetMode(ServoMode::kPosition);
  Check(!servo.StepOuter({0.0f, 0.0f, 0.0f, 0.0f}), "position mode requires configured Kt");
  Check(!servo.StepCurrent(input).valid, "missing Kt suppresses position mode output");
  config.torque_constant_nm_per_a = 0.5f;
  config.max_torque_nm = 1.0f;
  Servo position_servo(config);
  position_servo.SetMode(ServoMode::kPosition);
  Check(position_servo.StepOuter({0.0f, 0.0f, 0.0f, 1.0f}), "accept finite position command");
  Near(position_servo.StepCurrent(input).iq_target_a, 2.0f, "convert position torque to Iq");
  Check(!position_servo.StepOuter({0.0f, 0.0f, 0.0f, std::numeric_limits<float>::quiet_NaN()}),
        "reject nonfinite outer-loop torque");
  Near(position_servo.StepCurrent(input).iq_target_a, 0.0f, "bad outer input clears held target");

  config.min_duty = 0.5f;
  Servo invalid_margin(config);
  invalid_margin.SetMode(ServoMode::kCurrent);
  Check(!invalid_margin.StepCurrent(input).valid, "reject duty margin outside [0, 0.5)");
  config.min_duty = 0.0f;
  config.max_current_a = -1.0f;
  Servo invalid_current_limit(config);
  invalid_current_limit.SetMode(ServoMode::kCurrent);
  Check(!invalid_current_limit.StepCurrent(input).valid, "reject negative current limits");
  config.max_current_a = 5.0f;
  config.max_torque_nm = -1.0f;
  Servo invalid_torque_limit(config);
  invalid_torque_limit.SetMode(ServoMode::kPosition);
  Check(!invalid_torque_limit.StepOuter({0.0f, 0.0f, 0.0f, 0.0f}), "reject negative torque limits");
  config.max_torque_nm = 1.0f;
  config.position_integral_limit_nm = -1.0f;
  Servo invalid_integral_limit(config);
  invalid_integral_limit.SetMode(ServoMode::kPosition);
  Check(!invalid_integral_limit.StepOuter({0.0f, 0.0f, 0.0f, 0.0f}), "reject negative integral limits");
  config.position_integral_limit_nm = 0.0f;
  config.velocity_integral_limit_nm = -1.0f;
  Servo invalid_velocity_integral_limit(config);
  invalid_velocity_integral_limit.SetMode(ServoMode::kPosition);
  Check(!invalid_velocity_integral_limit.StepOuter({0.0f, 0.0f, 0.0f, 0.0f}),
        "reject negative velocity integral limits");
}

void TestVoltageInjection() {
  ServoConfig config{};
  config.max_current_a = 5.0f;
  config.min_duty = 0.1f;
  config.q_gains = {1.5f, 1000.0f};
  config.d_gains = {2.0f, 600.0f};
  const float max_v = 0.8f * 12.0f / kSqrt3;
  ServoCurrentInput input{0.3f,  -0.1f, {0.6f, 0.8f}, {0.0f, 1.0f},
                          12.0f, 1.0f,  0.0f};

  // 注入为零时与不带注入字段的输入逐位一致。
  Servo plain(config), zero(config), injected(config);
  for (auto* servo : {&plain, &zero, &injected}) {
    servo->SetMode(ServoMode::kCurrent);
  }
  auto zero_input = input;
  zero_input.injection_q_v = 0.0f;
  auto tone_input = input;
  tone_input.injection_q_v = 0.75f;
  for (unsigned step = 0; step < 4; ++step) {
    const auto reference = plain.StepCurrent(input);
    const auto same = zero.StepCurrent(zero_input);
    Check(same.vd_v == reference.vd_v && same.vq_v == reference.vq_v &&
              same.duty_a == reference.duty_a &&
              same.duty_b == reference.duty_b &&
              same.duty_c == reference.duty_c &&
              same.voltage_limited == reference.voltage_limited,
          "zero injection leaves the output bit-identical");
    // 未限压时注入只平移 vq，不进入积分：每拍的增量都等于注入量。
    const auto shifted = injected.StepCurrent(tone_input);
    Check(!shifted.voltage_limited,
          "a small injection stays inside the voltage circle");
    Near(shifted.vq_v - reference.vq_v, 0.75f,
         "unlimited injection adds directly to Vq");
    Near(shifted.vd_v, reference.vd_v, "injection leaves Vd untouched");
  }

  // 注入把电压推过电压圆：首拍削顶，回算出的积分抵掉超限量，此后请求值恰好停在圆上，不再累积。
  ServoConfig integral_only{};
  integral_only.max_current_a = 5.0f;
  integral_only.min_duty = 0.1f;
  integral_only.q_gains.ki_v_per_a_s = 1000.0f;
  Servo saturated(integral_only);
  saturated.SetMode(ServoMode::kCurrent);
  auto limit_input = CurrentInput(12.0f);
  limit_input.injection_q_v = 10.0f;
  for (unsigned step = 0; step < 200; ++step) {
    const auto out = saturated.StepCurrent(limit_input);
    Check(out.valid && out.voltage_limited == (step == 0),
          "an oversized injection is limited once, then back-calculation holds "
          "it on the circle");
    Near(out.vq_v, max_v, "limited injection clamps Vq to the voltage circle");
  }
  // 撤掉注入后的首拍即脱离限压；积分只带着回算出的超限量，幅值不超过电压上限。
  limit_input.injection_q_v = 0.0f;
  const auto released = saturated.StepCurrent(limit_input);
  Check(released.valid && !released.voltage_limited,
        "removing the injection leaves the limit at once");
  Near(released.vq_v, max_v - 10.0f,
       "the integral holds only the back-calculated excess");
  Check(std::abs(released.vq_v) <= max_v,
        "the integral stays within the voltage limit");

  limit_input.injection_q_v = std::numeric_limits<float>::quiet_NaN();
  Check(!saturated.StepCurrent(limit_input).valid,
        "reject a nonfinite injection");
  limit_input.injection_q_v = 0.0f;
  Near(saturated.StepCurrent(limit_input).vq_v, 0.0f,
       "a rejected injection clears the integral");

  // d 轴注入叠加到 vd_v，不干扰 q 轴基准。
  Servo d_plain(config), d_injected(config);
  d_plain.SetMode(ServoMode::kCurrent);
  d_injected.SetMode(ServoMode::kCurrent);
  auto d_input = input;
  d_input.injection_d_v = 0.6f;
  const auto d_ref = d_plain.StepCurrent(input);
  const auto d_out = d_injected.StepCurrent(d_input);
  Check(!d_out.voltage_limited, "small d-axis injection fits voltage circle");
  Near(d_out.vd_v - d_ref.vd_v, 0.6f, "d injection adds directly to Vd");
  Near(d_out.vq_v, d_ref.vq_v, "d injection leaves Vq untouched");

  auto d_nan = d_input;
  d_nan.injection_d_v = std::numeric_limits<float>::infinity();
  Check(!d_injected.StepCurrent(d_nan).valid,
        "reject nonfinite d-axis injection");
}

ServoConfig ImpedanceConfig() {
  ServoConfig config;
  config.max_current_a = 5.0f;
  config.max_torque_nm = 2.0f;
  config.torque_constant_nm_per_a = 0.5f;
  config.q_gains.kp_v_per_a = 1.0f;
  return config;
}

void TestImpedanceLaw() {
  Servo servo(ImpedanceConfig());
  servo.SetMode(ServoMode::kImpedance);
  auto current = CurrentInput(24.0f);
  current.command_iq_a = 4.0f;
  current.cogging_iq_a = 1.0f;
  const struct {
    ServoImpedanceInput input;
    float torque_nm;
  } cases[] = {
      {{7.0f, 3.0f, -4.0f, 0.0f, 0.0f, 0.0f}, 0.0f},
      {{-0.25f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f}, 0.5f},
      {{0.25f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f}, -0.5f},
      {{0.0f, 2.0f, 0.0f, 0.0f, 0.125f, 0.0f}, -0.25f},
      {{0.0f, -2.0f, 1.0f, 0.0f, 0.125f, 0.0f}, 0.375f},
      {{0.0f, 0.0f, 0.0f, 0.0f, 0.0f, -0.25f}, -0.25f},
      {{0.25f, 2.0f, 3.0f, 0.5f, 0.1f, 0.2f}, 0.175f},
  };
  for (const auto& test : cases) {
    Check(servo.StepImpedance(test.input), "accept finite SI impedance input");
    const auto output = servo.StepCurrent(current);
    Check(output.valid, "impedance produces a valid current-loop output");
    Near(output.iq_target_a, test.torque_nm / 0.5f,
         "spring, damping and feedforward use motor-shaft SI units and Kt");
    Near(output.id_a, 0.0f, "impedance retains the zero D-axis current target");
  }
}

void TestImpedanceLimits() {
  auto config = ImpedanceConfig();
  config.max_current_a = 1.5f;
  config.max_torque_nm = 0.5f;
  Servo torque_limited(config);
  torque_limited.SetMode(ServoMode::kImpedance);
  auto current = CurrentInput(24.0f);
  for (const float sign : {-1.0f, 1.0f}) {
    Check(torque_limited.StepImpedance({0, 0, 0, 0, 0, sign * 2.0f}),
          "large finite torque is accepted before limiting");
    Near(torque_limited.StepCurrent(current).iq_target_a, sign,
         "torque limit applies before conversion through Kt");
  }
  config.max_torque_nm = 2.0f;
  Servo current_limited(config);
  current_limited.SetMode(ServoMode::kImpedance);
  for (const float sign : {-1.0f, 1.0f}) {
    Check(current_limited.StepImpedance({0, 0, 0, 0, 0, sign * 2.0f}),
          "accept torque above the available current budget");
    Near(current_limited.StepCurrent(current).iq_target_a, sign * 1.5f,
         "current and torque limits use their intersection");
  }
  current_limited.SetCurrentLimits(-0.25f, 0.75f);
  Check(current_limited.StepImpedance({0, 0, 0, 0, 0, 2.0f}),
        "accept positive torque under asymmetric current limits");
  Near(current_limited.StepCurrent(current).iq_target_a, 0.75f,
       "positive impedance torque respects its directional current limit");
  Check(current_limited.StepImpedance({0, 0, 0, 0, 0, -2.0f}),
        "accept braking torque under asymmetric current limits");
  Near(current_limited.StepCurrent(current).iq_target_a, -0.25f,
       "negative impedance torque respects its directional current limit");
  current_limited.SetCurrentLimits(-1.5f, 0.0f);
  Check(current_limited.StepImpedance({0, 0, 0, 0, 0, 0.1f}),
        "accept a command at a zero outward-current allowance");
  Near(current_limited.StepCurrent(current).iq_target_a, 0.0f,
       "a soft-stop directional limit removes outward impedance torque");
}

void TestImpedanceExcludesMechanicalCompensation() {
  auto config = ImpedanceConfig();
  config.position_kp = 20.0f;
  config.position_ki = 1000.0f;
  config.position_kd = 10.0f;
  config.position_integral_limit_nm = 2.0f;
  config.inertia_kg_m2 = 0.1f;
  config.friction_positive_nm = 0.8f;
  config.friction_negative_nm = 0.9f;
  Servo servo(config);
  servo.SetMode(ServoMode::kPosition);
  Check(servo.StepOuter({-0.1f, 0, 1.0f, 0, 2.0f}),
        "prime the legacy position integral and mechanical compensation");
  servo.SetMode(ServoMode::kImpedance);
  auto current = CurrentInput(24.0f);
  current.cogging_iq_a = 3.0f;
  for (int i = 0; i < 64; ++i) {
    Check(servo.StepImpedance({0.1f, 0, 2.0f, 0.5f, 0, 0.25f}),
          "repeated impedance input remains valid");
    Near(servo.StepCurrent(current).iq_target_a, 0.4f,
         "impedance adds no legacy PID integral, friction, inertia or cogging");
  }

  config = ImpedanceConfig();
  config.q_gains = {};
  config.phase_resistance_ohm = 2.0f;
  config.back_emf_v_per_rad_s = 0.1f;
  config.enable_resistance_feedforward = true;
  config.enable_back_emf_feedforward = true;
  Servo electrical_feedforward(config);
  electrical_feedforward.SetMode(ServoMode::kImpedance);
  Check(electrical_feedforward.StepImpedance({0, 0, 0, 0, 0, 0.25f}),
        "accept torque with electrical voltage feedforward enabled");
  current.cogging_iq_a = 0.0f;
  current.electrical_velocity_rad_s = 3.0f;
  Near(electrical_feedforward.StepCurrent(current).vq_v, 1.3f,
       "impedance retains resistance and back-EMF voltage feedforward");
}

void TestImpedanceModesAndReset() {
  auto config = ImpedanceConfig();
  config.q_gains = {0.0f, 1000.0f};
  Servo servo(config);
  const ServoImpedanceInput target{0, 0, 0, 0, 0, 0.5f};
  Check(!servo.StepImpedance(target), "disabled servo rejects impedance steps");
  servo.SetMode(ServoMode::kImpedance);
  auto current = CurrentInput(24.0f);
  Check(servo.StepImpedance(target), "enter impedance mode");
  Near(servo.StepCurrent(current).vq_v, 0.05f,
       "impedance uses the existing current PI");
  servo.SetMode(ServoMode::kImpedance);
  Near(servo.StepCurrent(current).vq_v, 0.1f,
       "selecting the same impedance mode preserves its current integral");
  servo.Reset();
  Near(servo.StepCurrent(current).iq_target_a, 0.0f,
       "reset clears the impedance held current target");
  Near(servo.StepCurrent(current).vq_v, 0.0f,
       "reset clears the impedance current integral");
  Check(servo.StepImpedance(target), "reset retains impedance mode");
  servo.SetMode(ServoMode::kCurrent);
  current.command_iq_a = -0.3f;
  Check(!servo.StepImpedance(target), "current mode rejects impedance steps");
  Near(servo.StepCurrent(current).iq_target_a, -0.3f,
       "switching out of impedance restores direct current control");
  servo.SetMode(ServoMode::kImpedance);
  Near(servo.StepCurrent(current).iq_target_a, 0.0f,
       "reentering impedance cannot resume a stale torque target");
  servo.SetMode(ServoMode::kDisabled);
  Check(!servo.StepCurrent(current).valid,
        "disabled impedance cannot drive PWM");
}

void TestInvalidImpedanceInput() {
  const ServoImpedanceInput valid{0, 0, 0, 0, 0, 0.25f};
  auto current = CurrentInput(24.0f);
  Servo servo(ImpedanceConfig());
  servo.SetMode(ServoMode::kImpedance);
  float ServoImpedanceInput::* fields[] = {
      &ServoImpedanceInput::position_error_rad,
      &ServoImpedanceInput::measured_velocity_rad_s,
      &ServoImpedanceInput::desired_velocity_rad_s,
      &ServoImpedanceInput::stiffness_nm_per_rad,
      &ServoImpedanceInput::damping_nm_s_per_rad,
      &ServoImpedanceInput::feedforward_torque_nm,
  };
  for (const auto field : fields) {
    for (const float bad : {std::numeric_limits<float>::quiet_NaN(),
                            std::numeric_limits<float>::infinity(),
                            -std::numeric_limits<float>::infinity()}) {
      auto input = valid;
      input.*field = bad;
      Check(servo.StepImpedance(valid), "prime a valid impedance target");
      Check(!servo.StepImpedance(input),
            "reject every nonfinite impedance field");
      Near(servo.StepCurrent(current).iq_target_a, 0.0f,
           "invalid impedance input clears the previously held target");
    }
  }
  for (const auto gain : {&ServoImpedanceInput::stiffness_nm_per_rad,
                          &ServoImpedanceInput::damping_nm_s_per_rad}) {
    auto input = valid;
    input.*gain = -0.001f;
    Check(servo.StepImpedance(valid) && !servo.StepImpedance(input),
          "negative stiffness or damping is rejected");
    Near(servo.StepCurrent(current).iq_target_a, 0.0f,
         "negative impedance gain clears the held target");
  }
  auto no_kt = ImpedanceConfig();
  no_kt.torque_constant_nm_per_a = 0.0f;
  Servo unconfigured(no_kt);
  unconfigured.SetMode(ServoMode::kImpedance);
  Check(!unconfigured.StepImpedance(valid) &&
            !unconfigured.StepCurrent(current).valid,
        "impedance requires a positive torque constant");
}

void TestFeedforwardDisableOnReferenceCurve() {
  // 串联模式关闭前馈：位置跟踪忽略
  // desired_velocity/friction/inertia；定速跟踪保留速度目标并关闭
  // friction/inertia。
  {
    ServoConfig cascade{};
    cascade.max_current_a = 10.0f;
    cascade.max_torque_nm = 5.0f;
    cascade.torque_constant_nm_per_a = 0.5f;
    cascade.use_cascade = true;
    cascade.cascade_position_kp = 0.0f;
    cascade.velocity_kp = 1.0f;
    cascade.inertia_kg_m2 = 0.01f;
    cascade.friction_positive_nm = 0.2f;
    cascade.friction_negative_nm = 0.2f;
    cascade.friction_blend_turns_s = 0.1f;

    Servo servo(cascade);
    servo.SetMode(ServoMode::kPosition);
    const auto cur = CurrentInput(24.0f);

    ServoPositionInput pos_ff{0.0f, 0.0f, 2.0f, 0.0f, 5.0f, true, 10.0f, 1.0f};
    Check(servo.StepOuter(pos_ff), "cascade position curve with feedforward");
    Near(servo.outer_velocity_target_turns_s(), 2.0f,
         "position curve feedforward adds desired velocity");
    const float expected_torque = 2.0f + 0.2f + 0.01f * 6.2831853072f * 5.0f;
    Near(servo.StepCurrent(cur).iq_target_a, expected_torque / 0.5f,
         "position curve feedforward adds velocity, friction and inertia");

    ServoPositionInput pos_half_ff = pos_ff;
    pos_half_ff.feedforward_scale = 0.5f;
    Check(servo.StepOuter(pos_half_ff),
          "cascade position curve with half feedforward");
    Near(servo.outer_velocity_target_turns_s(), 1.0f,
         "half feedforward scales cascade velocity feedforward");
    Near(servo.StepCurrent(cur).iq_target_a, (0.5f * expected_torque) / 0.5f,
         "half feedforward scales velocity, friction and inertia");

    ServoPositionInput pos_no_ff = pos_ff;
    pos_no_ff.feedforward_scale = 0.0f;
    Check(servo.StepOuter(pos_no_ff),
          "cascade position curve without feedforward");
    Near(servo.outer_velocity_target_turns_s(), 0.0f,
         "disabling feedforward drops cascade velocity feedforward");
    Near(servo.StepCurrent(cur).iq_target_a, 0.0f,
         "disabling feedforward drops friction and inertia in position mode");

    ServoPositionInput vel_no_ff{0.0f, 0.0f,  2.0f,  0.0f,
                                 5.0f, false, 10.0f, 0.0f};
    Check(servo.StepOuter(vel_no_ff),
          "cascade velocity curve without feedforward");
    Near(servo.outer_velocity_target_turns_s(), 2.0f,
         "velocity curve keeps speed target when feedforward is disabled");
    Near(servo.StepCurrent(cur).iq_target_a, 2.0f / 0.5f,
         "velocity curve without feedforward keeps only feedback torque");

    for (const float invalid_scale :
         {-0.1f, 1.1f, std::numeric_limits<float>::quiet_NaN()}) {
      ServoPositionInput bad_ff = pos_ff;
      bad_ff.feedforward_scale = invalid_scale;
      Check(!servo.StepOuter(bad_ff),
            "invalid feedforward_scale must be rejected");
      servo.SetMode(ServoMode::kPosition);
    }
  }

  // 单环模式关闭前馈：位置曲线将期望阻尼速度参考与摩擦/惯量归零；速度曲线保留期望速度，仅关摩擦/惯量。
  {
    ServoConfig single{};
    single.max_current_a = 10.0f;
    single.max_torque_nm = 5.0f;
    single.torque_constant_nm_per_a = 0.5f;
    single.use_cascade = false;
    single.position_kp = 0.0f;
    single.position_kd = 1.0f;
    single.inertia_kg_m2 = 0.01f;
    single.friction_positive_nm = 0.2f;
    single.friction_negative_nm = 0.2f;
    single.friction_blend_turns_s = 0.1f;

    Servo servo(single);
    servo.SetMode(ServoMode::kPosition);
    const auto cur = CurrentInput(24.0f);

    ServoPositionInput single_pos_no_ff{0.0f, 1.0f, 2.0f, 0.0f,
                                        5.0f, true, 0.0f, 0.0f};
    Check(servo.StepOuter(single_pos_no_ff),
          "single-loop position curve without feedforward");
    Near(servo.StepCurrent(cur).iq_target_a, -1.0f / 0.5f,
         "single-loop position curve without ff damps toward zero velocity");

    ServoPositionInput single_vel_no_ff{0.0f, 1.0f,  2.0f, 0.0f,
                                        5.0f, false, 0.0f, 0.0f};
    Check(servo.StepOuter(single_vel_no_ff),
          "single-loop velocity curve without feedforward");
    Near(servo.StepCurrent(cur).iq_target_a, 1.0f / 0.5f,
         "single-loop velocity curve keeps velocity tracking without "
         "friction/inertia");
  }
}

}  // namespace

void TestChangingBusModulation() {
  ServoConfig config;
  config.max_current_a = 2.0f;
  config.min_duty = .1f;
  config.deadtime_comp_v = .1f;
  config.d_gains = config.q_gains = {.5f, 0.0f};
  Servo servo(config);
  servo.SetMode(ServoMode::kCurrent);
  ServoCurrentInput input{0.0f,  0.0f, {0.0f, 1.0f}, {0.0f, 1.0f},
                          12.0f, 1.0f, 0.0f};
  for (const float bus : {12.0f, 12.0f, 24.0f, 1.0f, 12.0f}) {
    input.bus_voltage_v = bus;
    // 清除上一拍限压回算的积分，单独核对缓存随母线更新。
    servo.Reset();
    const auto out = servo.StepCurrent(input);
    const float max_v = ((1.0f - 2.0f * config.min_duty) * bus -
                         2.0f * config.deadtime_comp_v) /
                        std::sqrt(3.0f);
    Check(out.valid, "valid dynamic bus remains supported");
    Near(out.vq_v, std::min(.5f, max_v), "bus change updates voltage limit");
    Near(out.duty_a, .5f, "zero alpha remains centered");
    Near(out.duty_b, .5f + .8660254038f * out.vq_v * (1.0f / bus),
         "bus change updates modulation reciprocal");
  }
  for (const float bus :
       {0.0f, .125f, std::numeric_limits<float>::quiet_NaN()}) {
    input.bus_voltage_v = bus;
    Check(!servo.StepCurrent(input).valid,
          "invalid bus or unusable span is rejected");
    input.bus_voltage_v = 12.0f;
    Check(servo.StepCurrent(input).valid, "valid bus recovers after rejection");
  }
}

int main() {
  TestChangingBusModulation();
  // 带宽法：Kp = L·2πf，Ki = R·2πf。
  const auto gains = phasechord::ServoCurrentGains::FromBandwidthHz(0.2f, 0.001f, 100.0f);
  Near(gains.kp_v_per_a, 0.62831853f, "Kp from phase inductance and bandwidth");
  Near(gains.ki_v_per_a_s, 125.66371f, "Ki from phase resistance and bandwidth");
  TestUpstreamCurrentEquations();
  TestModulationAndDualAngle();
  TestCurrentRecovery();
  TestVoltageFeedforward();
  TestPositionAndModeReset();
  TestPositionLimits();
  TestPositionFeedforwardAndDirectionalLimits();
  TestCascadePositionAndVelocity();
  TestCascadeAntiWindup();
  TestCascadeVelocityIntegralLimit();
  TestCascadeVoltageAntiWindup();
  TestCascadeIgnoresUnrelatedVoltageLimit();
  TestInvalidInputs();
  TestVoltageInjection();
  TestImpedanceLaw();
  TestImpedanceLimits();
  TestImpedanceExcludesMechanicalCompensation();
  TestImpedanceModesAndReset();
  TestInvalidImpedanceInput();
  TestFeedforwardDisableOnReferenceCurve();
}
