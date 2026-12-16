/** @file axis_stream.hpp
 *  @brief 从同拍板层和轴状态读取精简推流帧所需字段。
 */

#pragma once

#include <climits>

#include "board/critical.h"
#include "communication/stream_wire.h"
#include "motor/axis_controller.hpp"
#include "tim.h"

namespace phasechord {

/** 捕获精简遥测所需的同拍状态，保留过期样本的数值并清除有效标志。
 *  调用方须在前台串行访问已初始化的轴和配置；采样跨拍时重试，不屏蔽 ADC。
 *  板层在短临界区内补读优先级 0 故障和真实 MOE；本函数不修改轴状态。
 */
inline StreamSample ObserveStream(const AxisStatus& status,
                                  const AxisConfig& config, uint16_t seq) {
  StreamSample sample{};
  G431_StreamSnapshot board;
  int64_t whole;
  uint32_t now, cycle;
  const volatile AxisStatus& current = status;
  do {
    cycle = G431_IO_SampleCycle();
    G431_IO_GetStreamSnapshot(&board);
    sample.state = static_cast<uint8_t>(current.state);
    sample.fault = static_cast<uint8_t>(current.fault);
    // 整圈数跨两个字，保留逐字读取，并由外层拍号检查排除被中断拆开的值。
    G431_CopyAligned(&whole, &status.position.whole_turns, sizeof(whole));
    sample.position_turn = current.position.fractional_turns;
    sample.velocity = current.position.velocity_turns_s;
    sample.reference_velocity = current.reference_velocity_turns_s;
    sample.position_error = current.following_position_error_turns;
    sample.iq = current.current.iq_a;
    sample.iq_ref = current.current.iq_target_a;
    sample.id = current.current.id_a;
    sample.vq = current.current.vq_v;
    sample.flags = 0;
    if (current.current.current_limited)
      sample.flags |= STREAM_FLAG_CURRENT_LIMITED;
    if (current.current.voltage_limited)
      sample.flags |= STREAM_FLAG_VOLTAGE_LIMITED;
    if (current.position_reference_valid)
      sample.flags |= STREAM_FLAG_REFERENCE_VALID;
    if (current.position.valid) sample.flags |= STREAM_FLAG_POSITION_VALID;
    now = TIM2->CNT;
  } while (cycle != G431_IO_SampleCycle());

  const bool fresh = board.running && board.current_tick_valid &&
                     now - board.current_tick < 3U * board.pwm_period_ticks;
  if (board.pwm_enabled) sample.flags |= STREAM_FLAG_PWM;
  if (fresh) {
    sample.flags |= STREAM_FLAG_FRESH;
    if (board.encoder_valid) sample.flags |= STREAM_FLAG_ENCODER_VALID;
  } else {
    sample.flags &= ~(STREAM_FLAG_REFERENCE_VALID | STREAM_FLAG_POSITION_VALID);
  }
  if (config.outer_loop_mode == 1U) sample.flags |= STREAM_FLAG_OUTER_CASCADE;
  sample.tick = fresh ? board.current_tick : TIM2->CNT;
  sample.board_fault = static_cast<uint8_t>(board.fault);
  sample.position_whole = whole > INT32_MAX   ? INT32_MAX
                          : whole < INT32_MIN ? INT32_MIN
                                              : static_cast<int32_t>(whole);
  sample.seq = seq;
  return sample;
}

}  // namespace phasechord
