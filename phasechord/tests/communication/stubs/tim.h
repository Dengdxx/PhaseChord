/** @file tim.h
 *  @brief 为推流快照测试提供采样中断可抢占的 TIM2 读取入口。
 */

#ifndef TEST_STREAM_TIM_H
#define TEST_STREAM_TIM_H

#include "stm32g4xx.h"

#ifdef __cplusplus
extern "C" {
#endif
TIM_TypeDef* BoardStreamTimer2(void);
#ifdef __cplusplus
}
#endif
#undef TIM2
#define TIM2 BoardStreamTimer2()

#endif
