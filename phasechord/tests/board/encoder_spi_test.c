/** @file encoder_spi_test.c
 *  @brief 用寄存器事件驱动真实编码器传输，核对片选、发布、重读和截止保护。
 */

#include "board/encoder_spi.h"

#include <assert.h>
#include <limits.h>

#include "board/critical.h"
#include "board/pwm_timing.h"
#include "spi.h"

SPI_TypeDef board_spi1;
uint32_t board_basepri;
SPI_HandleTypeDef hspi1;
TIM_TypeDef board_tim2, board_tim7;
DMA_TypeDef board_dma1;
DMA_Channel_TypeDef board_dma_rx, board_dma_tx;
DMAMUX_Channel_TypeDef board_mux_rx, board_mux_tx;
GPIO_TypeDef board_encoder_cs;
unsigned board_irq_priorities[FMAC_IRQn + 1];
IRQn_Type board_pending_irq;

static unsigned faults;
static bool last_fault_transport;
static uint32_t last_fault_cycle;

enum { CYCLE = 42, START = 100, SAMPLE = 8500, PERIOD = 8500 };

void EncoderSpi_OnFault(bool transport, uint32_t cycle) {
  ++faults;
  last_fault_transport = transport;
  last_fault_cycle = cycle;
}

static volatile uint16_t* DmaBuffer(uint32_t address) {
  /* DMA 寄存器只存低 32 位；两个缓冲与替身寄存器均位于同一可执行映像。 */
  const uintptr_t anchor = (uintptr_t)&board_spi1;
  return (volatile uint16_t*)((anchor & ~(uintptr_t)UINT32_MAX) | address);
}

static void ExpectStart(uint16_t command) {
  assert(board_encoder_cs.BSRR == ((uint32_t)ENCODER_CS_Pin << 16));
  assert(TIM7->DIER == TIM_DIER_UDE);
  assert(TIM7->ARR + 1 == G431_ENCODER_CS_SETUP_TICKS);
  assert(DMA1_Channel1->CNDTR == 1 && DMA1_Channel2->CNDTR == 1);
  assert((DMA1_Channel1->CCR & DMA_CCR_EN) != 0);
  assert((DMA1_Channel2->CCR & DMA_CCR_EN) != 0);
  assert(*DmaBuffer(DMA1_Channel2->CMAR) == command);
}

static void Start(uint32_t sample) {
  assert(EncoderSpi_Request(CYCLE, sample));
  assert(TIM2->CCR4 == sample);
  assert((TIM2->DIER & TIM_DIER_CC4IE) != 0);
  ExpectStart(0x8300);
}

static void RxDone(uint16_t reply) {
  *DmaBuffer(DMA1_Channel1->CMAR) = reply;
  DMA1->ISR = DMA_ISR_TCIF1;
  TIM2->CNT += G431_ENCODER_CS_SETUP_TICKS + G431_ENCODER_FRAME_TICKS;
  EncoderSpi_HandleRxDmaIrq();
  DMA1->ISR = 0;
  assert(TIM7->DIER == TIM_DIER_UIE);
  assert(TIM7->ARR + 1 == G431_ENCODER_CS_HOLD_TICKS);
}

static void TimerExpires(void) {
  TIM2->CNT += TIM7->ARR + 1;
  TIM7->SR = TIM_SR_UIF;
  EncoderSpi_HandleTimerIrq();
}

static void ReadWords(uint16_t high, uint16_t low) {
  EncoderSpi_Frame frame;
  RxDone(high);
  assert(!EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame));
  TimerExpires();
  assert(board_encoder_cs.BSRR == ENCODER_CS_Pin);
  assert(TIM7->ARR + 1 == G431_ENCODER_CS_HIGH_TICKS);
  TimerExpires();
  ExpectStart(0x8400);
  RxDone(low);
  assert(!EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame));
}

static void Reset(void) {
  EncoderSpi_Cancel();
  EncoderSpi_Init();
  TIM2->CNT = START;
  TIM2->SR = 0;
  DMA1->ISR = 0;
  SPI1->SR = 0;
  faults = 0;
  board_pending_irq = NonMaskableInt_IRQn;
  assert(encoder_spi_first_prefetch_fault.reason ==
         ENCODER_PREFETCH_FAULT_NONE);
}

static void CheckFirstFault(EncoderSpi_PrefetchFaultReason reason,
                            uint32_t start, uint32_t deadline,
                            uint32_t failed) {
  assert(encoder_spi_first_prefetch_fault.reason == (uint32_t)reason);
  assert(encoder_spi_first_prefetch_fault.cycle == CYCLE);
  assert(encoder_spi_first_prefetch_fault.start_tick == start);
  assert(encoder_spi_first_prefetch_fault.deadline_tick == deadline);
  assert(encoder_spi_first_prefetch_fault.failure_tick == failed);
}

static void CheckFrameBeforeDeadline(void) {
  EncoderSpi_Frame frame;
  Reset();
  Start(SAMPLE);
  ReadWords(0x01, 0x04);
  TIM2->CNT = SAMPLE - G431_ENCODER_CS_HOLD_TICKS - 1;
  TimerExpires();
  assert(EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame));
  assert(frame.valid && frame.raw == 65);
  assert(frame.tick == START && frame.complete_tick == SAMPLE - 1);
  assert((TIM2->DIER & TIM_DIER_CC4IE) == 0);
  assert(board_encoder_cs.BSRR == ENCODER_CS_Pin && faults == 0);
  assert(encoder_spi_first_prefetch_fault.reason ==
         ENCODER_PREFETCH_FAULT_NONE);
  assert(!EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame));
}

static void CheckLateFrame(uint32_t late_by) {
  EncoderSpi_Frame frame;
  Reset();
  Start(SAMPLE);
  ReadWords(0x01, 0x04);
  TIM2->CNT = SAMPLE - G431_ENCODER_CS_HOLD_TICKS + late_by;
  TimerExpires();
  assert(faults == 1 && last_fault_transport && last_fault_cycle == CYCLE);
  CheckFirstFault(ENCODER_PREFETCH_FAULT_LATE, START, SAMPLE, SAMPLE + late_by);
  assert(!EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame) || !frame.valid);
  assert(!EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame));
  assert((TIM2->DIER & TIM_DIER_CC4IE) == 0);
  assert(board_encoder_cs.BSRR == ENCODER_CS_Pin);
}

static void CheckIndependentDeadline(void) {
  EncoderSpi_Frame frame;
  Reset();
  Start(SAMPLE);
  TIM2->CNT = SAMPLE;
  TIM2->SR = TIM_SR_CC4IF;
  EncoderSpi_HandleDeadlineIrq();
  assert(faults == 1 && last_fault_transport && last_fault_cycle == CYCLE);
  CheckFirstFault(ENCODER_PREFETCH_FAULT_CC4, START, SAMPLE, SAMPLE);
  const uint32_t phase = encoder_spi_first_prefetch_fault.phase;
  assert(phase != 0);
  assert(board_pending_irq == DMA1_Channel1_IRQn);
  assert(!EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame));
  EncoderSpi_HandleDeadlineIrq();
  assert(faults == 1);
  ++TIM2->CNT;
  EncoderSpi_HandleRxDmaIrq();
  assert(board_encoder_cs.BSRR == ENCODER_CS_Pin);
  assert(!EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame) || !frame.valid);
  assert(!EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame));
  EncoderSpi_Cancel();
  assert(!EncoderSpi_Request(CYCLE + 1, SAMPLE + 1));
  CheckFirstFault(ENCODER_PREFETCH_FAULT_CC4, START, SAMPLE, SAMPLE);
  assert(encoder_spi_first_prefetch_fault.phase == phase);
}

static void CheckHardError(bool spi_error) {
  EncoderSpi_Frame frame;
  Reset();
  Start(SAMPLE);
  if (spi_error) {
    SPI1->SR = SPI_SR_OVR;
    EncoderSpi_HandleSpiIrq();
  } else {
    DMA1->ISR = DMA_ISR_TEIF2;
    EncoderSpi_HandleTxDmaIrq();
  }
  assert(faults == 1 && last_fault_transport && last_fault_cycle == CYCLE);
  CheckFirstFault(
      spi_error ? ENCODER_PREFETCH_FAULT_SPI : ENCODER_PREFETCH_FAULT_DMA,
      START, SAMPLE, START);
  assert(board_pending_irq == NonMaskableInt_IRQn);
  assert((TIM2->DIER & TIM_DIER_CC4IE) == 0);
  assert(board_encoder_cs.BSRR == ENCODER_CS_Pin);
  assert(EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame) && !frame.spi_ok);
  assert(!EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame));
}

static void CheckParityRetry(void) {
  EncoderSpi_Frame frame;
  Reset();
  Start(SAMPLE);
  ReadWords(0x01, 0x05);
  TimerExpires();
  assert(!EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame));
  assert(TIM2->CCR4 == SAMPLE);
  TimerExpires();
  const uint32_t retry_tick = TIM2->CNT;
  ExpectStart(0x8300);
  ReadWords(0x01, 0x04);
  TimerExpires();
  assert(EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame));
  assert(frame.valid && frame.tick == retry_tick && faults == 0);
  assert(encoder_spi_first_prefetch_fault.reason ==
         ENCODER_PREFETCH_FAULT_NONE);
  assert(!EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame));
}

static void CheckParityRetryWithoutBudget(void) {
  EncoderSpi_Frame frame;
  Reset();
  Start(SAMPLE);
  ReadWords(0x01, 0x05);
  TIM2->CNT = SAMPLE - G431_ENCODER_CS_HOLD_TICKS - 1;
  TimerExpires();
  assert(faults == 1 && !last_fault_transport && last_fault_cycle == CYCLE);
  CheckFirstFault(ENCODER_PREFETCH_FAULT_PARITY, START, SAMPLE, SAMPLE - 1);
  assert(EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame));
  assert(frame.spi_ok && !frame.parity_ok && !frame.valid);
  assert(!EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame));
  assert((TIM2->DIER & TIM_DIER_CC4IE) == 0);
}

static void CheckRequestRejections(void) {
  Reset();
  assert(!EncoderSpi_Request(CYCLE, START));
  CheckFirstFault(ENCODER_PREFETCH_FAULT_REQUEST_BUDGET, START, START, START);

  Reset();
  assert(EncoderSpi_Request(CYCLE - 1, SAMPLE));
  ++TIM2->CNT;
  assert(!EncoderSpi_Request(CYCLE, SAMPLE + PERIOD));
  assert(last_fault_cycle == CYCLE);
  CheckFirstFault(ENCODER_PREFETCH_FAULT_REQUEST_BUSY, START + 1,
                  SAMPLE + PERIOD, START + 1);
  assert(encoder_spi_first_prefetch_fault.phase != 0);
}

int main(void) {
  /* 轴命令可以和 SPI 传输并行；嵌套访问板层时仍须保留先前更强的屏蔽。 */
  const uint32_t axis_mask = G431_AxisLock();
  assert(board_basepri == (G431_ADC_IRQ_PRIORITY << (8u - __NVIC_PRIO_BITS)));
  assert(G431_ENCODER_IRQ_PRIORITY < G431_ADC_IRQ_PRIORITY);
  const uint32_t board_mask = G431_ControlLock();
  const uint32_t nested_axis_mask = G431_AxisLock();
  assert(board_basepri ==
         (G431_ENCODER_IRQ_PRIORITY << (8u - __NVIC_PRIO_BITS)));
  G431_ControlUnlock(nested_axis_mask);
  G431_ControlUnlock(board_mask);
  assert(board_basepri == (G431_ADC_IRQ_PRIORITY << (8u - __NVIC_PRIO_BITS)));
  G431_ControlUnlock(axis_mask);
  assert(board_basepri == 0);
  board_irq_priorities[ADC1_2_IRQn] = UINT_MAX;
  board_irq_priorities[TIM7_IRQn] = UINT_MAX;
  board_irq_priorities[DMA1_Channel1_IRQn] = UINT_MAX;
  board_irq_priorities[DMA1_Channel2_IRQn] = UINT_MAX;
  EncoderSpi_Init();
  assert(board_irq_priorities[ADC1_2_IRQn] == 2);
  assert(board_irq_priorities[TIM7_IRQn] == 1);
  assert(board_irq_priorities[DMA1_Channel1_IRQn] == 1);
  assert(board_irq_priorities[DMA1_Channel2_IRQn] == 1);
  CheckFrameBeforeDeadline();
  CheckLateFrame(0);
  CheckLateFrame(1);
  CheckIndependentDeadline();
  CheckHardError(false);
  CheckHardError(true);
  CheckParityRetry();
  CheckParityRetryWithoutBudget();
  CheckRequestRejections();
  return 0;
}
