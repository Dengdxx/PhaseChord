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
  assert(!G431_PwmMakeTiming(&config, &timing));
  config.deadline_margin_ns = 6870;  /* 采样点减去截止和写保护后只剩 681 tick，短于 ADC 与 SPI 采集所需。 */
  assert(!G431_PwmMakeTiming(&config, &timing));
  config = DefaultConfig();
  config.sample_fraction = NAN;
  assert(!G431_PwmMakeTiming(&config, &timing));
}

int main(void)
{
  TestRatesAndTickWrap();
  TestDeadtimeAndAperture();
  return 0;
}
