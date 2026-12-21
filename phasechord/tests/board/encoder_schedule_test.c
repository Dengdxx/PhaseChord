/** @file encoder_schedule_test.c
 *  @brief 通过板层 ADC 入口核对编码器请求顺序、采样拍归属和停摆标记。
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

#include "board/critical.h"
#include "board/encoder_spi.h"
#include "board/g431_io.h"
#include "board/pwm_timing.h"
#include "stm32g4xx.h"

ADC_TypeDef board_adc1, board_adc2;
uint32_t board_basepri;
COMP_TypeDef board_comp1, board_comp3;
DAC_TypeDef board_dac1, board_dac3;
TIM_TypeDef board_tim1, board_tim2;
struct BoardDwt board_dwt;
struct BoardCoreDebug board_debug;

static G431_Snapshot sample;
static EncoderSpi_Frame prepared;
static bool has_frame, require_sync;
static bool timer_running, require_encoder = true;
static bool arm_on_sample, arm_accepted;
static G431_Fault request_fault;
static unsigned requests, reads, takes, cancellations, observations,
    publications;
static unsigned publication_at_request, acquisitions_at_request;
static uint32_t requested_cycle, requested_tick;

TIM_TypeDef* BoardAdcTimer2(void) {
  if (timer_running) {
    ++board_tim2.CNT;
  }
  return &board_tim2;
}

void EncoderSpi_Init(void) {}

void EncoderSpi_Cancel(void) {
  ++cancellations;
  has_frame = false;
}

bool EncoderSpi_Request(uint32_t cycle, uint32_t sample_tick) {
  ++requests;
  publication_at_request = publications;
  acquisitions_at_request = reads + takes;
  requested_cycle = cycle;
  requested_tick = sample_tick;
  if (request_fault != G431_FAULT_NONE) {
    EncoderSpi_OnFault(request_fault == G431_FAULT_SPI, cycle);
    return false;
  }
  return true;
}

static EncoderSpi_Frame Frame(uint32_t cycle, uint32_t tick) {
  return (EncoderSpi_Frame){.cycle = cycle,
                            .tick = tick,
                            .complete_tick = tick,
                            .spi_ok = true,
                            .parity_ok = true,
                            .valid = true};
}

bool EncoderSpi_Take(uint32_t cycle, uint32_t sample_tick, uint32_t period,
                     EncoderSpi_Frame* frame) {
  ++takes;
  const bool ready = has_frame;
  has_frame = false;
  if (!ready || !EncoderSpi_FrameFits(&prepared, cycle, sample_tick, period)) {
    return false;
  }
  *frame = prepared;
  return true;
}

void EncoderSpi_ReadSynchronous(uint32_t cycle, EncoderSpi_Frame* frame) {
  ++reads;
  *frame = Frame(cycle, TIM2->CNT);
}

void EncoderSpi_GetCounters(EncoderSpi_Counters* counters) {
  *counters = (EncoderSpi_Counters){0};
}

bool G431_IO_EncoderNeedsSync(void) { return require_sync; }

bool G431_IO_RequireEncoder(void) { return require_encoder; }

bool G431_IO_OnEncoderObservation(uint16_t raw, uint32_t tick, bool valid) {
  (void)raw;
  (void)tick;
  ++observations;
  return valid;
}

void G431_IO_OnSample(const G431_Snapshot* current) {
  ++publications;
  sample = *current;
  if (arm_on_sample) {
    assert(G431_IO_GetFault() == G431_FAULT_NONE);
    arm_accepted = G431_IO_EnableOutputs();
  }
}

static void Sample(uint32_t tick, bool captured) {
  const uint16_t biased_current = 2048;
  const uint32_t conversion_ticks =
      G431_ADC_TRIGGER_TICKS + G431_ADC_CONVERSION_TICKS;
  /* 复位上一次事件的标志，再提供本次捕获及注入转换的结果。 */
  TIM2->SR = captured ? TIM_SR_CC1IF : 0;
  TIM2->CCR1 = tick;
  TIM2->CNT = tick + conversion_ticks;
  ADC1->ISR = ADC_ISR_JEOS;
  ADC2->ISR = ADC_ISR_JEOS;
  ADC1->JDR1 = biased_current;
  ADC2->JDR1 = biased_current;
  assert(G431_IO_HandleAdcIrq());
}

static void CompletePrefetch(uint32_t period) {
  prepared = Frame(requested_cycle, requested_tick - period / 2);
  has_frame = true;
}

static void CheckRequest(uint32_t period, unsigned count) {
  assert(requests == count);
  assert(publication_at_request + 1 == publications);
  assert(acquisitions_at_request == reads + takes);
  assert(requested_cycle == sample.cycle + 1);
  assert(requested_tick == sample.current_tick + period);
}

int main(void) {
  const uint32_t period = G431_TIM2_HZ / G431_SAMPLE_HZ;
  uint32_t tick = UINT32_MAX - period / 2;
  assert(G431_IO_Start());

  Sample(tick, true);
  assert(sample.encoder_valid && !sample.encoder_prefetched);
  assert(reads == 1 && takes == 0);
  CheckRequest(period, 1);

  CompletePrefetch(period);
  tick += period;
  Sample(tick, true);
  assert(sample.encoder_valid && sample.encoder_prefetched);
  assert(reads == 1 && takes == 1);
  CheckRequest(period, 2);

  /* 未完成的包不能在本拍补做轮询，也不能伪装成有效的预取结果。 */
  tick += period;
  Sample(tick, true);
  assert(!sample.encoder_valid && !sample.encoder_prefetched);
  assert(cancellations == 1 && reads == 1 && takes == 2);
  CheckRequest(period, 3);

  /* 切入标定时先提交已取得的观测，再读取同拍角度并停止下一拍预取。 */
  CompletePrefetch(period);
  require_sync = true;
  tick += period;
  Sample(tick, true);
  assert(sample.encoder_valid && !sample.encoder_prefetched);
  assert(observations == 1 && reads == 2 && takes == 3 && requests == 3);
  tick += period;
  Sample(tick, true);
  assert(observations == 1 && reads == 3 && takes == 3 && requests == 3);

  require_sync = false;
  tick += period;
  Sample(tick, false);
  assert(!sample.current_tick_valid && requests == 3);

  /* 失去捕获后能回到预取，但不会接受上次无时间戳的结果。 */
  tick += period;
  Sample(tick, true);
  assert(!sample.encoder_valid);
  CheckRequest(period, 4);

  CompletePrefetch(period);
  tick += period;
  Sample(tick, true);
  assert(sample.encoder_valid && sample.encoder_prefetched);
  CheckRequest(period, 5);

  timer_running = true;
  assert(G431_IO_ConfigureBreak(3000, 3000));
  timer_running = false;
  assert(G431_IO_SetCurrentCalibration(G431_PHASE_A, 2048, 0.01f, true));
  assert(G431_IO_SetCurrentCalibration(G431_PHASE_B, 2048, 0.01f, true));

  /* 下一拍的失败抢在本拍开桥请求之前。只靠电流反馈的开环仍可受理。 */
  arm_on_sample = true;
  require_encoder = false;
  request_fault = G431_FAULT_ENCODER;
  CompletePrefetch(period);
  tick += period;
  Sample(tick, true);
  assert(arm_accepted && G431_IO_GetFault() == G431_FAULT_NONE);
  /* 前台已把开环轴切为空闲、尚未关桥时，编码器中断仍属于本次开环开桥。 */
  require_encoder = true;
  EncoderSpi_OnFault(true, sample.cycle + 1);
  assert(G431_IO_GetFault() == G431_FAULT_NONE);
  G431_IO_DisableOutputs();

  /* 缺帧后的正常新请求先恢复预取，使下一拍满足闭环开桥的本拍条件。 */
  request_fault = G431_FAULT_NONE;
  arm_on_sample = false;
  tick += period;
  Sample(tick, true);

  /* 闭环必须按下一拍原始故障拒绝开桥，即使本拍已有有效角度。 */
  arm_on_sample = true;
  require_encoder = true;
  request_fault = G431_FAULT_SPI;
  CompletePrefetch(period);
  tick += period;
  Sample(tick, true);
  assert(!arm_accepted && sample.encoder_valid);
  G431_IO_GetSnapshot(&sample);
  assert(sample.fault == G431_FAULT_SPI &&
         sample.fault_cycle == sample.cycle + 1);
  assert(!sample.pwm_armed && !sample.pwm_enabled);

  /* 样本年龄从捕获沿算，采集停摆从稍后的 ADC 入口算。只在后一阈值作废管线。 */
  const unsigned cancellations_before_poll = cancellations;
  const uint32_t timing_errors_before_poll = sample.timing_errors;
  const uint32_t last_irq_tick = TIM2->CNT;
  const uint32_t previous = G431_ControlLock();
  TIM2->CNT = sample.current_tick + 3 * period - 1;
  assert(!G431_IO_Poll().stale);
  ++TIM2->CNT;
  assert(G431_IO_Poll().stale);
  TIM2->CNT = last_irq_tick + 3 * period - 1;
  assert(G431_IO_Poll().stale);
  assert(cancellations == cancellations_before_poll);
  G431_ControlUnlock(previous);

  const uint32_t after_fault = G431_ControlLock();
  ++TIM2->CNT;
  const G431_PollStatus stopped = G431_IO_Poll();
  assert(stopped.fault == G431_FAULT_SPI && stopped.stale);
  assert(G431_IO_GetFault() == G431_FAULT_SPI);
  assert(G431_IO_Poll().stale);
  G431_ControlUnlock(after_fault);
  G431_IO_GetSnapshot(&sample);
  assert(!sample.running && !sample.current_tick_valid &&
         !sample.encoder_valid);
  assert(sample.timing_errors == timing_errors_before_poll + 1);
  assert(sample.fault == G431_FAULT_SPI);
  assert(cancellations == cancellations_before_poll + 1);

  /* 恢复采集后验证：校零中拒绝开桥和清障；截止中断错过时锁存故障并保持关桥。
   */
  arm_on_sample = false;
  request_fault = G431_FAULT_NONE;
  require_encoder = true;
  tick += period;
  Sample(tick, true);
  CompletePrefetch(period);
  tick += period;
  Sample(tick, true);
  assert(G431_IO_ClearFault());
  assert(G431_IO_GetFault() == G431_FAULT_NONE);

  assert(G431_IO_RequestZero());
  G431_IO_GetSnapshot(&sample);
  assert(sample.zero_active);
  assert(!G431_IO_EnableOutputs());

  /* 校零中触发 break 故障后，即使已收到新鲜采样仍须拒绝清障；取消校零后可清。
   */
  TIM1->SR |= TIM_SR_BIF;
  G431_IO_HandleBreakIrq();
  assert(G431_IO_GetFault() == G431_FAULT_BREAK);
  TIM1->SR = 0U;
  CompletePrefetch(period);
  tick += period;
  Sample(tick, true);
  assert(!G431_IO_ClearFault());
  assert(G431_IO_GetFault() == G431_FAULT_BREAK);

  G431_IO_ZeroCancel();
  G431_IO_GetSnapshot(&sample);
  assert(!sample.zero_active);
  CompletePrefetch(period);
  tick += period;
  Sample(tick, true);
  assert(G431_IO_ClearFault());
  assert(G431_IO_GetFault() == G431_FAULT_NONE);

  /* 截止中断在未完成提交时锁存故障并禁用输出，故障期间拒绝再次开桥。 */
  CompletePrefetch(period);
  tick += period;
  Sample(tick, true);
  TIM2->DIER |= TIM_DIER_CC2IE;
  TIM2->SR |= TIM_SR_CC2IF;
  TIM2->CNT = TIM2->CCR2;
  G431_IO_HandleDeadlineIrq();
  const G431_Fault deadline_fault = G431_IO_GetFault();
  assert(deadline_fault == G431_FAULT_ADC ||
         deadline_fault == G431_FAULT_OVERRUN);
  G431_IO_GetSnapshot(&sample);
  assert(!sample.pwm_enabled && !sample.pwm_armed);
  assert(!G431_IO_EnableOutputs());
}
