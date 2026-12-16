/** @file axis_no_audio_test.cpp
 *  @brief 验证 PHASECHORD_AUDIO=0 时裁掉音频功能但保留控制主路径与禁用提示。
 */

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "board/pwm_timing.h"
#include "motor/axis_controller.hpp"
#include "motor/axis_observation.hpp"

static_assert(PHASECHORD_AUDIO == 0,
              "axis_no_audio_test 必须在 PHASECHORD_AUDIO=0 下编译");

namespace {
using namespace phasechord;

void Check(bool condition, const char* description) {
  if (!condition) {
    std::fprintf(stderr, "axis_no_audio_test failed: %s\n", description);
    std::exit(EXIT_FAILURE);
  }
}

AxisConfig MakeConfig() {
  AxisConfig config;
  config.outer_loop_mode = AxisConfig::kOuterLoopCombined;
  config.pwm_hz = 20000;
  config.bus_voltage_v = 24.0f;
  config.phase_resistance_ohm = 0.8f;
  config.phase_inductance_h = 0.001f;
  config.pole_pairs = 2;
  config.commutation_calibrated = 1;
  config.current_limit_a = 4.0f;
  config.trip_current_a = 5.0f;
  config.current_zero_valid_mask = 7;
  config.torque_constant_nm_per_a = 0.5f;
  config.torque_limit_nm = 2.0f;
  config.position_kp = 0.5f;
  config.velocity_limit_turns_s = 30.0f;
  config.stop_ramp_a_s = 100.0f;
  config.pll_filter_hz = 0.0f;
  return config;
}

G431_Snapshot MakeSample(const AxisConfig& config, G431_PwmTiming& timing) {
  const G431_PwmConfig pwm{config.pwm_hz, config.deadtime_ns,
                           config.deadline_margin_ns, config.sample_fraction,
                           config.min_duty};
  Check(G431_PwmMakeTiming(&pwm, &timing), "pwm timing valid");
  G431_Snapshot sample{};
  sample.cycle = 1;
  sample.current_tick = timing.period;
  sample.encoder_tick = timing.period + (G431_TIM2_HZ / 1000000U);
  sample.pwm_tick = G431_PwmMidpoint(&timing, sample.current_tick);
  sample.pwm_period_ticks = timing.period;
  sample.pwm_dt = static_cast<float>(timing.period) / G431_TIM2_HZ;
  sample.pwm_hz = 1.0f / sample.pwm_dt;
  sample.encoder_raw = 0;
  sample.encoder_valid = sample.current_tick_valid = sample.running = true;
  sample.reconstructed_c_valid = true;
  for (auto& phase : sample.phase) {
    phase.raw_valid = phase.current_valid = phase.zero_valid = true;
    phase.raw = 2048;
    phase.offset_counts = 2048.0f;
    phase.amps_per_count = AxisConfig::kNominalCurrentGain;
  }
  return sample;
}
}  // namespace

int main() {
  const auto config = MakeConfig();
  G431_PwmTiming timing{};
  auto sample = MakeSample(config, timing);

  AxisController axis;
  Check(axis.Configure(config), "configure axis");
  Check(axis.Step(sample).disable, "idle disables output");

  AxisRequest req{AxisRequestKind::kTone};
  req.tone_hz = 1000.0f;
  req.tone_v = 0.5f;
  req.duration_ms = 100;
  const char* blocker = axis.ReadyBlocker(req, sample);
  Check(blocker != nullptr && std::strcmp(blocker, "audio_disabled") == 0,
        "ready tone returns audio_disabled");

  req.kind = AxisRequestKind::kAudioStart;
  req.audio_sample_hz = 16000.0f;
  blocker = axis.ReadyBlocker(req, sample);
  Check(blocker != nullptr && std::strcmp(blocker, "audio_disabled") == 0,
        "ready audio returns audio_disabled");

  for (AxisRequestKind kind :
       {AxisRequestKind::kTone, AxisRequestKind::kToneStop,
        AxisRequestKind::kAudioStart, AxisRequestKind::kAudioStop}) {
    AxisRequest audio_req{kind};
    audio_req.tone_hz = 1000.0f;
    audio_req.tone_v = 0.5f;
    audio_req.duration_ms = 100;
    audio_req.audio_sample_hz = 16000.0f;
    const char* reject = nullptr;
    Check(!axis.Request(audio_req, sample, &reject),
          "audio request rejected while idle");
    Check(reject != nullptr && std::strcmp(reject, "audio_disabled") == 0,
          "rejected audio request reports audio_disabled");
  }
  Check(
      axis.idle() && !axis.status().tone_active && !axis.status().audio_active,
      "axis remains idle with audio flags cleared");

  // 确认禁用音频后常规电流闭环控制仍正常运作。
  const char* start_blocker = nullptr;
  AxisRequest start{AxisRequestKind::kStartCurrent};
  Check(axis.Request(start, sample, &start_blocker), "start current works");
  Check(start_blocker == nullptr, "start current has no blocker");

  ++sample.cycle;
  sample.current_tick += timing.period;
  sample.encoder_tick = sample.current_tick + (G431_TIM2_HZ / 1000000U);
  sample.pwm_tick = G431_PwmMidpoint(&timing, sample.current_tick);
  Check(axis.Step(sample).enable, "first step requests pwm enable");

  sample.pwm_enabled = true;
  ++sample.cycle;
  sample.current_tick += timing.period;
  sample.encoder_tick = sample.current_tick + (G431_TIM2_HZ / 1000000U);
  sample.pwm_tick = G431_PwmMidpoint(&timing, sample.current_tick);
  const auto commit_out = axis.Step(sample);
  Check(commit_out.commit && !axis.status().tone_active &&
            !axis.status().audio_active,
        "closed-loop current commits pwm without audio");

  // 验证 AxisInfo 在无音频构建下输出 "audio":false。
  AxisInfo info{};
  char reply[512];
  Check(FormatAxisInfoReply(info, reply, sizeof(reply)),
        "format info succeeds");
  Check(std::strstr(reply, "\"audio\":false}\n") != nullptr,
        "info json ends with audio:false");
  return 0;
}
