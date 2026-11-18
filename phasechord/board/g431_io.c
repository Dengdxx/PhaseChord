#include "g431_io.h"

#include "adc.h"
#include "critical.h"
#include "measurement.h"
#include "pwm_timing.h"
#include "spi.h"

#include <math.h>

enum {
  PHASE_C_MAX_AGE_TICKS = 2 * (G431_TIM2_HZ / 1000),
  ZERO_TIMEOUT_TICKS = G431_TIM2_HZ / 2,
  SPI_TIMEOUT_TICKS = 4 * (G431_TIM2_HZ / 1000000),
  BREAK_SETTLE_TICKS = 25 * (G431_TIM2_HZ / 1000000),
  ADC_DRAIN_TICKS = 2 * (G431_TIM2_HZ / 1000000),
};

#define SPI_ERRORS (SPI_SR_OVR | SPI_SR_MODF | SPI_SR_FRE)
#define SPI_BUSY (SPI_SR_BSY | SPI_SR_FTLVL | SPI_SR_FRLVL)
#define ADC_INJECTED_FLAGS (ADC_ISR_JEOC | ADC_ISR_JEOS | ADC_ISR_JQOVF)
#define ADC_REGULAR_FLAGS (ADC_ISR_EOC | ADC_ISR_EOS | ADC_ISR_OVR)
#define BREAK_FLAGS (TIM_SR_BIF | TIM_SR_SBIF | TIM_SR_B2IF)
#define PWM_CHANNELS (TIM_CCER_CC1E | TIM_CCER_CC1NE | TIM_CCER_CC2E | \
                      TIM_CCER_CC2NE | TIM_CCER_CC3E | TIM_CCER_CC3NE)

typedef enum {
  PWM_OFF,
  PWM_ARMED,
  PWM_WAIT_BOTTOM,
  PWM_ON,
} PwmState;

typedef enum {
  WAIT_ADC,
  WAIT_SPI,
  WAIT_COMMIT,
  COMMITTED,
} CycleStage;

static G431_Snapshot snapshot;
static G431_PwmTiming timing;
static G431_CurrentAdcRange current_adc_range = {
  G431_CURRENT_ADC_MIN_COUNTS, G431_CURRENT_ADC_MAX_COUNTS,
};
static uint32_t zero_sum[G431_PHASE_COUNT];
static uint32_t zero_start_tick;
static uint32_t last_irq_tick;
static uint32_t last_capture_tick;
static uint32_t regular_start_tick;
static uint32_t spi_cr1;
static uint32_t spi_cr2;
static uint32_t phase_c_divider;
static uint32_t arm_bottom_tick;
static uint32_t fault_sample_cycle;
static volatile uint32_t deadline_capture;
static volatile uint32_t deadline_cycle;
static volatile CycleStage stage;
static volatile PwmState pwm_state;
static volatile G431_Fault first_fault;
static volatile G431_FaultInjection injection;
static bool break_configuring;
static bool break_configured;
static uint16_t break_a;
static uint16_t break_b;
static bool started;
static bool paused;
static bool have_capture;
static bool regular_pending;
static bool latest_usable;
static bool discard_injected = true;

static void StopOutputs(void)
{
  CLEAR_BIT(TIM1->BDTR, TIM_BDTR_MOE | TIM_BDTR_AOE);
  CLEAR_BIT(TIM1->DIER, TIM_DIER_UIE);
  CLEAR_BIT(TIM2->DIER, TIM_DIER_CC2IE);
  pwm_state = PWM_OFF;
  snapshot.pwm_armed = false;
  snapshot.pwm_enabled = false;
  injection = 0;
}

void G431_IO_DisableOutputs(void)
{
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  StopOutputs();
  __set_PRIMASK(primask);
}

/* Caller holds the short critical section or is already at priority zero. */
static void LatchFault(G431_Fault fault, uint32_t cycle)
{
  StopOutputs();
  if (first_fault == G431_FAULT_NONE)
  {
    first_fault = fault;
    fault_sample_cycle = snapshot.cycle;
    snapshot.fault = fault;
    snapshot.fault_cycle = cycle;
    snapshot.fault_tick = TIM2->CNT;
    snapshot.fault_raw_a = snapshot.phase[G431_PHASE_A].raw;
    snapshot.fault_raw_b = snapshot.phase[G431_PHASE_B].raw;
    snapshot.fault_encoder_raw = snapshot.encoder_raw;
    snapshot.overruns += fault == G431_FAULT_OVERRUN;
  }
}

static void ConfigureEncoderSelect(void)
{
  /* MX_TIM1_Init has configured the six PWM pins in their TIM1 AFs. */
  GPIO_InitTypeDef gpio = {
    .Pin = ENCODER_CS_Pin,
    .Mode = GPIO_MODE_OUTPUT_PP,
    .Pull = GPIO_NOPULL,
    .Speed = GPIO_SPEED_FREQ_HIGH,
  };
  HAL_GPIO_WritePin(ENCODER_CS_GPIO_Port, ENCODER_CS_Pin, GPIO_PIN_SET);
  HAL_GPIO_Init(ENCODER_CS_GPIO_Port, &gpio);
}

static void WriteCompares(uint32_t a, uint32_t b, uint32_t c)
{
  TIM1->CCR1 = a;
  TIM1->CCR2 = b;
  TIM1->CCR3 = c;
}

static void PrepareCarrier(void)
{
  /* With CEN clear, set DIR up in edge-aligned mode. UG at CNT=0 loads
     ARR/CCRs and RCR=1 before counting so subsequent UEVs occur at bottom. */
  TIM1->CR1 = TIM_CR1_ARPE | TIM_CR1_URS;
  CLEAR_BIT(TIM1->CR1, TIM_CR1_DIR);
  TIM1->CNT = 0;
  TIM1->ARR = timing.arr;
  TIM1->RCR = 1;
  TIM1->CCR4 = timing.sample;
  WriteCompares(timing.arr / 2, timing.arr / 2, timing.arr / 2);
  MODIFY_REG(TIM1->BDTR, TIM_BDTR_DTG | TIM_BDTR_MOE | TIM_BDTR_AOE,
             TIM_BDTR_OSSI | TIM_BDTR_OSSR | timing.deadtime_code);
  SET_BIT(TIM1->CCER, PWM_CHANNELS);
  TIM1->EGR = TIM_EGR_UG;
  SET_BIT(TIM1->CR1, TIM_CR1_CMS_0);
  TIM1->SR = ~TIM_SR_UIF;
}

static void UseTiming(const G431_PwmTiming *settings)
{
  timing = *settings;
  const uint32_t ticks_per_ms = G431_TIM2_HZ / 1000;
  phase_c_divider = (ticks_per_ms + timing.period / 2) / timing.period;
  snapshot.pwm_period_ticks = timing.period;
  snapshot.pwm_hz = (float)G431_TIM2_HZ / (float)timing.period;
  snapshot.pwm_dt = (float)timing.period / (float)G431_TIM2_HZ;
  snapshot.deadline_margin_ticks = 0;
  snapshot.min_deadline_margin_ticks = 0;
  snapshot.max_isr_cycles = 0;
}

bool G431_IO_Start(void)
{
  if (started)
  {
    return true;
  }
  G431_IO_DisableOutputs();
  ConfigureEncoderSelect();

  const G431_PwmConfig defaults = {
    .pwm_hz = G431_SAMPLE_HZ,
    .deadtime_ns = 200,
    .deadline_margin_ns = 2000,
    .sample_fraction = 0.9f,
    .min_duty = 0.15f,
  };
  G431_PwmTiming settings;
  if (!G431_PwmMakeTiming(&defaults, &settings))
  {
    return false;
  }
  UseTiming(&settings);

  for (unsigned phase = 0; phase < G431_PHASE_COUNT; ++phase)
  {
    snapshot.phase[phase].amps_per_count = G431_DEFAULT_AMPS_PER_COUNT;
  }

  if (HAL_ADCEx_Calibration_Start(&hadc1, ADC_SINGLE_ENDED) != HAL_OK ||
      HAL_ADCEx_Calibration_Start(&hadc2, ADC_SINGLE_ENDED) != HAL_OK)
  {
    ++snapshot.adc_errors;
    return false;
  }

  spi_cr1 = SPI1->CR1 & ~SPI_CR1_SPE;
  spi_cr2 = SPI1->CR2;
  SET_BIT(SPI1->CR1, SPI_CR1_SPE);

  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->CYCCNT = 0;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

  PrepareCarrier();
  /* TRGO2 drives ADC1. The same OC4REF edge reaches TIM2 CC1 via TRGO and ITR0. */
  MODIFY_REG(TIM1->CR2, TIM_CR2_MMS, TIM_TRGO_OC4REF);
  CLEAR_BIT(TIM2->SMCR, TIM_SMCR_TS | TIM_SMCR_SMS);
  MODIFY_REG(TIM2->CCMR1, TIM_CCMR1_CC1S, TIM_CCMR1_CC1S);
  SET_BIT(TIM2->CR1, TIM_CR1_CEN);
  SET_BIT(TIM2->CCER, TIM_CCER_CC1E);
  TIM2->SR = 0;

  /* The slave starts listening first. The master alone interrupts on JEOS. */
  if (HAL_ADCEx_InjectedStart(&hadc2) != HAL_OK ||
      HAL_ADCEx_InjectedStart_IT(&hadc1) != HAL_OK)
  {
    ++snapshot.adc_errors;
    return false;
  }

  last_irq_tick = TIM2->CNT;
  started = true;
  SET_BIT(TIM1->DIER, TIM_DIER_BIE);
  /* HAL_TIM_PWM_Start on an advanced timer would set MOE. */
  SET_BIT(TIM1->CR1, TIM_CR1_CEN);
  return true;
}

static void WaitTicks(uint32_t start, uint32_t ticks)
{
  while (TIM2->CNT - start < ticks)
  {
  }
}

static bool BreakInputActive(void)
{
  return break_configured && ((COMP1->CSR | COMP3->CSR) & COMP_CSR_VALUE) != 0;
}

static void ConfigureThresholdDac(DAC_TypeDef *dac, uint16_t counts)
{
  CLEAR_BIT(dac->CR, DAC_CR_EN1 | DAC_CR_TEN1);
  /* MODE1=011: internal only, unbuffered; HFSEL=10 for 170 MHz. */
  MODIFY_REG(dac->MCR, DAC_MCR_MODE1 | DAC_MCR_HFSEL,
             DAC_MCR_MODE1_1 | DAC_MCR_MODE1_0 | DAC_MCR_HFSEL_1);
  dac->DHR12R1 = counts;
  SET_BIT(dac->CR, DAC_CR_EN1);
}

bool G431_IO_ConfigureBreak(uint16_t phase_a_counts, uint16_t phase_b_counts)
{
  if (phase_a_counts == 0 || phase_a_counts >= 4095 ||
      phase_b_counts == 0 || phase_b_counts >= 4095)
  {
    return false;
  }

  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  if (!started || pwm_state != PWM_OFF || break_configuring)
  {
    __set_PRIMASK(primask);
    return false;
  }
  if (break_configured && break_a == phase_a_counts && break_b == phase_b_counts)
  {
    __set_PRIMASK(primask);
    return true;
  }

  break_configuring = true;
  CLEAR_BIT(TIM1->DIER, TIM_DIER_BIE);
  CLEAR_BIT(TIM1->BDTR, TIM_BDTR_BKE);
  CLEAR_BIT(COMP1->CSR, COMP_CSR_EN);
  CLEAR_BIT(COMP3->CSR, COMP_CSR_EN);
  __set_PRIMASK(primask);

  /* RM0440 tables 199/200: PA1/COMP1 uses DAC3_CH1. PA0/COMP3 uses
     DAC1_CH1 independently. Route both non-inverted outputs to TIM1 BKIN. */
  __HAL_RCC_DAC3_CLK_ENABLE();
  __HAL_RCC_DAC1_CLK_ENABLE();
  ConfigureThresholdDac(DAC3, phase_a_counts);
  ConfigureThresholdDac(DAC1, phase_b_counts);
  COMP1->CSR = COMP_CSR_INMSEL_2 | COMP_CSR_EN;
  COMP3->CSR = COMP_CSR_INMSEL_2 | COMP_CSR_INMSEL_0 | COMP_CSR_EN;
  WaitTicks(TIM2->CNT, BREAK_SETTLE_TICKS);

  __disable_irq();
  break_a = phase_a_counts;
  break_b = phase_b_counts;
  break_configured = true;
  MODIFY_REG(TIM1->AF1, TIM1_AF1_BKINE | TIM1_AF1_BKCMP1P | TIM1_AF1_BKCMP3P,
             TIM1_AF1_BKCMP1E | TIM1_AF1_BKCMP3E);
  TIM1->SR = ~BREAK_FLAGS;
  SET_BIT(TIM1->BDTR, TIM_BDTR_BKP | TIM_BDTR_BKE);
  if (BreakInputActive())
  {
    LatchFault(G431_FAULT_BREAK, snapshot.cycle);
  }
  else if (first_fault != G431_FAULT_BREAK)
  {
    SET_BIT(TIM1->DIER, TIM_DIER_BIE);
  }
  break_configuring = false;
  __set_PRIMASK(primask);
  return true;
}

static const char *OutputBlocker(void)
{
  if (first_fault != G431_FAULT_NONE) { return "board_fault"; }
  if (!started || paused) { return "board_not_running"; }
  if (pwm_state != PWM_OFF) { return "outputs_active"; }
  if (!break_configured || break_configuring) { return "break_not_configured"; }
  if ((TIM1->SR & BREAK_FLAGS) != 0 || BreakInputActive()) { return "break_active"; }
  if (snapshot.zero_active) { return "zero_in_progress"; }
  if (!snapshot.reconstructed_c_valid || !latest_usable) { return "board_sample"; }
  return NULL;
}

const char *G431_IO_OutputBlocker(void)
{
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  const char *blocker = OutputBlocker();
  __set_PRIMASK(primask);
  return blocker;
}

bool G431_IO_EnableOutputs(void)
{
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  const bool ready = OutputBlocker() == NULL &&
                     TIM2->CNT - snapshot.current_tick < timing.period;
  if (ready)
  {
    deadline_capture = snapshot.current_tick + timing.period;
    deadline_cycle = snapshot.cycle + 1;
    stage = WAIT_ADC;
    pwm_state = PWM_ARMED;
    snapshot.pwm_armed = true;
    TIM2->CCR2 = deadline_capture + timing.cutoff_offset;
    TIM2->SR = ~TIM_SR_CC2IF;
    SET_BIT(TIM2->DIER, TIM_DIER_CC2IE);
  }
  __set_PRIMASK(primask);
  return ready;
}

static uint32_t DutyCompare(float duty)
{
  uint32_t compare = (uint32_t)(duty * (float)timing.arr + 0.5f);
  if (compare < timing.duty_min)
  {
    compare = timing.duty_min;
  }
  else if (compare > timing.arr - timing.duty_min)
  {
    compare = timing.arr - timing.duty_min;
  }
  return compare;
}

static bool CommitWindowOpen(void)
{
  return G431_TickBefore(TIM2->CNT + G431_PWM_WRITE_GUARD_TICKS, TIM2->CCR2) &&
         (TIM1->CR1 & TIM_CR1_DIR) != 0 &&
         TIM1->CNT > timing.edge_guard + G431_PWM_WRITE_GUARD_TICKS;
}

bool G431_IO_CommitPwm(uint32_t cycle, float a, float b, float c)
{
  if (!(a >= 0.0f && a <= 1.0f && b >= 0.0f && b <= 1.0f && c >= 0.0f && c <= 1.0f))
  {
    return false;
  }
  const uint32_t compare_a = DutyCompare(a);
  const uint32_t compare_b = DutyCompare(b);
  const uint32_t compare_c = DutyCompare(c);

  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  bool committed = false;
  if (pwm_state == PWM_ON && stage == WAIT_COMMIT && cycle == deadline_cycle &&
      cycle == snapshot.cycle && G431_CaptureMatches(snapshot.current_tick, deadline_capture))
  {
    if ((TIM1->BDTR & TIM_BDTR_MOE) == 0 || (TIM1->SR & BREAK_FLAGS) != 0)
    {
      LatchFault(G431_FAULT_BREAK, cycle);
    }
    else if (!CommitWindowOpen())
    {
      LatchFault(G431_FAULT_OVERRUN, cycle);
    }
    else
    {
      /* This is the only running writer. Count remains > edge_guard while
         the three fixed register writes finish before the same UEV. */
      WriteCompares(compare_a, compare_b, compare_c);
      const uint32_t slack = TIM1->CNT;
      stage = COMMITTED;
      snapshot.deadline_margin_ticks = slack;
      if (snapshot.min_deadline_margin_ticks == 0 || slack < snapshot.min_deadline_margin_ticks)
      {
        snapshot.min_deadline_margin_ticks = slack;
      }
      committed = true;
    }
  }
  __set_PRIMASK(primask);
  return committed;
}

void G431_IO_HandleDeadlineIrq(void)
{
  if ((TIM2->SR & TIM_SR_CC2IF) == 0 || (TIM2->DIER & TIM_DIER_CC2IE) == 0)
  {
    return;
  }
  TIM2->SR = ~TIM_SR_CC2IF;
  const uint32_t cutoff = TIM2->CCR2;
  if (TIM2->CNT - cutoff >= timing.period - G431_PWM_WRITE_GUARD_TICKS ||
      (pwm_state == PWM_WAIT_BOTTOM && stage != COMMITTED))
  {
    LatchFault(G431_FAULT_OVERRUN, deadline_cycle);
  }
  else if (stage != COMMITTED)
  {
    const G431_Fault fault = stage == WAIT_ADC ? G431_FAULT_ADC :
                             stage == WAIT_SPI ? G431_FAULT_SPI : G431_FAULT_OVERRUN;
    LatchFault(fault, deadline_cycle);
  }
  else
  {
    /* Absolute free-running compare survives lost ADC/SPI completions and
       the loss of the entire TIM1 trigger stream. */
    deadline_capture += timing.period;
    ++deadline_cycle;
    stage = WAIT_ADC;
    TIM2->CCR2 = cutoff + timing.period;
  }
}

void G431_IO_HandleUpdateIrq(void)
{
  if ((TIM1->SR & TIM_SR_UIF) == 0 || (TIM1->DIER & TIM_DIER_UIE) == 0)
  {
    return;
  }

  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  CLEAR_BIT(TIM1->DIER, TIM_DIER_UIE);
  TIM1->SR = ~TIM_SR_UIF;
  if (pwm_state == PWM_WAIT_BOTTOM)
  {
    /* UIF must correspond to the just-completed down-count and transfer. */
    const uint32_t now = TIM2->CNT;
    const uint32_t remaining = arm_bottom_tick - now;
    if (stage != WAIT_ADC || (TIM1->CR1 & TIM_CR1_DIR) != 0 ||
        (remaining > G431_PWM_SYNC_GUARD_TICKS &&
         now - arm_bottom_tick > timing.arr / 4))
    {
      LatchFault(G431_FAULT_OVERRUN, deadline_cycle);
    }
    else if ((TIM1->SR & BREAK_FLAGS) != 0 || BreakInputActive())
    {
      LatchFault(G431_FAULT_BREAK, deadline_cycle);
    }
    else
    {
      SET_BIT(TIM1->BDTR, TIM_BDTR_MOE);
      if ((TIM1->SR & BREAK_FLAGS) != 0 || (TIM1->BDTR & TIM_BDTR_MOE) == 0)
      {
        LatchFault(G431_FAULT_BREAK, deadline_cycle);
      }
      else
      {
        pwm_state = PWM_ON;
        snapshot.pwm_enabled = true;
        snapshot.pwm_armed = false;
      }
    }
  }
  __set_PRIMASK(primask);
}

void G431_IO_HandleBreakIrq(void)
{
  if ((TIM1->SR & BREAK_FLAGS) != 0)
  {
    /* BIF can stay set while the comparator input remains active. */
    CLEAR_BIT(TIM1->DIER, TIM_DIER_BIE);
    LatchFault(G431_FAULT_BREAK, pwm_state == PWM_OFF ? snapshot.cycle : deadline_cycle);
  }
}

G431_Fault G431_IO_GetFault(void)
{
  return first_fault;
}

bool G431_IO_ClearFault(void)
{
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  bool cleared = started && pwm_state == PWM_OFF && !break_configuring &&
                 (TIM1->BDTR & TIM_BDTR_MOE) == 0 && !BreakInputActive() && latest_usable &&
                 TIM2->CNT - snapshot.current_tick < timing.period &&
                 (first_fault == G431_FAULT_NONE ||
                  snapshot.cycle != fault_sample_cycle);
  if (cleared)
  {
    TIM1->SR = ~BREAK_FLAGS;
    cleared = (TIM1->SR & BREAK_FLAGS) == 0;
  }
  if (cleared)
  {
    first_fault = G431_FAULT_NONE;
    snapshot.fault = G431_FAULT_NONE;
    SET_BIT(TIM1->DIER, TIM_DIER_BIE);
  }
  __set_PRIMASK(primask);
  return cleared;
}

bool G431_IO_InjectFault(G431_FaultInjection requested)
{
  if (requested < G431_INJECT_MISSING_ADC || requested > G431_INJECT_BREAK)
  {
    return false;
  }
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  const bool allowed = pwm_state == PWM_ON && injection == 0;
  if (allowed)
  {
    if (requested == G431_INJECT_BREAK)
    {
      /* BG drives the same hardware output shutdown as a comparator event. */
      TIM1->EGR = TIM_EGR_BG;
    }
    else
    {
      injection = requested;
    }
  }
  __set_PRIMASK(primask);
  return allowed;
}

static bool ReadEncoderRegister(uint16_t command, uint16_t *reply, uint32_t *cs_tick)
{
  if ((SPI1->SR & (SPI_BUSY | SPI_ERRORS)) != 0)
  {
    return false;
  }

  ENCODER_CS_GPIO_Port->BSRR = (uint32_t)ENCODER_CS_Pin << 16;
  *cs_tick = TIM2->CNT;
  /* MT6816 Rev. 2.1 section 8.6.2 requires 100 ns setup and half an SCK of hold. */
  WaitTicks(*cs_tick, G431_ENCODER_CS_SETUP_TICKS);
  *(__IO uint16_t *)&SPI1->DR = command;

  while ((SPI1->SR & SPI_SR_RXNE) == 0)
  {
    if (TIM2->CNT - *cs_tick >= SPI_TIMEOUT_TICKS)
    {
      return false;
    }
  }
  *reply = *(__IO uint16_t *)&SPI1->DR;

  while ((SPI1->SR & SPI_BUSY) != 0)
  {
    if (TIM2->CNT - *cs_tick >= SPI_TIMEOUT_TICKS)
    {
      return false;
    }
  }
  WaitTicks(TIM2->CNT, G431_ENCODER_CS_HOLD_TICKS);
  ENCODER_CS_GPIO_Port->BSRR = ENCODER_CS_Pin;
  return (SPI1->SR & SPI_ERRORS) == 0;
}

static void InvalidateEncoder(void)
{
  snapshot.encoder_spi_ok = false;
  snapshot.encoder_parity_ok = false;
  snapshot.encoder_no_magnet = false;
  snapshot.encoder_valid = false;
}

static void ReadEncoder(void)
{
  uint16_t high_reply;
  uint16_t low_reply;
  uint32_t high_tick = 0;
  uint32_t low_tick;

  snapshot.encoder_spi_ok = ReadEncoderRegister(0x8300, &high_reply, &high_tick);
  if (snapshot.encoder_spi_ok)
  {
    WaitTicks(TIM2->CNT, G431_ENCODER_CS_HIGH_TICKS);
    snapshot.encoder_spi_ok = ReadEncoderRegister(0x8400, &low_reply, &low_tick);
  }
  snapshot.encoder_tick = high_tick;
  if (!snapshot.encoder_spi_ok)
  {
    ENCODER_CS_GPIO_Port->BSRR = ENCODER_CS_Pin;
    /* Abort any partial frame and empty both FIFOs before the next sample. */
    __HAL_RCC_SPI1_FORCE_RESET();
    __HAL_RCC_SPI1_RELEASE_RESET();
    SPI1->CR2 = spi_cr2;
    SPI1->CR1 = spi_cr1 | SPI_CR1_SPE;
    ++snapshot.spi_errors;
    InvalidateEncoder();
    return;
  }

  const MT6816_Reading reading = MT6816_Decode(high_reply, low_reply);
  snapshot.encoder_raw = reading.counts;
  snapshot.encoder_parity_ok = reading.parity_ok;
  snapshot.encoder_no_magnet = reading.no_magnet;
  snapshot.encoder_valid = reading.parity_ok && !reading.no_magnet;
  snapshot.parity_errors += !reading.parity_ok;
  snapshot.magnet_errors += reading.parity_ok && reading.no_magnet;
}

static void UpdateReconstructedCurrent(void)
{
  const G431_PhaseSample *a = &snapshot.phase[G431_PHASE_A];
  const G431_PhaseSample *b = &snapshot.phase[G431_PHASE_B];
  snapshot.reconstructed_c_valid = a->current_valid && b->current_valid;
  snapshot.reconstructed_c_amps = snapshot.reconstructed_c_valid ? -a->amps - b->amps : 0.0f;
}

static void PublishPhase(unsigned phase, uint16_t raw, bool valid)
{
  G431_PhaseSample *reading = &snapshot.phase[phase];
  reading->raw = raw;
  reading->raw_valid = valid;
  const uint32_t sample_tick = phase == G431_PHASE_C ? regular_start_tick : snapshot.current_tick;
  if (snapshot.zero_active && sample_tick - zero_start_tick < ZERO_TIMEOUT_TICKS)
  {
    G431_AccumulateZero(reading, &zero_sum[phase], current_adc_range);
  }
  G431_UpdatePhaseCurrent(reading, current_adc_range);
}

static void ReadPhaseC(uint32_t adc_flags)
{
  if (!regular_pending)
  {
    G431_PhaseSample *phase_c = &snapshot.phase[G431_PHASE_C];
    if (phase_c->raw_valid &&
        last_irq_tick - snapshot.phase_c_tick >= PHASE_C_MAX_AGE_TICKS)
    {
      phase_c->raw_valid = false;
      G431_UpdatePhaseCurrent(phase_c, current_adc_range);
    }
    return;
  }

  const bool valid = (adc_flags & (ADC_ISR_EOC | ADC_ISR_OVR)) == ADC_ISR_EOC;
  const uint16_t raw = (uint16_t)ADC1->DR;
  ADC1->ISR = ADC_REGULAR_FLAGS;
  snapshot.phase_c_tick = regular_start_tick;
  PublishPhase(G431_PHASE_C, raw, valid);
  snapshot.adc_errors += !valid;
  regular_pending = false;
}

static void StartPhaseC(void)
{
  /* ES0431 2.5.10: keep regular ADC1 outside the next A/B trigger. */
  if (pwm_state == PWM_OFF && snapshot.cycle % phase_c_divider == 0 && snapshot.current_tick_valid &&
      TIM2->CNT - snapshot.current_tick < timing.period / 2 &&
      (ADC1->CR & ADC_CR_ADSTART) == 0)
  {
    ADC1->ISR = ADC_REGULAR_FLAGS;
    regular_start_tick = TIM2->CNT;
    LL_ADC_REG_StartConversion(ADC1);
    regular_pending = true;
  }
}

static uint32_t ReadTriggerTick(void)
{
  const uint32_t flags = TIM2->SR;
  const uint32_t tick = TIM2->CCR1;  /* Reading CCR1 clears CC1IF. */
  TIM2->SR = ~TIM_SR_CC1OF;

  const bool captured = (flags & TIM_SR_CC1IF) != 0;
  snapshot.current_tick = tick;
  snapshot.pwm_tick = G431_PwmMidpoint(&timing, tick);
  snapshot.current_tick_valid = captured && (flags & TIM_SR_CC1OF) == 0;
  uint32_t periods = 1;
  uint32_t elapsed = timing.period;
  if (captured)
  {
    if (have_capture)
    {
      elapsed = tick - last_capture_tick;
      periods = elapsed / timing.period + (elapsed % timing.period >= timing.period / 2);
    }
    last_capture_tick = tick;
  }
  have_capture = captured;
  snapshot.timing_errors += !snapshot.current_tick_valid || periods != 1;
  snapshot.cycle += periods != 0 ? periods : 1;
  return elapsed;
}

static void AdcReady(bool pair_valid)
{
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  if (pwm_state != PWM_OFF)
  {
    if (!pair_valid || stage != WAIT_ADC || snapshot.cycle != deadline_cycle ||
        !G431_CaptureMatches(snapshot.current_tick, deadline_capture))
    {
      LatchFault(G431_FAULT_ADC, deadline_cycle);
    }
    else
    {
      stage = WAIT_SPI;
    }
  }
  __set_PRIMASK(primask);
}

static void EncoderReady(void)
{
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  if (pwm_state != PWM_OFF && stage == WAIT_SPI)
  {
    if (!snapshot.encoder_valid)
    {
      const G431_Fault fault = snapshot.encoder_spi_ok ? G431_FAULT_ENCODER : G431_FAULT_SPI;
      LatchFault(fault, deadline_cycle);
    }
    else if (pwm_state == PWM_ARMED)
    {
      if (CommitWindowOpen())
      {
        const uint32_t neutral = timing.arr / 2;
        WriteCompares(neutral, neutral, neutral);
        arm_bottom_tick = snapshot.current_tick + timing.sample;
        stage = COMMITTED;
        pwm_state = PWM_WAIT_BOTTOM;
        TIM1->SR = ~TIM_SR_UIF;
        SET_BIT(TIM1->DIER, TIM_DIER_UIE);
      }
      else
      {
        LatchFault(G431_FAULT_OVERRUN, deadline_cycle);
      }
    }
    else
    {
      stage = WAIT_COMMIT;
    }
  }
  __set_PRIMASK(primask);
}

bool G431_IO_HandleAdcIrq(void)
{
  const uint32_t start_cycles = DWT->CYCCNT;
  const uint32_t flags_a = ADC1->ISR;
  if (!started || paused || (flags_a & ADC_ISR_JEOS) == 0)
  {
    return false;
  }

  const uint32_t flags_b = ADC2->ISR;
  const uint16_t raw_a = (uint16_t)ADC1->JDR1;
  const uint16_t raw_b = (uint16_t)ADC2->JDR1;
  ADC1->ISR = ADC_INJECTED_FLAGS;
  ADC2->ISR = ADC_INJECTED_FLAGS;

  const G431_FaultInjection request = injection;
  injection = 0;
  if (request == G431_INJECT_MISSING_ADC)
  {
    /* Leave the deadline waiting for ADC. TIM2 is already scheduled. */
    return true;
  }

  last_irq_tick = TIM2->CNT;
  snapshot.running = true;

  const uint32_t elapsed = ReadTriggerTick();
  const bool adc_ok = (flags_b & ADC_ISR_JEOS) != 0 &&
                      ((flags_a | flags_b) & ADC_ISR_JQOVF) == 0;
  snapshot.adc_errors += !adc_ok;
  /* ES0431 2.5.9: discard the first conversion after calibration or a long gap. */
  const bool pair_valid = adc_ok && snapshot.current_tick_valid &&
                          !discard_injected && elapsed <= G431_TIM2_HZ / 1000;
  const bool fresh_pair = pair_valid && G431_CaptureMatches(elapsed, timing.period) &&
                          G431_CurrentAdcInRange(raw_a, current_adc_range) &&
                          G431_CurrentAdcInRange(raw_b, current_adc_range);
  discard_injected = false;

  PublishPhase(G431_PHASE_A, raw_a, pair_valid);
  PublishPhase(G431_PHASE_B, raw_b, pair_valid);
  AdcReady(fresh_pair);
  ReadPhaseC(flags_a);
  StartPhaseC();
  if (snapshot.phase[G431_PHASE_A].zero_valid &&
      snapshot.phase[G431_PHASE_B].zero_valid &&
      snapshot.phase[G431_PHASE_C].zero_valid)
  {
    snapshot.zero_active = false;
  }
  UpdateReconstructedCurrent();

  if (request == G431_INJECT_MISSING_SPI)
  {
    /* There is an ADC result but no encoder completion for this cycle. */
    InvalidateEncoder();
    latest_usable = false;
    return true;
  }

  ReadEncoder();
  snapshot.encoder_valid = snapshot.encoder_valid && elapsed < 3 * timing.period;
  latest_usable = fresh_pair && snapshot.encoder_valid;
  EncoderReady();

  if (request == G431_INJECT_OVERRUN)
  {
    /* Remain in the priority-one ISR across the priority-zero deadline. */
    WaitTicks(snapshot.current_tick, timing.sample);
  }

  G431_IO_OnSample(&snapshot);
  snapshot.isr_cycles = DWT->CYCCNT - start_cycles;
  if (snapshot.isr_cycles > snapshot.max_isr_cycles)
  {
    snapshot.max_isr_cycles = snapshot.isr_cycles;
  }
  if (snapshot.current_tick_valid && TIM2->CNT - snapshot.current_tick >= timing.period)
  {
    ++snapshot.timing_errors;
  }
  return true;
}

__weak void G431_IO_OnSample(const G431_Snapshot *sample)
{
  (void)sample;
}

static void InvalidateMeasurements(void)
{
  snapshot.running = false;
  snapshot.current_tick_valid = false;
  InvalidateEncoder();
  latest_usable = false;
  for (unsigned phase = 0; phase < G431_PHASE_COUNT; ++phase)
  {
    snapshot.phase[phase].raw_valid = false;
    G431_UpdatePhaseCurrent(&snapshot.phase[phase], current_adc_range);
  }
  UpdateReconstructedCurrent();
}

bool G431_IO_Pause(void)
{
  const uint32_t previous = G431_ControlLock();
  const bool allowed = started && pwm_state == PWM_OFF && !snapshot.zero_active;
  const bool stopping = allowed && !paused;
  if (stopping)
  {
    paused = true;
    HAL_NVIC_DisableIRQ(ADC1_2_IRQn);
    CLEAR_BIT(TIM1->CR1, TIM_CR1_CEN);
    CLEAR_BIT(TIM2->DIER, TIM_DIER_CC2IE);
    InvalidateMeasurements();
  }
  G431_ControlUnlock(previous);
  if (stopping)
  {
    WaitTicks(TIM2->CNT, ADC_DRAIN_TICKS);
  }
  return allowed;
}

bool G431_IO_Resume(void)
{
  if (!started || !paused)
  {
    return false;
  }
  PrepareCarrier();
  /* A software update may change OC4REF with the counter stopped. Let any
     resulting conversion finish before resetting the capture and ADC flags. */
  WaitTicks(TIM2->CNT, ADC_DRAIN_TICKS);
  ADC1->ISR = ADC_INJECTED_FLAGS | ADC_REGULAR_FLAGS;
  ADC2->ISR = ADC_INJECTED_FLAGS;
  TIM2->SR = ~(TIM_SR_CC1IF | TIM_SR_CC1OF | TIM_SR_CC2IF);
  HAL_NVIC_ClearPendingIRQ(ADC1_2_IRQn);
  last_irq_tick = TIM2->CNT;
  discard_injected = true;
  have_capture = false;
  regular_pending = false;
  paused = false;
  HAL_NVIC_EnableIRQ(ADC1_2_IRQn);
  SET_BIT(TIM1->CR1, TIM_CR1_CEN);
  return true;
}

bool G431_IO_ConfigurePwm(const G431_PwmConfig *config)
{
  G431_PwmTiming settings;
  if (!G431_PwmMakeTiming(config, &settings))
  {
    return false;
  }

  const bool was_paused = paused;
  if (!G431_IO_Pause())
  {
    return false;
  }
  UseTiming(&settings);
  return was_paused || G431_IO_Resume();
}

void G431_IO_Poll(void)
{
  if (!started || paused)
  {
    return;
  }
  const uint32_t previous = G431_ControlLock();
  const uint32_t now = TIM2->CNT;
  if (snapshot.running && now - last_irq_tick >= 3 * timing.period)
  {
    InvalidateMeasurements();
    have_capture = false;
    discard_injected = true;
    ++snapshot.timing_errors;
  }
  if (snapshot.zero_active && now - zero_start_tick >= ZERO_TIMEOUT_TICKS)
  {
    snapshot.zero_active = false;
  }
  G431_ControlUnlock(previous);
}

void G431_IO_GetSnapshot(G431_Snapshot *sample)
{
  _Static_assert(sizeof(*sample) % sizeof(uint32_t) == 0 &&
                 _Alignof(G431_Snapshot) >= _Alignof(uint32_t), "snapshot requires aligned word copies");
  const uint32_t previous = G431_ControlLock();
  G431_CopyAligned(sample, &snapshot, sizeof(*sample));

  /* Refresh the fields the priority-zero handlers can change during the copy. */
  const uint32_t primask = __get_PRIMASK();
  __disable_irq();
  sample->overruns = snapshot.overruns;
  sample->fault = snapshot.fault;
  sample->fault_cycle = snapshot.fault_cycle;
  sample->fault_tick = snapshot.fault_tick;
  sample->fault_raw_a = snapshot.fault_raw_a;
  sample->fault_raw_b = snapshot.fault_raw_b;
  sample->fault_encoder_raw = snapshot.fault_encoder_raw;
  sample->pwm_armed = snapshot.pwm_armed;
  sample->pwm_enabled = (TIM1->BDTR & TIM_BDTR_MOE) != 0;
  __set_PRIMASK(primask);
  G431_ControlUnlock(previous);
}

bool G431_IO_RequestZero(void)
{
  const uint32_t previous = G431_ControlLock();
  const bool allowed = snapshot.running && !snapshot.zero_active && pwm_state == PWM_OFF;
  if (allowed)
  {
    zero_start_tick = TIM2->CNT;
    for (unsigned phase = 0; phase < G431_PHASE_COUNT; ++phase)
    {
      zero_sum[phase] = 0;
      snapshot.phase[phase].zero_valid = false;
      snapshot.phase[phase].zero_samples = 0;
      snapshot.phase[phase].offset_counts = 0.0f;
      G431_UpdatePhaseCurrent(&snapshot.phase[phase], current_adc_range);
    }
    UpdateReconstructedCurrent();
    snapshot.zero_active = true;
  }
  G431_ControlUnlock(previous);
  return allowed;
}

void G431_IO_ZeroCancel(void)
{
  const uint32_t previous = G431_ControlLock();
  snapshot.zero_active = false;
  G431_ControlUnlock(previous);
}

bool G431_IO_SetCurrentAdcRange(uint16_t min_counts, uint16_t max_counts)
{
  if (min_counts < G431_CURRENT_ADC_MIN_COUNTS || max_counts > G431_CURRENT_ADC_MAX_COUNTS ||
      min_counts >= max_counts)
  {
    return false;
  }

  const uint32_t previous = G431_ControlLock();
  const bool allowed = pwm_state == PWM_OFF && !snapshot.zero_active;
  if (allowed)
  {
    current_adc_range = (G431_CurrentAdcRange){min_counts, max_counts};
    for (unsigned phase = 0; phase < G431_PHASE_COUNT; ++phase)
    {
      G431_UpdatePhaseCurrent(&snapshot.phase[phase], current_adc_range);
    }
    UpdateReconstructedCurrent();
    latest_usable = latest_usable &&
                    G431_CurrentAdcInRange(snapshot.phase[G431_PHASE_A].raw, current_adc_range) &&
                    G431_CurrentAdcInRange(snapshot.phase[G431_PHASE_B].raw, current_adc_range);
  }
  G431_ControlUnlock(previous);
  return allowed;
}

bool G431_IO_SetCurrentGain(unsigned phase, float amps_per_count)
{
  if (phase >= G431_PHASE_COUNT)
  {
    return false;
  }
  const uint32_t previous = G431_ControlLock();
  const bool updated = pwm_state == PWM_OFF &&
                       G431_UpdatePhaseGain(&snapshot.phase[phase], amps_per_count, current_adc_range);
  UpdateReconstructedCurrent();
  G431_ControlUnlock(previous);
  return updated;
}

bool G431_IO_CalibrateCurrentGain(unsigned phase, float known_amps, uint16_t raw)
{
  if (phase >= G431_PHASE_COUNT)
  {
    return false;
  }
  const uint32_t previous = G431_ControlLock();
  const bool updated = pwm_state == PWM_OFF && !snapshot.zero_active &&
                       G431_CalibratePhaseGain(&snapshot.phase[phase], known_amps, raw, current_adc_range);
  UpdateReconstructedCurrent();
  G431_ControlUnlock(previous);
  return updated;
}

bool G431_IO_SetCurrentCalibration(unsigned phase, float offset_counts, float gain, bool valid)
{
  if (phase >= G431_PHASE_COUNT || !(offset_counts >= 0.0f && offset_counts <= 4095.0f) ||
      (valid && !(offset_counts > 0.0f && offset_counts < 4095.0f)) || !isfinite(gain) || gain == 0.0f)
  {
    return false;
  }

  const uint32_t previous = G431_ControlLock();
  const bool allowed = pwm_state == PWM_OFF && !snapshot.zero_active;
  if (allowed)
  {
    G431_PhaseSample *sample = &snapshot.phase[phase];
    sample->offset_counts = offset_counts;
    sample->amps_per_count = gain;
    sample->zero_samples = valid ? G431_ZERO_SAMPLES : 0;
    sample->zero_valid = valid;
    G431_UpdatePhaseCurrent(sample, current_adc_range);
    UpdateReconstructedCurrent();
  }
  G431_ControlUnlock(previous);
  return allowed;
}
