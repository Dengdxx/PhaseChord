/** @file bus.cpp
 *  @brief 实现 SocketCAN 接口的打开、批量接收、发送和错误归类。
 */
#include "bus.hpp"

#include <linux/can/error.h>
#include <linux/can/raw.h>
#include <net/if.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <new>

#include "can_axis.hpp"
#include "communication/can_impedance.h"
#include "communication/can_protocol.h"

namespace phasechord::sdk_core {
namespace {

// 接收与发送失败时，只有队列暂满可以稍后再试，其余都意味着接口不可用。
phasechord_status statusFromErrno(int error) noexcept {
  return error == EAGAIN || error == ENOBUFS ? PHASECHORD_BUSY
                                             : PHASECHORD_LINK_DOWN;
}

int configure(int fd, const char* interface_name) noexcept {
  ifreq request{};
  const std::size_t length = ::strnlen(interface_name, IFNAMSIZ);
  if (length == IFNAMSIZ) {
    return ENODEV;
  }
  std::memcpy(request.ifr_name, interface_name, length);
  if (::ioctl(fd, SIOCGIFMTU, &request) < 0) {
    return errno;
  }
  if (request.ifr_mtu < static_cast<int>(CANFD_MTU)) {
    return EPROTONOSUPPORT;
  }
  if (::ioctl(fd, SIOCGIFINDEX, &request) < 0) {
    return errno;
  }
  const int enable = 1;
  const can_err_mask_t errors = CAN_ERR_BUSOFF | CAN_ERR_RESTARTED;
  sockaddr_can address{};
  address.can_family = AF_CAN;
  address.can_ifindex = request.ifr_ifindex;
  // 先清空过滤器再 bind，避免收到无关节点的帧；attach() 时再放行各轴。
  const bool ok =
      ::setsockopt(fd, SOL_CAN_RAW, CAN_RAW_FILTER, nullptr, 0) == 0 &&
      ::setsockopt(fd, SOL_CAN_RAW, CAN_RAW_FD_FRAMES, &enable,
                   sizeof(enable)) == 0 &&
      ::setsockopt(fd, SOL_CAN_RAW, CAN_RAW_ERR_FILTER, &errors,
                   sizeof(errors)) == 0 &&
      ::bind(fd, reinterpret_cast<const sockaddr*>(&address),
             sizeof(address)) == 0;
  return ok ? 0 : errno;
}

}  // namespace

std::expected<int, int> CanBus::open(const char* interface_name) noexcept {
  const int fd =
      ::socket(PF_CAN, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, CAN_RAW);
  if (fd < 0) {
    return std::unexpected(errno);
  }
  if (const int error = configure(fd, interface_name)) {
    ::close(fd);
    return std::unexpected(error);
  }
  return fd;
}

Bus::~Bus() { ::close(fd_); }

bool Bus::wait(std::chrono::nanoseconds timeout) const noexcept {
  if (timeout.count() <= 0) {
    return true;
  }
  const auto seconds = std::chrono::floor<std::chrono::seconds>(timeout);
  const timespec limit{static_cast<time_t>(seconds.count()),
                       static_cast<long>((timeout - seconds).count())};
  pollfd entry{fd_, POLLIN, 0};
  return ::ppoll(&entry, 1, &limit, nullptr) != 0;
}

CanBus::CanBus(int fd) noexcept : Bus(fd) {
  for (std::size_t i = 0; i < kBatch; ++i) {
    buffers_[i] = {&frames_[i], sizeof(frames_[i])};
    messages_[i].msg_hdr.msg_iov = &buffers_[i];
    messages_[i].msg_hdr.msg_iovlen = 1;
  }
}

int CanBus::createAxis(std::uint8_t node, Axis*& out) noexcept {
  // 库以 -fno-exceptions 编译，普通 new 失败会直接终止调用方的进程。
  auto* axis = new (std::nothrow) CanAxis(*this, node);
  if (!axis) {
    return ENOMEM;
  }
  if (const int error = attach(node, *axis)) {
    delete axis;
    return error;
  }
  out = axis;
  return 0;
}

int CanBus::attach(std::uint8_t node, CanAxis& axis) noexcept {
  if (node < 1 || node >= axes_.size()) {
    return EINVAL;
  }
  if (axes_[node]) {
    return EEXIST;
  }
  axes_[node] = &axis;
  // 三类反馈帧的基址只有少数位不同，每根轴用一个掩码即可放行；
  // 同时匹配到的其他基址由 Axis::onFrame() 忽略。
  constexpr canid_t kImpedance = CAN_IMPEDANCE_FEEDBACK_ID_BASE;
  constexpr canid_t kVarying = (kImpedance ^ canid_t{CAN_REPLY_ID_BASE}) |
                               (kImpedance ^ canid_t{CAN_MGMT_REPLY_ID_BASE});
  std::array<can_filter, 128> filters;
  std::size_t count = 0;
  for (canid_t id = 1; id < axes_.size(); ++id) {
    if (axes_[id]) {
      filters[count++] = {
          (kImpedance & ~kVarying) | id,
          (CAN_SFF_MASK & ~kVarying) | CAN_EFF_FLAG | CAN_RTR_FLAG};
    }
  }
  if (::setsockopt(fd_, SOL_CAN_RAW, CAN_RAW_FILTER, filters.data(),
                   static_cast<socklen_t>(count * sizeof(can_filter))) < 0) {
    axes_[node] = nullptr;
    return errno;
  }
  return 0;
}

void CanBus::detach(const CanAxis& axis) noexcept {
  std::ranges::replace(axes_, &axis, nullptr);
}

phasechord_status CanBus::send(const canfd_frame& frame) const noexcept {
  // 急停可能在信号处理函数里发送，须保留被打断代码的 errno。
  const int saved_errno = errno;
  const bool sent =
      ::send(fd_, &frame, CANFD_MTU, MSG_DONTWAIT | MSG_NOSIGNAL) == CANFD_MTU;
  const auto status = sent ? PHASECHORD_OK : statusFromErrno(errno);
  errno = saved_errno;
  return status;
}

phasechord_status CanBus::poll(std::chrono::nanoseconds timeout) noexcept {
  if (!wait(timeout)) {
    return bus_off_ ? PHASECHORD_LINK_DOWN : PHASECHORD_TIMEOUT;
  }
  for (;;) {
    const int count =
        ::recvmmsg(fd_, messages_.data(), kBatch, MSG_DONTWAIT, nullptr);
    if (count < 0) {
      return errno == EAGAIN ? linkStatus() : PHASECHORD_LINK_DOWN;
    }
    const auto now = Clock::now();
    for (int i = 0; i < count; ++i) {
      dispatch(frames_[i], messages_[i].msg_len, now);
    }
    if (count < static_cast<int>(kBatch)) {
      return linkStatus();
    }
  }
}

void CanBus::dispatch(const canfd_frame& frame, std::size_t size,
                      Clock::time_point now) noexcept {
  if (frame.can_id & CAN_ERR_FLAG) {
    // 套接字只订阅了 Bus-Off 与重启两类错误帧。
    bus_off_ = (frame.can_id & CAN_ERR_BUSOFF) != 0;
    return;
  }
  if (size != CANFD_MTU) {
    return;  // 驱动板在 CAN FD 模式下不发经典帧。
  }
  bus_off_ = false;
  if (CanAxis* axis = axes_[frame.can_id & 0x7f]) {
    axis->onFrame(frame.can_id & 0x780, {frame.data, frame.len}, now);
  }
}

}  // namespace phasechord::sdk_core
