#include "board/measurement.h"

#include <assert.h>
#include <math.h>

static void TestEncoder(void)
{
  MT6816_Reading reading = MT6816_Decode(0xab00, 0xcd00);
  assert(reading.counts == 0 && reading.parity_ok && !reading.no_magnet);

  reading = MT6816_Decode(0xabff, 0xcdfc);
  assert(reading.counts == 16383 && reading.parity_ok && !reading.no_magnet);

  reading = MT6816_Decode(0xab40, 0xcd01);
  assert(reading.counts == 4096 && reading.parity_ok && !reading.no_magnet);

  reading = MT6816_Decode(0xab40, 0xcd00);
  assert(reading.counts == 4096 && !reading.parity_ok && !reading.no_magnet);

  reading = MT6816_Decode(0xab40, 0xcd02);
  assert(reading.counts == 4096 && reading.parity_ok && reading.no_magnet);
}

static void TestCurrent(void)
{
  const G431_CurrentAdcRange range = {G431_CURRENT_ADC_MIN_COUNTS, G431_CURRENT_ADC_MAX_COUNTS};
  G431_PhaseSample phase = {
    .amps_per_count = G431_DEFAULT_AMPS_PER_COUNT,
    .raw = 2048,
    .raw_valid = true,
  };
  uint32_t zero_sum = 0;
  G431_UpdatePhaseCurrent(&phase, range);
  assert(!phase.current_valid);
  assert(!G431_CalibratePhaseGain(&phase, 1.0f, 2100, range));

  phase.raw_valid = false;
  G431_AccumulateZero(&phase, &zero_sum, range);
  phase.raw_valid = true;
  phase.raw = 4095;
  G431_AccumulateZero(&phase, &zero_sum, range);
  assert(phase.zero_samples == 0 && zero_sum == 0);

  for (unsigned i = 0; i < G431_ZERO_SAMPLES - 1; ++i)
  {
    phase.raw = 2048 + (i % 2);
    G431_AccumulateZero(&phase, &zero_sum, range);
    assert(!phase.zero_valid);
  }
  phase.raw = 2049;
  G431_AccumulateZero(&phase, &zero_sum, range);
  assert(phase.zero_valid && phase.offset_counts == 2048.5f);

  phase.raw = 2099;
  G431_AccumulateZero(&phase, &zero_sum, range);
  assert(phase.zero_samples == G431_ZERO_SAMPLES && phase.offset_counts == 2048.5f);
  G431_UpdatePhaseCurrent(&phase, range);
  assert(phase.current_valid &&
         fabsf(phase.amps - 50.5f * G431_DEFAULT_AMPS_PER_COUNT) < 1e-6f);
  assert(G431_CalibratePhaseGain(&phase, -2.0f, phase.raw, range));
  assert(phase.current_valid && fabsf(phase.amps + 2.0f) < 1e-6f);
  assert(!G431_UpdatePhaseGain(&phase, 0.0f, range));
  assert(!G431_UpdatePhaseGain(&phase, INFINITY, range));
  assert(!G431_CalibratePhaseGain(&phase, NAN, phase.raw, range));
  G431_UpdatePhaseCurrent(&phase, range);
  assert(phase.current_valid && fabsf(phase.amps + 2.0f) < 1e-6f);

  phase.raw = 0;
  G431_UpdatePhaseCurrent(&phase, range);
  assert(!phase.current_valid && phase.amps == 0.0f);
}

static void TestLinearRange(void)
{
  const G431_CurrentAdcRange range = {100, 4000};
  G431_PhaseSample phase = {
    .raw = 99,
    .raw_valid = true,
    .offset_counts = 2048.0f,
    .amps_per_count = G431_DEFAULT_AMPS_PER_COUNT,
  };
  uint32_t zero_sum = 0;
  G431_AccumulateZero(&phase, &zero_sum, range);
  assert(phase.zero_samples == 0);
  phase.raw = 100;
  G431_AccumulateZero(&phase, &zero_sum, range);
  assert(phase.zero_samples == 1 && zero_sum == 100);
  phase.raw = 4001;
  G431_AccumulateZero(&phase, &zero_sum, range);
  assert(phase.zero_samples == 0 && zero_sum == 0);
  for (unsigned i = 0; i < G431_ZERO_SAMPLES; ++i)
  {
    phase.raw = 2048;
    G431_AccumulateZero(&phase, &zero_sum, range);
  }
  assert(phase.zero_valid && phase.offset_counts == 2048.0f);

  phase.raw = 100;
  G431_UpdatePhaseCurrent(&phase, range);
  assert(phase.current_valid);
  phase.raw = 4000;
  G431_UpdatePhaseCurrent(&phase, range);
  assert(phase.current_valid);
  assert(G431_CalibratePhaseGain(&phase, 1.5f, 4000, range));
  assert(!G431_CalibratePhaseGain(&phase, 1.5f, 4001, range));
  phase.raw = 4001;
  G431_UpdatePhaseCurrent(&phase, range);
  assert(phase.raw_valid && !phase.current_valid && phase.amps == 0.0f);
  G431_UpdatePhaseCurrent(&phase, (G431_CurrentAdcRange){100, 4001});
  assert(phase.current_valid);
}

int main(void)
{
  TestEncoder();
  TestCurrent();
  TestLinearRange();
  return 0;
}
