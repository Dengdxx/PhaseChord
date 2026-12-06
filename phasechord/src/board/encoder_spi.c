/** @file encoder_spi.c
 *  @brief 用 TIM7 建立片选时间、DMA 搬运两帧 MT6816
 * 数据，并发布下一采样拍的结果。
 */

#include "encoder_spi.h"

#include "measurement.h"
#include "pwm_timing.h"
#include "spi.h"

enum {
  SPI_TIMEOUT_TICKS = 4 * (G431_TIM2_HZ / 1000000),
  ENCODER_PACKET_MIN_TICKS = 2 *
          (G431_ENCODER_CS_SETUP_TICKS + G431_ENCODER_FRAME_TICKS +
           G431_ENCODER_CS_HOLD_TICKS) +
      G431_ENCODER_CS_HIGH_TICKS,
};

#define SPI_ERRORS (SPI_SR_OVR | SPI_SR_MODF | SPI_SR_FRE)
#define SPI_BUSY (SPI_SR_BSY | SPI_SR_FTLVL | SPI_SR_FRLVL)
#define SPI_REQUESTS                                                    \
  (SPI_CR2_RXDMAEN | SPI_CR2_TXDMAEN | SPI_CR2_RXNEIE | SPI_CR2_TXEIE | \
   SPI_CR2_ERRIE)
#define RX_FLAGS (DMA_IFCR_CTCIF1 | DMA_IFCR_CHTIF1 | DMA_IFCR_CTEIF1)
#define TX_FLAGS (DMA_IFCR_CTCIF2 | DMA_IFCR_CHTIF2 | DMA_IFCR_CTEIF2)

_Static_assert(G431_ENCODER_SPI_DIVISOR ==
                   (2u << (SPI_BAUDRATEPRESCALER_32 >> SPI_CR1_BR_Pos)),
               "encoder SPI divisor must match the frame timing budget");

static uint32_t spi_cr1, spi_cr2;
static uint16_t last_raw;
static volatile EncoderSpi_Counters counters;

#if PHASECHORD_ENCODER_ASYNC
static uint32_t Lock(void) {
  const uint32_t mask = __get_PRIMASK();
  __disable_irq();
  return mask;
}
#endif

static void ResetSpi(void) {
  ENCODER_CS_GPIO_Port->BSRR = ENCODER_CS_Pin;
  __HAL_RCC_SPI1_FORCE_RESET();
  __HAL_RCC_SPI1_RELEASE_RESET();
  SPI1->CR2 = spi_cr2;
  SPI1->CR1 = spi_cr1 | SPI_CR1_SPE;
}

static void Decode(EncoderSpi_Frame* frame, uint16_t high, uint16_t low) {
  const MT6816_Reading reading = MT6816_Decode(high, low);
  frame->raw = last_raw = reading.counts;
  frame->spi_ok = true;
  frame->parity_ok = reading.parity_ok;
  frame->no_magnet = reading.no_magnet;
  frame->valid = reading.parity_ok && !reading.no_magnet;
  counters.parity_errors += !reading.parity_ok;
  counters.magnet_errors += reading.parity_ok && reading.no_magnet;
}

#if PHASECHORD_ENCODER_ASYNC
typedef enum {
  ENCODER_IDLE,
  ENCODER_RECEIVE_HIGH,
  ENCODER_HOLD_HIGH,
  ENCODER_GAP,
  ENCODER_RECEIVE_LOW,
  ENCODER_HOLD_LOW,
  ENCODER_RETRY_GAP,
} EncoderPhase;

/* 优先级 1 的 DMA、SPI、TIM7 可以抢占 ADC，但彼此串行。
   优先级 0 的截止中断仅置 timeout_pending 并按需关桥，由 DMA IRQ 收尾。 */
static volatile EncoderPhase encoder_phase;
static volatile bool frame_ready, timeout_pending;
static bool parity_retried;
/* 供 SWD 读回的重读统计，避免在每拍的测量快照中复制。 */
static volatile struct {
  uint32_t parity_retries;         /* 已启动的重读。 */
  uint32_t parity_recovered;       /* 重读有效且按时发布。 */
  uint32_t parity_retry_no_budget; /* 原截止前不足以再次读取。 */
} retry_counters __attribute__((used));
static uint32_t packet_start_tick, packet_deadline;
static EncoderSpi_Frame encoder_frame;
static uint16_t high_reply;
volatile EncoderSpi_PrefetchFault encoder_spi_first_prefetch_fault
    __attribute__((used));
/* DMA 缓冲必须留在可由 DMA 访问的普通 SRAM，不能随热代码迁入原生 CCM。 */
static volatile uint16_t dma_command, dma_reply;

/* 调用方已屏蔽中断；只清本模块的请求与各通道独立标志，不清活动 DMA 的 GIF。 */
static void StopTransport(void) {
  TIM7->DIER = 0;
  CLEAR_BIT(TIM7->CR1, TIM_CR1_CEN);
  TIM7->SR = ~TIM_SR_UIF;
  CLEAR_BIT(SPI1->CR2, SPI_REQUESTS);
  CLEAR_BIT(DMA1_Channel1->CCR, DMA_CCR_EN);
  CLEAR_BIT(DMA1_Channel2->CCR, DMA_CCR_EN);
  DMA1->IFCR = RX_FLAGS | TX_FLAGS;
  CLEAR_BIT(TIM2->DIER, TIM_DIER_CC4IE);
  TIM2->SR = ~TIM_SR_CC4IF;
  HAL_NVIC_ClearPendingIRQ(TIM7_IRQn);
  HAL_NVIC_ClearPendingIRQ(DMA1_Channel1_IRQn);
  HAL_NVIC_ClearPendingIRQ(DMA1_Channel2_IRQn);
  HAL_NVIC_ClearPendingIRQ(SPI1_IRQn);
}

/* TIM7 每次从静止计数开始。UDE 在 UG 时关闭，URS 阻止软件重装产生请求；
   清旧 UIF 后才开放中断，CEN 最后置位，最短延时也不会在编程期间错过。 */
static void ArmTimer(uint32_t delay, bool transmit) {
  TIM7->DIER = 0;
  TIM7->CR1 = TIM_CR1_URS | TIM_CR1_OPM;
  TIM7->ARR = delay - 1;
  TIM7->CNT = 0;
  TIM7->EGR = TIM_EGR_UG;
  TIM7->SR = ~TIM_SR_UIF;
  TIM7->DIER = transmit ? TIM_DIER_UDE : TIM_DIER_UIE;
  SET_BIT(TIM7->CR1, TIM_CR1_CEN);
}

/* 在短临界区内配置一帧；TX 请求来自 TIM7_UP，不启用 SPI TXDMAEN。
   TIM7 在 CS 建立时间满足后直接触发 DMA，CPU 不必等待或处理 setup 中断。 */
static void BeginFrame(uint16_t command, bool first) {
  CLEAR_BIT(DMA1_Channel1->CCR, DMA_CCR_EN);
  CLEAR_BIT(DMA1_Channel2->CCR, DMA_CCR_EN);
  DMA1->IFCR = RX_FLAGS | TX_FLAGS;
  dma_command = command;
  DMA1_Channel1->CNDTR = 1;
  DMA1_Channel2->CNDTR = 1;
  __DMB();
  SET_BIT(DMA1_Channel1->CCR, DMA_CCR_EN);
  SET_BIT(DMA1_Channel2->CCR, DMA_CCR_EN);
  MODIFY_REG(SPI1->CR2, SPI_REQUESTS, SPI_CR2_RXDMAEN | SPI_CR2_ERRIE);
  ENCODER_CS_GPIO_Port->BSRR = (uint32_t)ENCODER_CS_Pin << 16;
  if (first) {
    encoder_frame.tick = TIM2->CNT;
  }
  ArmTimer(G431_ENCODER_CS_SETUP_TICKS, true);
}

/* 启动重读所需的最短窗口包含重新片选与两个完整 SPI 事务。 */
static bool RetryFits(uint32_t delay) {
  return G431_TickBefore(TIM2->CNT + delay + ENCODER_PACKET_MIN_TICKS,
                         packet_deadline);
}

/* 调用方须独占传输状态；只在故障路径写入，保留第一次通知关联的包。 */
static void RecordFirstFault(EncoderSpi_PrefetchFaultReason reason,
                             uint32_t failure_tick, EncoderPhase phase) {
  if (encoder_spi_first_prefetch_fault.reason != ENCODER_PREFETCH_FAULT_NONE) {
    return;
  }
  encoder_spi_first_prefetch_fault.cycle = encoder_frame.cycle;
  encoder_spi_first_prefetch_fault.start_tick = packet_start_tick;
  encoder_spi_first_prefetch_fault.deadline_tick = packet_deadline;
  encoder_spi_first_prefetch_fault.failure_tick = failure_tick;
  encoder_spi_first_prefetch_fault.phase = phase;
  encoder_spi_first_prefetch_fault.reason = reason;
}

/* 已确认帧未超期；只有最终结果对 ADC 可见。 */
static void PublishFrame(void) {
  const bool valid = encoder_frame.valid;
  const EncoderPhase phase = valid ? ENCODER_IDLE : encoder_phase;
  const uint32_t failure_tick = valid ? 0 : TIM2->CNT;
  StopTransport();
  encoder_phase = ENCODER_IDLE;
  frame_ready = true;
  if (!valid) {
    EncoderSpi_OnFault(false, encoder_frame.cycle);
    RecordFirstFault(encoder_frame.parity_ok ? ENCODER_PREFETCH_FAULT_MAGNET
                                             : ENCODER_PREFETCH_FAULT_PARITY,
                     failure_tick, phase);
  } else if (parity_retried) {
    ++retry_counters.parity_recovered;
  }
}

/* 调用方已屏蔽中断。错误包只发布一次，后续采样可诊断并重新预取，不自动开桥。 */
static void FailTransport(EncoderSpi_PrefetchFaultReason reason) {
  const uint32_t failure_tick = TIM2->CNT;
  const EncoderPhase phase = encoder_phase;
  StopTransport();
  ResetSpi();
  timeout_pending = false;
  encoder_phase = ENCODER_IDLE;
  encoder_frame.complete_tick = TIM2->CNT;
  encoder_frame.raw = last_raw;
  encoder_frame.spi_ok = false;
  encoder_frame.parity_ok = false;
  encoder_frame.no_magnet = false;
  encoder_frame.valid = false;
  ++counters.spi_errors;
  frame_ready = true;
  EncoderSpi_OnFault(true, encoder_frame.cycle);
  RecordFirstFault(reason, failure_tick, phase);
}

#endif

/* 初始化只在启动时执行；保留函数边界，便于独立核对 DMA/定时器的真实配置序列。
 */
__attribute__((noinline)) void EncoderSpi_Init(void) {
  /* 片选翻转频率低，使用低速输出；建立时间包含边沿传播余量。 */
  GPIO_InitTypeDef gpio = {.Pin = ENCODER_CS_Pin,
                           .Mode = GPIO_MODE_OUTPUT_PP,
                           .Pull = GPIO_NOPULL,
                           .Speed = GPIO_SPEED_FREQ_LOW};
  HAL_GPIO_WritePin(ENCODER_CS_GPIO_Port, ENCODER_CS_Pin, GPIO_PIN_SET);
  HAL_GPIO_Init(ENCODER_CS_GPIO_Port, &gpio);
  /* 初始化时尚无事务；驱动固定协议时钟，复位缓存也沿用相同分频。 */
  CLEAR_BIT(SPI1->CR1, SPI_CR1_SPE);
  MODIFY_REG(SPI1->CR1, SPI_CR1_BR, SPI_BAUDRATEPRESCALER_32);
  hspi1.Init.BaudRatePrescaler = SPI_BAUDRATEPRESCALER_32;
  spi_cr1 = SPI1->CR1 & ~SPI_CR1_SPE;
  spi_cr2 = SPI1->CR2 & ~SPI_REQUESTS;
  SPI1->CR2 = spi_cr2;
  SPI1->CR1 = spi_cr1 | SPI_CR1_SPE;
#if PHASECHORD_ENCODER_ASYNC
  encoder_spi_first_prefetch_fault = (EncoderSpi_PrefetchFault){0};
  __HAL_RCC_TIM7_CLK_ENABLE();
  TIM7->CR1 = TIM_CR1_URS | TIM_CR1_OPM;
  TIM7->PSC = 0;
  TIM7->DIER = 0;
  TIM7->EGR = TIM_EGR_UG;
  TIM7->SR = 0;
  DMAMUX1_Channel0->CCR = DMA_REQUEST_SPI1_RX;
  DMAMUX1_Channel1->CCR = DMA_REQUEST_TIM7_UP;
  DMA1_Channel1->CCR = DMA_CCR_PSIZE_0 | DMA_CCR_MSIZE_0 | DMA_CCR_PL_0 |
                       DMA_CCR_TCIE | DMA_CCR_TEIE;
  DMA1_Channel2->CCR = DMA_CCR_DIR | DMA_CCR_PSIZE_0 | DMA_CCR_MSIZE_0 |
                       DMA_CCR_PL_0 | DMA_CCR_TEIE;
  DMA1_Channel1->CPAR = (uint32_t)(uintptr_t)&SPI1->DR;
  DMA1_Channel2->CPAR = (uint32_t)(uintptr_t)&SPI1->DR;
  DMA1_Channel1->CMAR = (uint32_t)(uintptr_t)&dma_reply;
  DMA1_Channel2->CMAR = (uint32_t)(uintptr_t)&dma_command;
  HAL_NVIC_SetPriority(TIM7_IRQn, G431_ENCODER_IRQ_PRIORITY, 0);
  HAL_NVIC_EnableIRQ(TIM7_IRQn);
  HAL_NVIC_SetPriority(DMA1_Channel1_IRQn, G431_ENCODER_IRQ_PRIORITY, 0);
  HAL_NVIC_SetPriority(DMA1_Channel2_IRQn, G431_ENCODER_IRQ_PRIORITY, 0);
  /* 与同步构建共用 CubeMX 的 ADC
   * 初始化；只在异步构建中让两字传输可抢占控制计算。 */
  HAL_NVIC_SetPriority(ADC1_2_IRQn, G431_ADC_IRQ_PRIORITY, 0);
#endif
}

void EncoderSpi_Cancel(void) {
#if PHASECHORD_ENCODER_ASYNC
  const uint32_t mask = Lock();
  const bool active = encoder_phase != ENCODER_IDLE;
  StopTransport();
  frame_ready = timeout_pending = false;
  encoder_phase = ENCODER_IDLE;
  if (active) {
    ResetSpi();
  }
  ENCODER_CS_GPIO_Port->BSRR = ENCODER_CS_Pin;
  __set_PRIMASK(mask);
#endif
}

bool EncoderSpi_Request(uint32_t cycle, uint32_t sample_tick) {
#if PHASECHORD_ENCODER_ASYNC
  const uint32_t mask = Lock();
  const uint32_t now = TIM2->CNT;
  encoder_frame =
      (EncoderSpi_Frame){.cycle = cycle, .tick = now, .raw = last_raw};
  packet_deadline = sample_tick;
  EncoderSpi_PrefetchFaultReason reason = ENCODER_PREFETCH_FAULT_NONE;
  if (frame_ready || encoder_phase != ENCODER_IDLE) {
    reason = ENCODER_PREFETCH_FAULT_REQUEST_BUSY;
  } else if (!G431_TickBefore(now + ENCODER_PACKET_MIN_TICKS, sample_tick)) {
    reason = ENCODER_PREFETCH_FAULT_REQUEST_BUDGET;
  } else {
    const uint32_t flags = SPI1->SR;
    if ((flags & SPI_ERRORS) != 0) {
      reason = ENCODER_PREFETCH_FAULT_SPI;
    } else if ((flags & SPI_BUSY) != 0) {
      reason = ENCODER_PREFETCH_FAULT_SPI_BUSY;
    }
  }
  if (reason != ENCODER_PREFETCH_FAULT_NONE) {
    packet_start_tick = now;
    FailTransport(reason);
    __set_PRIMASK(mask);
    return false;
  }
  parity_retried = false;
  TIM2->CCR4 = sample_tick;
  TIM2->SR = ~TIM_SR_CC4IF;
  SET_BIT(TIM2->DIER, TIM_DIER_CC4IE);
  encoder_phase = ENCODER_RECEIVE_HIGH;
  BeginFrame(0x8300, true);
  packet_start_tick = encoder_frame.tick;
  __set_PRIMASK(mask);
  return true;
#else
  (void)cycle;
  (void)sample_tick;
  return false;
#endif
}

bool EncoderSpi_Take(uint32_t cycle, uint32_t sample_tick, uint32_t period,
                     EncoderSpi_Frame* frame) {
#if PHASECHORD_ENCODER_ASYNC
  if (!frame_ready) {
    return false;
  }
  frame_ready = false;
  if (!EncoderSpi_FrameFits(&encoder_frame, cycle, sample_tick, period)) {
    return false;
  }
  *frame = encoder_frame;
  return true;
#else
  (void)cycle;
  (void)sample_tick;
  (void)period;
  (void)frame;
  return false;
#endif
}

static void WaitTicks(uint32_t start, uint32_t ticks) {
  while (TIM2->CNT - start < ticks) {
  }
}

static bool ReadRegister(uint16_t command, uint16_t* reply, uint32_t* tick) {
  if ((SPI1->SR & (SPI_BUSY | SPI_ERRORS)) != 0) {
    return false;
  }
  ENCODER_CS_GPIO_Port->BSRR = (uint32_t)ENCODER_CS_Pin << 16;
  *tick = TIM2->CNT;
  WaitTicks(*tick, G431_ENCODER_CS_SETUP_TICKS);
  *(__IO uint16_t*)&SPI1->DR = command;
  while ((SPI1->SR & SPI_SR_RXNE) == 0) {
    if (TIM2->CNT - *tick >= SPI_TIMEOUT_TICKS) {
      return false;
    }
  }
  *reply = *(__IO uint16_t*)&SPI1->DR;
  while ((SPI1->SR & SPI_BUSY) != 0) {
    if (TIM2->CNT - *tick >= SPI_TIMEOUT_TICKS) {
      return false;
    }
  }
  WaitTicks(TIM2->CNT, G431_ENCODER_CS_HOLD_TICKS);
  ENCODER_CS_GPIO_Port->BSRR = ENCODER_CS_Pin;
  return (SPI1->SR & SPI_ERRORS) == 0;
}

void EncoderSpi_ReadSynchronous(uint32_t cycle, EncoderSpi_Frame* frame) {
  EncoderSpi_Cancel();
  *frame = (EncoderSpi_Frame){.cycle = cycle, .raw = last_raw};
  uint16_t high, low;
  uint32_t low_tick;
  bool okay = ReadRegister(0x8300, &high, &frame->tick);
  if (okay) {
    WaitTicks(TIM2->CNT, G431_ENCODER_CS_HIGH_TICKS);
    okay = ReadRegister(0x8400, &low, &low_tick);
  }
  if (okay) {
    Decode(frame, high, low);
  } else {
    ++counters.spi_errors;
    ResetSpi();
  }
  frame->complete_tick = TIM2->CNT;
}

void EncoderSpi_GetCounters(EncoderSpi_Counters* result) { *result = counters; }

void EncoderSpi_HandleRxDmaIrq(void) {
#if PHASECHORD_ENCODER_ASYNC
  const uint32_t mask = Lock();
  const uint32_t flags = DMA1->ISR;
  if (timeout_pending || ((flags & (DMA_ISR_TEIF1 | DMA_ISR_TEIF2)) != 0 &&
                          encoder_phase != ENCODER_IDLE)) {
    FailTransport(timeout_pending ? ENCODER_PREFETCH_FAULT_CC4
                                  : ENCODER_PREFETCH_FAULT_DMA);
  } else if ((flags & DMA_ISR_TCIF1) != 0) {
    CLEAR_BIT(DMA1_Channel1->CCR, DMA_CCR_EN);
    CLEAR_BIT(DMA1_Channel2->CCR, DMA_CCR_EN);
    DMA1->IFCR = RX_FLAGS | TX_FLAGS;
    if (encoder_phase == ENCODER_RECEIVE_HIGH ||
        encoder_phase == ENCODER_RECEIVE_LOW) {
      if ((SPI1->SR & SPI_ERRORS) != 0) {
        FailTransport(ENCODER_PREFETCH_FAULT_SPI);
      } else {
        if (encoder_phase == ENCODER_RECEIVE_HIGH) {
          high_reply = dma_reply;
          encoder_phase = ENCODER_HOLD_HIGH;
        } else {
          encoder_phase = ENCODER_HOLD_LOW;
        }
        ArmTimer(G431_ENCODER_CS_HOLD_TICKS, false);
      }
    }
  } else {
    DMA1->IFCR = flags & RX_FLAGS;
  }
  __set_PRIMASK(mask);
#endif
}

void EncoderSpi_HandleTxDmaIrq(void) {
#if PHASECHORD_ENCODER_ASYNC
  const uint32_t mask = Lock();
  const uint32_t flags = DMA1->ISR;
  if ((flags & DMA_ISR_TEIF2) != 0 && encoder_phase != ENCODER_IDLE) {
    FailTransport(ENCODER_PREFETCH_FAULT_DMA);
  } else {
    DMA1->IFCR = flags & TX_FLAGS;
  }
  __set_PRIMASK(mask);
#endif
}

void EncoderSpi_HandleTimerIrq(void) {
#if PHASECHORD_ENCODER_ASYNC
  const uint32_t mask = Lock();
  if ((TIM7->DIER & TIM_DIER_UIE) != 0 && (TIM7->SR & TIM_SR_UIF) != 0) {
    TIM7->DIER = 0;
    TIM7->SR = ~TIM_SR_UIF;
    if (timeout_pending || !G431_TickBefore(TIM2->CNT, packet_deadline)) {
      FailTransport(timeout_pending ? ENCODER_PREFETCH_FAULT_CC4
                                    : ENCODER_PREFETCH_FAULT_LATE);
    } else if (encoder_phase == ENCODER_GAP) {
      encoder_phase = ENCODER_RECEIVE_LOW;
      BeginFrame(0x8400, false);
    } else if (encoder_phase == ENCODER_RETRY_GAP) {
      if (RetryFits(0)) {
        ++retry_counters.parity_retries;
        parity_retried = true;
        encoder_phase = ENCODER_RECEIVE_HIGH;
        BeginFrame(0x8300, true);
      } else {
        ++retry_counters.parity_retry_no_budget;
        PublishFrame();
      }
    } else if (encoder_phase == ENCODER_HOLD_HIGH ||
               encoder_phase == ENCODER_HOLD_LOW) {
      /* RX DMA 完成不等于移位器空闲。保持时间过去后只检查一次，绝不在中断轮询。
       */
      const uint32_t flags = SPI1->SR;
      if ((flags & (SPI_BUSY | SPI_ERRORS)) != 0) {
        FailTransport((flags & SPI_ERRORS) != 0
                          ? ENCODER_PREFETCH_FAULT_SPI
                          : ENCODER_PREFETCH_FAULT_SPI_BUSY);
      } else {
        ENCODER_CS_GPIO_Port->BSRR = ENCODER_CS_Pin;
        if (encoder_phase == ENCODER_HOLD_HIGH) {
          encoder_phase = ENCODER_GAP;
          ArmTimer(G431_ENCODER_CS_HIGH_TICKS, false);
        } else {
          Decode(&encoder_frame, high_reply, dma_reply);
          encoder_frame.complete_tick = TIM2->CNT;
          if (!G431_TickBefore(encoder_frame.complete_tick, packet_deadline)) {
            FailTransport(ENCODER_PREFETCH_FAULT_LATE);
          } else if (!encoder_frame.parity_ok && !parity_retried &&
                     RetryFits(G431_ENCODER_CS_HIGH_TICKS)) {
            /* 坏字中的弱磁位也未通过校验。重读沿用原拍号和 CC4 截止。 */
            encoder_phase = ENCODER_RETRY_GAP;
            ArmTimer(G431_ENCODER_CS_HIGH_TICKS, false);
          } else {
            if (!encoder_frame.parity_ok && !parity_retried) {
              ++retry_counters.parity_retry_no_budget;
            }
            PublishFrame();
          }
        }
      }
    }
  }
  __set_PRIMASK(mask);
#endif
}

void EncoderSpi_HandleSpiIrq(void) {
#if PHASECHORD_ENCODER_ASYNC
  const uint32_t mask = Lock();
  if (encoder_phase != ENCODER_IDLE && (SPI1->SR & SPI_ERRORS) != 0) {
    FailTransport(ENCODER_PREFETCH_FAULT_SPI);
  }
  __set_PRIMASK(mask);
#endif
}

void EncoderSpi_HandleDeadlineIrq(void) {
#if PHASECHORD_ENCODER_ASYNC
  if ((TIM2->DIER & TIM_DIER_CC4IE) != 0 && (TIM2->SR & TIM_SR_CC4IF) != 0) {
    CLEAR_BIT(TIM2->DIER, TIM_DIER_CC4IE);
    TIM2->SR = ~TIM_SR_CC4IF;
    if (encoder_phase != ENCODER_IDLE) {
      const uint32_t failure_tick = TIM2->CNT;
      timeout_pending = true;
      EncoderSpi_OnFault(true, encoder_frame.cycle);
      HAL_NVIC_SetPendingIRQ(DMA1_Channel1_IRQn);
      RecordFirstFault(ENCODER_PREFETCH_FAULT_CC4, failure_tick, encoder_phase);
    }
  }
#endif
}

__weak void EncoderSpi_OnFault(bool transport, uint32_t cycle) {
  (void)transport;
  (void)cycle;
}
