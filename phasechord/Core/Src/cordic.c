/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file    cordic.c
  * @brief   This file provides code for the configuration
  *          of the CORDIC instances.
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
/* Includes ------------------------------------------------------------------*/
#include "cordic.h"

/* USER CODE BEGIN 0 */
#ifndef PHASECHORD_CORDIC_PRECISION_CYCLES
#define PHASECHORD_CORDIC_PRECISION_CYCLES 6
#endif
#if PHASECHORD_CORDIC_PRECISION_CYCLES != 5 && PHASECHORD_CORDIC_PRECISION_CYCLES != 6
#error PHASECHORD_CORDIC_PRECISION_CYCLES must be 5 or 6
#endif

/* USER CODE END 0 */

CORDIC_HandleTypeDef hcordic;

/* CORDIC init function */
void MX_CORDIC_Init(void)
{

  /* USER CODE BEGIN CORDIC_Init 0 */

  /* USER CODE END CORDIC_Init 0 */

  /* USER CODE BEGIN CORDIC_Init 1 */

  /* USER CODE END CORDIC_Init 1 */
  hcordic.Instance = CORDIC;
  if (HAL_CORDIC_Init(&hcordic) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN CORDIC_Init 2 */
  CORDIC_ConfigTypeDef config = {0};
  config.Function = CORDIC_FUNCTION_COSINE;
#if PHASECHORD_CORDIC_PRECISION_CYCLES == 5
  config.Precision = CORDIC_PRECISION_5CYCLES;
#else
  config.Precision = CORDIC_PRECISION_6CYCLES;
#endif
  config.Scale = CORDIC_SCALE_0;
  config.NbWrite = CORDIC_NBWRITE_1;
  config.NbRead = CORDIC_NBREAD_2;
  config.InSize = CORDIC_INSIZE_32BITS;
  config.OutSize = CORDIC_OUTSIZE_32BITS;
  /* HardwareSinCos 以 Q1.31 写入 θ/π（θ ∈ [−π, π)），依次读取余弦、正弦。 */
  if (HAL_CORDIC_Configure(&hcordic, &config) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE END CORDIC_Init 2 */

}

void HAL_CORDIC_MspInit(CORDIC_HandleTypeDef* cordicHandle)
{

  if(cordicHandle->Instance==CORDIC)
  {
  /* USER CODE BEGIN CORDIC_MspInit 0 */

  /* USER CODE END CORDIC_MspInit 0 */
    /* CORDIC clock enable */
    __HAL_RCC_CORDIC_CLK_ENABLE();
  /* USER CODE BEGIN CORDIC_MspInit 1 */

  /* USER CODE END CORDIC_MspInit 1 */
  }
}

void HAL_CORDIC_MspDeInit(CORDIC_HandleTypeDef* cordicHandle)
{

  if(cordicHandle->Instance==CORDIC)
  {
  /* USER CODE BEGIN CORDIC_MspDeInit 0 */

  /* USER CODE END CORDIC_MspDeInit 0 */
    /* Peripheral clock disable */
    __HAL_RCC_CORDIC_CLK_DISABLE();
  /* USER CODE BEGIN CORDIC_MspDeInit 1 */

  /* USER CODE END CORDIC_MspDeInit 1 */
  }
}

/* USER CODE BEGIN 1 */

/* USER CODE END 1 */

