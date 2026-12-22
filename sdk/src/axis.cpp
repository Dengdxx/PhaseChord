/** @file axis.cpp
 *  @brief 实现实时帧编解码、ISO-TP 文本命令以及启动和停止流程。
 */
#include "axis.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <numbers>

#include "communication/can_impedance.h"
#include "names.hpp"
#include "reply_json.hpp"
extern "C" {
#include "communication/can_protocol.h"
}

namespace phasechord::sdk_core {
namespace {

using namespace std::chrono_literals;

// 线上字段都是小端，发布目标 aarch64 和 x86_64 可以直接按内存表示读写。
static_assert(std::endian::native == std::endian::little);

constexpr std::string_view kProtocolVersion = "6";
constexpr auto kReplyTimeout = 1s;
constexpr auto kBridgeTimeout = 1s;
// 固件对实时回执的保留时间，超过它仍没收到就不会再来。
constexpr auto kFeedbackTimeout = 100ms;
constexpr auto kStopInterval = 20ms;

struct OpcodePayload {
  std::uint8_t opcode;
  std::uint8_t reserved[3];
  float value;
};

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
  const auto bytes = std::bit_cast<std::array<std::uint8_t, 8>>(
      OpcodePayload{opcode, {}, value});
  return makeFrame(0x200u + node, bytes);
}

// 负刚度的阻抗设定：固件必然拒绝它，但仍回传测量值，不改变状态也不刷新命令超时。
// 不能换成全零设定，阻抗模式会受理它并立即失去刚度。
constexpr auto kProbe = std::bit_cast<std::array<std::uint8_t, 20>>(
    std::array{0.0f, 0.0f, -1.0f, 0.0f, 0.0f});

std::int64_t nanoseconds(Clock::time_point time) noexcept {
  return std::chrono::nanoseconds(time.time_since_epoch()).count();
}

std::uint32_t milliseconds(Clock::time_point time) noexcept {
  return static_cast<std::uint32_t>(
      std::chrono::floor<std::chrono::milliseconds>(time.time_since_epoch())
          .count());
}

template <std::size_t N>
void assign(std::array<char, N>& out, std::string_view text) noexcept {
  const auto size = std::min(text.size(), N - 1);
  std::ranges::copy(text.substr(0, size), out.data());
  out[size] = '\0';
}

// 拼接短文本。不用 std::format，它会把 locale 等运行库一并静态链入成品。
// 超出容量的部分被截掉，得到的命令仍长于固件上限，由 exchange() 拒绝。
class Text {
 public:
  template <class... Parts>
  explicit Text(const Parts&... parts) noexcept {
    (append(parts), ...);
  }
  operator std::string_view() const noexcept { return {text_.data(), size_}; }

 private:
  void append(std::string_view part) noexcept {
    const auto count = std::min(part.size(), text_.size() - size_);
    std::ranges::copy(part.substr(0, count), text_.data() + size_);
    size_ += count;
  }
  void append(float value) noexcept {
    std::array<char, 32> digits;
    const auto end =
        std::to_chars(digits.data(), digits.data() + digits.size(), value).ptr;
    append(std::string_view(digits.data(), end));
  }

  std::array<char, 256> text_;
  std::size_t size_ = 0;
};

}  // namespace

Axis::Axis(Bus& bus, std::uint8_t node) noexcept
    : bus_(bus),
      node_(node),
      emergency_stop_(makeOpcodeFrame(node, CAN_ESTOP, 0)) {}

Axis::~Axis() {
  if (engaged_) {
    (void)sendOpcode(CAN_STOP);
  }
  bus_.detach(*this);
}

bool Axis::running() const noexcept {
  switch (feedback_.state) {
    case PHASECHORD_STATE_CURRENT:
    case PHASECHORD_STATE_POSITION:
    case PHASECHORD_STATE_IMPEDANCE:
    case PHASECHORD_STATE_STOPPING:
      return true;
    default:
      return engaged_;
  }
}

// ---- 反馈 ----

void Axis::onState(std::uint8_t state, std::uint8_t fault,
                   Clock::time_point now) noexcept {
  feedback_.state = state;
  feedback_.fault = fault;
  feedback_.state_at_ns = nanoseconds(now);
  if (!starting_ &&
      (state == PHASECHORD_STATE_IDLE || state == PHASECHORD_STATE_FAULT)) {
    engaged_ = false;
  }
}

void Axis::onFrame(std::uint32_t id_base, std::span<const std::uint8_t> data,
                   Clock::time_point now) noexcept {
  switch (id_base) {
    case 0x180: {
      CanImpedanceFeedback in;
      if (data.size() != CAN_IMPEDANCE_FEEDBACK_SIZE ||
          !CanImpedance_DecodeFeedback(data.data(), &in)) {
        return;
      }
      onState(in.state, in.fault, now);
      feedback_.motion_at_ns = feedback_.state_at_ns;
      feedback_.position_rad = in.position_rad;
      feedback_.velocity_rad_s = in.velocity_rad_s;
      feedback_.iq_a = in.iq_a;
      feedback_.position_valid = in.position_valid;
      feedback_.velocity_valid = in.velocity_valid;
      feedback_.iq_valid = in.iq_valid;
      if (!probing_) {
        feedback_.setpoint_rejected = !in.accepted;
      }
      return;
    }
    case 0x280: {
      if (data.size() != 8) {
        return;
      }
      onState(data[0], data[1], now);
      const auto opcode = data[2];
      if (opcode == CAN_IQ || opcode == CAN_MOVE || opcode == CAN_VELOCITY ||
          opcode == CAN_TORQUE_FF) {
        feedback_.setpoint_rejected = data[3] == 0;
      }
      return;
    }
    case 0x380:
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

// ---- 实时调用 ----

phasechord_status Axis::setImpedance(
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

phasechord_status Axis::sendOpcode(std::uint8_t opcode, float value) noexcept {
  if (!std::isfinite(value)) {
    return PHASECHORD_INVALID;
  }
  return bus_.send(makeOpcodeFrame(node_, opcode, value));
}

phasechord_status Axis::keepAlive() noexcept {
  return impedanceActive() ? PHASECHORD_INVALID : sendOpcode(CAN_HEARTBEAT);
}

phasechord_status Axis::requestFeedback() noexcept {
  if (impedanceActive() && !starting_) {
    return PHASECHORD_INVALID;
  }
  probing_ = true;
  return bus_.send(makeFrame(CAN_IMPEDANCE_COMMAND_ID_BASE + node_, kProbe));
}

phasechord_status Axis::emergencyStop() const noexcept {
  return bus_.send(emergency_stop_);
}

// ---- 管理调用 ----

phasechord_status Axis::fail(phasechord_status status,
                             std::string_view text) noexcept {
  assign(error_, text);
  return status;
}

phasechord_status Axis::failWithFault(std::string_view fault) noexcept {
  unsigned code = 0;
  std::from_chars(fault.data(), fault.data() + fault.size(), code);
  return fail(PHASECHORD_REJECTED, Text("axis fault: ", faultName(code)));
}

phasechord_status Axis::exchange(std::string_view text) noexcept {
  error_[0] = reply_[0] = '\0';
  const bool printable =
      std::ranges::all_of(text, [](char c) { return c >= 32 && c < 127; });
  if (text.empty() || text.size() >= command_.size() || !printable) {
    return fail(PHASECHORD_INVALID,
                "command must be 1 to 127 printable ASCII characters");
  }
  assign(command_, text);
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
    reply_[0] = '\0';
    return status;
  }
  return parseReply();
}

phasechord_status Axis::awaitReply() noexcept {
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
        frame.can_id = 0x300u + node_;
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

phasechord_status Axis::parseReply() noexcept {
  std::size_t size = 0;
  (void)IsoTp_RxData(&transport_, &size);
  while (size > 0 && reply_[size - 1] == '\n') {
    --size;
  }
  reply_[size] = '\0';
  const auto ok = replyField(reply_.data(), "ok");
  if (ok == "true") {
    return PHASECHORD_OK;
  }
  if (ok == "false") {
    return fail(PHASECHORD_REJECTED,
                replyField(reply_.data(), "error").value_or("rejected"));
  }
  return fail(PHASECHORD_PROTOCOL, "malformed reply");
}

phasechord_status Axis::command(std::string_view text) noexcept {
  (void)bus_.poll({});  // 按最新状态判断，例如刚急停或触发故障之后。
  if (running()) {
    reply_[0] = '\0';
    return fail(PHASECHORD_BUSY, "axis is running");
  }
  return exchange(text);
}

phasechord_status Axis::connect() noexcept {
  if (engaged_) {
    reply_[0] = '\0';
    return fail(PHASECHORD_BUSY, "axis is running");
  }
  if (const auto status = exchange("info"); status != PHASECHORD_OK) {
    return status;
  }
  const auto version = replyField(reply_.data(), "fw").value_or("missing");
  if (version != kProtocolVersion) {
    return fail(PHASECHORD_PROTOCOL, Text("firmware protocol ", version,
                                          ", SDK needs ", kProtocolVersion));
  }
  return awaitMotion();
}

phasechord_status Axis::getParameter(std::string_view key,
                                     double& value) noexcept {
  if (const auto status = command(Text("get ", key)); status != PHASECHORD_OK) {
    return status;
  }
  const auto text = replyField(reply_.data(), "value").value_or("");
  const auto [end, error] =
      std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc{} || end != text.data() + text.size()) {
    return fail(PHASECHORD_PROTOCOL, "malformed reply");
  }
  return PHASECHORD_OK;
}

phasechord_status Axis::setParameter(std::string_view key,
                                     double value) noexcept {
  // 固件以 float32 解析；非有限值会以 inf 或 nan 文本送出并被拒绝。
  return command(Text("set ", key, " ", static_cast<float>(value)));
}

phasechord_status Axis::setReference(double position_rad) noexcept {
  const auto turns = static_cast<float>(position_rad / (2 * std::numbers::pi));
  return command(Text("reference ", turns));
}

phasechord_status Axis::awaitMotion() noexcept {
  (void)bus_.poll({});  // 先收完旧帧，避免把它们当成这次请求的反馈。
  const auto before = feedback_.motion_at_ns;
  if (const auto status = requestFeedback(); status != PHASECHORD_OK) {
    return fail(status, "cannot send feedback request");
  }
  const auto deadline = Clock::now() + kFeedbackTimeout;
  while (feedback_.motion_at_ns == before) {
    const auto left = deadline - Clock::now();
    if (left <= 0ns) {
      return fail(PHASECHORD_TIMEOUT, "no position feedback from the board");
    }
    if (bus_.poll(left) == PHASECHORD_LINK_DOWN) {
      return fail(PHASECHORD_LINK_DOWN, "CAN interface is down or bus-off");
    }
  }
  return PHASECHORD_OK;
}

phasechord_status Axis::start(phasechord_mode mode) noexcept {
  constexpr std::array<std::string_view, 3> kNames{"current", "position",
                                                   "impedance"};
  const auto index = static_cast<std::size_t>(mode);
  if (index >= kNames.size()) {
    reply_[0] = '\0';
    return fail(PHASECHORD_INVALID, "unknown mode");
  }
  auto status = command(Text("start ", kNames[index]));
  if (status == PHASECHORD_REJECTED || status == PHASECHORD_BUSY ||
      status == PHASECHORD_LINK_DOWN) {
    return status;
  }
  // 从这里起固件可能已经开桥：没收到回复也按已启动处理。
  mode_ = mode;
  engaged_ = starting_ = true;
  if (status == PHASECHORD_OK) {
    status = confirmStart(kNames[index]);
  }
  starting_ = false;
  if (status != PHASECHORD_OK) {
    // stop 没发出去时轴可能仍在运行，留给 stop() 或析构函数再停。
    engaged_ = sendOpcode(CAN_STOP) != PHASECHORD_OK;
  }
  return status;
}

phasechord_status Axis::confirmStart(std::string_view mode_name) noexcept {
  const auto deadline = Clock::now() + kBridgeTimeout;
  do {
    // 命令超时从启动被受理时开始计。阻抗模式的心跳会被拒绝，只能尽快确认。
    if (!impedanceActive()) {
      (void)sendOpcode(CAN_HEARTBEAT);
    }
    if (const auto status = exchange("status"); status != PHASECHORD_OK) {
      return status;
    }
    if (replyField(reply_.data(), "state") != mode_name) {
      return failWithFault(replyField(reply_.data(), "fault").value_or("0"));
    }
    if (replyField(reply_.data(), "pwm") == "1") {
      return awaitMotion();
    }
  } while (Clock::now() < deadline);
  return fail(PHASECHORD_TIMEOUT, "bridge did not turn on");
}

phasechord_status Axis::stop(std::chrono::nanoseconds timeout) noexcept {
  reply_[0] = '\0';
  const auto deadline = Clock::now() + timeout;
  (void)bus_.poll({});
  auto next = Clock::now();
  auto seen = feedback_.state_at_ns;
  for (;;) {
    // stop 可重复受理，定时重发即可同时覆盖丢帧和查询停机进度。
    if (Clock::now() >= next) {
      if (sendOpcode(CAN_STOP) == PHASECHORD_LINK_DOWN) {
        return fail(PHASECHORD_LINK_DOWN, "CAN interface is down");
      }
      next += kStopInterval;
    }
    if (bus_.poll(kStopInterval) == PHASECHORD_LINK_DOWN) {
      return fail(PHASECHORD_LINK_DOWN, "CAN interface is down or bus-off");
    }
    if (feedback_.state_at_ns != seen) {
      seen = feedback_.state_at_ns;
      if (feedback_.state == PHASECHORD_STATE_IDLE) {
        break;
      }
      if (feedback_.state == PHASECHORD_STATE_FAULT) {
        return fail(PHASECHORD_REJECTED,
                    Text("axis fault: ", faultName(feedback_.fault)));
      }
    }
    if (Clock::now() >= deadline) {
      return fail(PHASECHORD_TIMEOUT, "axis did not reach idle");
    }
  }
  // 不按剩余期限截短这次等待：提前放弃会让迟到的回复混进下一条命令。
  if (const auto status = exchange("status"); status != PHASECHORD_OK) {
    return status;
  }
  if (replyField(reply_.data(), "pwm") != "0" ||
      replyField(reply_.data(), "armed") != "0") {
    return fail(PHASECHORD_PROTOCOL, "bridge still on after stop");
  }
  return PHASECHORD_OK;
}

}  // namespace phasechord::sdk_core
