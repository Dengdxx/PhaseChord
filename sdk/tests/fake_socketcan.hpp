/** @file fake_socketcan.hpp
 *  @brief 在测试进程内代替内核的 SocketCAN，使动态库无需改动即可在没有 CAN 的
 *  机器上运行。
 */
#pragma once

#include <linux/can.h>

/** 链接 fake_socketcan.cpp 的程序会截获 socket()、ioctl()、setsockopt()、
 *  bind()、send() 和 recvmmsg()。只改变 PF_CAN 套接字的行为，其余原样转给内核。
 */
namespace fake_can {

/** 下一次打开 CAN 套接字时交给动态库的描述符，由库负责关闭。
 *  须是保留消息边界的套接字，传递 canfd_frame，错误帧用 can_frame。
 */
void provide(int fd);

/** 创建一对套接字：一端已 provide()，返回留给测试的另一端。 */
int makeBus();

/** 之后的 send() 都以 error 失败，0 表示恢复。 */
void failSend(int error);
/** 下一次 recvmmsg() 以 error 失败。 */
void failNextReceive(int error);
/** 之后的 send() 不进内核，直接返回成功，用于单独测量库自身的开销。 */
void discardSend(bool enabled);

struct Calls {
  unsigned sends = 0;
  unsigned receives = 0;
};
/** 库在 CAN 套接字上调用 send() 和 recvmmsg() 的次数。 */
Calls calls();
void resetCalls();

/** 库最近一次设置的过滤器是否会放行 id。 */
bool filterAccepts(canid_t id);

}  // namespace fake_can
