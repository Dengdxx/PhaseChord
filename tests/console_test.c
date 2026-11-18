#include "communication/console.h"
#include "usart.h"
#include <assert.h>
#include <string.h>

UART_HandleTypeDef huart1 = {HAL_UART_STATE_READY, HAL_UART_STATE_READY};
static uint8_t *receive_byte;
static unsigned commands;
static unsigned interrupt_after;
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

  /* Error arrives while foreground consumes a command, not before Poll. */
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

  /* A full receive ring must not turn a truncated number into a command. */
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

  for (unsigned i = 0; i < 140; ++i) { feed("a"); }
  feed("\n");
  Console_Poll();
  assert(commands == 3 && strstr(transmitted, "\"ok\":false") != 0);
  return 0;
}
