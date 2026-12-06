/** @file spi.h
 *  @brief 将编码器驱动使用的 SPI、DMA、TIM7 与片选映射到主机寄存器替身。
 */

#ifndef TEST_BOARD_SPI_H
#define TEST_BOARD_SPI_H

#include "stm32g4xx.h"

#undef SPI1
#undef TIM7
#undef DMA1
#undef DMA1_Channel1
#undef DMA1_Channel2
#undef DMAMUX1_Channel0
#undef DMAMUX1_Channel1

extern SPI_TypeDef board_spi1;
extern TIM_TypeDef board_tim7;
extern DMA_TypeDef board_dma1;
extern DMA_Channel_TypeDef board_dma_rx, board_dma_tx;
extern DMAMUX_Channel_TypeDef board_mux_rx, board_mux_tx;
extern GPIO_TypeDef board_encoder_cs;
extern unsigned board_irq_priorities[];
extern IRQn_Type board_pending_irq;

#define SPI1 (&board_spi1)
#define TIM7 (&board_tim7)
#define DMA1 (&board_dma1)
#define DMA1_Channel1 (&board_dma_rx)
#define DMA1_Channel2 (&board_dma_tx)
#define DMAMUX1_Channel0 (&board_mux_rx)
#define DMAMUX1_Channel1 (&board_mux_tx)
#define ENCODER_CS_GPIO_Port (&board_encoder_cs)
#define ENCODER_CS_Pin (1u << 4)

#define SPI_BAUDRATEPRESCALER_32 SPI_CR1_BR_2
#define DMA_REQUEST_SPI1_RX 10u
#define DMA_REQUEST_TIM7_UP 9u
#define GPIO_MODE_OUTPUT_PP 0u
#define GPIO_NOPULL 0u
#define GPIO_SPEED_FREQ_LOW 0u
#define GPIO_PIN_SET 1u
#define __DMB() ((void)0)
#define __HAL_RCC_TIM7_CLK_ENABLE() ((void)0)
#define __HAL_RCC_SPI1_FORCE_RESET() (board_spi1.SR = 0)
#define __HAL_RCC_SPI1_RELEASE_RESET() ((void)0)

typedef struct {
  unsigned Pin, Mode, Pull, Speed;
} GPIO_InitTypeDef;
typedef struct {
  struct {
    unsigned BaudRatePrescaler;
  } Init;
} SPI_HandleTypeDef;
extern SPI_HandleTypeDef hspi1;

static inline void HAL_GPIO_Init(GPIO_TypeDef* gpio, GPIO_InitTypeDef* init) {
  (void)gpio;
  (void)init;
}

static inline void HAL_GPIO_WritePin(GPIO_TypeDef* gpio, uint32_t pin,
                                     unsigned state) {
  gpio->BSRR = state ? pin : pin << 16;
}

static inline void HAL_NVIC_SetPriority(IRQn_Type irq, unsigned priority,
                                        unsigned subpriority) {
  (void)subpriority;
  board_irq_priorities[irq] = priority;
}

static inline void HAL_NVIC_SetPendingIRQ(IRQn_Type irq) {
  board_pending_irq = irq;
}

#endif
