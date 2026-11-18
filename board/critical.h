#ifndef G431_CRITICAL_H
#define G431_CRITICAL_H

#include <stddef.h>

#include "stm32g4xx.h"

typedef uint32_t G431_AliasWord __attribute__((__may_alias__));

/* Both objects and size are word-aligned. Volatile word accesses keep this
   copy from lowering to the toolchain's bytewise memcpy inside the lock. */
__STATIC_FORCEINLINE void G431_CopyAligned(void *destination, const void *source, size_t size)
{
  volatile G431_AliasWord *dst = (volatile G431_AliasWord *)destination;
  const volatile G431_AliasWord *src = (const volatile G431_AliasWord *)source;
  for (size_t i = 0; i < size / sizeof(*dst); ++i)
  {
    dst[i] = src[i];
  }
}

/* Mask the priority-one control ISR while leaving priority-zero timer handlers enabled. */
static inline uint32_t G431_ControlLock(void)
{
  const uint32_t previous = __get_BASEPRI();
  __set_BASEPRI_MAX(1U << (8U - __NVIC_PRIO_BITS));
  __ISB();
  return previous;
}

static inline void G431_ControlUnlock(uint32_t previous)
{
  __set_BASEPRI(previous);
}

#endif
