/** @file tone_test.cpp
 *  @brief 单音发生器测试：覆盖频率、幅值、包络、时长到期、提前释放、
 * 立即清零和多通道求和。
 */

#include "motor/tone.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {

using phasechord::ToneGenerator;

constexpr float kSampleHz = 20000.0f;
constexpr unsigned kEnvelopeSteps = 40;  // 2 ms 的起音或释放。

void Check(bool condition, const char* description) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", description);
    std::exit(EXIT_FAILURE);
  }
}

void Near(float value, float expected, float tolerance,
          const char* description) {
  if (!(std::abs(value - expected) <= tolerance)) {
    std::fprintf(stderr, "%s: got %.8g, expected %.8g\n", description,
                 static_cast<double>(value), static_cast<double>(expected));
    std::exit(EXIT_FAILURE);
  }
}

void TestFrequencyAmplitudeAndAttack() {
  ToneGenerator tone;
  Check(!tone.active() && tone.Step() == 0.0f,
        "an idle generator outputs zero");
  // 采样率的四分之一：每拍前进四分之一周期，输出依次落在 0、+峰、0、-峰。
  tone.Start(0, kSampleHz / 4.0f, 0.8f, 100, kSampleHz);
  Check(tone.active(), "start activates the generator");
  float previous_peak = 0.0f;
  for (unsigned step = 0; step < 400; ++step) {
    const float output = tone.Step();
    if (step == 0) {
      Check(output == 0.0f, "the first step starts at the sine zero crossing");
    }
    if (step % 2 == 0) {
      Near(output, 0.0f, 1e-6f, "even steps sit on zero crossings");
      continue;
    }
    const float peak = step % 4 == 1 ? output : -output;
    Check(peak >= previous_peak, "the envelope rises monotonically");
    Check(peak <= 0.8f, "the envelope never overshoots the amplitude");
    if (step > kEnvelopeSteps + 1) {
      Check(peak == 0.8f, "sustain holds the exact amplitude");
    }
    previous_peak = peak;
  }
  Check(previous_peak == 0.8f, "the attack reaches the requested amplitude");

  // 1 kHz 在 20 kHz 下每周期 20 拍：正峰间隔即周期。
  tone.Reset();
  tone.Start(0, 1000.0f, 1.0f, 100, kSampleHz);
  for (unsigned step = 0; step < 2 * kEnvelopeSteps; ++step) {
    (void)tone.Step();
  }
  unsigned crossings = 0;
  float last = tone.Step();
  for (unsigned step = 0; step < 200; ++step) {
    const float output = tone.Step();
    Check(std::abs(output) <= 1.0f, "sustain stays within the amplitude");
    if (last < 0.0f && output >= 0.0f) {
      ++crossings;
    }
    last = output;
  }
  Check(crossings == 10, "1 kHz yields one rising crossing every 20 steps");
}

void TestExpiryAndRelease() {
  ToneGenerator tone;
  tone.Start(0, kSampleHz / 4.0f, 0.5f, 10, kSampleHz);
  // 10 ms 为 200 拍，其间保持激活。
  for (unsigned step = 0; step < 200; ++step) {
    (void)tone.Step();
    Check(
        tone.active(),
        "the tone stays active until its duration ends and release completes");
  }
  float previous_peak = 0.5f;
  unsigned release = 0;
  while (tone.active()) {
    const float magnitude = std::abs(tone.Step());
    Check(++release <= kEnvelopeSteps + 2, "release finishes in about 2 ms");
    if ((200 + release - 1) % 2 == 1) {
      Check(magnitude <= previous_peak, "release falls monotonically");
      previous_peak = magnitude;
    }
  }
  Check(release >= kEnvelopeSteps - 2, "release is a ramp, not a step");
  for (unsigned step = 0; step < 100; ++step) {
    Check(tone.Step() == 0.0f && !tone.active(),
          "an expired tone stays silent");
  }
}

void TestStopAndReset() {
  ToneGenerator tone;
  tone.Start(0, kSampleHz / 4.0f, 0.5f, 1000, kSampleHz);
  for (unsigned step = 0; step < 101; ++step) {
    (void)tone.Step();
  }
  tone.Stop();
  Check(tone.active(), "stop releases instead of cutting the output");
  Check(std::abs(tone.Step()) > 0.4f,
        "the first step after stop still carries the envelope");
  unsigned release = 1;
  while (tone.active()) {
    (void)tone.Step();
    Check(++release <= kEnvelopeSteps + 2, "stop releases in about 2 ms");
  }
  Check(tone.Step() == 0.0f, "a stopped tone is silent");

  tone.Start(0, kSampleHz / 4.0f, 0.5f, 1000, kSampleHz);
  for (unsigned step = 0; step < 102; ++step) {
    (void)tone.Step();
  }
  tone.Reset();
  Check(!tone.active() && tone.Step() == 0.0f, "reset silences immediately");
  // 清零后重新起音仍从过零和零包络开始。
  tone.Start(0, kSampleHz / 4.0f, 0.5f, 1000, kSampleHz);
  Check(tone.Step() == 0.0f, "a tone after reset restarts at zero phase");
  Near(tone.Step(), 0.5f / kEnvelopeSteps, 1e-6f,
       "a tone after reset restarts its attack");

  // 尚未走出任何有效包络拍即停音时应直接失活，不拖延到释放周期。
  ToneGenerator unstarted;
  unstarted.Start(0, kSampleHz / 4.0f, 0.5f, 1000, kSampleHz);
  unstarted.Stop();
  Check(!unstarted.active() && unstarted.Step() == 0.0f,
        "stopping before the first envelope step deactivates immediately");
}

void TestRetriggerKeepsEnvelope() {
  ToneGenerator tone;
  tone.Start(0, kSampleHz / 4.0f, 0.5f, 1000, kSampleHz);
  for (unsigned step = 0; step < 101; ++step) {
    (void)tone.Step();
  }
  // 发声中改写：相位和包络连续，下一拍仍在原幅值附近，不回到零重新起音。
  tone.Start(0, kSampleHz / 4.0f, 0.25f, 1000, kSampleHz);
  Near(tone.Step(), 0.5f, 1e-6f,
       "retrigger continues from the current envelope");
  for (unsigned step = 0; step < 2 * kEnvelopeSteps + 3; ++step) {
    (void)tone.Step();
  }
  Near(std::abs(tone.Step()), 0.25f, 1e-6f,
       "retrigger settles at the new amplitude");
}

void TestChannelsSum() {
  ToneGenerator tone;
  // 两个通道同频同相：输出为两者之和；各自到期，最后一个释放完才变为未激活。
  tone.Start(0, kSampleHz / 4.0f, 0.5f, 10, kSampleHz);
  tone.Start(ToneGenerator::kChannels - 1, kSampleHz / 4.0f, 0.25f, 20,
             kSampleHz);
  float peak = 0.0f;
  for (unsigned step = 0; step < 190; ++step) {
    peak = std::max(peak, std::abs(tone.Step()));
  }
  Near(peak, 0.75f, 1e-6f, "channels add up");
  Near(tone.amplitude_v(0), 0.5f, 0.0f,
       "an active channel reports its amplitude");
  Check(tone.frequency_hz(ToneGenerator::kChannels - 1) == kSampleHz / 4.0f,
        "a channel reports its frequency");
  Check(tone.amplitude_v(1) == 0.0f, "an unused channel reports zero");
  for (unsigned step = 0; step < 70; ++step) {
    (void)tone.Step();
  }
  Check(tone.active() && tone.amplitude_v(0) == 0.0f,
        "the generator stays active while another channel plays");
  peak = 0.0f;
  for (unsigned step = 0; step < 100; ++step) {
    peak = std::max(peak, std::abs(tone.Step()));
  }
  Near(peak, 0.25f, 1e-6f, "the remaining channel plays alone");
  for (unsigned step = 0; step < 100; ++step) {
    (void)tone.Step();
  }
  Check(!tone.active() && tone.Step() == 0.0f,
        "the generator goes inactive after the last channel releases");
  // 改写中的通道在过渡期间报告新旧幅值的较大者。
  tone.Start(0, 1000.0f, 0.5f, 100, kSampleHz);
  for (unsigned step = 0; step < 100; ++step) {
    (void)tone.Step();
  }
  tone.Start(0, 1000.0f, 0.2f, 100, kSampleHz);
  Near(tone.amplitude_v(0), 0.5f, 1e-6f,
       "a retriggered channel reports its current envelope");
  tone.Stop();
  Check(tone.active(), "stop releases every channel");
}

}  // namespace

int main() {
  TestChannelsSum();
  TestFrequencyAmplitudeAndAttack();
  TestExpiryAndRelease();
  TestStopAndReset();
  TestRetriggerKeepsEnvelope();
}
