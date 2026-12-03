/** @file console.h
 *  @brief USART1 控制台与轴命令接口。
 */

#ifndef PHASECHORD_CONSOLE_H
#define PHASECHORD_CONSOLE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 启动 USART1 的单字节接收中断；须在 HAL 串口初始化之后调用一次。
 * 后续接收由中断回调和 Console_Poll 自行续接。 */
void Console_Init(void);
/* 从前台周期调用，组装已接收字节并尝试发送一条命令回复。
 * 上一条回复 DMA 发完后才消费新字节，发送启动失败时计错并丢弃回复。 */
void Console_Poll(void);
/* 返回累计的 UART 错误数，包括接收环溢出、HAL 错误回调和 DMA 发送启动失败。
 * 超长或含非法字符的行通过错误 JSON 报告。 */
uint32_t Console_RxErrors(void);
/* 由应用实现，接收以 NUL 结尾且已去掉 CR/LF 的命令，向 reply 写入一行 JSON。
 * 调用方提供足以容纳整条回复、换行和 NUL 的 capacity（字节数）。实现只能在
 * 该容量内写入，且不得保留两个缓冲区的指针或重入 Console。命令无效时回复 ok=false。
 * 请求按远程命令处理：闭环启动后受 command_timeout_ms 约束，ping 刷新时限，
 * status 等查询只读取状态。 */
void Axis_Command(const char *line, char *reply, size_t capacity);
/* 由应用实现，在串口与 DMA 均空闲时按需生成一条精简推流帧写入 frame。
 * capacity 至少应能容纳完整帧与 NUL；无待发帧时返回 0，否则返回写入长度
 * （小于 capacity 且不含 NUL），不得重入 Console。 */
size_t Axis_PollStreamFrame(char* frame, size_t capacity);

#ifdef __cplusplus
}
#endif
#endif
