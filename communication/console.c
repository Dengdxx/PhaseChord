#include "communication/console.h"
#include "usart.h"

#include <string.h>

enum { RX_CAPACITY = 256, LINE_CAPACITY = 128, TX_CAPACITY = 1536 };
static uint8_t rx_byte;
static char rx_buffer[RX_CAPACITY];
static volatile uint16_t rx_head, rx_tail;
static volatile uint32_t rx_errors;
static volatile uint8_t rx_resync;
static char line[LINE_CAPACITY];
static size_t line_length;
static uint8_t discard_line;
static char tx_buffer[TX_CAPACITY];
static volatile uint8_t tx_busy;

void Console_Init(void) {
  (void)HAL_UART_Receive_IT(&huart1, &rx_byte, 1);
}

uint32_t Console_RxErrors(void) { return rx_errors; }

void HAL_UART_RxCpltCallback(UART_HandleTypeDef *uart) {
  if (uart != &huart1) { return; }
  const uint16_t next = (uint16_t)((rx_head + 1U) % RX_CAPACITY);
  if (next == rx_tail) {
    ++rx_errors;
    rx_resync = 1;
  } else {
    rx_buffer[rx_head] = (char)rx_byte;
    rx_head = next;
  }
  (void)HAL_UART_Receive_IT(&huart1, &rx_byte, 1);
}

void HAL_UART_TxCpltCallback(UART_HandleTypeDef *uart) {
  if (uart == &huart1) { tx_busy = 0; }
}

void HAL_UART_ErrorCallback(UART_HandleTypeDef *uart) {
  if (uart != &huart1) { return; }
  ++rx_errors;
  rx_resync = 1;
  if (uart->gState == HAL_UART_STATE_READY) { tx_busy = 0; }
  /* HAL aborts reception on overrun; restart only after it becomes ready. */
  if (uart->RxState == HAL_UART_STATE_READY) {
    (void)HAL_UART_Receive_IT(uart, &rx_byte, 1);
  }
}

/* Consume the byte and its receive-error state together. An IRQ may otherwise
 * report a dropped character while Poll is assembling a command. */
static int ReadByte(void) {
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

void Console_Poll(void) {
  if (huart1.RxState == HAL_UART_STATE_READY) {
    (void)HAL_UART_Receive_IT(&huart1, &rx_byte, 1);
  }
  if (tx_busy) { return; }
  for (;;) {
    const int ch = ReadByte();
    if (ch == -1) { return; }
    if (ch == -2) {
      line_length = 0;
      discard_line = 1;
      continue;
    }
    if (ch == '\r' || ch == '\n') {
      if (discard_line) {
        discard_line = 0;
        line_length = 0;
        static const char error[] = "{\"ok\":false,\"error\":\"receive error or long line; retry\"}\n";
        memcpy(tx_buffer, error, sizeof(error));
      } else if (line_length) {
        line[line_length] = '\0';
        Axis_Command(line, tx_buffer, sizeof(tx_buffer));
        line_length = 0;
      } else { continue; }
      tx_busy = 1;
      if (HAL_UART_Transmit_DMA(&huart1, (uint8_t *)tx_buffer,
                               (uint16_t)strlen(tx_buffer)) != HAL_OK) {
        tx_busy = 0;
        ++rx_errors;
      }
      return;
    }
    if (discard_line) { continue; }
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
