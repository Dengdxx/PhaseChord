/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.h
  * @brief          : Header for main.c file.
  *                   This file contains the common defines of the application.
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */

/* Define to prevent recursive inclusion -------------------------------------*/
#ifndef __MAIN_H
#define __MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include "stm32g4xx_hal.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */

/* USER CODE END Includes */

/* Exported types ------------------------------------------------------------*/
/* USER CODE BEGIN ET */

/* USER CODE END ET */

/* Exported constants --------------------------------------------------------*/
/* USER CODE BEGIN EC */

/* USER CODE END EC */

/* Exported macro ------------------------------------------------------------*/
/* USER CODE BEGIN EM */

/* USER CODE END EM */

/* Exported functions prototypes ---------------------------------------------*/
void Error_Handler(void);

/* USER CODE BEGIN EFP */

/* USER CODE END EFP */

/* Private defines -----------------------------------------------------------*/
#define CURRENT_B_Pin GPIO_PIN_0
#define CURRENT_B_GPIO_Port GPIOA
#define CURRENT_A_Pin GPIO_PIN_1
#define CURRENT_A_GPIO_Port GPIOA
#define CURRENT_C_Pin GPIO_PIN_2
#define CURRENT_C_GPIO_Port GPIOA
#define ADC_IBUS_RESERVED_Pin GPIO_PIN_3
#define ADC_IBUS_RESERVED_GPIO_Port GPIOA
#define WS2812_DATA_Pin GPIO_PIN_4
#define WS2812_DATA_GPIO_Port GPIOA
#define ENCODER_CS_Pin GPIO_PIN_4
#define ENCODER_CS_GPIO_Port GPIOC
#define BUTTON1_Pin GPIO_PIN_12
#define BUTTON1_GPIO_Port GPIOB
#define MOTOR_LIN3_Pin GPIO_PIN_13
#define MOTOR_LIN3_GPIO_Port GPIOB
#define MOTOR_LIN2_Pin GPIO_PIN_14
#define MOTOR_LIN2_GPIO_Port GPIOB
#define MOTOR_LIN1_Pin GPIO_PIN_15
#define MOTOR_LIN1_GPIO_Port GPIOB
#define MOTOR_HIN3_Pin GPIO_PIN_8
#define MOTOR_HIN3_GPIO_Port GPIOA
#define MOTOR_HIN2_Pin GPIO_PIN_9
#define MOTOR_HIN2_GPIO_Port GPIOA
#define MOTOR_HIN1_Pin GPIO_PIN_10
#define MOTOR_HIN1_GPIO_Port GPIOA

/* USER CODE BEGIN Private defines */

/* USER CODE END Private defines */

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */
