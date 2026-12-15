/** @file console.c
 *  @brief USART1 循环 DMA 接收、音频帧旁路与命令收发。
 */

#include "communication/console.h"

#include <stdbool.h>
#include <string.h>

#include "communication/audio_stream_wire.h"
#include "communication/reply_buffer.h"
#include "communication/stream_wire.h"
#include "usart.h"

/* 容量取定值以保证接收路径有界：256 字节循环 DMA 环、127 字符行长，
 * 104 字节音频旁路行缓冲、1536 字节回复缓冲及 67 字节空闲推流发送缓冲。 */
enum { RX_CAPACITY = 256, LINE_CAPACITY = 128, AUDIO_LINE_CAPACITY = 104 };
enum { PENDING_NONE = 0, PENDING_COMMAND = 1, PENDING_ERROR = 2 };
enum { LINE_KIND_IDLE = 0, LINE_KIND_COMMAND = 1, LINE_KIND_AUDIO = 2 };

static uint8_t rx_dma_buf[RX_CAPACITY];
static uint16_t rx_tail;
static uint32_t rx_tail_half_seq;
static volatile uint32_t rx_dma_half_seq;
static volatile uint32_t rx_errors;
static volatile uint8_t rx_resync; /* 置位表示缓冲内容已不可信，丢到下一行。 */

static char line[LINE_CAPACITY];
static size_t line_length;
static uint8_t discard_line; /* 当前行超长或含非法字符，行尾只回错误。 */
static char audio_line[AUDIO_LINE_CAPACITY];
static size_t audio_length;
static uint8_t audio_discard;
static uint8_t line_kind;

static char* tx_buffer; /* 借用共用前台回复缓冲，tx_busy 期间不可释放或改写。 */
static char stream_tx[STREAM_LINE_SIZE + 1U];
static uint8_t pending_reply; /* 共用缓冲被占或 TX 忙时保留已收齐的行或错误。 */
static volatile uint8_t tx_busy;

static uint16_t DmaRxHead(void) {
  if (!huart1.hdmarx || !huart1.hdmarx->Instance) {
    return 0U;
  }
  const uint32_t remaining = __HAL_DMA_GET_COUNTER(huart1.hdmarx);
  if (remaining == 0U || remaining >= RX_CAPACITY) {
    return 0U;
  }
  return (uint16_t)(RX_CAPACITY - remaining);
}

static void StartRxDma(void) {
  rx_tail = 0U;
  rx_tail_half_seq = 0U;
  rx_dma_half_seq = 0U;
  (void)HAL_UART_Receive_DMA(&huart1, rx_dma_buf, RX_CAPACITY);
}

void Console_Init(void) { StartRxDma(); }

uint32_t Console_RxErrors(void) { return rx_errors; }

void HAL_UART_RxHalfCpltCallback(UART_HandleTypeDef* uart) {
  if (uart == &huart1 && (rx_dma_half_seq & 1U) == 0U) {
    ++rx_dma_half_seq;
  }
}

void HAL_UART_RxCpltCallback(UART_HandleTypeDef* uart) {
  if (uart == &huart1 && (rx_dma_half_seq & 1U) != 0U) {
    ++rx_dma_half_seq;
  }
}

void HAL_UART_TxCpltCallback(UART_HandleTypeDef* uart) {
  if (uart == &huart1) {
    tx_busy = 0U;
  }
}

void HAL_UART_ErrorCallback(UART_HandleTypeDef* uart) {
  if (uart != &huart1) {
    return;
  }
  /* 错误可能已丢字节，标记重同步；HAL 已停止发送时即可释放 DMA 缓冲区。 */
  ++rx_errors;
  rx_resync = 1U;
  if (uart->gState == HAL_UART_STATE_READY) {
    tx_busy = 0U;
  }
  if (uart->RxState == HAL_UART_STATE_READY) {
    StartRxDma();
  }
}

/* 原子采样当前 DMA 写位置和半环序号：若发生跨圈覆盖则返回 -2 触发重同步，
 * 无新字节返回 -1；仅当消费一字节时推进 rx_tail 与 rx_tail_half_seq。 */
static int PeekByte(bool consume) {
  const uint32_t mask = __get_PRIMASK();
  __disable_irq();
  const uint16_t head = DmaRxHead();
  const uint32_t dma_seq = rx_dma_half_seq;
  const uint8_t resync = rx_resync;
  __set_PRIMASK(mask);

  const int32_t seq_diff = (int32_t)(dma_seq - rx_tail_half_seq);
  const bool overrun = seq_diff >= 3 || (seq_diff == 2 && head >= rx_tail);
  if (resync || overrun) {
    const uint32_t resync_mask = __get_PRIMASK();
    __disable_irq();
    const uint16_t sync_head = DmaRxHead();
    rx_dma_half_seq = (uint32_t)(sync_head >= (RX_CAPACITY / 2U) ? 1U : 0U);
    rx_tail = sync_head;
    rx_tail_half_seq = rx_dma_half_seq;
    rx_resync = 0U;
    __set_PRIMASK(resync_mask);
    if (overrun && !resync) {
      ++rx_errors;
    }
    return -2;
  }
  if (head == rx_tail) {
    return -1;
  }
  const int ch = (unsigned char)rx_dma_buf[rx_tail];
  if (consume) {
    const uint16_t prev = rx_tail;
    rx_tail = (uint16_t)((rx_tail + 1U) % RX_CAPACITY);
    if ((prev < (RX_CAPACITY / 2U) && rx_tail >= (RX_CAPACITY / 2U)) ||
        rx_tail < prev) {
      ++rx_tail_half_seq;
    }
  }
  return ch;
}

static bool StartDmaTx(char* buffer, size_t size) {
  tx_busy = 1U;
  if (HAL_UART_Transmit_DMA(&huart1, (uint8_t*)buffer, (uint16_t)size) ==
      HAL_OK) {
    return true;
  }
  tx_busy = 0U;
  ++rx_errors;
  return false;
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
  if (tx_busy) {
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

void Console_Poll(void) {
  /* 若初始化或错误回调未能挂起接收，由前台在 HAL 回到 READY 时补挂。 */
  if (huart1.RxState == HAL_UART_STATE_READY) {
    StartRxDma();
  }
  if (!tx_busy) {
    /* 仅在前台确认 DMA 结束后归还共用缓冲，不在中断内修改归属。 */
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
    /* TX 忙或上一条回复仍等待 ReplyBuffer 时，暂缓启动新普通命令，
     * 但允许 ! 开头的音频数据帧继续从 DMA 环旁路直通。 */
    const int peek = PeekByte(false);
    if (peek == -1) {
      if (!tx_busy && pending_reply == PENDING_NONE) {
        size_t stream_size = Axis_PollStreamFrame(stream_tx, sizeof(stream_tx));
        if (stream_size == 0U) {
          stream_size =
              Axis_PollAudioFeedbackFrame(stream_tx, sizeof(stream_tx));
        }
        if (stream_size > 0U && stream_size < sizeof(stream_tx)) {
          TransmitStream(stream_size);
        }
      }
      return;
    }
    if (peek == -2) {
      /* 缓冲内容已不可信：丢弃当前命令/音频行，命令流到行尾只回一条错误。 */
      if (line_kind == LINE_KIND_AUDIO) {
        audio_length = 0U;
        audio_discard = 1U;
      } else {
        line_length = 0U;
        discard_line = 1U;
        line_kind = LINE_KIND_COMMAND;
      }
      continue;
    }

    if (line_kind == LINE_KIND_IDLE &&
        (tx_busy || pending_reply != PENDING_NONE) &&
        peek != AUDIO_FRAME_PREFIX && peek != '\r' && peek != '\n') {
      return;
    }

    const int ch = PeekByte(true);
    if (ch < 0) {
      continue;
    }

    if (ch == '\r' || ch == '\n') {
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
      if (DispatchPendingReply()) {
        return;
      }
      /* ReplyBuffer 被占用或 TX 忙：先保留在 pending_reply，不覆盖 line。 */
      return;
    }

    if (line_kind == LINE_KIND_IDLE) {
      if (ch == AUDIO_FRAME_PREFIX) {
        line_kind = LINE_KIND_AUDIO;
        audio_length = 1U;
        audio_line[0] = (char)ch;
        audio_discard = 0U;
        continue;
      }
      line_kind = LINE_KIND_COMMAND;
    }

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
}
