/** @file control_profile_test.c
 *  @brief 验证快环分段统计的最大值、缺段排除、DWT 回绕及关闭宏的零副作用。
 */

#include <assert.h>
#include <stdint.h>
#include <string.h>

static unsigned dwt_reads;

#if PHASECHORD_CONTROL_PROFILE
static uint32_t test_dwt;

static uint32_t ReadDwt(void) {
  ++dwt_reads;
  return test_dwt;
}
#endif

#define CONTROL_PROFILE_READ_DWT() ReadDwt()
#include "board/control_profile.h"

static ControlProfile_Frame MakeFrame(uint32_t cycle, uint32_t entry,
                                      int outer) {
  ControlProfile_Frame frame = {0};
  frame.cycle = cycle;
  for (unsigned stage = 0; stage < CONTROL_PROFILE_STAGE_COUNT; ++stage) {
    frame.ticks[stage] = entry + stage * 10;
    frame.valid_mask |= 1u << stage;
  }
  if (!outer) {
    frame.valid_mask &= ~(1u << CONTROL_PROFILE_OUTER_DONE);
  }
  return frame;
}

static void TestMaxima(void) {
  ControlProfile_Snapshot stats = {0};
  ControlProfile_Frame frame = MakeFrame(1, 100, 1);
  ControlProfile_Accumulate(&stats, &frame);
  assert(stats.frames == 1 && stats.current_frames == 1);
  assert(stats.discarded_frames == 0 && stats.last_cycle == 1);
  assert(stats.max_segment_cycles[CONTROL_PROFILE_IRQ_ENTRY] == 0);
  for (unsigned stage = CONTROL_PROFILE_SPI_READY;
       stage < CONTROL_PROFILE_STAGE_COUNT; ++stage) {
    assert(stats.max_segment_cycles[stage] == 10);
  }
  assert(stats.max_to_pwm_cycles == 40 && stats.max_irq_cycles == 60);

  frame = MakeFrame(2, 200, 0);
  frame.ticks[CONTROL_PROFILE_CURRENT_DONE] += 4;
  ControlProfile_Accumulate(&stats, &frame);
  assert(stats.max_segment_cycles[CONTROL_PROFILE_CURRENT_DONE] == 14);
  assert(stats.max_segment_cycles[CONTROL_PROFILE_PWM_COMMITTED] == 10);
  assert(stats.max_segment_cycles[CONTROL_PROFILE_OUTER_DONE] == 10);
  assert(stats.max_segment_cycles[CONTROL_PROFILE_IRQ_END] == 20);
  assert(stats.max_to_pwm_cycles == 40 && stats.max_irq_cycles == 60);
  assert(stats.frames == 2 && stats.current_frames == 2);

  frame = MakeFrame(3, 500, 0);
  frame.ticks[CONTROL_PROFILE_PWM_COMMITTED] = 550;
  frame.ticks[CONTROL_PROFILE_IRQ_END] = 580;
  ControlProfile_Accumulate(&stats, &frame);
  assert(stats.max_segment_cycles[CONTROL_PROFILE_PWM_COMMITTED] == 20);
  assert(stats.max_segment_cycles[CONTROL_PROFILE_IRQ_END] == 30);
  assert(stats.max_to_pwm_cycles == 50 && stats.max_irq_cycles == 80);
  assert(stats.frames == 3 && stats.current_frames == 3);
}

static void TestIncomplete(void) {
  const ControlProfile_Frame complete = MakeFrame(5, 0, 1);
  ControlProfile_Snapshot stats = {0};
  ControlProfile_Accumulate(&stats, &complete);
  const ControlProfile_Snapshot expected = stats;
  for (unsigned stage = 0; stage < CONTROL_PROFILE_STAGE_COUNT; ++stage) {
    if (stage == CONTROL_PROFILE_OUTER_DONE) {
      continue;
    }
    ControlProfile_Frame missing = MakeFrame(6 + stage, 100000, 1);
    missing.valid_mask &= ~(1u << stage);
    missing.ticks[CONTROL_PROFILE_IRQ_END] += 99999;
    ControlProfile_Accumulate(&stats, &missing);
    assert(stats.current_frames == 1);
    assert(stats.max_to_pwm_cycles == expected.max_to_pwm_cycles);
    assert(stats.max_irq_cycles == expected.max_irq_cycles);
    assert(memcmp(stats.max_segment_cycles, expected.max_segment_cycles,
                  sizeof(stats.max_segment_cycles)) == 0);
  }
  ControlProfile_Frame idle = MakeFrame(20, 0, 0);
  idle.valid_mask = (1u << CONTROL_PROFILE_IRQ_ENTRY) |
                    (1u << CONTROL_PROFILE_SPI_READY) |
                    (1u << CONTROL_PROFILE_IRQ_END);
  ControlProfile_Accumulate(&stats, &idle);
  assert(stats.frames == 8 && stats.current_frames == 1);
  assert(stats.discarded_frames == 7 && stats.last_cycle == 20);
  assert(stats.last_valid_mask == idle.valid_mask);
  assert(stats.max_to_pwm_cycles == 40 && stats.max_irq_cycles == 60);
}

static void TestWrapAndReset(void) {
  ControlProfile_Snapshot stats = {0};
  const ControlProfile_Frame frame = MakeFrame(10, UINT32_MAX - 25, 1);
  ControlProfile_Accumulate(&stats, &frame);
  assert(stats.max_to_pwm_cycles == 40 && stats.max_irq_cycles == 60);
  for (unsigned stage = CONTROL_PROFILE_SPI_READY;
       stage < CONTROL_PROFILE_STAGE_COUNT; ++stage) {
    assert(stats.max_segment_cycles[stage] == 10);
  }
  ControlProfile_ResetStats(&stats);
  const ControlProfile_Snapshot empty = {0};
  assert(memcmp(&stats, &empty, sizeof(stats)) == 0);
}

static void TestRuntimeMacros(void) {
  ControlProfile_Reset();
  ControlProfile_Snapshot stats;
#if PHASECHORD_CONTROL_PROFILE
  CONTROL_PROFILE_BEGIN(42, UINT32_MAX - 25);
  for (unsigned stage = CONTROL_PROFILE_SPI_READY;
       stage < CONTROL_PROFILE_IRQ_END; ++stage) {
    test_dwt = (UINT32_MAX - 25) + stage * 10;
    CONTROL_PROFILE_MARK((ControlProfile_Stage)stage);
  }
  test_dwt = (UINT32_MAX - 25) + CONTROL_PROFILE_IRQ_END * 10;
  CONTROL_PROFILE_FINISH();
  ControlProfile_GetSnapshot(&stats);
  assert(dwt_reads == 6);
  assert(stats.current_frames == 1 && stats.last_cycle == 42);
  assert(stats.max_to_pwm_cycles == 40 && stats.max_irq_cycles == 60);
  assert(control_profile_frame.valid_mask == 0);
  /* 下一帧不能继承上一帧的电流环标记。 */
  CONTROL_PROFILE_BEGIN(43, 100);
  test_dwt = 200;
  CONTROL_PROFILE_FINISH();
  ControlProfile_GetSnapshot(&stats);
  assert(stats.frames == 2 && stats.current_frames == 1);
  assert(stats.discarded_frames == 1 && stats.max_to_pwm_cycles == 40);
#else
  unsigned side_effects = 0;
  CONTROL_PROFILE_BEGIN(++side_effects, ReadDwt());
  CONTROL_PROFILE_MARK((ControlProfile_Stage)++side_effects);
  CONTROL_PROFILE_FINISH();
  assert(side_effects == 0 && dwt_reads == 0);
  ControlProfile_GetSnapshot(&stats);
  assert(stats.frames == 0);
#endif
  ControlProfile_Reset();
  ControlProfile_GetSnapshot(&stats);
  const ControlProfile_Snapshot empty = {0};
  assert(memcmp(&stats, &empty, sizeof(stats)) == 0);
  assert(control_profile_frame.valid_mask == 0);
}

int main(void) {
  TestMaxima();
  TestIncomplete();
  TestWrapAndReset();
  TestRuntimeMacros();
  return 0;
}
