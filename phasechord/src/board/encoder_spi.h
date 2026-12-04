/** @file encoder_spi.h
 *  @brief 提供 MT6816 同步读取及在采样空档运行的 DMA 预取。
 */

#ifndef ENCODER_SPI_H
#define ENCODER_SPI_H

#include <stdbool.h>
#include <stdint.h>

#ifndef PHASECHORD_ENCODER_ASYNC
#define PHASECHORD_ENCODER_ASYNC 1
#endif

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
 *  异步构建独占 DMA1 CH1/CH2、TIM7、TIM2 CC4 和 PendSV。保持 CS
 * 高，不启动事务。
 */
void EncoderSpi_Init(void);
/** 取消所有预取、清除待处理事件并复位传输；保留错误累计与最后原始码。
 *  可从前台控制锁内或 ADC ISR 调用，内部只在短 PRIMASK
 * 区内修改外设，不等待总线。
 */
void EncoderSpi_Cancel(void);
/** 请求下一拍预取。start_now 为真时配置首字并立即启动定时器，否则由 PendSV
 * 启动。 从 ADC 调用，上一帧须已取走或取消。拒绝请求时通知 OnFault 并返回
 * false。
 *  首次偶校验失败且原截止前有余量时可完整重读一次，重读结果仍只交给原定拍号。
 */
bool EncoderSpi_Request(uint32_t cycle, uint32_t sample_tick, bool start_now);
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

/** 从优先级 2 的 PendSV 启动排队请求；迟到请求报告传输失败，不发送。 */
void EncoderSpi_HandlePendSv(void);
/** 处理优先级 1 的 DMA1 CH1 接收完成、错误及超时收尾，不等待外设。 */
void EncoderSpi_HandleRxDmaIrq(void);
/** 处理优先级 1 的 DMA1 CH2 发送错误；正常发送不启用 TC 中断。 */
void EncoderSpi_HandleTxDmaIrq(void);
/** 在优先级 1 的 TIM7 中推进片选保持和帧间间隔；每次只处理一个事件。 */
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
