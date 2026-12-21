/** @file stm32g4xx_hal.h
 *  @brief 供 config_flash_test 使用的最小 STM32G4 Flash/TIM1/RCC/NVIC 桩头。
 */

#ifndef PHASECHORD_CONFIG_FLASH_TEST_HAL_H
#define PHASECHORD_CONFIG_FLASH_TEST_HAL_H

#include <stdbool.h>
#include <stdint.h>

#ifdef _MSC_VER
#define __attribute__(x)
#endif
#define __RAM_FUNC

typedef enum {
  HAL_OK = 0,
  HAL_ERROR = 1,
} HAL_StatusTypeDef;

typedef enum {
  ADC1_2_IRQn = 18,
} IRQn_Type;

typedef struct {
  volatile uint32_t ACR;
  volatile uint32_t ECCR;
} FLASH_TypeDef;

typedef struct {
  volatile uint32_t CR1;
  volatile uint32_t BDTR;
} TIM_TypeDef;

typedef struct {
  volatile uint32_t CIFR;
} RCC_TypeDef;

typedef struct {
  uint32_t TypeErase;
  uint32_t Banks;
  uint32_t Page;
  uint32_t NbPages;
} FLASH_EraseInitTypeDef;

#define FLASH_BASE 0x08000000U
#define FLASH_PAGE_SIZE 2048U
#define FLASH_BANK_1 1U
#define FLASH_TYPEERASE_PAGES 0U
#define FLASH_TYPEPROGRAM_DOUBLEWORD 0U

#define FLASH_ACR_DCEN (1U << 10)
#define FLASH_ECCR_ECCC (1U << 30)
#define FLASH_ECCR_ECCD (1U << 31)
#define FLASH_ECCR_ECCIE (1U << 24)
#define FLASH_FLAG_SR_ERRORS 0x000001F8U
#define RCC_CIFR_CSSF (1U << 8)
#define TIM_CR1_CEN (1U << 0)
#define TIM_BDTR_MOE (1U << 15)

extern FLASH_TypeDef stub_flash;
extern TIM_TypeDef stub_tim1;
extern RCC_TypeDef stub_rcc;

#define FLASH (&stub_flash)
#define TIM1 (&stub_tim1)
#define RCC (&stub_rcc)

uint32_t __get_PRIMASK(void);
void __set_PRIMASK(uint32_t mask);
void __disable_irq(void);
void __DSB(void);
void __ISB(void);

void __HAL_FLASH_DATA_CACHE_DISABLE(void);
void __HAL_FLASH_DATA_CACHE_RESET(void);
void __HAL_FLASH_DATA_CACHE_ENABLE(void);
void __HAL_FLASH_CLEAR_FLAG(uint32_t flags);

uint32_t NVIC_GetEnableIRQ(IRQn_Type irq);
HAL_StatusTypeDef HAL_FLASH_Unlock(void);
HAL_StatusTypeDef HAL_FLASH_Lock(void);
HAL_StatusTypeDef HAL_FLASHEx_Erase(FLASH_EraseInitTypeDef* erase,
                                    uint32_t* page_error);
HAL_StatusTypeDef HAL_FLASH_Program(uint32_t type_program, uint32_t address,
                                    uint64_t data);

#endif
