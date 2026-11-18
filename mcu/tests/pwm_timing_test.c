#include "board/pwm_timing.h"

#include <assert.h>
#include <math.h>

static G431_PwmConfig DefaultConfig(void)
{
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
    assert(G431_PwmMakeTiming(&config, &timing));
    assert(timing.period == periods[i] && timing.arr * 2 == periods[i]);
    assert(timing.deadtime_code == 34);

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
  config.deadline_margin_ns = 6870;  /* Leaves 681 ticks, shorter than ADC and SPI alone. */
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
