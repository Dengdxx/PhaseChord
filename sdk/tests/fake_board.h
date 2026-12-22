/** @file fake_board.h
 *  @brief 假板两个编译单元共享的套接字和模拟时钟。
 */
#ifndef SDK_TEST_FAKE_BOARD_H
#define SDK_TEST_FAKE_BOARD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

extern int fake_board_fd;
uint32_t FakeBoard_Milliseconds(void);
/** 把 fd 上到达的字节送进固件串口的接收环，并把固件要发送的内容写回 fd。 */
void FakeBoard_PumpSerial(int fd);

#ifdef __cplusplus
}
#endif

#endif
