/** @file console.c
 *  @brief USART1 直接寄存器与 DMA 接收旁路（512B 循环 RX / 零中断 TX）。
 */

#include "communication/console.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "board/critical.h"
#include "board/pwm_timing.h"
#if PHASECHORD_AUDIO
#include "communication/audio_stream_wire.h"
#endif
#include "communication/reply_buffer.h"
#include "communication/stream_wire.h"
#include "usart.h"

/* 容量与波特率定值：PCLK2 与 TIM2 同频 170 MHz，BRR 取四舍五入整分频 184；
 * 512 字节循环 RX 环按 256 字节半环追踪，104 字节音频旁路、128 字节命令行与
 * 67 字节推流缓冲均静态分配。 */
enum {
  CONSOLE_BAUD_RATE = 921600U,
  CONSOLE_USART_CLK_HZ = (uint32_t)G431_TIM2_HZ,
  CONSOLE_USART_BRR = (CONSOLE_USART_CLK_HZ + (CONSOLE_BAUD_RATE / 2U)) /
      CONSOLE_BAUD_RATE,
  RX_CAPACITY = 512U,
  RX_HALF = 256U,
  RX_MASK = RX_CAPACITY - 1U,
  RX_HALF_MASK = RX_HALF - 1U,
  RX_HALF_SHIFT = 8U,
  LINE_CAPACITY = 128U
};

enum { PENDING_NONE = 0, PENDING_COMMAND = 1, PENDING_ERROR = 2 };
enum { LINE_KIND_IDLE = 0, LINE_KIND_COMMAND = 1 };
#if PHASECHORD_AUDIO
enum { AUDIO_LINE_CAPACITY = 104U, LINE_KIND_AUDIO = 2 };
#endif

#define RX_DMA_STATUS_FLAGS (DMA_ISR_TCIF4 | DMA_ISR_HTIF4 | DMA_ISR_TEIF4)
#define RX_DMA_CLEAR_FLAGS (DMA_IFCR_CTCIF4 | DMA_IFCR_CHTIF4 | DMA_IFCR_CTEIF4)
#define TX_DMA_STATUS_FLAGS (DMA_ISR_TCIF5 | DMA_ISR_TEIF5)
#define TX_DMA_CLEAR_FLAGS (DMA_IFCR_CTCIF5 | DMA_IFCR_CHTIF5 | DMA_IFCR_CTEIF5)
#define UART_RX_ERROR_FLAGS \
  (USART_ISR_ORE | USART_ISR_FE | USART_ISR_NE | USART_ISR_PE)
#define UART_RX_ERROR_CLEAR \
  (USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NECF | USART_ICR_PECF)
#define UART_UNUSED_IRQS                                          \
  (USART_CR1_IDLEIE | USART_CR1_RXNEIE_RXFNEIE | USART_CR1_TCIE | \
   USART_CR1_TXEIE_TXFNFIE | USART_CR1_PEIE)

_Static_assert(RX_CAPACITY == (2U * RX_HALF), "RX ring must split cleanly");
_Static_assert((RX_CAPACITY & RX_MASK) == 0U, "RX capacity must be power of 2");
_Static_assert((RX_HALF & RX_HALF_MASK) == 0U, "RX half must be power of 2");
_Static_assert((1U << RX_HALF_SHIFT) == RX_HALF,
               "RX half shift must match RX_HALF");
_Static_assert(RX_DMA_STATUS_FLAGS == RX_DMA_CLEAR_FLAGS,
               "DMA Ch4 ISR and IFCR bits must align");
_Static_assert(USART_ISR_PE == USART_ICR_PECF, "PE flag bit must match ICR");
_Static_assert(USART_ISR_FE == USART_ICR_FECF, "FE flag bit must match ICR");
_Static_assert(USART_ISR_NE == USART_ICR_NECF, "NE flag bit must match ICR");
_Static_assert(USART_ISR_ORE == USART_ICR_ORECF, "ORE flag bit must match ICR");
_Static_assert(DMA_ISR_TCIF5 == DMA_IFCR_CTCIF5,
               "DMA Ch5 TC bit must match IFCR");
_Static_assert(DMA_ISR_TEIF5 == DMA_IFCR_CTEIF5,
               "DMA Ch5 TE bit must match IFCR");

static uint8_t rx_dma_buf[RX_CAPACITY];
static uint32_t rx_read_pos;
static volatile uint32_t rx_dma_half_seq;
static volatile uint32_t rx_errors;
static volatile uint8_t rx_resync;

static char line[LINE_CAPACITY];
static size_t line_length;
static uint8_t discard_line; /* 当前行超长或含非法字符，行尾只回错误。 */
#if PHASECHORD_AUDIO
static char audio_line[AUDIO_LINE_CAPACITY];
static size_t audio_length;
static uint8_t audio_discard;
#endif
static uint8_t line_kind;

static char* tx_buffer; /* 借用共用前台回复缓冲，tx_busy 期间不可释放或改写。 */
static char stream_tx[STREAM_TORQUE_LINE_SIZE + 1U];
static uint8_t pending_reply; /* 共用缓冲被占或 TX 忙时保留已收齐的行或错误。 */
static uint8_t tx_busy;

static uint16_t DmaRxHead(void) {
  const uint32_t remaining = DMA1_Channel4->CNDTR;
  if (remaining == 0U || remaining >= RX_CAPACITY) {
    return 0U;
  }
  return (uint16_t)(RX_CAPACITY - remaining);
}

static inline void ClearDmaFlags(uint32_t flags) {
  DMA1->IFCR = flags;
#ifdef TEST_COMM_STM32G4XX_H
  DMA1->ISR &= ~flags;
#endif
}

static inline void ClearUartFlags(uint32_t flags) {
  USART1->ICR = flags;
#ifdef TEST_COMM_STM32G4XX_H
  USART1->ISR &= ~flags;
#endif
}

/* 仅写通道 4 自身标志位，绝不写 CGIF 也不触碰编码器 SPI 使用的通道 1/2。 */
static void PollRxDmaFlagsLocked(void) {
  const uint32_t flags = DMA1->ISR & RX_DMA_STATUS_FLAGS;
  if (flags == 0U) {
    return;
  }
  ClearDmaFlags(flags);
  if ((flags & DMA_ISR_TEIF4) != 0U) {
    ++rx_errors;
    rx_resync = 1U;
  }
  if ((flags & (DMA_ISR_HTIF4 | DMA_ISR_TCIF4)) ==
      (DMA_ISR_HTIF4 | DMA_ISR_TCIF4)) {
    rx_dma_half_seq += 2U;
  } else if ((flags & DMA_ISR_HTIF4) != 0U) {
    rx_dma_half_seq += ((rx_dma_half_seq & 1U) == 0U) ? 1U : 2U;
  } else if ((flags & DMA_ISR_TCIF4) != 0U) {
    rx_dma_half_seq += ((rx_dma_half_seq & 1U) != 0U) ? 1U : 2U;
  }
}

/* 在无 HTIF4/TCIF4 挂起的稳定瞬间合成单调写序号；若在采样后恰好跨越半环，
 * 继续循环吸收标志，避免半环计数与 CNDTR 出现 256 字节错位。 */
static uint32_t SampleRxWritePosLocked(void) {
  uint16_t head = 0U;
  for (;;) {
    PollRxDmaFlagsLocked();
    head = DmaRxHead();
    if ((DMA1->ISR & (DMA_ISR_HTIF4 | DMA_ISR_TCIF4)) == 0U) {
      break;
    }
  }
  const uint32_t hw_half = head >= RX_HALF ? 1U : 0U;
  if ((rx_dma_half_seq & 1U) != hw_half) {
    ++rx_dma_half_seq;
  }
  return (rx_dma_half_seq << RX_HALF_SHIFT) | (uint32_t)(head & RX_HALF_MASK);
}

static void StartRxDmaLocked(void) {
  CLEAR_BIT(DMA1_Channel4->CCR, DMA_CCR_EN);
  CLEAR_BIT(USART1->CR3, USART_CR3_DMAR);
  ClearUartFlags(UART_RX_ERROR_CLEAR);
  USART1->RQR = USART_RQR_RXFRQ;
  ClearDmaFlags(RX_DMA_CLEAR_FLAGS);
  DMA1_Channel4->CPAR = (uint32_t)(uintptr_t)&USART1->RDR;
  DMA1_Channel4->CMAR = (uint32_t)(uintptr_t)rx_dma_buf;
  DMA1_Channel4->CNDTR = RX_CAPACITY;
  rx_read_pos = 0U;
  rx_dma_half_seq = 0U;
  __DMB();
  DMA1_Channel4->CCR = DMA_CCR_MINC | DMA_CCR_CIRC | DMA_CCR_HTIE |
                       DMA_CCR_TCIE | DMA_CCR_TEIE | DMA_CCR_EN;
  SET_BIT(USART1->CR3, USART_CR3_DMAR | USART_CR3_EIE);
}

void Console_Init(void) {
  const uint32_t mask = G431_CommLock();
  rx_read_pos = 0U;
  rx_dma_half_seq = 0U;
  rx_errors = 0U;
  rx_resync = 0U;
  line_length = 0U;
  discard_line = 0U;
#if PHASECHORD_AUDIO
  audio_length = 0U;
  audio_discard = 0U;
#endif
  line_kind = LINE_KIND_IDLE;
  tx_buffer = NULL;
  pending_reply = PENDING_NONE;
  tx_busy = 0U;

  DMA1_Channel4->CCR = 0U;
  DMA1_Channel5->CCR = 0U;
  ClearDmaFlags(RX_DMA_CLEAR_FLAGS | TX_DMA_CLEAR_FLAGS);

  /* 先禁能 USART1 再写入 FIFOEN、波特率与收发位，随后使能 UE。 */
  USART1->CR1 = 0U;
  USART1->CR2 = 0U;
  USART1->CR3 = 0U;
  USART1->PRESC = 0U;
  USART1->BRR = CONSOLE_USART_BRR;
  ClearUartFlags(UART_RX_ERROR_CLEAR | USART_ICR_TCCF);
  USART1->RQR = USART_RQR_RXFRQ;
  USART1->CR1 = USART_CR1_FIFOEN | USART_CR1_TE | USART_CR1_RE;
  SET_BIT(USART1->CR1, USART_CR1_UE);

  DMAMUX1_Channel3->CCR = DMA_REQUEST_USART1_RX;
  DMAMUX1_Channel4->CCR = DMA_REQUEST_USART1_TX;
  DMA1_Channel5->CPAR = (uint32_t)(uintptr_t)&USART1->TDR;

  HAL_NVIC_SetPriority(USART1_IRQn, G431_COMM_IRQ_PRIORITY, 0);
  HAL_NVIC_SetPriority(DMA1_Channel4_IRQn, G431_COMM_IRQ_PRIORITY, 0);
  HAL_NVIC_SetPriority(DMA1_Channel5_IRQn, G431_COMM_IRQ_PRIORITY, 0);
  HAL_NVIC_DisableIRQ(DMA1_Channel5_IRQn);
  HAL_NVIC_ClearPendingIRQ(DMA1_Channel5_IRQn);
  HAL_NVIC_ClearPendingIRQ(USART1_IRQn);
  HAL_NVIC_ClearPendingIRQ(DMA1_Channel4_IRQn);
  HAL_NVIC_EnableIRQ(USART1_IRQn);
  HAL_NVIC_EnableIRQ(DMA1_Channel4_IRQn);

  StartRxDmaLocked();
  G431_ControlUnlock(mask);
}

uint32_t Console_RxErrors(void) { return rx_errors; }

void Console_HandleRxDmaIrq(void) { PollRxDmaFlagsLocked(); }

void Console_HandleTxDmaIrq(void) {
  ClearDmaFlags(DMA1->ISR & (DMA_ISR_TCIF5 | DMA_ISR_HTIF5 | DMA_ISR_TEIF5));
}

void Console_HandleUartIrq(void) {
  const uint32_t errors = USART1->ISR & UART_RX_ERROR_FLAGS;
  if (errors != 0U) {
    ClearUartFlags(errors);
    ++rx_errors;
    rx_resync = 1U;
  }
  const uint32_t cr1 = USART1->CR1;
  if ((cr1 & UART_UNUSED_IRQS) != 0U) {
    USART1->CR1 = cr1 & ~UART_UNUSED_IRQS;
  }
}

static void PollTxDma(void) {
  if (tx_busy == 0U) {
    return;
  }
  const uint32_t flags = DMA1->ISR & TX_DMA_STATUS_FLAGS;
  if (flags == 0U) {
    return;
  }
  CLEAR_BIT(DMA1_Channel5->CCR, DMA_CCR_EN);
  CLEAR_BIT(USART1->CR3, USART_CR3_DMAT);
  ClearDmaFlags(TX_DMA_CLEAR_FLAGS);
  if ((flags & DMA_ISR_TEIF5) != 0U) {
    const uint32_t mask = G431_CommLock();
    ++rx_errors;
    G431_ControlUnlock(mask);
  }
  tx_busy = 0U;
}

static bool StartDmaTx(char* buffer, size_t size) {
  if (buffer == NULL || size == 0U || size > UINT16_MAX || tx_busy != 0U) {
    const uint32_t mask = G431_CommLock();
    ++rx_errors;
    G431_ControlUnlock(mask);
    return false;
  }
  CLEAR_BIT(DMA1_Channel5->CCR, DMA_CCR_EN);
  ClearDmaFlags(TX_DMA_CLEAR_FLAGS);
  DMA1_Channel5->CMAR = (uint32_t)(uintptr_t)buffer;
  DMA1_Channel5->CNDTR = (uint32_t)size;
  __DMB();
  DMA1_Channel5->CCR = DMA_CCR_DIR | DMA_CCR_MINC | DMA_CCR_EN;
  SET_BIT(USART1->CR3, USART_CR3_DMAT);
  tx_busy = 1U;
  return true;
}

static void Transmit(size_t size) {
  if (!size) {
    ReplyBuffer_Release(REPLY_OWNER_CONSOLE);
    tx_buffer = NULL;
    return;
  }
  if (!StartDmaTx(tx_buffer, size)) {
    /* 启动失败就释放缓冲，回复丢失由上层超时报告。 */
    ReplyBuffer_Release(REPLY_OWNER_CONSOLE);
    tx_buffer = NULL;
  }
}

static void TransmitStream(size_t size) { (void)StartDmaTx(stream_tx, size); }

static bool DispatchPendingReply(void) {
  if (tx_busy != 0U) {
    return false;
  }
  char* reply = ReplyBuffer_Acquire(REPLY_OWNER_CONSOLE);
  if (!reply) {
    return false;
  }
  tx_buffer = reply;
  if (pending_reply == PENDING_ERROR) {
    static const char error[] =
        "{\"ok\":false,\"error\":\"receive error or long line; retry\"}\n";
    memcpy(tx_buffer, error, sizeof(error));
  } else {
    tx_buffer[0] = '\0';
    Axis_Command(line, tx_buffer, PHASECHORD_REPLY_CAPACITY);
  }
  pending_reply = PENDING_NONE;
  Transmit(strlen(tx_buffer));
  return true;
}

static void HandleRxResync(void) {
#if PHASECHORD_AUDIO
  if (line_kind == LINE_KIND_AUDIO) {
    audio_length = 0U;
    audio_discard = 1U;
  } else
#endif
  {
    line_length = 0U;
    discard_line = 1U;
    line_kind = LINE_KIND_COMMAND;
  }
}

static bool SnapshotRx(uint32_t* write_pos) {
  const uint32_t mask = G431_CommLock();
  const uint32_t latest = SampleRxWritePosLocked();
  const bool overrun = (uint32_t)(latest - rx_read_pos) >= RX_CAPACITY;
  if (rx_resync != 0U || overrun) {
    if (overrun && rx_resync == 0U) {
      ++rx_errors;
    }
    rx_read_pos = latest;
    rx_resync = 0U;
    G431_ControlUnlock(mask);
    return false;
  }
  *write_pos = latest;
  G431_ControlUnlock(mask);
  return true;
}

/* 提交已扫过区间前再次复核是否发生异步错误或扫描期间覆盖，避免提交半截行。
 */
static bool CommitRx(uint32_t start_pos, uint32_t next_pos) {
  const uint32_t mask = G431_CommLock();
  const uint32_t latest = SampleRxWritePosLocked();
  const bool overrun = (uint32_t)(latest - start_pos) >= RX_CAPACITY;
  if (rx_resync != 0U || overrun) {
    if (overrun && rx_resync == 0U) {
      ++rx_errors;
    }
    rx_read_pos = latest;
    rx_resync = 0U;
    G431_ControlUnlock(mask);
    return false;
  }
  rx_read_pos = next_pos;
  G431_ControlUnlock(mask);
  return true;
}

void Console_Poll(void) {
  /* 若 DMA 因通道传输错误关闭，由前台重新挂起循环接收。 */
  if ((DMA1_Channel4->CCR & DMA_CCR_EN) == 0U) {
    const uint32_t mask = G431_CommLock();
    if ((DMA1_Channel4->CCR & DMA_CCR_EN) == 0U) {
      StartRxDmaLocked();
    }
    G431_ControlUnlock(mask);
  }
  PollTxDma();
  if (tx_busy == 0U) {
    /* 仅在前台确认 DMA 搬运结束后归还共用缓冲，不在中断内修改归属。 */
    if (tx_buffer) {
      ReplyBuffer_Release(REPLY_OWNER_CONSOLE);
      tx_buffer = NULL;
    }
    if (pending_reply != PENDING_NONE) {
      (void)DispatchPendingReply();
      return;
    }
  }

  for (;;) {
    uint32_t write_pos = 0U;
    if (!SnapshotRx(&write_pos)) {
      HandleRxResync();
      continue;
    }
    uint32_t start_pos = rx_read_pos;
    if (write_pos == start_pos) {
      if (tx_busy == 0U && pending_reply == PENDING_NONE) {
        size_t stream_size = Axis_PollStreamFrame(stream_tx, sizeof(stream_tx));
#if PHASECHORD_AUDIO
        if (stream_size == 0U) {
          stream_size =
              Axis_PollAudioFeedbackFrame(stream_tx, sizeof(stream_tx));
        }
#endif
        if (stream_size > 0U && stream_size < sizeof(stream_tx)) {
          TransmitStream(stream_size);
        }
      }
      return;
    }

    const uint32_t count = write_pos - start_pos;
    uint32_t commit_start = start_pos;
    bool blocked_for_tx = false;
    bool resynced = false;
    for (uint32_t offset = 0U; offset < count; ++offset) {
      const uint32_t pos = start_pos + offset;
      const int ch = (unsigned char)rx_dma_buf[pos & RX_MASK];

      /* TX 忙或上一条回复仍等待 ReplyBuffer 时，暂缓消费新普通命令，
       * 但允许 ! 开头的音频数据帧继续从 DMA 环旁路直通。 */
      if (line_kind == LINE_KIND_IDLE &&
          (tx_busy != 0U || pending_reply != PENDING_NONE) &&
#if PHASECHORD_AUDIO
          ch != AUDIO_FRAME_PREFIX &&
#endif
          ch != '\r' && ch != '\n') {
        if (!CommitRx(commit_start, pos)) {
          HandleRxResync();
          resynced = true;
        }
        blocked_for_tx = true;
        break;
      }

      if (ch == '\r' || ch == '\n') {
        if (!CommitRx(commit_start, pos + 1U)) {
          HandleRxResync();
          resynced = true;
          break;
        }
        commit_start = pos + 1U;
#if PHASECHORD_AUDIO
        if (line_kind == LINE_KIND_AUDIO) {
          if (!audio_discard && audio_length > 0U) {
            audio_line[audio_length] = '\0';
            Axis_AudioFrame(audio_line, audio_length);
          }
          audio_length = 0U;
          audio_discard = 0U;
          line_kind = LINE_KIND_IDLE;
          continue;
        }
#endif
        if (discard_line) {
          discard_line = 0U;
          line_length = 0U;
          line_kind = LINE_KIND_IDLE;
          pending_reply = PENDING_ERROR;
        } else if (line_length > 0U) {
          line[line_length] = '\0';
          line_length = 0U;
          line_kind = LINE_KIND_IDLE;
          pending_reply = PENDING_COMMAND;
        } else {
          line_kind = LINE_KIND_IDLE;
          continue;
        }
        (void)DispatchPendingReply();
        /* 发出一条命令回复即返回；若缓冲被占则保留 pending_reply 等待下拍。 */
        return;
      }

      if (line_kind == LINE_KIND_IDLE) {
#if PHASECHORD_AUDIO
        if (ch == AUDIO_FRAME_PREFIX) {
          line_kind = LINE_KIND_AUDIO;
          audio_length = 1U;
          audio_line[0] = (char)ch;
          audio_discard = 0U;
          continue;
        }
#endif
        line_kind = LINE_KIND_COMMAND;
      }

#if PHASECHORD_AUDIO
      if (line_kind == LINE_KIND_AUDIO) {
        if (audio_discard) {
          continue;
        }
        if (ch >= 32 && ch < 127 && audio_length + 1U < sizeof(audio_line)) {
          audio_line[audio_length++] = (char)ch;
        } else {
          audio_discard = 1U;
        }
        continue;
      }
#endif

      if (discard_line) {
        continue;
      }
      /* 只接受可打印 ASCII：退格删除末尾，其它控制字符使整行作废。 */
      if (ch == '\b' || ch == 127) {
        if (line_length > 0U) {
          --line_length;
        }
      } else if (ch >= 32 && ch < 127) {
        if (line_length + 1U < sizeof(line)) {
          line[line_length++] = (char)ch;
        } else {
          discard_line = 1U;
        }
      } else {
        discard_line = 1U;
      }
    }

    if (resynced) {
      continue;
    }
    if (blocked_for_tx) {
      return;
    }
    if (write_pos != commit_start && !CommitRx(commit_start, write_pos)) {
      HandleRxResync();
    }
  }
}
