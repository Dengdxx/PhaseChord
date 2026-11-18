#ifndef G431_IO_H
#define G431_IO_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
  G431_PHASE_A,
  G431_PHASE_B,
  G431_PHASE_C,
  G431_PHASE_COUNT,
  G431_TIM2_HZ = 170000000,
  G431_SAMPLE_HZ = 20000,
  G431_ZERO_SAMPLES = 128,
  G431_CURRENT_ADC_MIN_COUNTS = 1,
  G431_CURRENT_ADC_MAX_COUNTS = 4094,
};

typedef struct {
  float offset_counts;
  float amps_per_count;
  float amps;
  uint16_t raw;
  uint16_t zero_samples;
  bool raw_valid;
  bool zero_valid;
  bool current_valid;
} G431_PhaseSample;

typedef struct {
  uint32_t pwm_hz;
  uint32_t deadtime_ns;
  uint32_t deadline_margin_ns;
  float sample_fraction;  /* CCR4 / ARR, sampled on the down-count. */
  float min_duty;
} G431_PwmConfig;

typedef enum {
  G431_FAULT_NONE,
  G431_FAULT_ADC,
  G431_FAULT_SPI,
  G431_FAULT_ENCODER,
  G431_FAULT_OVERRUN,
  G431_FAULT_BREAK,
} G431_Fault;

typedef enum {
  G431_INJECT_MISSING_ADC = 1,
  G431_INJECT_MISSING_SPI,
  G431_INJECT_OVERRUN,
  G431_INJECT_BREAK,
} G431_FaultInjection;

typedef struct {
  uint32_t cycle;
  uint32_t current_tick;  /* TIM2 capture of the shared ADC trigger. */
  uint32_t phase_c_tick;  /* Separate ADC1 regular conversion start. */
  uint32_t encoder_tick;  /* First CS assertion, before sensor delay correction. */
  uint32_t pwm_tick;  /* Midpoint of the next PWM interval in TIM2 ticks. */
  uint32_t pwm_period_ticks;
  float pwm_hz;
  float pwm_dt;
  G431_PhaseSample phase[G431_PHASE_COUNT];
  float reconstructed_c_amps;
  float vbus_volts;
  uint32_t adc_errors;
  uint32_t timing_errors;
  uint32_t spi_errors;
  uint32_t parity_errors;
  uint32_t magnet_errors;
  uint32_t isr_cycles;
  uint32_t max_isr_cycles;
  uint32_t deadline_margin_ticks;
  uint32_t min_deadline_margin_ticks;
  uint32_t overruns;
  G431_Fault fault;
  uint32_t fault_cycle;
  uint32_t fault_tick;
  uint16_t fault_raw_a;
  uint16_t fault_raw_b;
  uint16_t fault_encoder_raw;
  uint16_t encoder_raw;
  bool current_tick_valid;
  bool reconstructed_c_valid;
  bool vbus_valid;
  bool encoder_valid;
  bool encoder_parity_ok;
  bool encoder_no_magnet;
  bool encoder_spi_ok;
  bool zero_active;
  bool running;
  bool pwm_armed;
  bool pwm_enabled;
} G431_Snapshot;

/* Call once after CubeMX peripheral initialization. The six PWM outputs stay low. */
bool G431_IO_Start(void);
void G431_IO_Poll(void);
void G431_IO_GetSnapshot(G431_Snapshot *sample);
/* Configure while idle. Acquisition restarts with fresh data at the new rate. */
bool G431_IO_ConfigurePwm(const G431_PwmConfig *config);
/* Positive-going analog thresholds in ADC counts; call from the foreground. */
bool G431_IO_ConfigureBreak(uint16_t phase_a_counts, uint16_t phase_b_counts);
/* Requests a neutral preload followed by MOE at the next TIM1 underflow. */
bool G431_IO_EnableOutputs(void);
/* Foreground readiness; output arming also checks the latest sample's deadline. */
const char *G431_IO_OutputBlocker(void);
bool G431_IO_CommitPwm(uint32_t cycle, float a, float b, float c);
void G431_IO_DisableOutputs(void);
G431_Fault G431_IO_GetFault(void);
bool G431_IO_ClearFault(void);
bool G431_IO_Pause(void);
bool G431_IO_Resume(void);
bool G431_IO_InjectFault(G431_FaultInjection injection);

/* Call with verified zero phase current. Each phase needs fresh samples. */
bool G431_IO_RequestZero(void);
void G431_IO_ZeroCancel(void);
/* Inclusive linear ADC bounds for all three phases; change with PWM off. */
bool G431_IO_SetCurrentAdcRange(uint16_t min_counts, uint16_t max_counts);
bool G431_IO_SetCurrentGain(unsigned phase, float amps_per_count);
bool G431_IO_CalibrateCurrentGain(unsigned phase, float known_amps, uint16_t raw);
bool G431_IO_SetCurrentCalibration(unsigned phase, float offset_counts, float gain, bool valid);

bool G431_IO_HandleAdcIrq(void);
void G431_IO_HandleDeadlineIrq(void);
void G431_IO_HandleBreakIrq(void);
void G431_IO_HandleUpdateIrq(void);

/* Runs in the ADC ISR. Poll invalidates stalled data for GetSnapshot. */
/* GetSnapshot reports the latest completed ISR timing. */
void G431_IO_OnSample(const G431_Snapshot *sample);

#ifdef __cplusplus
}
#endif

#endif
