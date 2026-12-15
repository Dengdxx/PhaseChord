/** @file phasechord/tests/stubs/usart.h
 *  @brief USART HAL 桩声明：仅供 console.c 在主机上编译，行为由 console_test.c 提供。
 */

#ifndef TEST_USART_H
#define TEST_USART_H

#include <stdint.h>

typedef struct {
  volatile uint32_t CNDTR;
} DMA_Channel_TypeDef;

typedef struct {
  DMA_Channel_TypeDef* Instance;
} DMA_HandleTypeDef;

typedef struct {
  unsigned RxState;
  unsigned gState;
  DMA_HandleTypeDef* hdmarx;
} UART_HandleTypeDef;

enum { HAL_OK, HAL_ERROR, HAL_UART_STATE_READY, HAL_UART_STATE_BUSY_RX };

extern UART_HandleTypeDef huart1;

#define __HAL_DMA_GET_COUNTER(hdma) ((hdma)->Instance->CNDTR)

unsigned HAL_UART_Receive_DMA(UART_HandleTypeDef*, uint8_t*, uint16_t);
unsigned HAL_UART_Transmit_DMA(UART_HandleTypeDef*, uint8_t*, uint16_t);
uint32_t __get_PRIMASK(void);
void __disable_irq(void);
void __set_PRIMASK(uint32_t);
void HAL_UART_RxHalfCpltCallback(UART_HandleTypeDef*);
void HAL_UART_RxCpltCallback(UART_HandleTypeDef*);
void HAL_UART_TxCpltCallback(UART_HandleTypeDef*);
void HAL_UART_ErrorCallback(UART_HandleTypeDef*);

#endif
