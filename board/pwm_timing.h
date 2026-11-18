#ifndef G431_PWM_TIMING_H
#define G431_PWM_TIMING_H

#include "g431_io.h"

enum {
  G431_PWM_SYNC_GUARD_TICKS = 16,
  G431_PWM_WRITE_GUARD_TICKS = 48,
  G431_PWM_MIN_MARGIN_NS = 500,
  G431_PWM_MAX_DEADTIME_NS = 5929,
  /* ADC1/2 run at 42.5 MHz, with 12.5 cycles for sampling and conversion each.
     DS12589 Table 60 bounds the asynchronous trigger latency at 2.5 ADC cycles. */
  G431_ADC_TRIGGER_TICKS = 10,
  G431_ADC_SAMPLE_TICKS = 50,
  G431_ADC_CONVERSION_TICKS = 2 * G431_ADC_SAMPLE_TICKS,
  /* SPI1 uses 16-bit frames and a clock prescaler of 16. */
  G431_ENCODER_FRAME_TICKS = 16 * 16,
  G431_ENCODER_CS_SETUP_TICKS = 26,
  G431_ENCODER_CS_HOLD_TICKS = 12,
  G431_ENCODER_CS_HIGH_TICKS = 20,
  /* Allow for IRQ entry, peripheral accesses and frame bookkeeping. This is
     a configuration floor. TIM2 checks the actual acquisition and commit. */
  G431_PWM_ACQUISITION_TICKS = G431_ADC_TRIGGER_TICKS + G431_ADC_CONVERSION_TICKS +
      2 * (G431_ENCODER_CS_SETUP_TICKS + G431_ENCODER_FRAME_TICKS + G431_ENCODER_CS_HOLD_TICKS) +
      G431_ENCODER_CS_HIGH_TICKS + 128,
};

typedef struct {
  uint32_t arr;
  uint32_t period;
  uint32_t sample;
  uint32_t cutoff_offset;
  uint32_t edge_guard;
  uint32_t duty_min;
  uint32_t deadtime_code;
} G431_PwmTiming;

static inline uint32_t G431_PwmTicksFromNs(uint32_t ns)
{
  return (ns * (G431_TIM2_HZ / 1000000) + 999) / 1000;
}

static inline bool G431_PwmMakeTiming(const G431_PwmConfig *config, G431_PwmTiming *t)
{
  if ((config->pwm_hz != 20000 && config->pwm_hz != 30000 && config->pwm_hz != 40000) ||
      config->deadtime_ns == 0 || config->deadtime_ns > G431_PWM_MAX_DEADTIME_NS ||
      config->deadline_margin_ns < G431_PWM_MIN_MARGIN_NS || config->deadline_margin_ns >= 25000 ||
      !(config->sample_fraction >= 0.5f && config->sample_fraction <= 0.99f) ||
      !(config->min_duty > 0.0f && config->min_duty < 0.5f))
  {
    return false;
  }

  t->arr = (G431_TIM2_HZ + config->pwm_hz) / (2 * config->pwm_hz);
  t->period = 2 * t->arr;
  t->sample = (uint32_t)(config->sample_fraction * (float)t->arr + 0.5f);
  const uint32_t margin = G431_PwmTicksFromNs(config->deadline_margin_ns);
  const uint32_t deadtime = G431_PwmTicksFromNs(config->deadtime_ns);
  t->edge_guard = margin + G431_PWM_SYNC_GUARD_TICKS;
  if (t->sample <= t->edge_guard + G431_PWM_WRITE_GUARD_TICKS + G431_PWM_ACQUISITION_TICKS)
  {
    return false;
  }
  t->cutoff_offset = t->sample - t->edge_guard;
  const float duty_ticks = config->min_duty * (float)t->arr;
  t->duty_min = (uint32_t)duty_ticks;
  t->duty_min += (float)t->duty_min < duty_ticks;

  /* RM0440 TIMx_BDTR.DTG: round up to the requested deadtime in each range. */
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

  /* Keep trigger latency, the aperture and deadtime ahead of the earliest
     down-count phase transition. */
  const uint32_t aperture_ticks = G431_ADC_TRIGGER_TICKS + G431_ADC_SAMPLE_TICKS;
  return t->duty_min * 2 < t->arr && t->duty_min * 2 > encoded_ticks &&
         t->sample > t->arr - t->duty_min + encoded_ticks + aperture_ticks;
}

static inline bool G431_TickBefore(uint32_t a, uint32_t b)
{
  return a - b > UINT32_MAX / 2;
}

static inline bool G431_CaptureMatches(uint32_t captured, uint32_t expected)
{
  const uint32_t tolerance = G431_PWM_SYNC_GUARD_TICKS / 2;
  return captured - expected + tolerance <= 2 * tolerance;
}

static inline uint32_t G431_PwmMidpoint(const G431_PwmTiming *t, uint32_t capture)
{
  return capture + t->sample + t->arr;
}

#endif
