/** @file pwm_timing_test.c
 *  @brief PWM 时序测试：覆盖支持载波率、TIM2 回绕比较、死区编码边界和采样/截止余量校验。
 */

#include "board/pwm_timing.h"

#include <assert.h>
#include <math.h>

static G431_PwmConfig DefaultConfig(void)
{
  /* 20 kHz、200 ns 死区、2 us 截止余量、0.9 采样位置、15% 最小占空比。 */
  return (G431_PwmConfig){20000, 200, 2000, 0.9f, 0.15f};
}

static void TestEncoderAcquisitionBudget(void) {
  /* 每次读取传输 16 位，片选保持至少半个 SCK 周期。 */
  assert(G431_ENCODER_FRAME_TICKS == 16u * G431_ENCODER_SPI_DIVISOR);
  assert(2u * G431_ENCODER_CS_HOLD_TICKS >= G431_ENCODER_SPI_DIVISOR);

  const uint32_t frame_ticks = G431_ENCODER_CS_SETUP_TICKS +
                               G431_ENCODER_FRAME_TICKS +
                               G431_ENCODER_CS_HOLD_TICKS;
  const uint32_t acquisition_ticks =
      G431_ADC_TRIGGER_TICKS + G431_ADC_CONVERSION_TICKS + 2 * frame_ticks +
      G431_ENCODER_CS_HIGH_TICKS;
  assert(G431_PWM_ACQUISITION_TICKS > acquisition_ticks);

  const G431_PwmConfig config = DefaultConfig();
  G431_PwmTiming timing;
  assert(
      G431_PwmMakeTimingForMode(&config, G431_PWM_LATCH_SAME_VALLEY, &timing));
  assert(timing.cutoff_offset >
         G431_PWM_ACQUISITION_TICKS + G431_PWM_WRITE_GUARD_TICKS);
}

static void TestRatesAndTickWrap(void)
{
  const uint32_t rates[] = {20000, 30000, 40000};
  const uint32_t periods[] = {8500, 5666, 4250};
  for (unsigned i = 0; i < sizeof(rates) / sizeof(rates[0]); ++i)
  {
    G431_PwmConfig config = DefaultConfig();
    config.pwm_hz = rates[i];
    G431_PwmTiming timing;
    /* 中心对齐模式下 period = 2 * ARR。 */
    assert(G431_PwmMakeTiming(&config, &timing));
    assert(timing.period == periods[i] && timing.arr * 2 == periods[i]);
    assert(timing.deadtime_code == 34);

    /* 捕获时刻接近 UINT32_MAX，截止点和中点均跨越回绕。 */
    const uint32_t capture = UINT32_MAX - 32;
    const uint32_t cutoff = capture + timing.cutoff_offset;
    const uint32_t midpoint = G431_PwmMidpoint(&timing, capture);
    assert(G431_TickBefore(capture, cutoff));
    assert(G431_TickBefore(cutoff, midpoint));
    assert(!G431_TickBefore(cutoff, cutoff));
    assert(!G431_TickBefore(midpoint, capture));
    assert(midpoint - cutoff == timing.edge_guard + timing.arr);
    assert(G431_CaptureMatches(0, UINT32_MAX));
    assert(!G431_CaptureMatches(capture + timing.period, capture));
  }
}

static void TestNextPeakTimingAndGuards(void) {
  const uint32_t rates[] = {20000, 30000, 40000};
  for (unsigned i = 0; i < sizeof(rates) / sizeof(rates[0]); ++i) {
    G431_PwmConfig config = DefaultConfig();
    config.pwm_hz = rates[i];
    config.sample_fraction = 0.99f;
    G431_PwmTiming peak;
    G431_PwmTiming valley;
    assert(G431_PwmMakeTimingForMode(&config, G431_PWM_LATCH_SAME_VALLEY,
                                     &valley));
    assert(G431_PwmMakeTimingForMode(&config, G431_PWM_LATCH_NEXT_PEAK, &peak));
    assert(peak.period == valley.period && peak.sample == valley.sample);
    assert(peak.edge_guard == valley.edge_guard &&
           peak.duty_min == valley.duty_min);
    assert(valley.latch_offset == valley.sample);
    assert(peak.latch_offset == valley.latch_offset + peak.arr);
    assert(peak.cutoff_offset == valley.cutoff_offset + peak.arr);
    assert(peak.cutoff_offset < peak.latch_offset &&
           peak.latch_offset < peak.period);

    G431_PwmTiming build;
    assert(G431_PwmMakeTiming(&config, &build));
    const G431_PwmTiming* expected =
        PHASECHORD_PWM_LATCH_NEXT_PEAK ? &peak : &valley;
    assert(build.latch_offset == expected->latch_offset);
    assert(build.cutoff_offset == expected->cutoff_offset);

    const uint32_t capture = UINT32_MAX - peak.sample / 2;
    const uint32_t cutoff = capture + peak.cutoff_offset;
    const uint32_t midpoint = G431_PwmMidpoint(&peak, capture);
    assert(midpoint == capture + peak.sample + peak.period);
    assert(G431_TickBefore(cutoff, capture + peak.latch_offset));
    assert(G431_TickBefore(capture + peak.latch_offset, capture + peak.period));
    assert(G431_TickBefore(cutoff - 1, cutoff));
    assert(!G431_TickBefore(cutoff, cutoff));

    /* 采样后的下数和谷底后的上数都属于本拍，距离在谷底连续。 */
    assert(G431_PwmPeakSlack(&peak, peak.sample, true) == peak.latch_offset);
    assert(G431_PwmPeakSlack(&peak, peak.sample + 1, true) == 0);
    assert(G431_PwmPeakSlack(&peak, 1, true) == peak.arr + 1);
    assert(G431_PwmPeakSlack(&peak, 0, true) == peak.arr);
    assert(G431_PwmPeakSlack(&peak, 0, false) == peak.arr);
    assert(G431_PwmPeakSlack(&peak, 1, false) == peak.arr - 1);
    assert(G431_PwmPeakSlack(&peak, peak.arr, false) == 0);
    const uint32_t guard = peak.edge_guard + G431_PWM_WRITE_GUARD_TICKS;
    assert(G431_PwmPeakSlack(&peak, peak.arr - guard - 1, false) > guard);
    assert(G431_PwmPeakSlack(&peak, peak.arr - guard, false) == guard);

    if (config.pwm_hz == 20000) {
      assert(peak.sample == 4208 && peak.cutoff_offset == 8102);
      assert(valley.cutoff_offset == 3852 && midpoint - capture == 12708);
    }
  }
}

static void TestDeadtimeAndAperture(void)
{
  G431_PwmConfig config = DefaultConfig();
  config.min_duty = 0.45f;
  G431_PwmTiming timing;
  /* 覆盖 DTG 四段编码的换段起点（127/128、255、505 tick）与最大死区。 */
  const uint32_t deadtime_ns[] = {747, 748, 1495, 2965, 5929};
  const uint32_t code[] = {0x7f, 0x80, 0xc0, 0xe0, 0xff};
  for (unsigned i = 0; i < sizeof(deadtime_ns) / sizeof(deadtime_ns[0]); ++i)
  {
    config.deadtime_ns = deadtime_ns[i];
    assert(G431_PwmMakeTiming(&config, &timing));
    assert(timing.deadtime_code == code[i]);
  }
  config.deadtime_ns = 5930;
  assert(!G431_PwmMakeTiming(&config, &timing));

  config = DefaultConfig();
  config.min_duty = 0.1f;
  assert(!G431_PwmMakeTiming(&config, &timing));
  config.min_duty = 0.12f;
  assert(!G431_PwmMakeTiming(&config, &timing));
  config = DefaultConfig();
  config.pwm_hz = 40000;
  config.deadline_margin_ns = 8000;
  assert(
      !G431_PwmMakeTimingForMode(&config, G431_PWM_LATCH_SAME_VALLEY, &timing));
  assert(G431_PwmMakeTimingForMode(&config, G431_PWM_LATCH_NEXT_PEAK, &timing));
  config.deadline_margin_ns =
      6870; /* 谷底模式的采集窗口短于 ADC 与 SPI 预算。 */
  assert(
      !G431_PwmMakeTimingForMode(&config, G431_PWM_LATCH_SAME_VALLEY, &timing));
  assert(G431_PwmMakeTimingForMode(&config, G431_PWM_LATCH_NEXT_PEAK, &timing));
  /* 扩展提交窗口后，ADC 孔径约束仍适用于峰顶模式。 */
  config.min_duty = 0.1f;
  assert(
      !G431_PwmMakeTimingForMode(&config, G431_PWM_LATCH_NEXT_PEAK, &timing));
  config = DefaultConfig();
  config.sample_fraction = NAN;
  assert(!G431_PwmMakeTiming(&config, &timing));
}

int main(void)
{
  TestEncoderAcquisitionBudget();
  TestRatesAndTickWrap();
  TestNextPeakTimingAndGuards();
  TestDeadtimeAndAperture();
  return 0;
}
