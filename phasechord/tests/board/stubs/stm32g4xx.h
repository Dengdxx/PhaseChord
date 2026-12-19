/** @file stm32g4xx.h
 *  @brief 将板层使用的设备寄存器映射到主机内存，沿用 STM32G431 的实际位定义。
 */

#ifndef TEST_BOARD_STM32G4XX_H
#define TEST_BOARD_STM32G4XX_H

#include <stdint.h>

/* 跳过 Cortex-M 内联指令，保留芯片寄存器布局和位定义。 */
#define __CORE_CM4_H_GENERIC
#define __CMSIS_GENERIC
#define __IO volatile
#define __I volatile const
#define __O volatile
#include "stm32g431xx.h"

#undef ADC1
#undef ADC2
#undef COMP1
#undef COMP3
#undef DAC1
#undef DAC3
#undef TIM1
#undef TIM2

extern ADC_TypeDef board_adc1, board_adc2;
extern COMP_TypeDef board_comp1, board_comp3;
extern DAC_TypeDef board_dac1, board_dac3;
extern TIM_TypeDef board_tim1, board_tim2;
extern struct BoardDwt {
  uint32_t CTRL, CYCCNT;
} board_dwt;
extern struct BoardCoreDebug {
  uint32_t DEMCR;
} board_debug;

#define ADC1 (&board_adc1)
#define ADC2 (&board_adc2)
#define COMP1 (&board_comp1)
#define COMP3 (&board_comp3)
#define DAC1 (&board_dac1)
#define DAC3 (&board_dac3)
#define TIM1 (&board_tim1)
#define TIM2 (&board_tim2)
#define DWT (&board_dwt)
#define CoreDebug (&board_debug)
#define DWT_CTRL_CYCCNTENA_Msk 1u
#define CoreDebug_DEMCR_TRCENA_Msk (1u << 24)

#define __RAM_FUNC
#define __weak __attribute__((weak))
#define __STATIC_FORCEINLINE static inline
#if PHASECHORD_SNAPSHOT_TEST
/* 在快照的中断屏蔽入口模拟一次抢占，沿用实际板层状态更新路径。 */
#ifdef __cplusplus
extern "C" {
#endif
uint32_t BoardSnapshotPrimask(void);
void BoardSnapshotDisableIrq(void);
void BoardSnapshotRestoreIrq(uint32_t mask);
#ifdef __cplusplus
}
#endif
#define __get_PRIMASK() BoardSnapshotPrimask()
#define __disable_irq() BoardSnapshotDisableIrq()
#define __set_PRIMASK(mask) BoardSnapshotRestoreIrq(mask)
#else
#define __get_PRIMASK() 0u
#define __disable_irq() ((void)0)
#define __set_PRIMASK(mask) ((void)(mask))
#endif
extern uint32_t board_basepri;
#if PHASECHORD_REQUEST_SNAPSHOT_TEST
#ifdef __cplusplus
extern "C" {
#endif
void BoardRequestBeforeLock(void);
#ifdef __cplusplus
}
#endif
#endif
#define __get_BASEPRI() board_basepri
#define __set_BASEPRI(mask) (board_basepri = (mask))
static inline void __set_BASEPRI_MAX(uint32_t mask) {
#if PHASECHORD_REQUEST_SNAPSHOT_TEST
  BoardRequestBeforeLock();
#endif
  if (mask && (!board_basepri || mask < board_basepri)) board_basepri = mask;
}
#define __ISB() ((void)0)
#define __HAL_RCC_DAC1_CLK_ENABLE() ((void)0)
#define __HAL_RCC_DAC3_CLK_ENABLE() ((void)0)

#define CLEAR_BIT(REG, BIT) ((REG) &= ~(BIT))
#define SET_BIT(REG, BIT) ((REG) |= (BIT))
#define MODIFY_REG(REG, CLEAR, SET) ((REG) = ((REG) & ~(CLEAR)) | (SET))

#define TIM_TRGO_OC4REF TIM_CR2_MMS

static inline void HAL_NVIC_EnableIRQ(IRQn_Type irq) { (void)irq; }
static inline void HAL_NVIC_DisableIRQ(IRQn_Type irq) { (void)irq; }
static inline void HAL_NVIC_ClearPendingIRQ(IRQn_Type irq) { (void)irq; }

#endif
