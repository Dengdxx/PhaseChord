/** @file encoder_spi.h
 *  @brief 提供 MT6816 同步读取及在采样空档运行的 DMA 预取。
 */

#ifndef ENCODER_SPI_H
#define ENCODER_SPI_H

#include <stdbool.h>
#include <stdint.h>

#include "control_priorities.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  uint32_t cycle;         /* 本帧预定交给的 ADC 拍号。 */
  uint32_t tick;          /* 第一帧实际 CS 下降沿附近的 TIM2 计数。 */
  uint32_t complete_tick; /* 两帧、片选保持及解码全部完成的 TIM2 计数。 */
  uint16_t raw;
  bool spi_ok;
  bool parity_ok;
  bool no_magnet;
  bool valid;
} EncoderSpi_Frame;

typedef struct {
  uint32_t spi_errors;
  uint32_t parity_errors; /* 每个坏包均计数，包括随后被重读恢复的包。 */
  uint32_t magnet_errors;
} EncoderSpi_Counters;

#if PHASECHORD_ENCODER_ASYNC
typedef enum {
  ENCODER_PREFETCH_FAULT_NONE,
  ENCODER_PREFETCH_FAULT_REQUEST_BUSY,
  ENCODER_PREFETCH_FAULT_REQUEST_BUDGET,
  ENCODER_PREFETCH_FAULT_SPI_BUSY,
  ENCODER_PREFETCH_FAULT_SPI,
  ENCODER_PREFETCH_FAULT_DMA,
  ENCODER_PREFETCH_FAULT_CC4,
  ENCODER_PREFETCH_FAULT_LATE,
  ENCODER_PREFETCH_FAULT_PARITY,
  ENCODER_PREFETCH_FAULT_MAGNET,
} EncoderSpi_PrefetchFaultReason;

typedef struct {
  uint32_t reason; /* EncoderSpi_PrefetchFaultReason，最后写入。 */
  uint32_t cycle;
  uint32_t
      start_tick; /* 首次 CS 下降沿附近的 TIM2 计数；请求被拒时为请求时刻。 */
  uint32_t deadline_tick; /* 原定采样截止，重读沿用。 */
  uint32_t failure_tick;  /* 检出失败时的 TIM2 计数，在清理传输前采集。 */
  uint32_t phase;         /* 清理前的驱动阶段，取值见 EncoderPhase。 */
} EncoderSpi_PrefetchFault;

/** 供 SWD 只读的首个异步预取失败。reason
 * 非零后记录冻结，重新初始化驱动时才清除。
 *  即使关桥也记录，须与板层首次故障的拍号核对；取消、采样恢复和重读成功均不清除。
 */
extern volatile EncoderSpi_PrefetchFault encoder_spi_first_prefetch_fault;
#endif

/** 判断帧是否属于本拍且在采样前完整就绪，不判断传感器状态。
 *  period 为正，所有真实间隔须小于 TIM2
 * 半量程。无效帧也可属于本拍，调用方仍须检查 valid。
 */
static inline bool EncoderSpi_FrameFits(const EncoderSpi_Frame* frame,
                                        uint32_t cycle, uint32_t sample_tick,
                                        uint32_t period) {
  return frame->cycle == cycle && sample_tick - frame->tick < period &&
         frame->complete_tick - frame->tick < period &&
         sample_tick - frame->complete_tick < period;
}

/** 初始化专用 SPI1 采集资源；须在 CubeMX SPI/DMA 初始化和 TIM2 启动后调用。
 *  异步构建独占 DMA1 CH1（禁用 CH2）、DMA2 CH1..CH5、TIM3 和 TIM2 CC4。保持 CS
 * 高，不启动事务。
 */
void EncoderSpi_Init(void);
/** 取消所有预取、清除待处理事件并复位传输；保留错误累计与最后原始码。
 *  可从前台控制锁内或 ADC ISR 调用，内部只在短 PRIMASK
 * 区内修改外设，不等待总线。
 */
void EncoderSpi_Cancel(void);
/** 立即启动目标拍的两字预取，sample_tick 为该拍的 TIM2 采样截止。
 *  从 ADC 中断调用，上一帧须已取走或取消。首次偶校验失败可在原截止内重读一次。
 *  异步构建拒绝请求时通知 OnFault 并返回 false；同步构建直接返回 false。
 */
bool EncoderSpi_Request(uint32_t cycle, uint32_t sample_tick);
/** 取走一帧；从 ADC ISR 调用，即使帧过期也会丢弃，不能重复消费。
 *  只有 FrameFits 成功才填写 frame 并返回 true；传输或传感器失败由帧标志表示。
 */
bool EncoderSpi_Take(uint32_t cycle, uint32_t sample_tick, uint32_t period,
                     EncoderSpi_Frame* frame);
/** 同拍读取两个独立片选的寄存器；用于预热和需要同拍相位的校准。
 *  从 ADC ISR 调用，先取消预取。每帧超时 4 µs，同步读取仅尝试一次，失败在 frame
 * 中报告。
 */
void EncoderSpi_ReadSynchronous(uint32_t cycle, EncoderSpi_Frame* frame);
/** 在 ADC ISR 或控制锁内复制累计错误计数，counters 须非空。 */
void EncoderSpi_GetCounters(EncoderSpi_Counters* counters);

/** 处理优先级 1 的 DMA1 CH1 接收错误及 TIM2 CC4 超时挂起收尾，不等待外设。 */
void EncoderSpi_HandleRxDmaIrq(void);
/** 处理优先级 1 的 DMA2
 * 硬件链完成及传输错误；完成时解码并按需启动重读，不等待外设。 */
void EncoderSpi_HandleChainIrq(void);
/** 在优先级 1 的 TIM3 中推进偶校验重读前的片选空闲间隔。 */
void EncoderSpi_HandleTimerIrq(void);
/** 在优先级 1 的 SPI1 中处理总线错误，不通过 HAL 运行另一个传输状态机。 */
void EncoderSpi_HandleSpiIrq(void);
/** 在 TIM2 优先级 0 中处理 CC4 超时，须先处理 PWM 的 CC2/CC3。 */
void EncoderSpi_HandleDeadlineIrq(void);
/** 异步故障通知；传输失败 transport=true，校验或弱磁失败为 false。
 *  可在优先级 0 或 1 调用。实现须自行保护与功率状态的并发访问，不得等待外设。
 */
void EncoderSpi_OnFault(bool transport, uint32_t cycle);

#ifdef __cplusplus
}
#endif
#endif
