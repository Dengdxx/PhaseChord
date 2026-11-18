#ifndef G431_MEASUREMENT_H
#define G431_MEASUREMENT_H

#include "g431_io.h"

#define G431_DEFAULT_AMPS_PER_COUNT (3.3f / (4096.0f * 0.005f * 20.0f))

typedef struct {
  uint16_t counts;
  bool parity_ok;
  bool no_magnet;
} MT6816_Reading;

typedef struct {
  uint16_t min_counts;
  uint16_t max_counts;
} G431_CurrentAdcRange;

static inline bool G431_CurrentAdcInRange(uint16_t raw, G431_CurrentAdcRange range)
{
  return raw >= range.min_counts && raw <= range.max_counts;
}

MT6816_Reading MT6816_Decode(uint16_t high_reply, uint16_t low_reply);
void G431_AccumulateZero(G431_PhaseSample *phase, uint32_t *sum, G431_CurrentAdcRange range);
void G431_UpdatePhaseCurrent(G431_PhaseSample *phase, G431_CurrentAdcRange range);
bool G431_UpdatePhaseGain(G431_PhaseSample *phase, float amps_per_count, G431_CurrentAdcRange range);
bool G431_CalibratePhaseGain(G431_PhaseSample *phase, float known_amps, uint16_t raw, G431_CurrentAdcRange range);

#endif
