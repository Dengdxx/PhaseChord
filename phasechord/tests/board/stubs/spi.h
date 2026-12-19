/** @file spi.h
 *  @brief 将编码器驱动使用的 SPI、DMA1/DMA2、DMAMUX1、TIM3
 * 与片选映射到主机寄存器替身。
 */

#ifndef TEST_BOARD_SPI_H
#define TEST_BOARD_SPI_H

#include "stm32g4xx.h"

#undef SPI1
#undef TIM3
#undef DMA1
#undef DMA2
#undef DMA1_Channel1
#undef DMA1_Channel2
#undef DMA2_Channel1
#undef DMA2_Channel2
#undef DMA2_Channel3
#undef DMA2_Channel4
#undef DMA2_Channel5
#undef DMAMUX1_Channel0
#undef DMAMUX1_Channel6
#undef DMAMUX1_Channel7
#undef DMAMUX1_Channel8
#undef DMAMUX1_Channel9
#undef DMAMUX1_Channel10

extern SPI_TypeDef board_spi1;
extern TIM_TypeDef board_tim3;
extern DMA_TypeDef board_dma1, board_dma2;
extern DMA_Channel_TypeDef board_dma_rx, board_dma_tx;
extern DMA_Channel_TypeDef board_dma2_ch[5];
extern DMAMUX_Channel_TypeDef board_mux_rx, board_mux_chain[5];
extern GPIO_TypeDef board_encoder_cs;
extern unsigned board_irq_priorities[];
extern IRQn_Type board_pending_irq;

#define SPI1 (&board_spi1)
#define TIM3 (&board_tim3)
#define DMA1 (&board_dma1)
#define DMA2 (&board_dma2)
#define DMA1_Channel1 (&board_dma_rx)
#define DMA1_Channel2 (&board_dma_tx)
#define DMA2_Channel1 (&board_dma2_ch[0])
#define DMA2_Channel2 (&board_dma2_ch[1])
#define DMA2_Channel3 (&board_dma2_ch[2])
#define DMA2_Channel4 (&board_dma2_ch[3])
#define DMA2_Channel5 (&board_dma2_ch[4])
#define DMAMUX1_Channel0 (&board_mux_rx)
#define DMAMUX1_Channel6 (&board_mux_chain[0])
#define DMAMUX1_Channel7 (&board_mux_chain[1])
#define DMAMUX1_Channel8 (&board_mux_chain[2])
#define DMAMUX1_Channel9 (&board_mux_chain[3])
#define DMAMUX1_Channel10 (&board_mux_chain[4])
#define ENCODER_CS_GPIO_Port (&board_encoder_cs)
#define ENCODER_CS_Pin (1u << 4)

#define SPI_BAUDRATEPRESCALER_16 (SPI_CR1_BR_1 | SPI_CR1_BR_0)
#define SPI_BAUDRATEPRESCALER_32 SPI_CR1_BR_2
#define DMA_REQUEST_SPI1_RX 10u
#define DMA_REQUEST_TIM3_CH1 61u
#define DMA_REQUEST_TIM3_CH2 62u
#define DMA_REQUEST_TIM3_CH3 63u
#define DMA_REQUEST_TIM3_CH4 64u
#define DMA_REQUEST_TIM3_UP 65u
#define GPIO_MODE_OUTPUT_PP 0u
#define GPIO_NOPULL 0u
#define GPIO_SPEED_FREQ_LOW 0u
#define GPIO_SPEED_FREQ_HIGH 2u
#define GPIO_PIN_SET 1u
#define __DMB() ((void)0)
#define __HAL_RCC_TIM3_CLK_ENABLE() ((void)0)
#define __HAL_RCC_DMA2_CLK_ENABLE() ((void)0)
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
  for (unsigned pin = 0; pin < 16; ++pin) {
    if (init->Pin & (1u << pin)) {
      const unsigned shift = 2u * pin;
      gpio->OSPEEDR = (gpio->OSPEEDR & ~(3u << shift)) | (init->Speed << shift);
    }
  }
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
