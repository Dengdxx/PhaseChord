/** @file axis_pwm_ready_test.cpp
 *  @brief 通过公开查询和请求验证 PWM 前置阻塞、边界及只读性，不代表实板验证。
 */

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <limits>

#include "motor/axis_controller.hpp"

namespace {
using namespace phasechord;

void Check(bool condition) {
  if (!condition) {
    std::fprintf(stderr, "PWM public interface check failed\n");
    std::exit(EXIT_FAILURE);
  }
}

struct Fixture {
  AxisController axis;
  AxisConfig config{};
  G431_Snapshot sample{};
  AxisRequest request{AxisRequestKind::kPwmTest};

  explicit Fixture(bool configure = true) {
    config.trip_current_a = 5.0f;
    sample.running = sample.current_tick_valid = sample.encoder_valid = true;
    sample.pwm_period_ticks = G431_TIM2_HZ / 20000;
    for (auto& phase : sample.phase) {
      phase.current_valid = phase.zero_valid = true;
    }
    request.duration_ms = 1;
    if (configure) {
      Check(axis.Configure(config));
    }
  }

  void CheckReadiness(const char* expected) {
    const auto before = axis.status();
    const auto input = sample;
    for (unsigned i = 0; i < 3; ++i) {
      const char* reason = axis.ReadyBlocker(request, sample);
      if (expected) {
        if (!reason || std::strcmp(reason, expected)) {
          std::fprintf(stderr, "expected %s, got %s\n", expected,
                       reason ? reason : "ready");
          Check(false);
        }
      } else {
        Check(!reason);
      }
    }
    Check(std::memcmp(&before, &axis.status(), sizeof(before)) == 0);
    Check(std::memcmp(&input, &sample, sizeof(input)) == 0);
    Check(axis.Request(request, sample) == (expected == nullptr));
    if (expected) {
      Check(std::memcmp(&before, &axis.status(), sizeof(before)) == 0);
    }
  }
};

void Test(const char* name) {
  Fixture f(std::strcmp(name, "not_configured") != 0);
  const char* expected = name;
  if (!std::strcmp(name, "healthy")) {
    expected = nullptr;
  } else if (!std::strcmp(name, "not_configured")) {
    f.CheckReadiness(expected);
    return;
  } else if (!std::strcmp(name, "axis_fault")) {
    f.axis.Trip(AxisFault::kEmergencyStop, f.sample);
  } else if (!std::strcmp(name, "axis_busy")) {
    Check(f.axis.Request(f.request, f.sample));
  } else if (!std::strcmp(name, "soft_travel")) {
    f.config.soft_min_turns = -1.0f;
    f.config.soft_max_turns = 1.0f;
    Check(f.axis.Configure(f.config));
  } else if (!std::strcmp(name, "running") ||
             !std::strcmp(name, "current_tick_valid") ||
             !std::strcmp(name, "pwm_period_ticks")) {
    if (!std::strcmp(name, "running")) {
      f.sample.running = false;
    }
    if (!std::strcmp(name, "current_tick_valid")) {
      f.sample.current_tick_valid = false;
    }
    if (!std::strcmp(name, "pwm_period_ticks")) {
      f.sample.pwm_period_ticks = 0;
    }
    expected = "sample_stale";
  } else if (!std::strcmp(name, "board_fault")) {
    f.sample.fault = G431_FAULT_BREAK;
  } else if (!std::strcmp(name, "zero_in_progress")) {
    f.sample.zero_active = true;
  } else if (!std::strcmp(name, "zero_a") || !std::strcmp(name, "zero_b") ||
             !std::strcmp(name, "current_a") ||
             !std::strcmp(name, "current_b")) {
    const unsigned phase = name[std::strlen(name) - 1] == 'a' ? 0 : 1;
    f.sample.phase[phase].current_valid = false;
    const bool zero = !std::strncmp(name, "zero", 4);
    f.sample.phase[phase].zero_valid = !zero;
    expected = zero ? "current_zero" : "current_sample";
  } else if (!std::strcmp(name, "encoder_sample")) {
    f.sample.encoder_valid = false;
  } else if (!std::strcmp(name, "trip_current")) {
    f.config.trip_current_a = 0.0f;
    Check(f.axis.Configure(f.config));
  } else if (!std::strcmp(name, "overcurrent_a") ||
             !std::strcmp(name, "overcurrent_b") ||
             !std::strcmp(name, "overcurrent_c")) {
    if (!std::strcmp(name, "overcurrent_a")) {
      f.sample.phase[0].amps = -5.0f;
    }
    if (!std::strcmp(name, "overcurrent_b")) {
      f.sample.phase[1].amps = 5.0f;
    }
    if (!std::strcmp(name, "overcurrent_c")) {
      f.sample.phase[0].amps = f.sample.phase[1].amps = 2.5f;
    }
    expected = "overcurrent";
  } else if (!std::strcmp(name, "below_trip")) {
    f.sample.phase[0].amps = std::nextafter(5.0f, 0.0f);
    expected = nullptr;
  } else {
    Check(false);
  }
  f.CheckReadiness(expected);
}

void TestBlockerPriority() {
  Fixture unconfigured(false);
  unconfigured.sample.fault = G431_FAULT_BREAK;
  unconfigured.axis.Trip(AxisFault::kEmergencyStop, unconfigured.sample);
  unconfigured.CheckReadiness("not_configured");

  Fixture stale;
  stale.sample.running = false;
  stale.sample.fault = G431_FAULT_BREAK;
  stale.CheckReadiness("sample_stale");
}

void TestParameterCompatibility() {
  // 查询没有具体参数；原请求仍须逐相检查占空比、有限值和 1..10000 ms 时长。
  for (unsigned phase = 0; phase < 3; ++phase) {
    const float min_duty = AxisConfig{}.min_duty;
    for (float duty :
         {std::nextafter(min_duty, 0.0f), std::nextafter(1.0f - min_duty, 1.0f),
          0.0f, 1.0f, std::numeric_limits<float>::quiet_NaN(),
          std::numeric_limits<float>::infinity(),
          -std::numeric_limits<float>::infinity()}) {
      Fixture f;
      f.request.duty[phase] = duty;
      Check(!f.axis.ReadyBlocker(f.request, f.sample));
      Check(!f.axis.Request(f.request, f.sample));
      Check(f.axis.idle());
    }
    for (float duty : {min_duty, 1.0f - min_duty}) {
      Fixture f;
      f.request.duty[phase] = duty;
      f.CheckReadiness(nullptr);
    }
  }
  for (uint32_t duration : {0U, 1U, 10000U, 10001U, UINT32_MAX}) {
    Fixture f;
    f.request.duration_ms = duration;
    Check(!f.axis.ReadyBlocker(f.request, f.sample));
    Check(f.axis.Request(f.request, f.sample) ==
          (duration >= 1 && duration <= 10000));
  }
  Fixture nonfinite;
  nonfinite.request.value = std::numeric_limits<float>::quiet_NaN();
  Check(!nonfinite.axis.ReadyBlocker(nonfinite.request, nonfinite.sample));
  Check(!nonfinite.axis.Request(nonfinite.request, nonfinite.sample));
  Fixture original;
  // 原 Controller 不要求原始 ADC/C 相标志、位置估计、关桥标志或母线/R/L/换相。
  original.sample.pwm_enabled = original.sample.pwm_armed = true;
  original.sample.phase[0].zero_valid = original.sample.phase[1].zero_valid =
      false;
  original.CheckReadiness(nullptr);
}
}  // namespace

int main(int argc, char** argv) {
  if (argc == 2) {
    Test(argv[1]);
    return 0;
  }
  for (const char* name : {"healthy",
                           "not_configured",
                           "axis_fault",
                           "axis_busy",
                           "soft_travel",
                           "running",
                           "current_tick_valid",
                           "pwm_period_ticks",
                           "board_fault",
                           "zero_in_progress",
                           "zero_a",
                           "zero_b",
                           "current_a",
                           "current_b",
                           "encoder_sample",
                           "trip_current",
                           "overcurrent_a",
                           "overcurrent_b",
                           "overcurrent_c",
                           "below_trip"}) {
    Test(name);
  }
  TestBlockerPriority();
  TestParameterCompatibility();
}
