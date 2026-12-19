/** @file cordic.h
 *  @brief 为轴请求入口测试提供 CORDIC、PendSV 和 NVIC 的主机替身。
 */

#ifndef TEST_REQUEST_CORDIC_H
#define TEST_REQUEST_CORDIC_H

#include "stm32g4xx.h"

extern struct RequestCordic {
  uint32_t WDATA, RDATA;
} request_cordic;
extern struct RequestScb {
  uint32_t ICSR;
} request_scb;

#undef CORDIC
#define CORDIC (&request_cordic)
#define SCB (&request_scb)
#define SCB_ICSR_PENDSVSET_Msk (1u << 28)

static inline void HAL_NVIC_SetPriority(IRQn_Type irq, unsigned priority,
                                        unsigned subpriority) {
  (void)irq;
  (void)priority;
  (void)subpriority;
}

#endif
