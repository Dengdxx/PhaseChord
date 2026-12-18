/** @file control_history.h
 *  @brief 定义诊断构建下快环短时控制历史环形缓冲、首故障冻结及读出接口。
 */

#ifndef PHASECHORD_CONTROL_HISTORY_H
#define PHASECHORD_CONTROL_HISTORY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef PHASECHORD_CONTROL_HISTORY
#define PHASECHORD_CONTROL_HISTORY 0
#endif

#if PHASECHORD_CONTROL_HISTORY != 0 && PHASECHORD_CONTROL_HISTORY != 1
#error "PHASECHORD_CONTROL_HISTORY must be 0 or 1"
#endif

#ifndef CONTROL_HISTORY_CAPACITY
#define CONTROL_HISTORY_CAPACITY 24u
#endif

#define CONTROL_HISTORY_MAX_READ_COUNT 6u

#ifdef __cplusplus
extern "C" {
#endif

/** 控制历史单条样本状态标志位。 */
typedef enum {
  CONTROL_HISTORY_FLAG_PWM_ENABLED = 1u << 0,
  CONTROL_HISTORY_FLAG_ENCODER_VALID = 1u << 1,
  CONTROL_HISTORY_FLAG_CURRENT_VALID = 1u << 2,
  CONTROL_HISTORY_FLAG_VOLTAGE_LIMITED = 1u << 3,
  CONTROL_HISTORY_FLAG_CURRENT_LIMITED = 1u << 4,
  CONTROL_HISTORY_FLAG_COMMITTED = 1u << 5,
  CONTROL_HISTORY_FLAG_TICK_VALID = 1u << 6,
  CONTROL_HISTORY_FLAG_PREFETCHED = 1u << 7,
} ControlHistory_Flag;

/** 单个快环控制周期的固定采样记录（48 字节紧凑布局，4 字节对齐）。 */
typedef struct {
  uint32_t cycle;
  uint32_t tick;
  uint16_t encoder_raw;
  uint16_t deadline_margin_ticks;
  uint8_t state;
  uint8_t axis_fault;
  uint8_t board_fault;
  uint8_t flags;
  float ia_a;
  float ib_a;
  float id_a;
  float iq_a;
  float iq_target_a;
  float vd_v;
  float vq_v;
  float velocity_turns_s;
} ControlHistory_Sample;

/** 控制历史环形缓冲状态；首故障冻结后不再覆写历史样本。 */
typedef struct {
  uint32_t write_index;
  uint32_t count;
  uint32_t total_written;
  uint32_t generation;
  uint32_t freeze_cycle;
  uint32_t freeze_tick;
  uint8_t freeze_axis_fault;
  uint8_t freeze_board_fault;
  bool frozen;
  uint8_t reserved;
  ControlHistory_Sample samples[CONTROL_HISTORY_CAPACITY];
} ControlHistory;

/** 控制历史状态查询快照，含容量、时基、冻结现场、最小提交余量与整窗 CRC32。 */
typedef struct {
  uint32_t capacity;
  uint32_t tick_hz;
  uint32_t count;
  uint32_t total_written;
  uint32_t dropped;
  uint32_t generation;
  uint32_t freeze_cycle;
  uint32_t freeze_tick;
  uint32_t crc32;
  uint16_t min_deadline_margin_ticks;
  uint8_t freeze_axis_fault;
  uint8_t freeze_board_fault;
  bool frozen;
  bool has_committed_margin;
} ControlHistory_Status;

/** 按时间正序分页拷贝的历史样本切片；单次最多返回
 * CONTROL_HISTORY_MAX_READ_COUNT 条。 */
typedef struct {
  uint32_t offset;
  uint32_t count;
  uint32_t total;
  uint32_t total_written;
  uint32_t generation;
  bool frozen;
  ControlHistory_Sample samples[CONTROL_HISTORY_MAX_READ_COUNT];
} ControlHistory_Page;

/** 初始化控制历史实例，清空全部样本、计数、冻结标志与代次。
 *  history 为空时无动作。 */
void ControlHistory_Init(ControlHistory* history);

/** 清空控制历史样本与冻结状态，并递增 generation；history 为空时无动作。 */
void ControlHistory_ResetState(ControlHistory* history);

/** 写入一条控制样本并在出现首个非零故障时立即冻结。
 *  history 与 sample 均须非空；已冻结或指针为空时返回 false 且不修改缓冲。 */
bool ControlHistory_Record(ControlHistory* history,
                           const ControlHistory_Sample* sample);

/** 在非快环路径或关桥停机后主动冻结控制历史，不追加伪造样本。
 *  history 须非空；已处于冻结状态或 history 为空时返回 false。 */
bool ControlHistory_Freeze(ControlHistory* history, uint8_t axis_fault,
                           uint8_t board_fault, uint32_t cycle, uint32_t tick);

/** 计算按时间顺序排列样本数组的 CRC-32/ISO-HDLC 校验值。
 *  samples 为空或 count 为 0 时返回 0。 */
uint32_t ControlHistory_ComputeSampleCrc(const ControlHistory_Sample* samples,
                                         size_t count);

/** 生成控制历史摘要快照，按时间正序计算整窗 CRC32 与已提交最小截止余量。
 *  out 须非空；history 为空时将 out 清零。 */
void ControlHistory_GetStatus(const ControlHistory* history, uint32_t tick_hz,
                              ControlHistory_Status* out);

/** 从最旧样本（下标 0）起拷贝最多 min(max_count,
 * CONTROL_HISTORY_MAX_READ_COUNT) 条样本。
 *  out 须非空，否则返回 0；offset 越界或 history 为空时返回 0 并填好页元数据。
 */
size_t ControlHistory_CopyPage(const ControlHistory* history, size_t offset,
                               size_t max_count, ControlHistory_Page* out);

#if PHASECHORD_CONTROL_HISTORY
/** 重置全局控制历史并递增 generation；调用方须在控制锁内确保互斥。 */
void ControlHistory_GlobalReset(void);

/** 向全局控制历史写入一拍样本，遇首故障立即冻结；调用方须持有控制锁或在采样
 *  ISR 内串行调用。sample 须非空，否则返回 false。 */
bool ControlHistory_GlobalRecord(const ControlHistory_Sample* sample);

/** 冻结全局控制历史，保留首故障信息；已冻结时返回 false。 */
bool ControlHistory_GlobalFreeze(uint8_t axis_fault, uint8_t board_fault,
                                 uint32_t cycle, uint32_t tick);

/** 复制全局控制历史状态快照；调用方须在控制锁内调用，out 须非空。 */
void ControlHistory_GlobalGetStatus(uint32_t tick_hz,
                                    ControlHistory_Status* out);

/** 从全局控制历史拷贝分页样本；调用方须在控制锁内调用，out 须非空。 */
size_t ControlHistory_GlobalCopyPage(size_t offset, size_t max_count,
                                     ControlHistory_Page* out);

#define CONTROL_HISTORY_RECORD(sample_ptr) \
  ControlHistory_GlobalRecord((sample_ptr))
#define CONTROL_HISTORY_FREEZE(axis_fault, board_fault, cycle, tick) \
  ControlHistory_GlobalFreeze((axis_fault), (board_fault), (cycle), (tick))
#else
#define CONTROL_HISTORY_RECORD(sample_ptr) ((void)0)
#define CONTROL_HISTORY_FREEZE(axis_fault, board_fault, cycle, tick) ((void)0)
#endif

#ifdef __cplusplus
}
#endif

#endif
