/** @file can_axis.cpp
 *  @brief 实现实时帧编解码和 ISO-TP 文本命令。
 */
#include "can_axis.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

#include "communication/can_protocol.h"

namespace phasechord::sdk_core {
namespace {

using namespace std::chrono_literals;

// 线上字段都是小端，发布目标 aarch64 和 x86_64 可以直接按内存表示读写。
static_assert(std::endian::native == std::endian::little);

constexpr auto kReplyTimeout = 1s;

canfd_frame makeFrame(std::uint32_t id,
                      std::span<const std::uint8_t> data) noexcept {
  canfd_frame frame{};
  frame.can_id = id;
  frame.len = static_cast<std::uint8_t>(data.size());
  frame.flags = CANFD_BRS;
  std::ranges::copy(data, frame.data);
  return frame;
}

canfd_frame makeOpcodeFrame(std::uint8_t node, std::uint8_t opcode,
                            float value) noexcept {
  std::array<std::uint8_t, CAN_COMMAND_SIZE> bytes;
  Can_Encode(opcode, value, bytes.data());
  return makeFrame(CAN_COMMAND_ID_BASE + node, bytes);
}

// 负刚度的阻抗设定：固件必然拒绝它，但仍回传测量值，不改变状态也不刷新命令超时。
// 不能换成全零设定，阻抗模式会受理它并立即失去刚度。
constexpr auto kProbe = std::bit_cast<std::array<std::uint8_t, 20>>(
    std::array{0.0f, 0.0f, -1.0f, 0.0f, 0.0f});

std::uint32_t milliseconds(Clock::time_point time) noexcept {
  return static_cast<std::uint32_t>(
      std::chrono::floor<std::chrono::milliseconds>(time.time_since_epoch())
          .count());
}

}  // namespace

CanAxis::CanAxis(CanBus& bus, std::uint8_t node) noexcept
    : bus_(bus),
      node_(node),
      emergency_stop_(makeOpcodeFrame(node, CAN_ESTOP, 0)) {}

CanAxis::~CanAxis() {
  if (engaged()) {
    (void)sendOpcode(CAN_STOP, 0);
  }
  bus_.detach(*this);
}

phasechord_status CanAxis::poll(std::chrono::nanoseconds timeout) noexcept {
  return bus_.poll(timeout);
}

void CanAxis::onFrame(std::uint32_t id_base, std::span<const std::uint8_t> data,
                      Clock::time_point now) noexcept {
  switch (id_base) {
    case CAN_IMPEDANCE_FEEDBACK_ID_BASE: {
      CanImpedanceFeedback in;
      if (data.size() != CAN_IMPEDANCE_FEEDBACK_SIZE ||
          !CanImpedance_DecodeFeedback(data.data(), &in)) {
        return;
      }
      onMotion(in, !probing_, now);
      return;
    }
    case CAN_REPLY_ID_BASE: {
      if (data.size() != 8) {
        return;
      }
      onState(data[0], data[1], now);
      const auto opcode = data[2];
      if (opcode == CAN_IQ || opcode == CAN_MOVE || opcode == CAN_VELOCITY ||
          opcode == CAN_TORQUE_FF) {
        onSetpoint(data[3] != 0);
      }
      return;
    }
    case CAN_MGMT_REPLY_ID_BASE:
      if (exchanging_ && !data.empty()) {
        (void)IsoTp_OnFrame(&transport_, data.data(),
                            static_cast<std::uint8_t>(data.size()),
                            milliseconds(now));
      }
      return;
    default:
      return;
  }
}

phasechord_status CanAxis::setImpedance(
    const phasechord_impedance_target& target) noexcept {
  const CanImpedanceCommand command{
      target.position_rad, target.velocity_rad_s, target.stiffness_nm_per_rad,
      target.damping_nm_s_per_rad, target.torque_ff_nm};
  std::array<std::uint8_t, CAN_IMPEDANCE_COMMAND_SIZE> data;
  if (!CanImpedance_EncodeCommand(&command, data.data())) {
    return PHASECHORD_INVALID;
  }
  probing_ = false;
  return bus_.send(makeFrame(CAN_IMPEDANCE_COMMAND_ID_BASE + node_, data));
}

phasechord_status CanAxis::sendOpcode(std::uint8_t opcode,
                                      float value) noexcept {
  if (!std::isfinite(value)) {
    return PHASECHORD_INVALID;
  }
  return bus_.send(makeOpcodeFrame(node_, opcode, value));
}

phasechord_status CanAxis::sendProbe() noexcept {
  probing_ = true;
  return bus_.send(makeFrame(CAN_IMPEDANCE_COMMAND_ID_BASE + node_, kProbe));
}

phasechord_status CanAxis::emergencyStop() const noexcept {
  return bus_.send(emergency_stop_);
}

phasechord_status CanAxis::transact(std::string_view text) noexcept {
  std::ranges::copy(text, command_.data());
  const IsoTpConfig config{
      .rx_buffer = reinterpret_cast<std::uint8_t*>(reply_.data()),
      .rx_capacity = reply_.size() - 1,
      .rx_block_size = 0,
      .rx_stmin = 0,
      .rx_timeout_ms = 0,  // 整条命令统一由 kReplyTimeout 限时。
      .fc_timeout_ms = 0,
      .tx_dl = ISOTP_MAX_FRAME_SIZE};
  IsoTp_Init(&transport_, &config);
  (void)IsoTp_Send(&transport_,
                   reinterpret_cast<const std::uint8_t*>(command_.data()),
                   text.size());
  exchanging_ = true;
  const auto status = awaitReply();
  exchanging_ = false;
  if (status != PHASECHORD_OK) {
    return status;
  }
  std::size_t size = 0;
  (void)IsoTp_RxData(&transport_, &size);
  while (size > 0 && reply_[size - 1] == '\n') {
    --size;
  }
  reply_[size] = '\0';
  return PHASECHORD_OK;
}

phasechord_status CanAxis::awaitReply() noexcept {
  // 分片出错时也等到期限为止：板子可能还在发旧回复的剩余分片，提前返回会让它们
  // 混进下一次传输。
  const auto deadline = Clock::now() + kReplyTimeout;
  canfd_frame frame{};  // 队列暂满时留待下一轮重发，len 为 0 表示没有待发帧。
  for (;;) {
    const auto now = Clock::now();
    if (now >= deadline) {
      return fail(PHASECHORD_TIMEOUT, "no complete reply from the board");
    }
    for (;;) {
      if (frame.len == 0) {
        frame.can_id = CAN_MGMT_COMMAND_ID_BASE + node_;
        frame.flags = CANFD_BRS;
        if (!IsoTp_NextTxFrame(&transport_, milliseconds(now), frame.data,
                               &frame.len)) {
          break;
        }
      }
      const auto sent = bus_.send(frame);
      if (sent == PHASECHORD_LINK_DOWN) {
        return fail(sent, "CAN interface is down");
      }
      if (sent != PHASECHORD_OK) {
        break;
      }
      frame.len = 0;
    }
    if (bus_.poll(frame.len ? 1ms : 10ms) == PHASECHORD_LINK_DOWN) {
      return fail(PHASECHORD_LINK_DOWN, "CAN interface is down or bus-off");
    }
    if (IsoTp_RxReady(&transport_)) {
      return PHASECHORD_OK;
    }
  }
}

}  // namespace phasechord::sdk_core
