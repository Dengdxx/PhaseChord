/** @file console_test.c
 *  @brief USART1 接收、命令回复和录波发送测试。
 */

/* 控制台测试：覆盖 USART 行组装、接收错误重同步、环形缓冲溢出和超长行丢弃。 */
#include "communication/console.h"
#include "usart.h"
#include <assert.h>
#include <string.h>

/* HAL 桩把接收字节交给 RxCplt 回调，并记录最近发送内容和执行过的命令。 */
UART_HandleTypeDef huart1 = {HAL_UART_STATE_READY, HAL_UART_STATE_READY};
static uint8_t *receive_byte;
static unsigned commands;
static unsigned interrupt_after;
static unsigned trace_pending;
static uint32_t primask;
static char executed[80];
static char transmitted[768];

unsigned HAL_UART_Receive_IT(UART_HandleTypeDef *uart, uint8_t *data, uint16_t n) {
  assert(n == 1);
  receive_byte = data;
  uart->RxState = HAL_UART_STATE_BUSY_RX;
  return HAL_OK;
}
unsigned HAL_UART_Transmit_DMA(UART_HandleTypeDef *uart, uint8_t *data, uint16_t n) {
  (void)uart;
  assert(n < sizeof(transmitted));
  memcpy(transmitted, data, n);
  transmitted[n] = 0;
  return HAL_OK;
}
uint32_t __get_PRIMASK(void) { return primask; }
void __disable_irq(void) { primask = 1; }
/* 恢复中断时按计数注入一次接收错误，模拟前台处理命令期间的异步 UART 事件。 */
void __set_PRIMASK(uint32_t value) {
  primask = value;
  if (!value && interrupt_after && --interrupt_after == 0) {
    HAL_UART_ErrorCallback(&huart1);
  }
}
void Axis_Command(const char *line, char *reply, size_t capacity) {
  assert(strlen(line) < sizeof(executed) && capacity > 4);
  memcpy(executed, line, strlen(line) + 1U);
  memcpy(reply, "OK\r\n", sizeof("OK\r\n"));
  ++commands;
}
size_t Axis_TraceStreamFrame(char *frame, size_t capacity) {
  const char sample[] = "@sample\n";
  if (!trace_pending) { return 0; }
  assert(capacity >= sizeof(sample) - 1U);
  --trace_pending;
  memcpy(frame, sample, sizeof(sample) - 1U);
  return sizeof(sample) - 1U;
}
static void feed(const char *text) {
  while (*text) {
    *receive_byte = (uint8_t)*text++;
    huart1.RxState = HAL_UART_STATE_READY;
    HAL_UART_RxCpltCallback(&huart1);
  }
}
static void complete_tx(void) { HAL_UART_TxCpltCallback(&huart1); }

int main(void) {
  Console_Init();
  feed("status\r\n");
  Console_Poll();
  assert(commands == 1 && strcmp(executed, "status") == 0);
  complete_tx();
  Console_Poll();

  /* 错误在前台消费命令期间到达，而不是在 Poll 之前。 */
  feed("gain a 0.0081\n");
  interrupt_after = 4;
  Console_Poll();
  assert(commands == 1 && Console_RxErrors() == 1);
  feed("\n");
  Console_Poll();
  assert(commands == 1 && strstr(transmitted, "\"ok\":false") != 0);
  complete_tx();
  feed("status\n");
  Console_Poll();
  assert(commands == 2 && strcmp(executed, "status") == 0);
  complete_tx();

  /* 接收环溢出后，截断的命令不得被当作有效命令行执行。 */
  for (unsigned i = 0; i < 300; ++i) { feed("x"); }
  feed("zero\n");
  Console_Poll();
  assert(commands == 2);
  feed("\n");
  Console_Poll();
  complete_tx();
  feed("stop\n");
  Console_Poll();
  assert(commands == 3 && strcmp(executed, "stop") == 0);
  complete_tx();

  /* 超过 LINE_CAPACITY 的行整行丢弃并回一条错误。 */
  for (unsigned i = 0; i < 140; ++i) { feed("a"); }
  feed("\n");
  Console_Poll();
  assert(commands == 3 && strstr(transmitted, "\"ok\":false") != 0);
  complete_tx();

  /* 空闲时插发录波；命令积压时先发回复，帧未结束前不得覆盖 DMA 缓冲。 */
  trace_pending = 1;
  feed("status\n");
  Console_Poll();
  assert(commands == 4 && trace_pending == 1 && strcmp(transmitted, "OK\r\n") == 0);
  Console_Poll();
  assert(commands == 4 && trace_pending == 1 && strcmp(transmitted, "OK\r\n") == 0);
  complete_tx();
  Console_Poll();
  assert(trace_pending == 0 && strcmp(transmitted, "@sample\n") == 0);
  feed("status\n");
  Console_Poll();
  assert(commands == 4 && strcmp(transmitted, "@sample\n") == 0);
  complete_tx();
  Console_Poll();
  assert(commands == 5 && strcmp(transmitted, "OK\r\n") == 0);
  return 0;
}
