/** @file phasechord/tests/stubs/stm32g4xx.h
 *  @brief 将 USART1/DMA1/DMAMUX1 寄存器映射至主机内存，仅供 console_test 使用。
 */

#ifndef TEST_COMM_STM32G4XX_H
#define TEST_COMM_STM32G4XX_H

#include <stdbool.h>
#include <stdint.h>

/* 跳过 Cortex-M 内联汇编指令，保留 STM32G431 真实寄存器布局与位定义。 */
#define __CORE_CM4_H_GENERIC
#define __CMSIS_GENERIC
#define __IO volatile
#define __I volatile const
#define __O volatile
#include "stm32g431xx.h"

#undef USART1
#undef DMA1
#undef DMA1_Channel4
#undef DMA1_Channel5
#undef DMAMUX1_Channel3
#undef DMAMUX1_Channel4

extern USART_TypeDef console_usart1;
extern DMA_TypeDef console_dma1;
extern DMA_Channel_TypeDef console_dma_rx, console_dma_tx;
extern DMAMUX_Channel_TypeDef console_mux_rx, console_mux_tx;

#define USART1 (&console_usart1)
#define DMA1 (&console_dma1)
#define DMA1_Channel4 (&console_dma_rx)
#define DMA1_Channel5 (&console_dma_tx)
#define DMAMUX1_Channel3 (&console_mux_rx)
#define DMAMUX1_Channel4 (&console_mux_tx)

#define DMA_REQUEST_USART1_RX 24U
#define DMA_REQUEST_USART1_TX 25U

#define CLEAR_BIT(REG, BIT) ((REG) &= ~(BIT))
#define SET_BIT(REG, BIT) ((REG) |= (BIT))
#define MODIFY_REG(REG, CLEAR, SET) ((REG) = ((REG) & ~(CLEAR)) | (SET))

#define __DMB() ((void)0)
#define __ISB() ((void)0)
#define __STATIC_FORCEINLINE static inline

extern uint32_t console_basepri;
extern uint32_t console_max_basepri_prio;
void ConsoleTest_SetBasepri(uint32_t mask);
void ConsoleTest_SetBasepriMax(uint32_t mask);

static inline uint32_t __get_BASEPRI(void) { return console_basepri; }
static inline void __set_BASEPRI(uint32_t mask) {
  ConsoleTest_SetBasepri(mask);
}
static inline void __set_BASEPRI_MAX(uint32_t mask) {
  ConsoleTest_SetBasepriMax(mask);
}

void HAL_NVIC_SetPriority(IRQn_Type irq, uint32_t priority,
                          uint32_t subpriority);
void HAL_NVIC_EnableIRQ(IRQn_Type irq);
void HAL_NVIC_DisableIRQ(IRQn_Type irq);
void HAL_NVIC_ClearPendingIRQ(IRQn_Type irq);

#endif
