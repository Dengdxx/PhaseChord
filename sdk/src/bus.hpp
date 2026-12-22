/** @file bus.hpp
 *  @brief 总线基类，以及 SocketCAN 收发与按节点分派。
 */
#pragma once

#include <linux/can.h>
#include <sys/socket.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>

#include "phasechord/sdk.h"

namespace phasechord::sdk_core {

using Clock = std::chrono::steady_clock;

class Axis;
class CanAxis;

/** 一条到驱动板的链路，拥有描述符。公开语义见 sdk.h 的 phasechord_bus。 */
class Bus {
 public:
  virtual ~Bus();
  Bus(const Bus&) = delete;
  Bus& operator=(const Bus&) = delete;

  int fd() const noexcept { return fd_; }
  virtual phasechord_status poll(std::chrono::nanoseconds timeout) noexcept = 0;
  /** 创建本总线上的轴。成功返回 0 并写入 out，由调用方 delete；否则返回
   *  errno。 */
  virtual int createAxis(std::uint8_t node, Axis*& out) noexcept = 0;

 protected:
  explicit Bus(int fd) noexcept : fd_(fd) {}
  /** timeout 大于 0 时等描述符有事件，期满仍没有返回 false。 */
  bool wait(std::chrono::nanoseconds timeout) const noexcept;

  const int fd_;
};

class CanBus final : public Bus {
 public:
  /** 打开接口，返回可交给构造函数的非阻塞描述符，失败时为 errno。 */
  static std::expected<int, int> open(const char* interface_name) noexcept;

  explicit CanBus(int fd) noexcept;

  int createAxis(std::uint8_t node, Axis*& out) noexcept override;
  /** 登记 axis 并放行其回复帧。返回 0 或 errno。 */
  int attach(std::uint8_t node, CanAxis& axis) noexcept;
  void detach(const CanAxis& axis) noexcept;

  /** 异步信号安全。 */
  phasechord_status send(const canfd_frame& frame) const noexcept;
  phasechord_status poll(std::chrono::nanoseconds timeout) noexcept override;

 private:
  // 一次系统调用最多取回的帧数，够 4 根轴同周期的回执加管理帧。
  static constexpr std::size_t kBatch = 8;

  phasechord_status linkStatus() const noexcept {
    return bus_off_ ? PHASECHORD_LINK_DOWN : PHASECHORD_OK;
  }
  void dispatch(const canfd_frame& frame, std::size_t size,
                Clock::time_point now) noexcept;

  bool bus_off_ = false;
  std::array<CanAxis*, 128> axes_{};
  std::array<canfd_frame, kBatch> frames_{};
  std::array<iovec, kBatch> buffers_{};
  std::array<mmsghdr, kBatch> messages_{};
};

}  // namespace phasechord::sdk_core
