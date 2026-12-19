/** @file critical.h
 *  @brief 提供保存和恢复原中断屏蔽状态的板级临界区操作。
 */

#ifndef G431_CRITICAL_H
#define G431_CRITICAL_H

#include <stddef.h>

#include "control_priorities.h"
#include "stm32g4xx.h"

/* 允许 G431_CopyAligned 通过同一种字类型访问不同结构体的对象表示。 */
typedef uint32_t G431_AliasWord __attribute__((__may_alias__));

/* 按 32 位字拷贝。源和目标须各有 size 字节、地址按 4 字节对齐且互不重叠，
   size 须为 4 的倍数。调用方须用控制锁保护拷贝，或在采样序号变化时重试，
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

static inline uint32_t G431_LockFromPriority(uint32_t priority) {
  const uint32_t previous = __get_BASEPRI();
  __set_BASEPRI_MAX(priority << (8U - __NVIC_PRIO_BITS));
  __ISB();
  return previous;
}

/* 板层更新采集管线时同时屏蔽编码器和 ADC，允许优先级 0 的保护中断抢占。 */
static inline uint32_t G431_ControlLock(void) {
  return G431_LockFromPriority(G431_ENCODER_IRQ_PRIORITY);
}

/* 前台访问轴控制器时屏蔽 ADC 与低优先级外环 PendSV，异步编码器仍可按原截止完成当前包。
   板层状态须用其快照或独立保护的接口读取；修改采集管线须使用 G431_ControlLock。
 */
static inline uint32_t G431_AxisLock(void) {
  return G431_LockFromPriority(G431_ADC_IRQ_PRIORITY);
}

/* 前台与通信中断共享状态时仅屏蔽优先级 >= G431_COMM_IRQ_PRIORITY
   的通信中断，不阻塞保护、编码器、快环 ADC 与外环 PendSV。 */
static inline uint32_t G431_CommLock(void) {
  return G431_LockFromPriority(G431_COMM_IRQ_PRIORITY);
}

/* 恢复到本层锁返回的 BASEPRI，嵌套锁须按进入的逆序解除。 */
static inline void G431_ControlUnlock(uint32_t previous)
{
  __set_BASEPRI(previous);
}

#endif
