/** @file fake_socketcan.cpp
 *  @brief 实现 SocketCAN 系统调用的进程内替身。
 */
#include "fake_socketcan.hpp"

#include <dlfcn.h>
#include <linux/can/raw.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstring>
#include <vector>

#include "check.hpp"

namespace {

int provided_fd = -1;
std::atomic<int> can_fd{-1};
std::atomic<int> send_error{0};
std::atomic<int> receive_error{0};
std::atomic<bool> discard{false};
std::vector<can_filter> filters;
std::atomic<unsigned> sends{0};
std::atomic<unsigned> receives{0};

template <class Function>
Function next(const char* name) {
  return reinterpret_cast<Function>(::dlsym(RTLD_NEXT, name));
}

ssize_t (*real_send)(int, const void*, size_t, int);
int (*real_recvmmsg)(int, mmsghdr*, unsigned, int, timespec*);

}  // namespace

namespace fake_can {

void provide(int fd) { provided_fd = fd; }

int makeBus() {
  // 提前查找，避免首次收发时 dlsym() 的分配和加锁算到动态库头上。
  real_send = next<decltype(real_send)>("send");
  real_recvmmsg = next<decltype(real_recvmmsg)>("recvmmsg");
  int ends[2];
  CHECK(::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0,
                     ends) == 0);
  provide(ends[0]);
  return ends[1];
}

void failSend(int error) { send_error = error; }
void failNextReceive(int error) { receive_error = error; }
void discardSend(bool enabled) { discard = enabled; }

Calls calls() { return {sends, receives}; }
void resetCalls() { sends = receives = 0; }

bool filterAccepts(canid_t id) {
  for (const auto& filter : filters) {
    if ((id & filter.can_mask) == (filter.can_id & filter.can_mask)) {
      return true;
    }
  }
  return false;
}

}  // namespace fake_can

// 可执行文件中的定义优先于 libc，动态库里的调用也会解析到这里。
extern "C" {

int socket(int domain, int type, int protocol) noexcept {
  if (domain != PF_CAN) {
    return next<int (*)(int, int, int)>("socket")(domain, type, protocol);
  }
  if (provided_fd < 0) {
    errno = EAFNOSUPPORT;
    return -1;
  }
  can_fd = provided_fd;
  provided_fd = -1;
  return can_fd;
}

int ioctl(int fd, unsigned long request, ...) noexcept {
  va_list arguments;
  va_start(arguments, request);
  void* argument = va_arg(arguments, void*);
  va_end(arguments);
  if (fd != can_fd) {
    return next<int (*)(int, unsigned long, ...)>("ioctl")(fd, request,
                                                           argument);
  }
  auto* interface = static_cast<ifreq*>(argument);
  const bool fd_capable = !std::strcmp(interface->ifr_name, "can0");
  if (!fd_capable && std::strcmp(interface->ifr_name, "classic0")) {
    errno = ENODEV;
    return -1;
  }
  if (request == SIOCGIFMTU) {
    interface->ifr_mtu = fd_capable ? CANFD_MTU : CAN_MTU;
  } else {
    interface->ifr_ifindex = 1;
  }
  return 0;
}

int setsockopt(int fd, int level, int name, const void* value,
               socklen_t length) noexcept {
  if (fd != can_fd || level != SOL_CAN_RAW) {
    return next<int (*)(int, int, int, const void*, socklen_t)>("setsockopt")(
        fd, level, name, value, length);
  }
  if (name == CAN_RAW_FILTER) {
    const auto* entries = static_cast<const can_filter*>(value);
    filters.assign(entries, entries + length / sizeof(can_filter));
  }
  return 0;
}

int bind(int fd, const sockaddr* address, socklen_t length) noexcept {
  return fd == can_fd ? 0
                      : next<int (*)(int, const sockaddr*, socklen_t)>("bind")(
                            fd, address, length);
}

ssize_t send(int fd, const void* data, size_t size, int flags) {
  if (fd == can_fd) {
    ++sends;
    if (const int error = send_error) {
      errno = error;
      return -1;
    }
    if (discard) {
      return static_cast<ssize_t>(size);
    }
  }
  return real_send(fd, data, size, flags);
}

int recvmmsg(int fd, mmsghdr* messages, unsigned count, int flags,
             timespec* timeout) {
  if (fd == can_fd) {
    ++receives;
    if (const int error = receive_error.exchange(0)) {
      errno = error;
      return -1;
    }
  }
  return real_recvmmsg(fd, messages, count, flags, timeout);
}

}  // extern "C"
