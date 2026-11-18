#include "control/servo.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {

using phasechord::Servo;
using phasechord::ServoConfig;
using phasechord::ServoCurrentInput;
using phasechord::ServoMode;

void Check(bool condition, const char* description) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", description);
    std::exit(EXIT_FAILURE);
  }
}

void Near(float actual, float expected, float tolerance, const char* description) {
  if (!(std::abs(actual - expected) <= tolerance)) {
    std::fprintf(stderr, "%s: got %.8g, expected %.8g\n", description, actual, expected);
    std::exit(EXIT_FAILURE);
  }
}

ServoCurrentInput ZeroCurrent() {
  return {0.0f, 0.0f, {0.0f, 1.0f}, {0.0f, 1.0f}, 24.0f, 0.0f, 0.0f};
}

void TestCurrentPiTracksElapsedTime() {
  ServoConfig config;
  config.max_current_a = 4.0f;
  config.q_gains = {0.0f, 200.0f};
  auto input = ZeroCurrent();
  input.command_iq_a = 1.0f;
  const unsigned rates[] = {20000, 30000, 40000};
  for (const auto hz : rates) {
    Servo servo(config);
    servo.SetMode(ServoMode::kCurrent);
    phasechord::ServoCurrentOutput output;
    for (unsigned i = 0; i < hz / 100; ++i) {
      output = servo.StepCurrent(input, 1.0f / hz);
      Check(output.valid && !output.voltage_limited, "current response remains unsaturated");
    }
    Near(output.vq_v, 2.0f, 3e-5f, "10 ms of current integration at each configured rate");
    input.command_iq_a = -1.0f;
    for (unsigned i = 0; i < hz / 100; ++i) {
      output = servo.StepCurrent(input, 1.0f / hz);
    }
    Near(output.vq_v, 0.0f, 3e-5f, "10 ms of reversed error cancels the current integral");
    input.command_iq_a = 1.0f;
  }
}

void TestDeadtimeCompensation() {
  ServoConfig config;
  config.max_current_a = 4.0f;
  config.min_duty = 0.15f;
  config.deadtime_blend_a = 0.1f;
  Servo baseline(config);
  config.deadtime_comp_v = 0.5f;
  Servo compensated(config);
  baseline.SetMode(ServoMode::kCurrent);
  compensated.SetMode(ServoMode::kCurrent);
  auto input = ZeroCurrent();
  const auto line_voltage = [&](Servo& servo, float phase_a) {
    input.phase_a_a = phase_a;
    input.phase_b_a = -0.5f * phase_a;
    const auto output = servo.StepCurrent(input);
    Check(output.valid && !output.voltage_limited, "compensation stays inside normal PWM headroom");
    Near(output.duty_b, output.duty_c, 1e-7f, "equal phase currents receive equal compensation");
    return (output.duty_a - output.duty_b) * input.bus_voltage_v;
  };

  Near(line_voltage(baseline, 1.0f), 0.0f, 1e-7f, "disabled compensation preserves neutral line voltage");
  Near(line_voltage(compensated, 0.0f), 0.0f, 1e-7f, "zero current gives no compensation");
  const float tiny = line_voltage(compensated, 0.0001f);
  Check(tiny > 0.0f && tiny < 0.002f, "compensation blends smoothly through zero");
  Near(line_voltage(compensated, -0.0001f), -tiny, 2e-6f, "compensation reverses with the current");
  const float small = line_voltage(compensated, 0.1f);
  const float large = line_voltage(compensated, 10.0f);
  Check(small > tiny && large > small && large < 2.0f * config.deadtime_comp_v,
        "compensation increases with current and caps the phase-to-phase correction");

  input.bus_voltage_v = 0.5f;
  const auto limited = compensated.StepCurrent(input);
  Check(!limited.valid, "reject a bus voltage with no headroom after deadtime compensation");
  Near(limited.duty_a, 0.5f, 1e-7f, "invalid output cannot command a clipped phase");

  config.q_gains = {10.0f,100.0f};
  Servo saturated(config);
  saturated.SetMode(ServoMode::kCurrent);
  input.bus_voltage_v=24.0f;
  input.command_iq_a=4.0f;
  input.phase_a_a=input.phase_b_a=0.0f;
  const auto high=saturated.StepCurrent(input);
  Check(high.valid && high.voltage_limited, "PI saturation includes compensation headroom");
  Check(std::abs(high.vq_v) <= ((1.0f-2.0f*config.min_duty)*24.0f-1.0f)/std::sqrt(3.0f)+1e-5f,
        "reserve maximum phase-to-phase compensation before PI limiting");
}

}  // namespace

int main() {
  TestCurrentPiTracksElapsedTime();
  TestDeadtimeCompensation();
}
