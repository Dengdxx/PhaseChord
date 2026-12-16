/** @file console.h
 *  @brief USART1 控制台、音频流分帧与轴命令接口。
 */

#ifndef PHASECHORD_CONSOLE_H
#define PHASECHORD_CONSOLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef PHASECHORD_AUDIO
#define PHASECHORD_AUDIO 1
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* 直接接管 USART1 与 DMA1_Channel4/5 寄存器（921600 baud、8 字节硬件 FIFO、
 * 512 字节循环接收 DMA 与零中断轮询发送 DMA）；须在 CubeMX 开启时钟与
 * PB6/PB7 引脚复用之后调用一次。 */
void Console_Init(void);
/* 从前台周期调用，批量扫描循环 DMA 接收环、组装并分发命令或旁路 ! 音频帧，
 * 并在空闲时轮询 TX DMA 完成标志及发起 $ / @ 推流。内部使用优先级 3 的
 * BASEPRI 锁，绝不阻塞快环控制或保护中断。 */
void Console_Poll(void);
/* 返回累计的 UART/DMA 异常计数，包含接收环覆盖、UART 硬件错误、DMA 传输错误
 * 及发送启动失败；超长或含非法字符的行通过错误 JSON 报告。 */
uint32_t Console_RxErrors(void);
/* 在 DMA1_Channel4_IRQHandler 中调用（优先级 3）：吸收半环/满环与传输错误标志。
 */
void Console_HandleRxDmaIrq(void);
/* 在 DMA1_Channel5_IRQHandler
 * 中调用：正常发送已禁用该通道中断，仅防御性清标志。
 */
void Console_HandleTxDmaIrq(void);
/* 在 USART1_IRQHandler 中调用（优先级 3）：清除 UART 接收错误标志并请求重同步，
 * 不断开循环接收 DMA。 */
void Console_HandleUartIrq(void);
/* 由应用实现，接收以 NUL 结尾且已去掉 CR/LF 的命令，向 reply 写入一行 JSON。
 * 调用方提供足以容纳整条回复、换行和 NUL 的 capacity（字节数）。实现只能在
 * 该容量内写入，且不得保留两个缓冲区的指针或重入 Console。命令无效时回复 ok=false。
 * 请求按远程命令处理：闭环启动后受 command_timeout_ms 约束，ping 刷新时限，
 * status 等查询只读取状态。 */
void Axis_Command(const char *line, char *reply, size_t capacity);
#if PHASECHORD_AUDIO
/* 由应用实现，处理以 ! 开头的音频流数据帧（不含 CR/LF），不占用 ReplyBuffer。
 */
void Axis_AudioFrame(const char* line, size_t length);
#endif
/* 由应用实现，在串口与 DMA 均空闲时按需生成一条精简推流帧写入 frame。
 * capacity 至少应能容纳完整帧与 NUL；无待发帧时返回 0，否则返回写入长度
 * （小于 capacity 且不含 NUL），不得重入 Console。 */
size_t Axis_PollStreamFrame(char* frame, size_t capacity);
#if PHASECHORD_AUDIO
/* 由应用实现，在串口与 DMA 均空闲且无遥测帧待发时，生成一条 @ 音频水位帧写入
 * frame。 */
size_t Axis_PollAudioFeedbackFrame(char* frame, size_t capacity);
#endif

#ifdef __cplusplus
}
#endif
#endif
