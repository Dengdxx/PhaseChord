/** @file can_axis.hpp
 *  @brief 经 CAN FD 控制一根轴：实时帧编解码和 ISO-TP 文本命令。
 */
#pragma once

#include <linux/can.h>

#include <span>

#include "axis.hpp"
#include "bus.hpp"
#include "communication/isotp.h"

namespace phasechord::sdk_core {

class CanAxis final : public Axis {
 public:
  CanAxis(CanBus& bus, std::uint8_t node) noexcept;
  ~CanAxis() override;

  phasechord_status setImpedance(
      const phasechord_impedance_target& target) noexcept override;
  phasechord_status sendOpcode(std::uint8_t opcode,
                               float value) noexcept override;
  phasechord_status emergencyStop() const noexcept override;

  void onFrame(std::uint32_t id_base, std::span<const std::uint8_t> data,
               Clock::time_point now) noexcept;

 private:
  phasechord_status poll(std::chrono::nanoseconds timeout) noexcept override;
  phasechord_status sendProbe() noexcept override;
  phasechord_status transact(std::string_view text) noexcept override;
  const char* linkDownText() const noexcept override {
    return "CAN interface is down or bus-off";
  }
  phasechord_status awaitReply() noexcept;

  CanBus& bus_;
  const std::uint8_t node_;
  const canfd_frame emergency_stop_;
  // 最近一帧阻抗设定是探测，它必然被拒，不算设定值被拒。
  bool probing_ = false;
  bool exchanging_ = false;
  IsoTp transport_{};
  std::array<char, kCommandCapacity> command_{};
};

}  // namespace phasechord::sdk_core
