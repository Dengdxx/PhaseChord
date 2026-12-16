/** @file measurement.c
 *  @brief 解码 MT6816 读数并计算电流零偏、相电流和增益。
 */

#include "measurement.h"

#include <math.h>

#if defined(__arm__) && defined(__clang__)
/* 与采集路径融合，避免角度和状态返回值的打包及跨区调用。 */
__attribute__((always_inline))
#endif
MT6816_Reading MT6816_Decode(uint16_t high_reply, uint16_t low_reply) {
  /* MT6816 Rev. 2.1 §8.6.5：两个回复的低字节拼成角度与状态字。 */
  const uint16_t data = (uint16_t)((high_reply << 8) | (low_reply & 0xffu));
  /* 16 位折叠异或得到偶校验：最低位为 0 表示通过。 */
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

PHASECHORD_COLD_FLASH void G431_AccumulateZero(G431_PhaseSample* phase,
                                               uint32_t* sum,
                                               G431_CurrentAdcRange range) {
  if (phase->zero_valid)
  {
    return;
  }

  if (!phase->raw_valid || !G431_CurrentAdcInRange(phase->raw, range))
  {
    /* 被截顶打断的批次若只丢弃越界样本，均值会偏向窗内尾部，因此整批重来。 */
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
    /* 无效样本不得留下上一次的电流值。 */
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
  /* 零偏未建立、样本越界或码值没有变化时无法反算增益；带符号比值保留采样方向。 */
  if (!phase->zero_valid || !G431_CurrentAdcInRange(raw, range) || delta == 0.0f)
  {
    return false;
  }

  return G431_UpdatePhaseGain(phase, known_amps / delta, range);
}
