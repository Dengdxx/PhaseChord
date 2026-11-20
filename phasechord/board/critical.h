/** @file critical.h
 *  @brief 提供保存和恢复原中断屏蔽状态的板级临界区操作。
 */

#ifndef G431_CRITICAL_H
#define G431_CRITICAL_H

#include <stddef.h>

#include "stm32g4xx.h"

/* 允许 G431_CopyAligned 通过同一种字类型访问不同结构体的对象表示。 */
typedef uint32_t G431_AliasWord __attribute__((__may_alias__));

/* 按 32 位字拷贝。源和目标须各有 size 字节、地址按 4 字节对齐且互不重叠，
   size 须为 4 的倍数。调用方用 G431_ControlLock 防止控制 ISR 在拷贝时改写数据，
   并单独处理优先级 0 中断可能改写的字段。volatile 保留固定的逐字访问宽度。 */
__STATIC_FORCEINLINE void G431_CopyAligned(void *destination, const void *source, size_t size)
{
  volatile G431_AliasWord *dst = (volatile G431_AliasWord *)destination;
  const volatile G431_AliasWord *src = (const volatile G431_AliasWord *)source;
  for (size_t i = 0; i < size / sizeof(*dst); ++i)
  {
    dst[i] = src[i];
  }
}

/* 屏蔽优先级数值 ≥1 的中断（控制 ISR、ADC/SPI、通信），保留优先级 0 的 TIM2
   截止检查与 TIM1 更新/break 处理器。返回进入前的 BASEPRI，供
   G431_ControlUnlock 恢复；必须与 Unlock 按嵌套顺序成对调用。 */
static inline uint32_t G431_ControlLock(void)
{
  const uint32_t previous = __get_BASEPRI();
  __set_BASEPRI_MAX(1U << (8U - __NVIC_PRIO_BITS));
  __ISB();
  return previous;
}

/* 恢复到 Lock 返回的屏蔽值。 */
static inline void G431_ControlUnlock(uint32_t previous)
{
  __set_BASEPRI(previous);
}

#endif
