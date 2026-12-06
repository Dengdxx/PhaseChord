/** @file adc.h
 *  @brief 为主机板层测试提供 ADC 启动和校准接口。
 */

#ifndef TEST_BOARD_ADC_H
#define TEST_BOARD_ADC_H

#include "stm32g4xx.h"

/* break 配置会轮询 TIM2；仅在配置时由夹具推进时钟。 */
TIM_TypeDef* BoardAdcTimer2(void);
#undef TIM2
#define TIM2 BoardAdcTimer2()

typedef ADC_TypeDef ADC_HandleTypeDef;
#define hadc1 board_adc1
#define hadc2 board_adc2
#define ADC_SINGLE_ENDED 0u
#define HAL_OK 0u

static inline unsigned HAL_ADCEx_Calibration_Start(ADC_HandleTypeDef* adc,
                                                   unsigned mode) {
  (void)adc;
  (void)mode;
  return HAL_OK;
}

static inline unsigned HAL_ADCEx_InjectedStart(ADC_HandleTypeDef* adc) {
  (void)adc;
  return HAL_OK;
}

static inline unsigned HAL_ADCEx_InjectedStart_IT(ADC_HandleTypeDef* adc) {
  (void)adc;
  return HAL_OK;
}

static inline void LL_ADC_REG_StartConversion(ADC_TypeDef* adc) {
  SET_BIT(adc->CR, ADC_CR_ADSTART);
}

#endif
