/** @file encoder_pipeline_test.c
 *  @brief 核对预取包的拍号、真实采集区间及回绕边界，防止迟到或旧包驱动下一拍。
 */

#include <assert.h>
#include <stdint.h>

#include "board/encoder_spi.h"

int main(void) {
  EncoderSpi_Frame frame = {.cycle = 42,
                            .tick = 12000,
                            .complete_tick = 13000,
                            .raw = 100,
                            .spi_ok = true,
                            .parity_ok = true,
                            .valid = true};
  assert(EncoderSpi_FrameFits(&frame, 42, 15000, 8500));
  assert(!EncoderSpi_FrameFits(&frame, 41, 15000, 8500));
  assert(!EncoderSpi_FrameFits(&frame, 43, 15000, 8500));
  assert(!EncoderSpi_FrameFits(&frame, 42, 20500, 8500));
  assert(EncoderSpi_FrameFits(&frame, 42, 20499, 8500));
  assert(!EncoderSpi_FrameFits(&frame, 42, 11999, 8500));
  assert(!EncoderSpi_FrameFits(&frame, 42, 12999, 8500));
  assert(EncoderSpi_FrameFits(&frame, 42, 13000, 8500));
  frame.complete_tick = frame.tick - 1;
  assert(!EncoderSpi_FrameFits(&frame, 42, 15000, 8500));
  frame.complete_tick = frame.tick + 8500;
  assert(!EncoderSpi_FrameFits(&frame, 42, 20500, 8500));

  frame.cycle = 0;
  frame.tick = UINT32_MAX - 500;
  frame.complete_tick = UINT32_MAX - 50;
  assert(EncoderSpi_FrameFits(&frame, 0, 100, 8500));
  assert(!EncoderSpi_FrameFits(&frame, UINT32_MAX, 100, 8500));
  frame.complete_tick = 10;
  assert(EncoderSpi_FrameFits(&frame, 0, 100, 8500));
  frame.complete_tick = 101;
  assert(!EncoderSpi_FrameFits(&frame, 0, 100, 8500));

  /* 归属正确不等于反馈有效；传输及校验失败须继续交给调用方故障分类。 */
  frame.complete_tick = 10;
  frame.spi_ok = frame.parity_ok = frame.valid = false;
  assert(EncoderSpi_FrameFits(&frame, 0, 100, 8500));
}
