/** @file measurement.h
 *  @brief 编码器读数解码与电流采样换算接口。
 */

#ifndef G431_MEASUREMENT_H
#define G431_MEASUREMENT_H

#include "g431_io.h"

/* 默认电流增益：3.3 V 参考 / 4096 counts / 5 mΩ 采样电阻 / 20 倍放大。 */
#define G431_DEFAULT_AMPS_PER_COUNT (3.3f / (4096.0f * 0.005f * 20.0f))

typedef struct {
  uint16_t counts;     /* 单圈角度码值，0–16383。 */
  bool parity_ok;      /* 16 位角度字的偶校验是否通过。 */
  bool no_magnet;      /* 传感器报告磁通密度不足；偶校验通过时可信。 */
} MT6816_Reading;

/* 三相共用的电流 ADC 有效闭区间（ADC 码），实测取三路线性窗的交集。
   测量方法见 docs/hardware-validation.md。 */
typedef struct {
  uint16_t min_counts;
  uint16_t max_counts;
} G431_CurrentAdcRange;

/* 判断原始 ADC 码 raw 是否落在 range 的闭区间内。 */
static inline bool G431_CurrentAdcInRange(uint16_t raw, G431_CurrentAdcRange range)
{
  return raw >= range.min_counts && raw <= range.max_counts;
}

/* 解析两帧 SPI 回复，依次传入高、低字节读取事务的 16 位回复，各取低 8 位。
   调用方只在 parity_ok 为真且 no_magnet 为假时使用返回的角度码。 */
MT6816_Reading MT6816_Decode(uint16_t high_reply, uint16_t low_reply);
/* 累积一次实际零电流采样，采满 G431_ZERO_SAMPLES 个连续合格点后写入零偏并置
   zero_valid，后续调用保持结果。调用方每个原始采样调用一次，开始前清零该相
   的 *sum 和 zero_samples，并清除 zero_valid。无效或越界样本会重置整批。 */
void G431_AccumulateZero(G431_PhaseSample *phase, uint32_t *sum, G431_CurrentAdcRange range);
/* 由 raw 与零偏重算 amps。current_valid 要求 raw_valid、zero_valid、raw 在有效
   窗内且结果有限；任一条件不满足时 amps 置 0，避免控制环沿用旧电流。 */
void G431_UpdatePhaseCurrent(G431_PhaseSample *phase, G431_CurrentAdcRange range);
/* 更新增益并立即重算电流。amps_per_count 非有限或为零时返回 false，且不修改
   任何状态。 */
bool G431_UpdatePhaseGain(G431_PhaseSample *phase, float amps_per_count, G431_CurrentAdcRange range);
/* 由已知电流（A）与对应原始码反算带符号增益。要求 zero_valid 为真且 raw 在
   有效窗内并与零偏不同；条件不符或增益非有限、为零时返回 false，保留原标定。 */
bool G431_CalibratePhaseGain(G431_PhaseSample *phase, float known_amps, uint16_t raw, G431_CurrentAdcRange range);

#endif
