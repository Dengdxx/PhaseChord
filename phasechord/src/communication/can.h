/** @file can.h
 *  @brief 定义 CAN 传输层的轮询与实时/管理双通道接口。
 */

#ifndef PHASECHORD_CAN_H
#define PHASECHORD_CAN_H
#include <stdbool.h>
#include <stdint.h>

#include "communication/can_impedance.h"
#ifdef __cplusplus
extern "C" {
#endif
/* 以节点地址 node 与模式 fd_mode（true=CAN FD 1M/5M BRS，false=经典 CAN 2.0
 * 1M） 启动 FDCAN1：FD 模式下过滤器 0 使用双 ID 匹配 0x200+node 和 0x100+node
 * 至 RX FIFO0， 经典 2.0 模式下过滤器 0 仅匹配
 * 0x200+node（不支持阻抗帧）；过滤器 1 始终匹配 0x300+node 至 RX FIFO1（ISO-TP
 * 管理通道）。从前台在 MX_FDCAN1_Init 后调用，node 须在 1–127。 若在 CAN
 * 管理命令回调内请求切换节点号或模式，暂存目标参数并在回复发完排空后生效；
 * 否则立即停用旧实例并重配外设与过滤器。节点越界或 HAL 失败时返回 false。 */
bool Can_Init(unsigned node, bool fd_mode);
/* 返回当前是否运行在 CAN FD 模式（false 表示经典 CAN 2.0 模式）。 */
bool Can_FdEnabled(void);
/* 开关 CAN 100 ms 周期状态广播（0x280+node，默认关闭）；不影响显式控制帧回执。
 */
void Can_SetPeriodicFeedback(bool enabled);
/* 返回当前是否已开启 CAN 100 ms 周期状态广播。 */
bool Can_PeriodicFeedbackEnabled(void);
/* 从前台周期调用：优先消费 RX FIFO0 的实时控制帧（每轮最多 3 帧），
 * 随后轮询 ISO-TP 超时、RX FIFO1 管理帧（每轮最多 3 帧）并经共用缓冲派发
 * Axis_Command，最后推发 ISO-TP 回复/流控帧（0x380+node）；开启遥测且空闲时
 * 每 100 ms 发送一帧状态。未启动时直接返回；Bus-Off 期间丢弃在途 ISO-TP
 * 并恢复总线。外设自动重传反馈；实时回执队头自入队满 100 ms 后申请取消后续
 * 重传，已在总线上的帧仍可能完成，管理帧按 250 ms 回收旧分片。队列满时丢弃回执
 * 并计错，命令可能已经执行。调用方须持续轮询，取消的实际时刻受轮询间隔影响。
 */
void Can_Poll(void);
/* 返回 CAN 配置、总线、协议、收发失败、回执过期及 ISO-TP 错误的累计诊断计数。
 * HAL 错误位按轮询汇总，清轴故障时保留该计数。 */
uint32_t Can_Errors(void);
/* 上电以来的 CAN 错误计数。total 与 Can_Errors 相同；各分类互不重叠，
 * 总线协议错误、对端流控中止和外设调用失败不归类，只计入 total。 */
typedef struct {
  uint32_t total;
  uint32_t tx_expired;    /* 发送队头超过寿命，已申请取消。 */
  uint32_t tx_fifo_full;  /* 发送 FIFO 满，丢弃实时回执。 */
  uint32_t bus_off;       /* 进入 Bus-Off 的次数。 */
  uint32_t rx_invalid;    /* 收到的帧格式、长度、内容或分片序号无效。 */
  uint32_t isotp_timeout; /* 等待 ISO-TP 连续帧或流控帧超时。 */
} CanErrorCounts;
/* 返回分因计数的副本，不清零。从前台调用。 */
CanErrorCounts Can_ErrorCounts(void);
/* 应用层实现：把操作码 opcode 和参数 value 提交给轴状态机，返回是否接受。
 * args 为帧内 data[1..3]，只有 CAN_TONE 使用，其余操作码下恒为 0。
 * 从前台传入已解码的值，单位随操作码而定（A、机械圈、圈/s、N·m）。
 * 请求按远程命令处理：闭环启动后受 command_timeout_ms 约束，心跳刷新时限，
 * 状态查询只读取状态。
 * 未知操作码、状态不符或参数越界时返回 false，回执的 accepted 字节为 0。 */
bool Axis_CanCommand(uint8_t opcode, float value, const uint8_t args[3]);
/* 应用层实现：提交完整阻抗设定并填充同轮测量反馈，返回是否受理。
 * 调用方须在前台提供有限的已解码 command 和可写 16B reply；拒绝也须填充反馈。
 * 数据帧不会启动模式；仅已显式启动的阻抗模式接受，并刷新该模式控制时限。 */
bool Axis_CanImpedanceCommand(const CanImpedanceCommand* command,
                              uint8_t reply[CAN_IMPEDANCE_FEEDBACK_SIZE]);
/* 应用层实现：填充反馈帧的 [0]=轴状态、[1]=故障、[2..3]=0、[4..7]=Iq（A，小端
 * float32）。 调用方随后把 [2]/[3] 覆盖为操作码和接受标志；data 至少可写 8
 * 字节。 */
void Axis_CanFeedback(uint8_t data[8]);
#ifdef __cplusplus
}
#endif
#endif
