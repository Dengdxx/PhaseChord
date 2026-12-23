/** @file cordic.h
 *  @brief 用主机三角函数代替 CORDIC 外设，并记录 PendSV 挂起请求。
 */
#ifndef SDK_TEST_CORDIC_H
#define SDK_TEST_CORDIC_H

#include <cmath>
#include <cstdint>

#include "stm32g4xx.h"

/** 固件写入 Q1.31 的 angle/π，再依次读出 cos 和 sin。 */
struct FakeCordic {
  struct Input {
    void operator=(std::uint32_t value) {
      angle =
          static_cast<std::int32_t>(value) * (3.14159265358979 / 2147483648.0);
      sine_next = false;
    }
    double angle = 0;
    bool sine_next = false;
  } WDATA;
  struct Output {
    operator std::uint32_t() const {
      const double value =
          input.sine_next ? std::sin(input.angle) : std::cos(input.angle);
      input.sine_next = true;
      const double scaled = value * 2147483648.0;
      return static_cast<std::uint32_t>(static_cast<std::int32_t>(
          scaled >= 2147483647.0 ? 2147483647.0 : scaled));
    }
    Input& input;
  } RDATA{WDATA};
};
struct FakeScb {
  std::uint32_t ICSR;
};
extern FakeCordic fake_cordic;
extern FakeScb fake_scb;

#undef CORDIC
#undef SCB
#define CORDIC (&fake_cordic)
#define SCB (&fake_scb)
#define SCB_ICSR_PENDSVSET_Msk (1u << 28)

static inline void HAL_NVIC_SetPriority(IRQn_Type, unsigned, unsigned) {}

#endif
