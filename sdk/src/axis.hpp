/** @file axis.hpp
 *  @brief 单轴的线上编解码、反馈缓存和管理命令流程。
 */
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <span>
#include <string_view>

#include "bus.hpp"
#include "communication/isotp.h"
#include "phasechord/sdk.h"

namespace phasechord::sdk_core {

/** 公开语义见 sdk.h 中的同名函数。缓冲都在对象内，构造之后不再申请内存。 */
class Axis {
 public:
  Axis(Bus& bus, std::uint8_t node) noexcept;
  ~Axis();
  Axis(const Axis&) = delete;
  Axis& operator=(const Axis&) = delete;

  phasechord_status connect() noexcept;
  phasechord_status command(std::string_view text) noexcept;
  phasechord_status getParameter(std::string_view key, double& value) noexcept;
  phasechord_status setParameter(std::string_view key, double value) noexcept;
  phasechord_status setReference(double position_rad) noexcept;
  phasechord_status start(phasechord_mode mode) noexcept;
  phasechord_status stop(std::chrono::nanoseconds timeout) noexcept;
  const char* error() const noexcept { return error_.data(); }
  const char* reply() const noexcept { return reply_.data(); }

  phasechord_status setImpedance(
      const phasechord_impedance_target& target) noexcept;
  /** 发送 0x200 命令；value 为非有限值时返回 PHASECHORD_INVALID。 */
  phasechord_status sendOpcode(std::uint8_t opcode, float value = 0) noexcept;
  phasechord_status keepAlive() noexcept;
  phasechord_status requestFeedback() noexcept;
  phasechord_status emergencyStop() const noexcept;
  const phasechord_feedback& feedback() const noexcept { return feedback_; }

  void onFrame(std::uint32_t id_base, std::span<const std::uint8_t> data,
               Clock::time_point now) noexcept;

 private:
  bool running() const noexcept;
  bool impedanceActive() const noexcept {
    return engaged_ && mode_ == PHASECHORD_MODE_IMPEDANCE;
  }
  void onState(std::uint8_t state, std::uint8_t fault,
               Clock::time_point now) noexcept;
  phasechord_status fail(phasechord_status status,
                         std::string_view text) noexcept;
  phasechord_status failWithFault(std::string_view fault) noexcept;
  /** 发送一条命令并等待完整回复，不检查轴是否在运行。 */
  phasechord_status exchange(std::string_view text) noexcept;
  phasechord_status awaitReply() noexcept;
  phasechord_status parseReply() noexcept;
  phasechord_status confirmStart(std::string_view mode_name) noexcept;
  phasechord_status awaitMotion() noexcept;

  Bus& bus_;
  const std::uint8_t node_;
  const canfd_frame emergency_stop_;
  phasechord_feedback feedback_{};
  phasechord_mode mode_ = PHASECHORD_MODE_CURRENT;
  // 本对象启动了闭环，且还没看到它结束。
  bool engaged_ = false;
  // start() 进行中，此时的空闲状态可能早于启动。
  bool starting_ = false;
  // 最近一帧 0x100 是探测，它必然被拒，不算设定值被拒。
  bool probing_ = false;
  bool exchanging_ = false;
  IsoTp transport_{};
  // 命令和回复容量与固件一致：127 字节命令，1536 字节回复，另加结尾 NUL。
  std::array<char, 128> command_{};
  std::array<char, 1537> reply_{};
  std::array<char, 128> error_{};
};

}  // namespace phasechord::sdk_core
