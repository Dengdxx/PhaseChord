/** @file axis.h
 *  @brief 固件单轴应用的初始化和前台轮询入口。
 */

#ifndef PHASECHORD_AXIS_H
#define PHASECHORD_AXIS_H

#ifdef __cplusplus
extern "C" {
#endif
// 加载 Flash 配置、启动板层采样并初始化通信，保持输出关闭。
// 时钟和外设初始化完成后调用一次。没有有效记录时使用默认值。
// 通过 status 的 started、config_loaded 和 config_error 确认板层启动、记录加载及配置应用情况。
void Axis_Init(void);
// 检查采集是否中断，处理故障、更新校零和校准结果，并轮询 CAN 与串口。
// 在 Axis_Init 后由前台主循环调用。处理 Flash 命令时会暂停采集并阻塞前台。
void Axis_Poll(void);
// 在低优先级 PendSV 上下文中计算并提交已调度的 1 kHz 位置/阻抗外环。
// 仅由 PendSV_Handler 调用；允许更高优先级的 ADC 与编码器中断抢占计算阶段。
void Axis_HandleOuterIrq(void);
#ifdef __cplusplus
}
#endif
#endif
