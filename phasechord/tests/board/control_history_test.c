/** @file control_history_test.c
 *  @brief 验证短时控制历史环形回绕、首故障冻结、CRC32、分页读出及关闭宏行为。
 */

#include "board/control_history.h"

#include <assert.h>
#include <stdint.h>
#include <string.h>

#if !PHASECHORD_CONTROL_HISTORY
static ControlHistory_Sample* BumpSamplePtr(ControlHistory_Sample* sample,
                                            unsigned* side_effects) {
  ++(*side_effects);
  return sample;
}

static uint8_t BumpU8(unsigned* side_effects) {
  ++(*side_effects);
  return 1u;
}

static uint32_t BumpU32(unsigned* side_effects) {
  ++(*side_effects);
  return 1u;
}
#endif

static ControlHistory_Sample MakeSample(uint32_t cycle, uint32_t tick,
                                        uint16_t margin, uint8_t axis_fault,
                                        uint8_t board_fault, uint8_t flags) {
  ControlHistory_Sample s = {0};
  s.cycle = cycle;
  s.tick = tick;
  s.encoder_raw = (uint16_t)(cycle & 0x3fffu);
  s.deadline_margin_ticks = margin;
  s.state = 2u;
  s.axis_fault = axis_fault;
  s.board_fault = board_fault;
  s.flags = flags;
  s.ia_a = 0.25f * (float)cycle;
  s.ib_a = -0.25f * (float)cycle;
  s.id_a = 0.05f;
  s.iq_a = 0.5f;
  s.iq_target_a = 0.6f;
  s.vd_v = -0.1f;
  s.vq_v = 1.2f;
  s.velocity_turns_s = 3.5f;
  return s;
}

static void TestEmptyAndNullGuards(void) {
  ControlHistory h;
  memset(&h, 0xa5, sizeof(h));
  ControlHistory_Init(&h);
  ControlHistory_Status st;
  memset(&st, 0x5a, sizeof(st));
  ControlHistory_GetStatus(&h, 170000000u, &st);
  assert(st.capacity == CONTROL_HISTORY_CAPACITY);
  assert(st.tick_hz == 170000000u);
  assert(st.count == 0u && st.total_written == 0u && st.dropped == 0u);
  assert(st.generation == 0u && !st.frozen && st.crc32 == 0u);
  assert(!st.has_committed_margin && st.min_deadline_margin_ticks == 0u);

  ControlHistory_Init(NULL);
  ControlHistory_ResetState(NULL);
  const ControlHistory_Sample dummy =
      MakeSample(1u, 100u, 200u, 0u, 0u, CONTROL_HISTORY_FLAG_COMMITTED);
  assert(!ControlHistory_Record(NULL, &dummy));
  assert(!ControlHistory_Record(&h, NULL));
  assert(!ControlHistory_Freeze(NULL, 1u, 0u, 1u, 1u));
  assert(ControlHistory_ComputeSampleCrc(NULL, 1u) == 0u);
  assert(ControlHistory_ComputeSampleCrc(&dummy, 0u) == 0u);

  ControlHistory_Page page;
  assert(ControlHistory_CopyPage(NULL, 0u, 6u, &page) == 0u);
  assert(ControlHistory_CopyPage(&h, 0u, 6u, &page) == 0u);
  assert(page.total == 0u && page.count == 0u && page.generation == 0u);
  ControlHistory_GetStatus(NULL, 170000000u, &st);
  assert(st.capacity == 0u && st.count == 0u);
}

static void TestWrapMarginsAndPaginatedCrc(void) {
  ControlHistory h;
  ControlHistory_Init(&h);

  /* 验证仅统计已提交样本的最小截止余量，先写一条高余量无效/未提交低值对照。 */
  const uint32_t start_tick = UINT32_MAX - 10u * 8500u;
  for (uint32_t i = 0u; i < 60u; ++i) {
    const bool committed = (i % 3u) != 0u;
    const uint8_t flags = committed ? (CONTROL_HISTORY_FLAG_PWM_ENABLED |
                                       CONTROL_HISTORY_FLAG_COMMITTED |
                                       CONTROL_HISTORY_FLAG_TICK_VALID)
                                    : (CONTROL_HISTORY_FLAG_PWM_ENABLED |
                                       CONTROL_HISTORY_FLAG_TICK_VALID);
    /* 第 40 拍写入最小已提交余量 310；未提交拍填入更小值 12 不应污染最小值。 */
    const uint16_t margin =
        !committed ? 12u : (i == 40u ? 310u : (uint16_t)(500u + i));
    const ControlHistory_Sample sample =
        MakeSample(i, start_tick + i * 8500u, margin, 0u, 0u, flags);
    assert(ControlHistory_Record(&h, &sample));
  }

  ControlHistory_Status st;
  ControlHistory_GetStatus(&h, 170000000u, &st);
  assert(st.count == CONTROL_HISTORY_CAPACITY);
  assert(st.total_written == 60u);
  assert(st.dropped == 60u - CONTROL_HISTORY_CAPACITY);
  assert(!st.frozen);
  assert(st.has_committed_margin);
  assert(st.min_deadline_margin_ticks == 310u);

  ControlHistory_Sample reassembled[CONTROL_HISTORY_CAPACITY];
  size_t collected = 0u;
  for (size_t off = 0u; off < CONTROL_HISTORY_CAPACITY;
       off += CONTROL_HISTORY_MAX_READ_COUNT) {
    ControlHistory_Page page;
    const size_t got =
        ControlHistory_CopyPage(&h, off, CONTROL_HISTORY_MAX_READ_COUNT, &page);
    assert(got == CONTROL_HISTORY_MAX_READ_COUNT);
    assert(page.offset == off && page.count == got);
    assert(page.total == CONTROL_HISTORY_CAPACITY && page.total_written == 60u);
    assert(!page.frozen && page.generation == 0u);
    for (size_t j = 0u; j < got; ++j) {
      reassembled[collected++] = page.samples[j];
    }
  }
  assert(collected == CONTROL_HISTORY_CAPACITY);

  /* 验证越界读取返回 0 且页元数据保持完整。 */
  ControlHistory_Page tail;
  assert(ControlHistory_CopyPage(&h, CONTROL_HISTORY_CAPACITY, 6u, &tail) ==
         0u);
  assert(tail.total == CONTROL_HISTORY_CAPACITY && tail.count == 0u);
  assert(ControlHistory_CopyPage(&h, 0u, 0u, &tail) == 0u);

  /* 验证保留的 24 条按时间正序、跨越 UINT32_MAX 时基连续且整窗 CRC32 一致。 */
  for (size_t i = 0u; i < CONTROL_HISTORY_CAPACITY; ++i) {
    assert(reassembled[i].cycle == 36u + (uint32_t)i);
    if (i > 0u) {
      assert((uint32_t)(reassembled[i].tick - reassembled[i - 1u].tick) ==
             8500u);
    }
  }
  assert(ControlHistory_ComputeSampleCrc(reassembled, collected) == st.crc32);

  /* 全未提交样本时 has_committed_margin 为 false。 */
  ControlHistory_ResetState(&h);
  const ControlHistory_Sample uncommitted = MakeSample(1u, 50u, 9u, 0u, 0u, 0u);
  assert(ControlHistory_Record(&h, &uncommitted));
  ControlHistory_GetStatus(&h, 170000000u, &st);
  assert(st.generation == 1u && !st.has_committed_margin &&
         st.min_deadline_margin_ticks == 0u);
}

static void TestFirstFaultFreezeAndReset(void) {
  ControlHistory h;
  ControlHistory_Init(&h);

  for (uint32_t i = 0u; i < 10u; ++i) {
    const ControlHistory_Sample s = MakeSample(
        i, 1000u + i * 8500u, 420u, 0u, 0u, CONTROL_HISTORY_FLAG_COMMITTED);
    assert(ControlHistory_Record(&h, &s));
  }
  const ControlHistory_Sample fault_s =
      MakeSample(99u, 123456u, 0u, 4u, 0u, CONTROL_HISTORY_FLAG_TICK_VALID);
  assert(ControlHistory_Record(&h, &fault_s));

  ControlHistory_Status before;
  ControlHistory_GetStatus(&h, 170000000u, &before);
  assert(before.frozen);
  assert(before.count == 11u && before.total_written == 11u);
  assert(before.freeze_axis_fault == 4u && before.freeze_board_fault == 0u);
  assert(before.freeze_cycle == 99u && before.freeze_tick == 123456u);

  /* 首故障冻结后，正常样本、另一故障样本和主动冻结调用都不得修改缓冲。 */
  const ControlHistory_Sample normal_after =
      MakeSample(100u, 132000u, 500u, 0u, 0u, CONTROL_HISTORY_FLAG_COMMITTED);
  const ControlHistory_Sample second_fault =
      MakeSample(101u, 140500u, 0u, 5u, 2u, CONTROL_HISTORY_FLAG_TICK_VALID);
  assert(!ControlHistory_Record(&h, &normal_after));
  assert(!ControlHistory_Record(&h, &second_fault));
  assert(!ControlHistory_Freeze(&h, 7u, 3u, 102u, 149000u));

  ControlHistory_Status after;
  ControlHistory_GetStatus(&h, 170000000u, &after);
  assert(memcmp(&before, &after, sizeof(before)) == 0);

  ControlHistory_Page p1;
  ControlHistory_Page p2;
  assert(ControlHistory_CopyPage(&h, 6u, 6u, &p1) == 5u);
  assert(p1.samples[4].cycle == 99u && p1.samples[4].axis_fault == 4u);

  /* ResetState 递增 generation，清冻结后可继续记录，并在异步 Freeze
   * 时不加伪样本。
   */
  ControlHistory_ResetState(&h);
  ControlHistory_GetStatus(&h, 170000000u, &after);
  assert(after.generation == 1u && !after.frozen && after.count == 0u &&
         after.crc32 == 0u);

  for (uint32_t i = 0u; i < 5u; ++i) {
    const ControlHistory_Sample s =
        MakeSample(200u + i, 5000u + i * 8500u, 600u, 0u, 0u,
                   CONTROL_HISTORY_FLAG_COMMITTED);
    assert(ControlHistory_Record(&h, &s));
  }
  assert(ControlHistory_Freeze(&h, 2u, 5u, 777u, 888999u));
  assert(!ControlHistory_Freeze(&h, 1u, 1u, 778u, 900000u));
  assert(!ControlHistory_Record(&h, &normal_after));
  ControlHistory_GetStatus(&h, 170000000u, &after);
  assert(after.frozen && after.count == 5u && after.total_written == 5u);
  assert(after.freeze_axis_fault == 2u && after.freeze_board_fault == 5u);
  assert(after.freeze_cycle == 777u && after.freeze_tick == 888999u);
  assert(ControlHistory_CopyPage(&h, 0u, 6u, &p2) == 5u);
  assert(p2.frozen && p2.generation == 1u);
}

static void TestGlobalMacros(void) {
#if PHASECHORD_CONTROL_HISTORY
  ControlHistory_GlobalReset();
  ControlHistory_Status st;
  ControlHistory_GlobalGetStatus(170000000u, &st);
  const uint32_t base_gen = st.generation;
  assert(st.count == 0u && !st.frozen);

  const ControlHistory_Sample s0 =
      MakeSample(10u, 1000u, 333u, 0u, 0u, CONTROL_HISTORY_FLAG_COMMITTED);
  const ControlHistory_Sample s1 =
      MakeSample(11u, 9500u, 0u, 0u, 3u, CONTROL_HISTORY_FLAG_TICK_VALID);
  assert(CONTROL_HISTORY_RECORD(&s0));
  assert(CONTROL_HISTORY_RECORD(&s1));
  assert(!CONTROL_HISTORY_RECORD(&s0));
  assert(!CONTROL_HISTORY_FREEZE(1u, 1u, 12u, 18000u));

  ControlHistory_GlobalGetStatus(170000000u, &st);
  assert(st.frozen && st.count == 2u && st.total_written == 2u);
  assert(st.freeze_axis_fault == 0u && st.freeze_board_fault == 3u);
  assert(st.min_deadline_margin_ticks == 333u);

  ControlHistory_Page page;
  assert(ControlHistory_GlobalCopyPage(0u, 6u, &page) == 2u);
  assert(ControlHistory_ComputeSampleCrc(page.samples, 2u) == st.crc32);

  ControlHistory_GlobalReset();
  assert(CONTROL_HISTORY_FREEZE(6u, 0u, 55u, 66u));
  ControlHistory_GlobalGetStatus(170000000u, &st);
  assert(st.generation == base_gen + 1u && st.frozen && st.count == 0u &&
         st.freeze_axis_fault == 6u);
#else
  unsigned side_effects = 0u;
  ControlHistory_Sample s = MakeSample(1u, 2u, 3u, 0u, 0u, 0u);
  CONTROL_HISTORY_RECORD(BumpSamplePtr(&s, &side_effects));
  CONTROL_HISTORY_FREEZE(BumpU8(&side_effects), BumpU8(&side_effects),
                         BumpU32(&side_effects), BumpU32(&side_effects));
  assert(side_effects == 0u);
  assert(BumpSamplePtr(&s, &side_effects) == &s &&
         BumpU8(&side_effects) == 1u && BumpU32(&side_effects) == 1u &&
         side_effects == 3u);
#endif
}

int main(void) {
  TestEmptyAndNullGuards();
  TestWrapMarginsAndPaginatedCrc();
  TestFirstFaultFreezeAndReset();
  TestGlobalMacros();
  return 0;
}
