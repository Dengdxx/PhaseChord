/** @file console.c
 *  @brief USART1 命令收发。
 */

#include "communication/console.h"

#include <stdbool.h>
#include <string.h>

#include "communication/reply_buffer.h"
#include "communication/stream_wire.h"
#include "usart.h"

/* 容量取定值以保证接收路径有界：256 字节接收环、127 字符行长，回复共用 1536
 * 字节缓冲；缓冲区都在静态区，不占用中断栈。 */
enum { RX_CAPACITY = 256, LINE_CAPACITY = 128 };
enum { PENDING_NONE = 0, PENDING_COMMAND = 1, PENDING_ERROR = 2 };
static uint8_t rx_byte;
static char rx_buffer[RX_CAPACITY];
static volatile uint16_t rx_head, rx_tail; /* 中断只写 head，前台只写 tail。 */
static volatile uint32_t rx_errors;
static volatile uint8_t rx_resync;        /* 置位表示缓冲内容已不可信，丢到下一行。 */
static char line[LINE_CAPACITY];
static size_t line_length;
static uint8_t discard_line;              /* 当前行超长或含非法字符，行尾只回错误。 */
static char* tx_buffer; /* 借用共用前台回复缓冲，tx_busy 期间不可释放或改写。 */
static char stream_tx[STREAM_LINE_SIZE +
                      1U]; /* 串口推流专用静态发送缓冲，不占用 ReplyBuffer。 */
static uint8_t pending_reply; /* 共用缓冲被占时保留已收齐的行或错误提示。 */
static volatile uint8_t tx_busy;

void Console_Init(void) {
  (void)HAL_UART_Receive_IT(&huart1, &rx_byte, 1);
}

uint32_t Console_RxErrors(void) { return rx_errors; }

void HAL_UART_RxCpltCallback(UART_HandleTypeDef *uart) {
  if (uart != &huart1) { return; }
  const uint16_t next = (uint16_t)((rx_head + 1U) % RX_CAPACITY);
  if (next == rx_tail) {
    /* 环满时丢弃本字节并标记重同步：已缓存的内容可能是半条命令，不能继续执行。 */
    ++rx_errors;
    rx_resync = 1;
  } else {
    rx_buffer[rx_head] = (char)rx_byte;
    rx_head = next;
  }
  /* 每次完成回调都重新申请一个字节，否则这次单字节接收结束后就没有新的回调。 */
  (void)HAL_UART_Receive_IT(&huart1, &rx_byte, 1);
}

void HAL_UART_TxCpltCallback(UART_HandleTypeDef *uart) {
  if (uart == &huart1) { tx_busy = 0; }
}

void HAL_UART_ErrorCallback(UART_HandleTypeDef *uart) {
  if (uart != &huart1) { return; }
  /* 错误可能已丢字节，标记重同步；HAL 已停止发送时即可释放 DMA 缓冲区。 */
  ++rx_errors;
  rx_resync = 1;
  if (uart->gState == HAL_UART_STATE_READY) { tx_busy = 0; }
  /* HAL 在过载等错误后会中止接收；只有回到 READY 才能重新挂起接收。 */
  if (uart->RxState == HAL_UART_STATE_READY) {
    (void)HAL_UART_Receive_IT(uart, &rx_byte, 1);
  }
}

/* 在同一临界区里取字节并读取重同步状态。否则中断可能在两者之间报告丢字符，
 * 让 Poll 继续用已不完整的缓冲拼命令。无字节返回 -1，需重同步返回 -2。 */
static int ReadByte(void) {
  /* 空轮询可延至下一次 Poll；真正消费字节时仍在锁内复核重同步状态。 */
  if (!rx_resync && rx_tail == rx_head) {
    return -1;
  }
  /* 保存并恢复原 PRIMASK，不假设调用上下文一定开着中断。 */
  const uint32_t mask = __get_PRIMASK();
  __disable_irq();
  int result = -1;
  if (rx_resync) {
    rx_tail = rx_head;
    rx_resync = 0;
    result = -2;
  } else if (rx_tail != rx_head) {
    result = (unsigned char)rx_buffer[rx_tail];
    rx_tail = (uint16_t)((rx_tail + 1U) % RX_CAPACITY);
  }
  __set_PRIMASK(mask);
  return result;
}

static bool StartDmaTx(char* buffer, size_t size) {
  tx_busy = 1;
  if (HAL_UART_Transmit_DMA(&huart1, (uint8_t*)buffer, (uint16_t)size) ==
      HAL_OK) {
    return true;
  }
  tx_busy = 0;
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
    (void)HAL_UART_Receive_IT(&huart1, &rx_byte, 1);
  }
  /* 上一条回复尚未发完时不改写 tx_buffer，也不消费新行。 */
  if (tx_busy) { return; }
  /* 仅在前台确认 DMA 结束后归还共用缓冲，不在中断内修改归属。 */
  if (tx_buffer) {
    ReplyBuffer_Release(REPLY_OWNER_CONSOLE);
    tx_buffer = NULL;
  }
  if (pending_reply != PENDING_NONE) {
    (void)DispatchPendingReply();
    return;
  }
  for (;;) {
    const int ch = ReadByte();
    if (ch == -1) {
      const size_t stream_size =
          Axis_PollStreamFrame(stream_tx, sizeof(stream_tx));
      if (stream_size > 0U && stream_size < sizeof(stream_tx)) {
        TransmitStream(stream_size);
      }
      return;
    }
    if (ch == -2) {
      /* 缓冲内容已不可信：丢弃当前行，到行尾只回一条错误。 */
      line_length = 0;
      discard_line = 1;
      continue;
    }
    if (ch == '\r' || ch == '\n') {
      /* 空行忽略；超长或被中断打断的行不执行，统一回一条错误 JSON。 */
      if (discard_line) {
        discard_line = 0;
        line_length = 0;
        pending_reply = PENDING_ERROR;
      } else if (line_length) {
        line[line_length] = '\0';
        line_length = 0;
        pending_reply = PENDING_COMMAND;
      } else {
        continue;
      }
      (void)DispatchPendingReply();
      return;
    }
    if (discard_line) { continue; }
    /* 只接受可打印 ASCII：退格删除末尾，其它控制字符使整行作废。 */
    if (ch == '\b' || ch == 127) {
      if (line_length) { --line_length; }
    } else if (ch >= 32 && ch < 127) {
      if (line_length + 1U < sizeof(line)) { line[line_length++] = (char)ch; }
      else { discard_line = 1; }
    } else {
      discard_line = 1;
    }
  }
}
