/** @file control_profile.h
 *  @brief 在诊断构建中记录快环分段 DWT 计数，并提供不依赖硬件的统计接口。
 */

#ifndef CONTROL_PROFILE_H
#define CONTROL_PROFILE_H

#include <stdint.h>

#ifndef PHASECHORD_CONTROL_PROFILE
#define PHASECHORD_CONTROL_PROFILE 0
#endif

#if PHASECHORD_CONTROL_PROFILE != 0 && PHASECHORD_CONTROL_PROFILE != 1
#error "PHASECHORD_CONTROL_PROFILE must be 0 or 1"
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  CONTROL_PROFILE_IRQ_ENTRY,
  CONTROL_PROFILE_SPI_READY,
  CONTROL_PROFILE_ESTIMATOR_DONE,
  CONTROL_PROFILE_CURRENT_DONE,
  CONTROL_PROFILE_PWM_COMMITTED,
  CONTROL_PROFILE_OUTER_DONE,
  CONTROL_PROFILE_IRQ_END,
  CONTROL_PROFILE_STAGE_COUNT
} ControlProfile_Stage;

typedef struct {
  uint32_t cycle;
  uint32_t valid_mask;
  uint32_t ticks[CONTROL_PROFILE_STAGE_COUNT];
} ControlProfile_Frame;

typedef struct {
  uint32_t frames;
  uint32_t current_frames;
  uint32_t discarded_frames;
  uint32_t last_cycle;
  uint32_t last_valid_mask;
  /* 下标表示结束阶段；IRQ_ENTRY 槽保持为零。IRQ_END 从 OUTER_DONE
   * 或提交点起算。 */
  uint32_t max_segment_cycles[CONTROL_PROFILE_STAGE_COUNT];
  /* 从传入的 ISR 入口 DWT 到写完 CCR，不包含 ADC 触发至 ISR 入口的延迟。 */
  uint32_t max_to_pwm_cycles;
  /* 入口至 IRQ_END 打点，不含本模块随后聚合统计或异常进出栈。 */
  uint32_t max_irq_cycles;
} ControlProfile_Snapshot;

/** 将一帧计数归入统计；缺段帧只更新帧计数与最近帧标识。
 *  stats、frame 须非空，阶段须按枚举顺序发生，整帧时间须短于 DWT 的一次回绕。
 *  OUTER_DONE 可省略；空闲、失败或缺段帧不更新任何最大耗时。 */
void ControlProfile_Accumulate(ControlProfile_Snapshot* stats,
                               const ControlProfile_Frame* frame);

/** 清空调用方提供的统计对象；stats 须非空。 */
void ControlProfile_ResetStats(ControlProfile_Snapshot* stats);

/** 复制诊断累计值；snapshot 须非空，调用方须排除采样中断中的并发更新。 */
void ControlProfile_GetSnapshot(ControlProfile_Snapshot* snapshot);

/** 清空累计值和正在记录的帧；调用方须排除采样中断中的并发记录与更新。 */
void ControlProfile_Reset(void);

/* 仅供内联标记共用；调用方通过宏记录，不直接修改此对象。 */
extern ControlProfile_Frame control_profile_frame;

/** 聚合当前帧并结束记录；调用方须已记录 IRQ_END，且每帧只调用一次。
 *  此函数放在 CCR 提交及分段标记之后，聚合开销不计入本模块的 IRQ_END。 */
void ControlProfile_Finish(void);

#if defined(__GNUC__) || defined(__clang__)
#define CONTROL_PROFILE_INLINE static inline __attribute__((always_inline))
#elif defined(_MSC_VER)
#define CONTROL_PROFILE_INLINE static __forceinline
#else
#define CONTROL_PROFILE_INLINE static inline
#endif

/** 开始一帧；须在本次采样序号确定后传入真实中断入口 DWT，不能补造缺失时间戳。
 */
CONTROL_PROFILE_INLINE void ControlProfile_BeginAt(uint32_t cycle,
                                                   uint32_t entry_dwt) {
  control_profile_frame.cycle = cycle;
  control_profile_frame.ticks[CONTROL_PROFILE_IRQ_ENTRY] = entry_dwt;
  control_profile_frame.valid_mask = 1u << CONTROL_PROFILE_IRQ_ENTRY;
}

/** 记录一个实际完成阶段；须先 BeginAt，stage 须有效且每阶段每帧至多记录一次。
 */
CONTROL_PROFILE_INLINE void ControlProfile_MarkAt(ControlProfile_Stage stage,
                                                  uint32_t dwt) {
  control_profile_frame.ticks[stage] = dwt;
  control_profile_frame.valid_mask |= 1u << stage;
}

#undef CONTROL_PROFILE_INLINE

#ifdef __cplusplus
}
#endif

#if PHASECHORD_CONTROL_PROFILE
/* 目标调用方须已启用 DWT_CYCCNT，并在整帧期间保持计数器连续运行。 */
/* 主机没有 DWT，只提供零占位供控制器测试链接；统计测试须显式注入读数。 */
#ifndef CONTROL_PROFILE_READ_DWT
#if defined(__arm__) || defined(__thumb__)
#define CONTROL_PROFILE_READ_DWT() (*(volatile const uint32_t*)0xe0001004u)
#else
#define CONTROL_PROFILE_READ_DWT() 0u
#endif
#endif
/* 只约束编译器调度，不发出总线屏障；调用点应位于阶段结果写回之后。 */
#if defined(__GNUC__) || defined(__clang__)
#define CONTROL_PROFILE_BARRIER() __asm__ volatile("" ::: "memory")
#elif defined(_MSC_VER)
#include <intrin.h>
#define CONTROL_PROFILE_BARRIER() _ReadWriteBarrier()
#else
#error "Control profile requires a compiler memory barrier"
#endif
#define CONTROL_PROFILE_BEGIN(cycle, entry_dwt) \
  ControlProfile_BeginAt((cycle), (entry_dwt))
#define CONTROL_PROFILE_MARK(stage)                             \
  do {                                                          \
    CONTROL_PROFILE_BARRIER();                                  \
    ControlProfile_MarkAt((stage), CONTROL_PROFILE_READ_DWT()); \
    CONTROL_PROFILE_BARRIER();                                  \
  } while (0)
#define CONTROL_PROFILE_FINISH()                   \
  do {                                             \
    CONTROL_PROFILE_MARK(CONTROL_PROFILE_IRQ_END); \
    ControlProfile_Finish();                       \
  } while (0)
#else
#define CONTROL_PROFILE_BEGIN(cycle, entry_dwt) \
  do {                                          \
  } while (0)
#define CONTROL_PROFILE_MARK(stage) \
  do {                              \
  } while (0)
#define CONTROL_PROFILE_FINISH() \
  do {                           \
  } while (0)
#endif

#endif
