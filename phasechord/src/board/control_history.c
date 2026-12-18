/** @file control_history.c
 *  @brief 实现短时控制历史环形缓冲、首故障冻结、CRC32 校验与分页读出。
 */

#include "board/control_history.h"

#include <string.h>

_Static_assert(sizeof(ControlHistory_Sample) == 48u,
               "ControlHistory_Sample 须保持 48 字节紧凑布局");

static uint32_t Crc32Update(uint32_t crc, const void* data, size_t size) {
  const uint8_t* bytes = (const uint8_t*)data;
  for (size_t i = 0u; i < size; ++i) {
    crc ^= bytes[i];
    for (unsigned bit = 0u; bit < 8u; ++bit) {
      crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
  }
  return crc;
}

static size_t ValidCount(const ControlHistory* history) {
  return history->count <= CONTROL_HISTORY_CAPACITY
             ? (size_t)history->count
             : (size_t)CONTROL_HISTORY_CAPACITY;
}

static size_t OldestIndex(const ControlHistory* history) {
  const size_t count = ValidCount(history);
  const size_t write_idx =
      (size_t)(history->write_index % CONTROL_HISTORY_CAPACITY);
  return (write_idx + CONTROL_HISTORY_CAPACITY - count) %
         CONTROL_HISTORY_CAPACITY;
}

void ControlHistory_Init(ControlHistory* history) {
  if (history) {
    memset(history, 0, sizeof(*history));
  }
}

void ControlHistory_ResetState(ControlHistory* history) {
  if (!history) {
    return;
  }
  const uint32_t next_generation = history->generation + 1u;
  memset(history, 0, sizeof(*history));
  history->generation = next_generation;
}

bool ControlHistory_Record(ControlHistory* history,
                           const ControlHistory_Sample* sample) {
  if (!history || !sample || history->frozen) {
    return false;
  }
  const size_t idx = (size_t)(history->write_index % CONTROL_HISTORY_CAPACITY);
  history->samples[idx] = *sample;
  history->write_index = (uint32_t)((idx + 1u) % CONTROL_HISTORY_CAPACITY);
  if (history->count < CONTROL_HISTORY_CAPACITY) {
    ++history->count;
  }
  ++history->total_written;
  if (sample->axis_fault != 0u || sample->board_fault != 0u) {
    history->frozen = true;
    history->freeze_axis_fault = sample->axis_fault;
    history->freeze_board_fault = sample->board_fault;
    history->freeze_cycle = sample->cycle;
    history->freeze_tick = sample->tick;
  }
  return true;
}

bool ControlHistory_Freeze(ControlHistory* history, uint8_t axis_fault,
                           uint8_t board_fault, uint32_t cycle, uint32_t tick) {
  if (!history || history->frozen) {
    return false;
  }
  history->frozen = true;
  history->freeze_axis_fault = axis_fault;
  history->freeze_board_fault = board_fault;
  history->freeze_cycle = cycle;
  history->freeze_tick = tick;
  return true;
}

uint32_t ControlHistory_ComputeSampleCrc(const ControlHistory_Sample* samples,
                                         size_t count) {
  if (!samples || count == 0u) {
    return 0u;
  }
  uint32_t crc = 0xffffffffu;
  for (size_t i = 0u; i < count; ++i) {
    crc = Crc32Update(crc, &samples[i], sizeof(samples[i]));
  }
  return ~crc;
}

void ControlHistory_GetStatus(const ControlHistory* history, uint32_t tick_hz,
                              ControlHistory_Status* out) {
  if (!out) {
    return;
  }
  memset(out, 0, sizeof(*out));
  if (!history) {
    return;
  }
  const size_t count = ValidCount(history);
  const size_t oldest = OldestIndex(history);
  out->capacity = CONTROL_HISTORY_CAPACITY;
  out->tick_hz = tick_hz;
  out->count = (uint32_t)count;
  out->total_written = history->total_written;
  out->dropped = history->total_written > CONTROL_HISTORY_CAPACITY
                     ? history->total_written - CONTROL_HISTORY_CAPACITY
                     : 0u;
  out->generation = history->generation;
  out->freeze_cycle = history->freeze_cycle;
  out->freeze_tick = history->freeze_tick;
  out->freeze_axis_fault = history->freeze_axis_fault;
  out->freeze_board_fault = history->freeze_board_fault;
  out->frozen = history->frozen;
  if (count == 0u) {
    return;
  }

  uint32_t crc = 0xffffffffu;
  bool have_margin = false;
  uint16_t min_margin = 0u;
  for (size_t i = 0u; i < count; ++i) {
    const ControlHistory_Sample* sample =
        &history->samples[(oldest + i) % CONTROL_HISTORY_CAPACITY];
    crc = Crc32Update(crc, sample, sizeof(*sample));
    if ((sample->flags & CONTROL_HISTORY_FLAG_COMMITTED) != 0u) {
      if (!have_margin || sample->deadline_margin_ticks < min_margin) {
        min_margin = sample->deadline_margin_ticks;
        have_margin = true;
      }
    }
  }
  out->crc32 = ~crc;
  out->min_deadline_margin_ticks = min_margin;
  out->has_committed_margin = have_margin;
}

size_t ControlHistory_CopyPage(const ControlHistory* history, size_t offset,
                               size_t max_count, ControlHistory_Page* out) {
  if (!out) {
    return 0u;
  }
  memset(out, 0, sizeof(*out));
  if (!history) {
    return 0u;
  }
  const size_t total = ValidCount(history);
  out->offset = (uint32_t)offset;
  out->total = (uint32_t)total;
  out->total_written = history->total_written;
  out->generation = history->generation;
  out->frozen = history->frozen;
  if (offset >= total || max_count == 0u) {
    return 0u;
  }
  size_t count = total - offset;
  if (count > max_count) {
    count = max_count;
  }
  if (count > CONTROL_HISTORY_MAX_READ_COUNT) {
    count = CONTROL_HISTORY_MAX_READ_COUNT;
  }
  const size_t oldest = OldestIndex(history);
  for (size_t i = 0u; i < count; ++i) {
    out->samples[i] =
        history->samples[(oldest + offset + i) % CONTROL_HISTORY_CAPACITY];
  }
  out->count = (uint32_t)count;
  return count;
}

#if PHASECHORD_CONTROL_HISTORY
static ControlHistory global_history;

void ControlHistory_GlobalReset(void) {
  ControlHistory_ResetState(&global_history);
}

bool ControlHistory_GlobalRecord(const ControlHistory_Sample* sample) {
  return ControlHistory_Record(&global_history, sample);
}

bool ControlHistory_GlobalFreeze(uint8_t axis_fault, uint8_t board_fault,
                                 uint32_t cycle, uint32_t tick) {
  return ControlHistory_Freeze(&global_history, axis_fault, board_fault, cycle,
                               tick);
}

void ControlHistory_GlobalGetStatus(uint32_t tick_hz,
                                    ControlHistory_Status* out) {
  ControlHistory_GetStatus(&global_history, tick_hz, out);
}

size_t ControlHistory_GlobalCopyPage(size_t offset, size_t max_count,
                                     ControlHistory_Page* out) {
  return ControlHistory_CopyPage(&global_history, offset, max_count, out);
}
#endif
