/** @file encoder_spi.c
 *  @brief 用 TIM3 定时事件驱动 DMA2/DMA1 自动完成两帧 MT6816 片选与 SPI
 * 传输，并以单次中断发布下一采样拍结果。
 */

#include "encoder_spi.h"

#include "measurement.h"
#include "pwm_timing.h"
#include "spi.h"

enum {
  SPI_TIMEOUT_TICKS = 4 * (G431_TIM2_HZ / 1000000),
  CHAIN_CS_SETUP_TICKS = G431_ENCODER_CS_SETUP_TICKS,
  /* 覆盖 DMA 总线仲裁与 /16 分频器自由运行相位（0..16 ticks）后的完整移位余量。
   */
  CHAIN_SPI_GUARD_TICKS = 72,
  CHAIN_CS_HOLD_TICKS = G431_ENCODER_CS_HOLD_TICKS,
  /* 兼顾 PC4 低速输出上升时间与 MT6816 帧间片选高电平要求。 */
  CHAIN_CS_HIGH_TICKS = 36,
  CHAIN_FRAME_HOLD_SPAN = G431_ENCODER_FRAME_TICKS + CHAIN_SPI_GUARD_TICKS +
      CHAIN_CS_HOLD_TICKS,
  CHAIN_CCR1_TICKS = CHAIN_CS_SETUP_TICKS,
  CHAIN_CCR2_TICKS = CHAIN_CCR1_TICKS + CHAIN_FRAME_HOLD_SPAN,
  CHAIN_CCR3_TICKS = CHAIN_CCR2_TICKS + CHAIN_CS_HIGH_TICKS,
  CHAIN_CCR4_TICKS = CHAIN_CCR3_TICKS + CHAIN_CS_SETUP_TICKS,
  CHAIN_ARR_TICKS = CHAIN_CCR4_TICKS + CHAIN_FRAME_HOLD_SPAN - 1,
  ENCODER_PACKET_MIN_TICKS = CHAIN_ARR_TICKS + 1,
  // BeginSequence 配寄存器与 DMA 完成中断退出的软件裕量（约 1.5 µs @ 170
  // MHz）。
  ENCODER_REQUEST_OVERHEAD_TICKS = 256,
};

#define SPI_ERRORS (SPI_SR_OVR | SPI_SR_MODF | SPI_SR_FRE)
#define SPI_BUSY (SPI_SR_BSY | SPI_SR_FTLVL | SPI_SR_FRLVL)
#define SPI_REQUESTS                                                    \
  (SPI_CR2_RXDMAEN | SPI_CR2_TXDMAEN | SPI_CR2_RXNEIE | SPI_CR2_TXEIE | \
   SPI_CR2_ERRIE)
#define RX_FLAGS (DMA_IFCR_CTCIF1 | DMA_IFCR_CHTIF1 | DMA_IFCR_CTEIF1)
#define TX_FLAGS (DMA_IFCR_CTCIF2 | DMA_IFCR_CHTIF2 | DMA_IFCR_CTEIF2)
#define CHAIN_DMA_FLAGS                                                    \
  (DMA_IFCR_CTCIF1 | DMA_IFCR_CHTIF1 | DMA_IFCR_CTEIF1 | DMA_IFCR_CTCIF2 | \
   DMA_IFCR_CHTIF2 | DMA_IFCR_CTEIF2 | DMA_IFCR_CTCIF3 | DMA_IFCR_CHTIF3 | \
   DMA_IFCR_CTEIF3 | DMA_IFCR_CTCIF4 | DMA_IFCR_CHTIF4 | DMA_IFCR_CTEIF4 | \
   DMA_IFCR_CTCIF5 | DMA_IFCR_CHTIF5 | DMA_IFCR_CTEIF5)
#define CHAIN_DMA_TE_FLAGS                                         \
  (DMA_ISR_TEIF1 | DMA_ISR_TEIF2 | DMA_ISR_TEIF3 | DMA_ISR_TEIF4 | \
   DMA_ISR_TEIF5)
#define CHAIN_TIM3_DIER                                                \
  (TIM_DIER_CC1DE | TIM_DIER_CC2DE | TIM_DIER_CC3DE | TIM_DIER_CC4DE | \
   TIM_DIER_UDE)
#define RX_DMA_IDLE_CCR \
  (DMA_CCR_MINC | DMA_CCR_PSIZE_0 | DMA_CCR_MSIZE_0 | DMA_CCR_PL | DMA_CCR_TEIE)
#define CHAIN_SPI_TX_IDLE_CCR \
  (DMA_CCR_DIR | DMA_CCR_PSIZE_0 | DMA_CCR_MSIZE_0 | DMA_CCR_PL | DMA_CCR_TEIE)
#define CHAIN_BSRR_TX_IDLE_CCR \
  (DMA_CCR_DIR | DMA_CCR_PSIZE_1 | DMA_CCR_MSIZE_1 | DMA_CCR_PL | DMA_CCR_TEIE)
#define CHAIN_FINAL_BSRR_IDLE_CCR (CHAIN_BSRR_TX_IDLE_CCR | DMA_CCR_TCIE)

_Static_assert(G431_ENCODER_SPI_DIVISOR ==
                   (2u << (SPI_BAUDRATEPRESCALER_16 >> SPI_CR1_BR_Pos)),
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

#if defined(__clang__) || defined(__GNUC__)
__attribute__((always_inline))
#endif
static inline void Decode(EncoderSpi_Frame* frame, uint16_t high,
                          uint16_t low) {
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
  ENCODER_SEQUENCE,
  ENCODER_RETRY_GAP,
} EncoderPhase;

/* 优先级 2 的 DMA1 CH1、DMA2、SPI1 与 TIM3 低于 ADC，不抢占 PWM 提交，
   但高于外环 PendSV，退出快环即 tail-chain 发布并在原截止内触发重读，彼此串行。
   优先级 0 的截止中断仅置 timeout_pending 并按需关桥，由 DMA1_Channel1 收尾。
 */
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
volatile EncoderSpi_PrefetchFault encoder_spi_first_prefetch_fault
    __attribute__((used));
/* DMA 源/目的缓冲必须留在 22 KiB 普通 DMA-SRAM，禁止加 const 或迁入 CCM。 */
static volatile uint16_t dma_cmd_high, dma_cmd_low;
static volatile uint32_t dma_cs_low, dma_cs_high;
static volatile uint16_t dma_rx_words[2];

#if defined(__clang__) || defined(__GNUC__)
__attribute__((always_inline))
#endif
static inline void DisableChainChannels(void) {
  DMA1_Channel1->CCR = RX_DMA_IDLE_CCR;
  DMA2_Channel1->CCR = CHAIN_SPI_TX_IDLE_CCR;
  DMA2_Channel2->CCR = CHAIN_BSRR_TX_IDLE_CCR;
  DMA2_Channel3->CCR = CHAIN_BSRR_TX_IDLE_CCR;
  DMA2_Channel4->CCR = CHAIN_SPI_TX_IDLE_CCR;
  DMA2_Channel5->CCR = CHAIN_FINAL_BSRR_IDLE_CCR;
}

/* 调用方已屏蔽中断；只清各通道自身标志，不清 GIF。 */
static void StopTransport(void) {
  TIM3->DIER = 0;
  CLEAR_BIT(TIM3->CR1, TIM_CR1_CEN);
  TIM3->SR = 0;
  CLEAR_BIT(SPI1->CR2, SPI_REQUESTS);
  DisableChainChannels();
  CLEAR_BIT(DMA1_Channel2->CCR, DMA_CCR_EN);
  DMA1->IFCR = RX_FLAGS | TX_FLAGS;
  DMA2->IFCR = CHAIN_DMA_FLAGS;
  CLEAR_BIT(TIM2->DIER, TIM_DIER_CC4IE);
  TIM2->SR = ~TIM_SR_CC4IF;
  HAL_NVIC_ClearPendingIRQ(TIM3_IRQn);
  HAL_NVIC_ClearPendingIRQ(DMA1_Channel1_IRQn);
  HAL_NVIC_ClearPendingIRQ(DMA1_Channel2_IRQn);
  HAL_NVIC_ClearPendingIRQ(DMA2_Channel1_IRQn);
  HAL_NVIC_ClearPendingIRQ(DMA2_Channel2_IRQn);
  HAL_NVIC_ClearPendingIRQ(DMA2_Channel3_IRQn);
  HAL_NVIC_ClearPendingIRQ(DMA2_Channel4_IRQn);
  HAL_NVIC_ClearPendingIRQ(DMA2_Channel5_IRQn);
  HAL_NVIC_ClearPendingIRQ(SPI1_IRQn);
}

/* 仅用于偶校验失败后的重试片选高电平间隔，沿用当前 CC4 截止保护。 */
static void ArmRetryTimer(uint32_t delay) {
  TIM3->DIER = 0;
  CLEAR_BIT(TIM3->CR1, TIM_CR1_CEN);
  TIM3->CR1 = TIM_CR1_URS | TIM_CR1_OPM;
  TIM3->ARR = delay - 1;
  TIM3->CNT = 0;
  TIM3->EGR = TIM_EGR_UG;
  TIM3->SR = 0;
  TIM3->DIER = TIM_DIER_UIE;
  SET_BIT(TIM3->CR1, TIM_CR1_CEN);
}

/* 在短临界区内启动一次完整两帧硬件自动化序列：
   CPU 拉低首帧 CS 后，TIM3 CCR1..CCR4 与 UEV 依次驱动 DMA2 写命令与 BSRR，
   DMA1_Channel1 收满两字后由 DMA2_Channel5 TC 触发唯一一次完成中断。 */
static void BeginSequence(bool first) {
  TIM3->DIER = 0;
  CLEAR_BIT(TIM3->CR1, TIM_CR1_CEN);
  DisableChainChannels();
  DMA1->IFCR = RX_FLAGS | TX_FLAGS;
  DMA2->IFCR = CHAIN_DMA_FLAGS;
  DMA1_Channel1->CNDTR = 2;
  DMA2_Channel1->CNDTR = 1;
  DMA2_Channel2->CNDTR = 1;
  DMA2_Channel3->CNDTR = 1;
  DMA2_Channel4->CNDTR = 1;
  DMA2_Channel5->CNDTR = 1;
  TIM3->CR1 = TIM_CR1_URS | TIM_CR1_OPM;
  /* ArmRetryTimer 会改写 ARR，每包启动前恢复；CCR1..CCR4 只在 Init
   * 写入且运行中不变。 */
  TIM3->ARR = CHAIN_ARR_TICKS;
  TIM3->CNT = 0;
  TIM3->EGR = TIM_EGR_UG;
  TIM3->SR = 0;
  __DMB();
  DMA1_Channel1->CCR = RX_DMA_IDLE_CCR | DMA_CCR_EN;
  DMA2_Channel1->CCR = CHAIN_SPI_TX_IDLE_CCR | DMA_CCR_EN;
  DMA2_Channel2->CCR = CHAIN_BSRR_TX_IDLE_CCR | DMA_CCR_EN;
  DMA2_Channel3->CCR = CHAIN_BSRR_TX_IDLE_CCR | DMA_CCR_EN;
  DMA2_Channel4->CCR = CHAIN_SPI_TX_IDLE_CCR | DMA_CCR_EN;
  DMA2_Channel5->CCR = CHAIN_FINAL_BSRR_IDLE_CCR | DMA_CCR_EN;
  MODIFY_REG(SPI1->CR2, SPI_REQUESTS, SPI_CR2_RXDMAEN | SPI_CR2_ERRIE);
  ENCODER_CS_GPIO_Port->BSRR = (uint32_t)ENCODER_CS_Pin << 16;
  if (first) {
    encoder_frame.tick = TIM2->CNT;
  }
  TIM3->DIER = CHAIN_TIM3_DIER;
  SET_BIT(TIM3->CR1, TIM_CR1_CEN);
}

/* 启动重读所需的最短窗口包含间隔、软件进出序列开销与完整硬件自动化两帧序列。 */
static bool RetryFits(uint32_t delay) {
  return G431_TickBefore(TIM2->CNT + delay + ENCODER_PACKET_MIN_TICKS +
                             ENCODER_REQUEST_OVERHEAD_TICKS,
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

/* 已确认帧未超期；冷异常或无预算回退留 Flash 统一清理与上告故障。 */
PHASECHORD_COLD_FLASH static void PublishFrame(void) {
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

/* 无效帧重读与故障上告保持在 Flash，使 CCM 完成中断热路径零远跳。 */
PHASECHORD_COLD_FLASH static void EncoderChain_HandleInvalidFrame(void) {
  if (!encoder_frame.parity_ok && !parity_retried &&
      RetryFits(CHAIN_CS_HIGH_TICKS)) {
    /* 坏字中的弱磁位也未通过校验。重读沿用原拍号和 CC4 截止，不能清除 CC4IE。
     */
    CLEAR_BIT(SPI1->CR2, SPI_REQUESTS);
    encoder_phase = ENCODER_RETRY_GAP;
    ArmRetryTimer(CHAIN_CS_HIGH_TICKS);
    return;
  }
  if (!encoder_frame.parity_ok && !parity_retried) {
    ++retry_counters.parity_retry_no_budget;
  }
  PublishFrame();
}

/* 故障清理保持留在 Flash，避免被内联进 CCM 快环入口挤占可执行区。 */
PHASECHORD_COLD_FLASH static void FailTransport(
    EncoderSpi_PrefetchFaultReason reason) {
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
  /* SPI /16 的短保持与帧间高电平窗口需要快速边沿，实际有效脉宽须在 PC4 实测。
   */
  GPIO_InitTypeDef gpio = {.Pin = ENCODER_CS_Pin,
                           .Mode = GPIO_MODE_OUTPUT_PP,
                           .Pull = GPIO_NOPULL,
                           .Speed = GPIO_SPEED_FREQ_HIGH};
  HAL_GPIO_WritePin(ENCODER_CS_GPIO_Port, ENCODER_CS_Pin, GPIO_PIN_SET);
  HAL_GPIO_Init(ENCODER_CS_GPIO_Port, &gpio);
  /* 初始化时尚无事务；驱动固定协议时钟，复位缓存也沿用相同分频。 */
  CLEAR_BIT(SPI1->CR1, SPI_CR1_SPE);
  MODIFY_REG(SPI1->CR1, SPI_CR1_BR, SPI_BAUDRATEPRESCALER_16);
  hspi1.Init.BaudRatePrescaler = SPI_BAUDRATEPRESCALER_16;
  spi_cr1 = SPI1->CR1 & ~SPI_CR1_SPE;
  spi_cr2 = SPI1->CR2 & ~SPI_REQUESTS;
  SPI1->CR2 = spi_cr2;
  SPI1->CR1 = spi_cr1 | SPI_CR1_SPE;
#if PHASECHORD_ENCODER_ASYNC
  encoder_spi_first_prefetch_fault = (EncoderSpi_PrefetchFault){0};
  dma_cmd_high = 0x8300u;
  dma_cmd_low = 0x8400u;
  dma_cs_high = (uint32_t)ENCODER_CS_Pin;
  dma_cs_low = (uint32_t)ENCODER_CS_Pin << 16;
  dma_rx_words[0] = 0u;
  dma_rx_words[1] = 0u;

  __HAL_RCC_TIM3_CLK_ENABLE();
  __HAL_RCC_DMA2_CLK_ENABLE();
  TIM3->CR1 = TIM_CR1_URS | TIM_CR1_OPM;
  TIM3->CR2 = 0;
  TIM3->SMCR = 0;
  TIM3->CCMR1 = 0;
  TIM3->CCMR2 = 0;
  TIM3->CCER = 0;
  TIM3->PSC = 0;
  TIM3->ARR = CHAIN_ARR_TICKS;
  TIM3->CCR1 = CHAIN_CCR1_TICKS;
  TIM3->CCR2 = CHAIN_CCR2_TICKS;
  TIM3->CCR3 = CHAIN_CCR3_TICKS;
  TIM3->CCR4 = CHAIN_CCR4_TICKS;
  TIM3->DIER = 0;
  TIM3->EGR = TIM_EGR_UG;
  TIM3->SR = 0;

  CLEAR_BIT(DMA1_Channel1->CCR, DMA_CCR_EN);
  CLEAR_BIT(DMA1_Channel2->CCR, DMA_CCR_EN);
  DMA1_Channel2->CCR = 0;
  DMA1->IFCR = RX_FLAGS | TX_FLAGS;
  HAL_NVIC_DisableIRQ(DMA1_Channel2_IRQn);
  HAL_NVIC_ClearPendingIRQ(DMA1_Channel2_IRQn);

  DMAMUX1_Channel0->CCR = DMA_REQUEST_SPI1_RX;
  DMA1_Channel1->CCR = RX_DMA_IDLE_CCR;
  DMA1_Channel1->CPAR = (uint32_t)(uintptr_t)&SPI1->DR;
  DMA1_Channel1->CMAR = (uint32_t)(uintptr_t)dma_rx_words;

  CLEAR_BIT(DMA2_Channel1->CCR, DMA_CCR_EN);
  CLEAR_BIT(DMA2_Channel2->CCR, DMA_CCR_EN);
  CLEAR_BIT(DMA2_Channel3->CCR, DMA_CCR_EN);
  CLEAR_BIT(DMA2_Channel4->CCR, DMA_CCR_EN);
  CLEAR_BIT(DMA2_Channel5->CCR, DMA_CCR_EN);
  DMA2->IFCR = CHAIN_DMA_FLAGS;

  DMAMUX1_Channel6->CCR = DMA_REQUEST_TIM3_CH1;
  DMAMUX1_Channel7->CCR = DMA_REQUEST_TIM3_CH2;
  DMAMUX1_Channel8->CCR = DMA_REQUEST_TIM3_CH3;
  DMAMUX1_Channel9->CCR = DMA_REQUEST_TIM3_CH4;
  DMAMUX1_Channel10->CCR = DMA_REQUEST_TIM3_UP;

  DMA2_Channel1->CCR = CHAIN_SPI_TX_IDLE_CCR;
  DMA2_Channel1->CPAR = (uint32_t)(uintptr_t)&SPI1->DR;
  DMA2_Channel1->CMAR = (uint32_t)(uintptr_t)&dma_cmd_high;

  DMA2_Channel2->CCR = CHAIN_BSRR_TX_IDLE_CCR;
  DMA2_Channel2->CPAR = (uint32_t)(uintptr_t)&ENCODER_CS_GPIO_Port->BSRR;
  DMA2_Channel2->CMAR = (uint32_t)(uintptr_t)&dma_cs_high;

  DMA2_Channel3->CCR = CHAIN_BSRR_TX_IDLE_CCR;
  DMA2_Channel3->CPAR = (uint32_t)(uintptr_t)&ENCODER_CS_GPIO_Port->BSRR;
  DMA2_Channel3->CMAR = (uint32_t)(uintptr_t)&dma_cs_low;

  DMA2_Channel4->CCR = CHAIN_SPI_TX_IDLE_CCR;
  DMA2_Channel4->CPAR = (uint32_t)(uintptr_t)&SPI1->DR;
  DMA2_Channel4->CMAR = (uint32_t)(uintptr_t)&dma_cmd_low;

  DMA2_Channel5->CCR = CHAIN_FINAL_BSRR_IDLE_CCR;
  DMA2_Channel5->CPAR = (uint32_t)(uintptr_t)&ENCODER_CS_GPIO_Port->BSRR;
  DMA2_Channel5->CMAR = (uint32_t)(uintptr_t)&dma_cs_high;

  HAL_NVIC_SetPriority(SPI1_IRQn, G431_ENCODER_IRQ_PRIORITY, 0);
  HAL_NVIC_SetPriority(TIM3_IRQn, G431_ENCODER_IRQ_PRIORITY, 0);
  HAL_NVIC_EnableIRQ(TIM3_IRQn);
  HAL_NVIC_SetPriority(DMA1_Channel1_IRQn, G431_ENCODER_IRQ_PRIORITY, 0);
  HAL_NVIC_EnableIRQ(DMA1_Channel1_IRQn);
  HAL_NVIC_SetPriority(DMA2_Channel1_IRQn, G431_ENCODER_IRQ_PRIORITY, 0);
  HAL_NVIC_EnableIRQ(DMA2_Channel1_IRQn);
  HAL_NVIC_SetPriority(DMA2_Channel2_IRQn, G431_ENCODER_IRQ_PRIORITY, 0);
  HAL_NVIC_EnableIRQ(DMA2_Channel2_IRQn);
  HAL_NVIC_SetPriority(DMA2_Channel3_IRQn, G431_ENCODER_IRQ_PRIORITY, 0);
  HAL_NVIC_EnableIRQ(DMA2_Channel3_IRQn);
  HAL_NVIC_SetPriority(DMA2_Channel4_IRQn, G431_ENCODER_IRQ_PRIORITY, 0);
  HAL_NVIC_EnableIRQ(DMA2_Channel4_IRQn);
  HAL_NVIC_SetPriority(DMA2_Channel5_IRQn, G431_ENCODER_IRQ_PRIORITY, 0);
  HAL_NVIC_EnableIRQ(DMA2_Channel5_IRQn);
  /* 与同步构建共用 CubeMX 初始化；异步构建中保持 ADC 优先级 1 高于编码器 2，
     避免完成中断抢占 PWM 提交，同时在退出快环后立即 tail-chain 发布结果。 */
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
  } else if (!G431_TickBefore(now + ENCODER_PACKET_MIN_TICKS +
                                  ENCODER_REQUEST_OVERHEAD_TICKS,
                              sample_tick)) {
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
  encoder_phase = ENCODER_SEQUENCE;
  BeginSequence(true);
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
  } else {
    DMA1->IFCR = flags & RX_FLAGS;
  }
  __set_PRIMASK(mask);
#endif
}

PHASECHORD_FAST_LOOP_FUNC void EncoderSpi_HandleChainIrq(void) {
#if PHASECHORD_ENCODER_ASYNC
  const uint32_t mask = Lock();
  const uint32_t dma1_flags = DMA1->ISR;
  const uint32_t dma2_flags = DMA2->ISR;
  const uint32_t spi_flags = SPI1->SR;
  if (timeout_pending ||
      (((dma1_flags & (DMA_ISR_TEIF1 | DMA_ISR_TEIF2)) != 0 ||
        (dma2_flags & CHAIN_DMA_TE_FLAGS) != 0) &&
       encoder_phase != ENCODER_IDLE)) {
    FailTransport(timeout_pending ? ENCODER_PREFETCH_FAULT_CC4
                                  : ENCODER_PREFETCH_FAULT_DMA);
  } else if ((dma2_flags & DMA_ISR_TCIF5) != 0) {
    DMA2->IFCR = CHAIN_DMA_FLAGS;
    DMA1->IFCR = RX_FLAGS | TX_FLAGS;
    if (encoder_phase == ENCODER_SEQUENCE) {
      if ((spi_flags & SPI_ERRORS) != 0) {
        FailTransport(ENCODER_PREFETCH_FAULT_SPI);
      } else if ((spi_flags & SPI_BUSY) != 0 || DMA1_Channel1->CNDTR != 0 ||
                 (dma1_flags & DMA_ISR_TCIF1) == 0) {
        FailTransport(ENCODER_PREFETCH_FAULT_SPI_BUSY);
      } else {
        DisableChainChannels();
        Decode(&encoder_frame, dma_rx_words[0], dma_rx_words[1]);
        encoder_frame.complete_tick = TIM2->CNT;
        if (!G431_TickBefore(encoder_frame.complete_tick, packet_deadline)) {
          FailTransport(ENCODER_PREFETCH_FAULT_LATE);
        } else if (encoder_frame.valid) {
          /* 常态有效帧直接在 CCM 完成收尾并发布，不回跳 Flash 调
           * StopTransport。 */
          TIM3->DIER = 0;
          TIM3->CR1 = TIM_CR1_URS | TIM_CR1_OPM;
          TIM3->SR = 0;
          SPI1->CR2 = spi_cr2;
          CLEAR_BIT(TIM2->DIER, TIM_DIER_CC4IE);
          TIM2->SR = ~TIM_SR_CC4IF;
          encoder_phase = ENCODER_IDLE;
          frame_ready = true;
          if (parity_retried) {
            ++retry_counters.parity_recovered;
          }
        } else {
          EncoderChain_HandleInvalidFrame();
        }
      }
    }
  } else {
    DMA2->IFCR = dma2_flags & CHAIN_DMA_FLAGS;
  }
  __set_PRIMASK(mask);
#endif
}

void EncoderSpi_HandleTimerIrq(void) {
#if PHASECHORD_ENCODER_ASYNC
  const uint32_t mask = Lock();
  if ((TIM3->DIER & TIM_DIER_UIE) != 0 && (TIM3->SR & TIM_SR_UIF) != 0) {
    TIM3->DIER = 0;
    CLEAR_BIT(TIM3->CR1, TIM_CR1_CEN);
    TIM3->SR = ~TIM_SR_UIF;
    if (timeout_pending || !G431_TickBefore(TIM2->CNT, packet_deadline)) {
      FailTransport(timeout_pending ? ENCODER_PREFETCH_FAULT_CC4
                                    : ENCODER_PREFETCH_FAULT_LATE);
    } else if (encoder_phase == ENCODER_RETRY_GAP) {
      if (RetryFits(0)) {
        ++retry_counters.parity_retries;
        parity_retried = true;
        encoder_phase = ENCODER_SEQUENCE;
        BeginSequence(true);
      } else {
        ++retry_counters.parity_retry_no_budget;
        PublishFrame();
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

PHASECHORD_COLD_FLASH void EncoderSpi_HandleDeadlineIrq(void) {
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
