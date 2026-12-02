/** @file measurement_test.c
 *  @brief 测量测试：覆盖 MT6816 解码、电流零偏累积边界和相电流增益标定。
 */

#include "board/measurement.h"

#include <assert.h>
#include <math.h>

static void TestEncoder(void)
{
  /* 解码只使用两个回复字的低 8 位：高字低字节为角度高位，低字低字节含角度低位与状态。 */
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

  /* 台架捕获的坏帧必须丢弃，即使前后回复的角度高字节都相同。 */
  reading = MT6816_Decode(0x0f, 0xd1);
  assert(reading.counts == 1012 && reading.parity_ok && !reading.no_magnet);
  reading = MT6816_Decode(0x0f, 0x70);
  assert(reading.counts == 988 && !reading.parity_ok);
  reading = MT6816_Decode(0x0f, 0x2d);
  assert(reading.counts == 971 && reading.parity_ok && !reading.no_magnet);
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
  /* 未完成零偏累积时电流无效，也无法由已知电流反算增益。 */
  assert(!phase.current_valid);
  assert(!G431_CalibratePhaseGain(&phase, 1.0f, 2100, range));

  phase.raw_valid = false;
  G431_AccumulateZero(&phase, &zero_sum, range);
  phase.raw_valid = true;
  phase.raw = 4095;
  /* 越限样本丢弃整批累积，避免截断尾部拉偏零偏均值。 */
  G431_AccumulateZero(&phase, &zero_sum, range);
  assert(phase.zero_samples == 0 && zero_sum == 0);

  for (unsigned i = 0; i < G431_ZERO_SAMPLES - 1; ++i)
  {
    /* 128 个样本交替 2048/2049，最后均值应为 2048.5。 */
    phase.raw = 2048 + (i % 2);
    G431_AccumulateZero(&phase, &zero_sum, range);
    assert(!phase.zero_valid);
  }
  phase.raw = 2049;
  G431_AccumulateZero(&phase, &zero_sum, range);
  assert(phase.zero_valid && phase.offset_counts == 2048.5f);

  phase.raw = 2099;
  /* 零偏一旦有效，后续样本不再改写结果。 */
  G431_AccumulateZero(&phase, &zero_sum, range);
  assert(phase.zero_samples == G431_ZERO_SAMPLES && phase.offset_counts == 2048.5f);
  G431_UpdatePhaseCurrent(&phase, range);
  assert(phase.current_valid &&
         fabsf(phase.amps - 50.5f * G431_DEFAULT_AMPS_PER_COUNT) < 1e-6f);
  assert(G431_CalibratePhaseGain(&phase, -2.0f, phase.raw, range));
  assert(phase.current_valid && fabsf(phase.amps + 2.0f) < 1e-6f);
  /* 无效增益不得覆盖已标定的电流换算。 */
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
  /* 线性窗边界包含端点，越界样本同样清空零偏累积。 */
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
  /* 上限可配置，4001 在放宽后的窗口内重新有效。 */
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
