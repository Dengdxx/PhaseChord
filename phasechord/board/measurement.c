#include "measurement.h"

#include <math.h>

MT6816_Reading MT6816_Decode(uint16_t high_reply, uint16_t low_reply)
{
  /* MT6816 Rev. 2.1 section 8.6.5: the two low RX bytes contain angle and status. */
  const uint16_t data = (uint16_t)((high_reply << 8) | (low_reply & 0xffu));
  uint16_t parity = data;
  parity ^= parity >> 8;
  parity ^= parity >> 4;
  parity ^= parity >> 2;
  parity ^= parity >> 1;
  return (MT6816_Reading){
    .counts = data >> 2,
    .parity_ok = (parity & 1u) == 0,
    .no_magnet = (data & 2u) != 0,
  };
}

void G431_AccumulateZero(G431_PhaseSample *phase, uint32_t *sum, G431_CurrentAdcRange range)
{
  if (phase->zero_valid)
  {
    return;
  }

  if (!phase->raw_valid || !G431_CurrentAdcInRange(phase->raw, range))
  {
    /* A batch interrupted by clipping could bias the mean toward the in-range tail. */
    *sum = 0;
    phase->zero_samples = 0;
    return;
  }

  *sum += phase->raw;
  if (++phase->zero_samples == G431_ZERO_SAMPLES)
  {
    phase->offset_counts = (float)*sum / G431_ZERO_SAMPLES;
    phase->zero_valid = true;
  }
}

void G431_UpdatePhaseCurrent(G431_PhaseSample *phase, G431_CurrentAdcRange range)
{
  phase->amps = (phase->raw - phase->offset_counts) * phase->amps_per_count;
  phase->current_valid = phase->raw_valid && phase->zero_valid &&
                         G431_CurrentAdcInRange(phase->raw, range) && isfinite(phase->amps);
  if (!phase->current_valid)
  {
    phase->amps = 0.0f;
  }
}

bool G431_UpdatePhaseGain(G431_PhaseSample *phase, float amps_per_count, G431_CurrentAdcRange range)
{
  if (!isfinite(amps_per_count) || amps_per_count == 0.0f)
  {
    return false;
  }

  phase->amps_per_count = amps_per_count;
  G431_UpdatePhaseCurrent(phase, range);
  return true;
}

bool G431_CalibratePhaseGain(G431_PhaseSample *phase, float known_amps, uint16_t raw, G431_CurrentAdcRange range)
{
  const float delta = raw - phase->offset_counts;
  if (!phase->zero_valid || !G431_CurrentAdcInRange(raw, range) || delta == 0.0f)
  {
    return false;
  }

  return G431_UpdatePhaseGain(phase, known_amps / delta, range);
}
