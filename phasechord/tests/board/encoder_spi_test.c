/** @file encoder_spi_test.c
 *  @brief 用寄存器事件驱动 TIM3+DMA2
 * 硬件自动化编码器链，核对配置、单中断发布、完整性校验、重读与截止保护。
 */

#include "board/encoder_spi.h"

#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>

#include "board/critical.h"
#include "board/pwm_timing.h"
#include "spi.h"

SPI_TypeDef board_spi1;
uint32_t board_basepri;
SPI_HandleTypeDef hspi1;
TIM_TypeDef board_tim2, board_tim3;
DMA_TypeDef board_dma1, board_dma2;
DMA_Channel_TypeDef board_dma_rx, board_dma_tx;
DMA_Channel_TypeDef board_dma2_ch[5];
DMAMUX_Channel_TypeDef board_mux_rx, board_mux_chain[5];
GPIO_TypeDef board_encoder_cs;
unsigned board_irq_priorities[FMAC_IRQn + 1];
IRQn_Type board_pending_irq;

static unsigned faults;
static bool last_fault_transport;
static uint32_t last_fault_cycle;

enum {
  CYCLE = 42,
  START = 100,
  SAMPLE = 8500,
  PERIOD = 8500,
  EXPECTED_CCR1 = 26,
  EXPECTED_CCR2 = 366,
  EXPECTED_CCR3 = 402,
  EXPECTED_CCR4 = 428,
  EXPECTED_ARR = 767,
  EXPECTED_CS_HIGH_DELAY = 36,
};

void EncoderSpi_OnFault(bool transport, uint32_t cycle) {
  ++faults;
  last_fault_transport = transport;
  last_fault_cycle = cycle;
}

static uintptr_t AnchorHigh(void) {
  return (uintptr_t)&board_spi1 & ~(uintptr_t)UINT32_MAX;
}

static volatile uint16_t* DmaBuffer16(uint32_t address) {
  return (volatile uint16_t*)(AnchorHigh() | address);
}

static volatile uint32_t* DmaBuffer32(uint32_t address) {
  return (volatile uint32_t*)(AnchorHigh() | address);
}

static void ExpectInitRegisters(void) {
  assert(DMAMUX1_Channel0->CCR == DMA_REQUEST_SPI1_RX);
  assert(DMAMUX1_Channel6->CCR == DMA_REQUEST_TIM3_CH1);
  assert(DMAMUX1_Channel7->CCR == DMA_REQUEST_TIM3_CH2);
  assert(DMAMUX1_Channel8->CCR == DMA_REQUEST_TIM3_CH3);
  assert(DMAMUX1_Channel9->CCR == DMA_REQUEST_TIM3_CH4);
  assert(DMAMUX1_Channel10->CCR == DMA_REQUEST_TIM3_UP);

  assert(DMA1_Channel2->CCR == 0);
  assert((DMA1_Channel1->CCR &
          (DMA_CCR_MINC | DMA_CCR_PSIZE_Msk | DMA_CCR_MSIZE_Msk | DMA_CCR_TEIE |
           DMA_CCR_TCIE)) ==
         (DMA_CCR_MINC | DMA_CCR_PSIZE_0 | DMA_CCR_MSIZE_0 | DMA_CCR_TEIE));
  assert(DMA1_Channel1->CPAR == (uint32_t)(uintptr_t)&SPI1->DR);

  assert((DMA2_Channel1->CCR & (DMA_CCR_DIR | DMA_CCR_PSIZE_Msk |
                                DMA_CCR_MSIZE_Msk | DMA_CCR_TCIE)) ==
         (DMA_CCR_DIR | DMA_CCR_PSIZE_0 | DMA_CCR_MSIZE_0));
  assert(DMA2_Channel1->CPAR == (uint32_t)(uintptr_t)&SPI1->DR);
  assert(*DmaBuffer16(DMA2_Channel1->CMAR) == 0x8300u);

  assert((DMA2_Channel2->CCR & (DMA_CCR_DIR | DMA_CCR_PSIZE_Msk |
                                DMA_CCR_MSIZE_Msk | DMA_CCR_TCIE)) ==
         (DMA_CCR_DIR | DMA_CCR_PSIZE_1 | DMA_CCR_MSIZE_1));
  assert(DMA2_Channel2->CPAR ==
         (uint32_t)(uintptr_t)&ENCODER_CS_GPIO_Port->BSRR);
  assert(*DmaBuffer32(DMA2_Channel2->CMAR) == ENCODER_CS_Pin);

  assert((DMA2_Channel3->CCR & (DMA_CCR_DIR | DMA_CCR_PSIZE_Msk |
                                DMA_CCR_MSIZE_Msk | DMA_CCR_TCIE)) ==
         (DMA_CCR_DIR | DMA_CCR_PSIZE_1 | DMA_CCR_MSIZE_1));
  assert(DMA2_Channel3->CPAR ==
         (uint32_t)(uintptr_t)&ENCODER_CS_GPIO_Port->BSRR);
  assert(*DmaBuffer32(DMA2_Channel3->CMAR) == ((uint32_t)ENCODER_CS_Pin << 16));

  assert((DMA2_Channel4->CCR & (DMA_CCR_DIR | DMA_CCR_PSIZE_Msk |
                                DMA_CCR_MSIZE_Msk | DMA_CCR_TCIE)) ==
         (DMA_CCR_DIR | DMA_CCR_PSIZE_0 | DMA_CCR_MSIZE_0));
  assert(DMA2_Channel4->CPAR == (uint32_t)(uintptr_t)&SPI1->DR);
  assert(*DmaBuffer16(DMA2_Channel4->CMAR) == 0x8400u);

  assert((DMA2_Channel5->CCR & (DMA_CCR_DIR | DMA_CCR_PSIZE_Msk |
                                DMA_CCR_MSIZE_Msk | DMA_CCR_TCIE)) ==
         (DMA_CCR_DIR | DMA_CCR_PSIZE_1 | DMA_CCR_MSIZE_1 | DMA_CCR_TCIE));
  assert(DMA2_Channel5->CPAR ==
         (uint32_t)(uintptr_t)&ENCODER_CS_GPIO_Port->BSRR);
  assert(*DmaBuffer32(DMA2_Channel5->CMAR) == ENCODER_CS_Pin);
}

static void ExpectSequenceStart(void) {
  assert(board_encoder_cs.BSRR == ((uint32_t)ENCODER_CS_Pin << 16));
  assert(TIM3->CCR1 == EXPECTED_CCR1);
  assert(TIM3->CCR2 == EXPECTED_CCR2);
  assert(TIM3->CCR3 == EXPECTED_CCR3);
  assert(TIM3->CCR4 == EXPECTED_CCR4);
  assert(TIM3->ARR == EXPECTED_ARR);
  assert(TIM3->DIER == (TIM_DIER_CC1DE | TIM_DIER_CC2DE | TIM_DIER_CC3DE |
                        TIM_DIER_CC4DE | TIM_DIER_UDE));
  assert((TIM3->CR1 & (TIM_CR1_URS | TIM_CR1_OPM | TIM_CR1_CEN)) ==
         (TIM_CR1_URS | TIM_CR1_OPM | TIM_CR1_CEN));
  assert(DMA1_Channel1->CNDTR == 2);
  assert((DMA1_Channel1->CCR & DMA_CCR_EN) != 0);
  for (unsigned i = 0; i < 5; ++i) {
    assert(board_dma2_ch[i].CNDTR == 1);
    assert((board_dma2_ch[i].CCR & DMA_CCR_EN) != 0);
  }
  assert((SPI1->CR2 & (SPI_CR2_RXDMAEN | SPI_CR2_ERRIE | SPI_CR2_TXDMAEN)) ==
         (SPI_CR2_RXDMAEN | SPI_CR2_ERRIE));
}

static void Start(uint32_t sample) {
  assert(EncoderSpi_Request(CYCLE, sample));
  assert(TIM2->CCR4 == sample);
  assert((TIM2->DIER & TIM_DIER_CC4IE) != 0);
  ExpectSequenceStart();
}

static void HardwareCompleteChain(uint16_t high, uint16_t low) {
  volatile uint16_t* rx = DmaBuffer16(DMA1_Channel1->CMAR);
  rx[0] = high;
  rx[1] = low;
  DMA1_Channel1->CNDTR = 0;
  DMA1->ISR = DMA_ISR_TCIF1;
  for (unsigned i = 0; i < 5; ++i) {
    board_dma2_ch[i].CNDTR = 0;
  }
  board_encoder_cs.BSRR = ENCODER_CS_Pin;
  CLEAR_BIT(TIM3->CR1, TIM_CR1_CEN);
  TIM3->SR =
      TIM_SR_CC1IF | TIM_SR_CC2IF | TIM_SR_CC3IF | TIM_SR_CC4IF | TIM_SR_UIF;
  DMA2->ISR = DMA_ISR_TCIF1 | DMA_ISR_TCIF2 | DMA_ISR_TCIF3 | DMA_ISR_TCIF4 |
              DMA_ISR_TCIF5;
}

static void RetryTimerExpires(void) {
  assert(TIM3->ARR + 1 == EXPECTED_CS_HIGH_DELAY);
  assert(TIM3->DIER == TIM_DIER_UIE);
  TIM2->CNT += EXPECTED_CS_HIGH_DELAY;
  TIM3->SR = TIM_SR_UIF;
  EncoderSpi_HandleTimerIrq();
}

static void Reset(void) {
  EncoderSpi_Cancel();
  EncoderSpi_Init();
  ExpectInitRegisters();
  TIM2->CNT = START;
  TIM2->SR = 0;
  DMA1->ISR = 0;
  DMA2->ISR = 0;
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
  HardwareCompleteChain(0x01, 0x04);
  TIM2->CNT = SAMPLE - 1;
  EncoderSpi_HandleChainIrq();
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
  HardwareCompleteChain(0x01, 0x04);
  TIM2->CNT = SAMPLE + late_by;
  EncoderSpi_HandleChainIrq();
  assert(faults == 1 && last_fault_transport && last_fault_cycle == CYCLE);
  CheckFirstFault(ENCODER_PREFETCH_FAULT_LATE, START, SAMPLE, SAMPLE + late_by);
  assert(!EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame) || !frame.valid);
  assert(!EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame));
  assert((TIM2->DIER & TIM_DIER_CC4IE) == 0);
  assert(board_encoder_cs.BSRR == ENCODER_CS_Pin);
}

static void CheckIncompleteRx(void) {
  EncoderSpi_Frame frame;
  Reset();
  Start(SAMPLE);
  HardwareCompleteChain(0x01, 0x04);
  DMA1_Channel1->CNDTR = 1;
  TIM2->CNT = START + EXPECTED_ARR + 1;
  EncoderSpi_HandleChainIrq();
  assert(faults == 1 && last_fault_transport && last_fault_cycle == CYCLE);
  CheckFirstFault(ENCODER_PREFETCH_FAULT_SPI_BUSY, START, SAMPLE,
                  START + EXPECTED_ARR + 1);
  assert(EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame) && !frame.spi_ok);
  assert(!EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame));

  Reset();
  Start(SAMPLE);
  HardwareCompleteChain(0x01, 0x04);
  SPI1->SR = SPI_SR_BSY;
  TIM2->CNT = START + EXPECTED_ARR + 1;
  EncoderSpi_HandleChainIrq();
  CheckFirstFault(ENCODER_PREFETCH_FAULT_SPI_BUSY, START, SAMPLE,
                  START + EXPECTED_ARR + 1);
  assert(EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame) && !frame.spi_ok);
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

static void CheckHardError(unsigned kind) {
  EncoderSpi_Frame frame;
  Reset();
  Start(SAMPLE);
  if (kind == 0) {
    SPI1->SR = SPI_SR_OVR;
    EncoderSpi_HandleSpiIrq();
  } else if (kind == 1) {
    DMA1->ISR = DMA_ISR_TEIF1;
    EncoderSpi_HandleRxDmaIrq();
  } else {
    DMA2->ISR = DMA_ISR_TEIF2;
    EncoderSpi_HandleChainIrq();
  }
  assert(faults == 1 && last_fault_transport && last_fault_cycle == CYCLE);
  CheckFirstFault(
      kind == 0 ? ENCODER_PREFETCH_FAULT_SPI : ENCODER_PREFETCH_FAULT_DMA,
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
  HardwareCompleteChain(0x01, 0x05);
  TIM2->CNT += EXPECTED_ARR + 1;
  EncoderSpi_HandleChainIrq();
  assert(!EncoderSpi_Take(CYCLE, SAMPLE, PERIOD, &frame));
  assert(TIM2->CCR4 == SAMPLE);
  assert((TIM2->DIER & TIM_DIER_CC4IE) != 0);
  RetryTimerExpires();
  const uint32_t retry_tick = TIM2->CNT;
  ExpectSequenceStart();
  HardwareCompleteChain(0x01, 0x04);
  TIM2->CNT += EXPECTED_ARR + 1;
  EncoderSpi_HandleChainIrq();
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
  HardwareCompleteChain(0x01, 0x05);
  TIM2->CNT = SAMPLE - 1;
  EncoderSpi_HandleChainIrq();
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
  // 剩余窗口只够硬件序列（768 tick）但不足软件装填与完成中断裕量（+256
  // tick）时须提前拒绝，且不能拉低 CS。
  assert(!EncoderSpi_Request(CYCLE, START + EXPECTED_ARR + 1 + 16));
  CheckFirstFault(ENCODER_PREFETCH_FAULT_REQUEST_BUDGET, START,
                  START + EXPECTED_ARR + 1 + 16, START);
  assert(board_encoder_cs.BSRR == ENCODER_CS_Pin);

  Reset();
  assert(EncoderSpi_Request(CYCLE, START + EXPECTED_ARR + 1 + 256 + 1));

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
  /* ADC 优先级高于异步编码器，避免完成中断抢占 PWM 提交；嵌套锁须保留更强屏蔽。
   */
  assert(G431_ADC_IRQ_PRIORITY < G431_ENCODER_IRQ_PRIORITY);
  assert(G431_ENCODER_IRQ_PRIORITY < G431_OUTER_IRQ_PRIORITY);
  assert(G431_OUTER_IRQ_PRIORITY < G431_COMM_IRQ_PRIORITY);
  assert(G431_CONTROL_IRQ_PRIORITY <= G431_ADC_IRQ_PRIORITY);
  assert(G431_CONTROL_IRQ_PRIORITY <= G431_ENCODER_IRQ_PRIORITY);
  const uint32_t comm_mask = G431_CommLock();
  assert(board_basepri == (G431_COMM_IRQ_PRIORITY << (8u - __NVIC_PRIO_BITS)));
  const uint32_t board_mask = G431_ControlLock();
  assert(board_basepri ==
         (G431_CONTROL_IRQ_PRIORITY << (8u - __NVIC_PRIO_BITS)));
  const uint32_t nested_comm_mask = G431_CommLock();
  assert(board_basepri ==
         (G431_CONTROL_IRQ_PRIORITY << (8u - __NVIC_PRIO_BITS)));
  G431_ControlUnlock(nested_comm_mask);
  G431_ControlUnlock(board_mask);
  assert(board_basepri == (G431_COMM_IRQ_PRIORITY << (8u - __NVIC_PRIO_BITS)));
  G431_ControlUnlock(comm_mask);
  assert(board_basepri == 0);
  const uint32_t axis_mask = G431_AxisLock();
  assert(board_basepri == (G431_ADC_IRQ_PRIORITY << (8u - __NVIC_PRIO_BITS)));
  G431_ControlUnlock(axis_mask);
  assert(board_basepri == 0);
  board_irq_priorities[ADC1_2_IRQn] = UINT_MAX;
  board_irq_priorities[SPI1_IRQn] = UINT_MAX;
  board_irq_priorities[TIM3_IRQn] = UINT_MAX;
  board_irq_priorities[DMA1_Channel1_IRQn] = UINT_MAX;
  board_irq_priorities[DMA2_Channel1_IRQn] = UINT_MAX;
  board_irq_priorities[DMA2_Channel2_IRQn] = UINT_MAX;
  board_irq_priorities[DMA2_Channel3_IRQn] = UINT_MAX;
  board_irq_priorities[DMA2_Channel4_IRQn] = UINT_MAX;
  board_irq_priorities[DMA2_Channel5_IRQn] = UINT_MAX;
  EncoderSpi_Init();
  /* Windows CRT 断言可能等待对话框，初始化回归直接报告失败以便无人值守。 */
  if (((board_encoder_cs.OSPEEDR >> 8u) & 3u) != GPIO_SPEED_FREQ_HIGH) {
    fprintf(stderr, "encoder CS must use high-speed GPIO\n");
    return EXIT_FAILURE;
  }
  assert(board_irq_priorities[ADC1_2_IRQn] == G431_ADC_IRQ_PRIORITY);
  assert(board_irq_priorities[SPI1_IRQn] == G431_ENCODER_IRQ_PRIORITY);
  assert(board_irq_priorities[TIM3_IRQn] == G431_ENCODER_IRQ_PRIORITY);
  assert(board_irq_priorities[DMA1_Channel1_IRQn] == G431_ENCODER_IRQ_PRIORITY);
  assert(board_irq_priorities[DMA2_Channel1_IRQn] == G431_ENCODER_IRQ_PRIORITY);
  assert(board_irq_priorities[DMA2_Channel2_IRQn] == G431_ENCODER_IRQ_PRIORITY);
  assert(board_irq_priorities[DMA2_Channel3_IRQn] == G431_ENCODER_IRQ_PRIORITY);
  assert(board_irq_priorities[DMA2_Channel4_IRQn] == G431_ENCODER_IRQ_PRIORITY);
  assert(board_irq_priorities[DMA2_Channel5_IRQn] == G431_ENCODER_IRQ_PRIORITY);
  CheckFrameBeforeDeadline();
  CheckLateFrame(0);
  CheckLateFrame(1);
  CheckIncompleteRx();
  CheckIndependentDeadline();
  CheckHardError(0);
  CheckHardError(1);
  CheckHardError(2);
  CheckParityRetry();
  CheckParityRetryWithoutBudget();
  CheckRequestRejections();
  return 0;
}
