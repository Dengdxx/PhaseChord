/** @file pwm_timing.h
 *  @brief 推导 PWM、采样及截止时序，并提供可处理 TIM2 回绕的时间比较。
 */

#ifndef G431_PWM_TIMING_H
#define G431_PWM_TIMING_H

#include "g431_io.h"

enum {
  /* 截止点到锁存边沿额外预留的同步余量（TIM2 ticks）。G431_CaptureMatches
     取一半， 用于比较实测与预期的捕获时刻或周期。 */
  G431_PWM_SYNC_GUARD_TICKS = 16,
  /* 截止点前为写三相 CCR 预留的固定预算（TIM2 ticks）。 */
  G431_PWM_WRITE_GUARD_TICKS = 48,
  /* deadline_margin_ns 请求值下限；实际截止点距锁存边沿另加同步容差。 */
  G431_PWM_MIN_MARGIN_NS = 500,
  /* tDTS=1/170 MHz 时 DTG 编码的上限：1008 tDTS ≈ 5929 ns。 */
  G431_PWM_MAX_DEADTIME_NS = 5929,
  /* ADC1/2 时钟 42.5 MHz，采样与转换各 12.5 个 ADC 周期。根据 DS12589 表 60，
     注入触发未打断常规转换时，异步触发延迟最多 2.5 个 ADC 周期。换算到 170 MHz
     的 TIM2 即触发 10 ticks、采样 50 ticks。 */
  G431_ADC_TRIGGER_TICKS = 10,
  G431_ADC_SAMPLE_TICKS = 50,
  /* 采样加转换共 2×12.5 个 ADC 周期，用于估算一次注入转换的时间。 */
  G431_ADC_CONVERSION_TICKS = 2 * G431_ADC_SAMPLE_TICKS,
  /* SPI1 分频 16，16 位帧、时钟 10.625 MHz，缩短两帧时间以留出 40 kHz
     偶校验重读窗口。 CS 建立和保持分别按 MT6816 的最短要求 100 ns 和半个 SCK
     周期留出余量， 帧间另留片选高电平时间。 */
  G431_ENCODER_SPI_DIVISOR = 16,
  G431_ENCODER_FRAME_TICKS = 16 * G431_ENCODER_SPI_DIVISOR,
  G431_ENCODER_CS_SETUP_TICKS = 26,
  G431_ENCODER_CS_HOLD_TICKS = G431_ENCODER_SPI_DIVISOR / 2 + 4,
  G431_ENCODER_CS_HIGH_TICKS = 20,
  /* 采集预算：触发 + 转换 + 两次编码器事务（CS 建立、帧、保持）+ 帧间高电平，
     再加 128 ticks 固定余量，覆盖中断入口、外设访问与记账。这是配置下限，
     实际采集与提交由 TIM2 截止检查判定。 */
  G431_PWM_ACQUISITION_TICKS = G431_ADC_TRIGGER_TICKS +
      G431_ADC_CONVERSION_TICKS +
      2 * (G431_ENCODER_CS_SETUP_TICKS + G431_ENCODER_FRAME_TICKS +
           G431_ENCODER_CS_HOLD_TICKS) +
      G431_ENCODER_CS_HIGH_TICKS + 128,
};

typedef struct {
  uint32_t arr;             /* TIM1 ARR：中心对齐下每半周期的计数值。 */
  uint32_t period;          /* 完整 PWM 周期 = 2×arr（TIM2 ticks）。 */
  uint32_t sample;          /* 采样比较值 CCR4，等于下计数触发时距谷底的 tick 数。 */
  uint32_t cutoff_offset;   /* 采样捕获到提交截止点的 TIM2 ticks。 */
  uint32_t latch_offset;    /* 采样捕获到 CCR 锁存边沿的 TIM2 ticks。 */
  uint32_t edge_guard;      /* 提交截止点到锁存边沿的保护量（TIM2 ticks）。 */
  uint32_t duty_min;        /* 最小占空比对应的比较值，向上取整。 */
  uint32_t deadtime_code;   /* 可直接写入 TIM1_BDTR.DTG 的编码。 */
} G431_PwmTiming;

/* 把纳秒向上取整为 TIM2 ticks。PWM 配置的输入小于 25000 ns，远低于 32 位中间值的上限。 */
static inline uint32_t G431_PwmTicksFromNs(uint32_t ns)
{
  return (ns * (G431_TIM2_HZ / 1000000) + 999) / 1000;
}

/* 由 config 推导 TIM1/TIM2 时序，写入调用方提供的 t。配置超出范围，或采集、
   提交、死区和采样窗预算无法同时满足时返回 false，此时 t 可能只填了一部分。
   实际运行余量由 TIM2 截止检查和 ISR 统计确认。 */
static inline bool G431_PwmIsAllowedHz(uint32_t hz) {
  return hz == 20000u || hz == 30000u || hz == 40000u;
}

static inline bool G431_PwmMakeTimingForMode(const G431_PwmConfig* config,
                                             G431_PwmLatchMode mode,
                                             G431_PwmTiming* t) {
  if (!G431_PwmIsAllowedHz(config->pwm_hz) || config->deadtime_ns == 0 ||
      config->deadtime_ns > G431_PWM_MAX_DEADTIME_NS ||
      config->deadline_margin_ns < G431_PWM_MIN_MARGIN_NS ||
      config->deadline_margin_ns >= 25000 ||
      !(config->sample_fraction >= 0.5f && config->sample_fraction <= 0.99f) ||
      !(config->min_duty > 0.0f && config->min_duty < 0.5f)) {
    return false;
  }

  /* 中心对齐下一个完整周期为 2×ARR，故 ARR 四舍五入为 TIM2 频率除以 2×PWM 频率。 */
  t->arr = (G431_TIM2_HZ + config->pwm_hz) / (2 * config->pwm_hz);
  t->period = 2 * t->arr;
  t->sample = (uint32_t)(config->sample_fraction * (float)t->arr + 0.5f);
  const uint32_t margin = G431_PwmTicksFromNs(config->deadline_margin_ns);
  const uint32_t deadtime = G431_PwmTicksFromNs(config->deadtime_ns);
  /* 计算截止点时额外扣除同步容差，以吸收 TIM1 触发到 TIM2 捕获的误差。 */
  t->edge_guard = margin + G431_PWM_SYNC_GUARD_TICKS;
  /* 下数到谷底需 sample ticks，下一峰顶还需完整的上数半周期。 */
  t->latch_offset = t->sample + (mode == G431_PWM_LATCH_NEXT_PEAK ? t->arr : 0);
  if (t->latch_offset <=
      t->edge_guard + G431_PWM_WRITE_GUARD_TICKS + G431_PWM_ACQUISITION_TICKS) {
    return false;
  }
  t->cutoff_offset = t->latch_offset - t->edge_guard;
  const float duty_ticks = config->min_duty * (float)t->arr;
  t->duty_min = (uint32_t)duty_ticks;
  t->duty_min += (float)t->duty_min < duty_ticks;

  /* RM0440 TIMx_BDTR.DTG：按档位向上取整到请求的死区。 */
  uint32_t encoded_ticks = deadtime;
  if (deadtime <= 127)
  {
    t->deadtime_code = deadtime;
  }
  else if (deadtime <= 254)
  {
    encoded_ticks = (deadtime + 1) / 2 * 2;
    t->deadtime_code = 0x80u + encoded_ticks / 2 - 64;
  }
  else if (deadtime <= 504)
  {
    encoded_ticks = (deadtime + 7) / 8 * 8;
    t->deadtime_code = 0xc0u + encoded_ticks / 8 - 32;
  }
  else
  {
    encoded_ticks = (deadtime + 15) / 16 * 16;
    t->deadtime_code = 0xe0u + encoded_ticks / 16 - 32;
  }

  /* 在下计数中，抵达最早可能的比较沿（CNT = arr - duty_min）前须留足触发
     延迟、采样孔径及死区余量。谷底和峰顶附近的最短脉冲宽度也须大于死区。 */
  const uint32_t aperture_ticks = G431_ADC_TRIGGER_TICKS + G431_ADC_SAMPLE_TICKS;
  return t->duty_min * 2 < t->arr && t->duty_min * 2 > encoded_ticks &&
         t->sample > t->arr - t->duty_min + encoded_ticks + aperture_ticks;
}

static inline G431_PwmLatchMode G431_PwmBuildLatchMode(void) {
  return PHASECHORD_PWM_LATCH_NEXT_PEAK ? G431_PWM_LATCH_NEXT_PEAK
                                        : G431_PWM_LATCH_SAME_VALLEY;
}

static inline bool G431_PwmMakeTiming(const G431_PwmConfig* config,
                                      G431_PwmTiming* t) {
  return G431_PwmMakeTimingForMode(config, G431_PwmBuildLatchMode(), t);
}

/* 峰顶锁存时，从所属采样后的下计数或随后的上计数推算距峰顶的剩余时间。
   仍在采样点之前的下计数属于另一个写入窗口，返回 0。 */
static inline uint32_t G431_PwmPeakSlack(const G431_PwmTiming* t,
                                         uint32_t count, bool down) {
  if (down) {
    return count <= t->sample ? count + t->arr : 0;
  }
  return t->arr - count;
}

/* 判断 TIM2 时间戳 a 是否早于 b，可跨 32 位回绕。调用方须保证两者实际间隔
   小于半个计数范围；相等时返回 false。 */
static inline bool G431_TickBefore(uint32_t a, uint32_t b)
{
  return a - b > UINT32_MAX / 2;
}

/* 捕获值是否落在期望值 ±G431_PWM_SYNC_GUARD_TICKS/2 内；差值运算天然回绕安全。 */
static inline bool G431_CaptureMatches(uint32_t captured, uint32_t expected)
{
  const uint32_t tolerance = G431_PWM_SYNC_GUARD_TICKS / 2;
  return captured - expected + tolerance <= 2 * tolerance;
}

/* 从有效的 CCR4 触发捕获推算 PWM 生效区间的中点（TIM2 ticks）。
   新比较值在锁存边沿统一更新，再过半周期到达区间中点。 */
static inline uint32_t G431_PwmMidpoint(const G431_PwmTiming *t, uint32_t capture)
{
  return capture + t->latch_offset + t->arr;
}

#endif
