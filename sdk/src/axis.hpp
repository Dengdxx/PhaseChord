/** @file axis.hpp
 *  @brief 单轴中与传输无关的部分：反馈缓存、文本命令结果和启停流程。
 */
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <string_view>

#include "bus.hpp"
#include "communication/can_impedance.h"
#include "phasechord/sdk.h"

namespace phasechord::sdk_core {

/** 公开语义见 sdk.h 中的同名函数。缓冲都在对象内，构造之后不再申请内存。
 *
 *  派生类实现一种传输，并在自己的析构函数里停机：基类析构时虚函数已不可用。
 */
class Axis {
 public:
  Axis() = default;
  virtual ~Axis() = default;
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

  virtual phasechord_status setImpedance(
      const phasechord_impedance_target& target) noexcept = 0;
  /** 发送一个实时命令，opcode 见 can_protocol.h，位置类参数单位为圈；value
   *  为非有限值时返回 PHASECHORD_INVALID。 */
  virtual phasechord_status sendOpcode(std::uint8_t opcode,
                                       float value) noexcept = 0;
  phasechord_status keepAlive() noexcept;
  phasechord_status requestFeedback() noexcept;
  virtual phasechord_status emergencyStop() const noexcept = 0;
  const phasechord_feedback& feedback() const noexcept { return feedback_; }

 protected:
  // 命令和回复容量与固件一致：127 字节命令，1536 字节回复，另加结尾 NUL。
  static constexpr std::size_t kCommandCapacity = 128;
  static constexpr std::size_t kReplyCapacity = 1537;

  /** 收帧并更新反馈缓存，语义同 phasechord_bus_poll()。 */
  virtual phasechord_status poll(std::chrono::nanoseconds timeout) noexcept = 0;
  /** 连接前丢弃链路上残留的数据。 */
  virtual phasechord_status synchronize() noexcept { return PHASECHORD_OK; }
  /** 使反馈缓存跟上此前发出的命令，之后按状态决定能否执行管理命令。 */
  virtual void refresh() noexcept { (void)poll({}); }
  /** 请求一次位置、速度和 Iq，不改变轴状态。 */
  virtual phasechord_status sendProbe() noexcept = 0;
  /** 发送停机请求，并让板子回报状态。 */
  virtual phasechord_status sendStop() noexcept;
  /** 发送一条已校验的文本命令，把回复写入 reply_，不含换行，以 NUL 结尾。 */
  virtual phasechord_status transact(std::string_view text) noexcept = 0;
  virtual const char* linkDownText() const noexcept = 0;

  bool engaged() const noexcept { return engaged_; }
  void onState(std::uint8_t state, std::uint8_t fault,
               Clock::time_point now) noexcept;
  /** setpoint 为真表示这是设定值的回执，同时更新 setpoint_rejected。 */
  void onMotion(const CanImpedanceFeedback& in, bool setpoint,
                Clock::time_point now) noexcept;
  void onSetpoint(bool accepted) noexcept {
    feedback_.setpoint_rejected = !accepted;
  }
  phasechord_status fail(phasechord_status status,
                         std::string_view text) noexcept;

  std::array<char, kReplyCapacity> reply_{};

 private:
  bool running() const noexcept;
  bool impedanceActive() const noexcept {
    return engaged_ && mode_ == PHASECHORD_MODE_IMPEDANCE;
  }
  phasechord_status failWithFault(std::string_view fault) noexcept;
  /** 发送一条命令并等待完整回复，不检查轴是否在运行。 */
  phasechord_status exchange(std::string_view text) noexcept;
  phasechord_status confirmStart(std::string_view mode_name) noexcept;
  phasechord_status awaitMotion() noexcept;

  phasechord_feedback feedback_{};
  phasechord_mode mode_ = PHASECHORD_MODE_CURRENT;
  // 本对象启动了闭环，且还没看到它结束。
  bool engaged_ = false;
  // start() 进行中，此时的空闲状态可能早于启动。
  bool starting_ = false;
  std::array<char, 128> error_{};
};

}  // namespace phasechord::sdk_core
