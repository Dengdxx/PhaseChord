/** @file axis.cpp
 *  @brief 实现反馈缓存、文本命令结果判定以及启动和停止流程。
 */
#include "axis.hpp"

#include <algorithm>
#include <charconv>
#include <numbers>

#include "communication/can_protocol.h"
#include "names.hpp"
#include "reply_json.hpp"

namespace phasechord::sdk_core {
namespace {

using namespace std::chrono_literals;

constexpr std::string_view kProtocolVersion = "6";
constexpr auto kBridgeTimeout = 1s;
// 固件对实时回执的保留时间，超过它仍没收到就不会再来。
constexpr auto kFeedbackTimeout = 100ms;
constexpr auto kStopInterval = 20ms;

std::int64_t nanoseconds(Clock::time_point time) noexcept {
  return std::chrono::nanoseconds(time.time_since_epoch()).count();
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

void Axis::onMotion(const CanImpedanceFeedback& in, bool setpoint,
                    Clock::time_point now) noexcept {
  onState(in.state, in.fault, now);
  feedback_.motion_at_ns = feedback_.state_at_ns;
  feedback_.position_rad = in.position_rad;
  feedback_.velocity_rad_s = in.velocity_rad_s;
  feedback_.iq_a = in.iq_a;
  feedback_.position_valid = in.position_valid;
  feedback_.velocity_valid = in.velocity_valid;
  feedback_.iq_valid = in.iq_valid;
  if (setpoint) {
    feedback_.setpoint_rejected = !in.accepted;
  }
}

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

// ---- 实时调用 ----

phasechord_status Axis::keepAlive() noexcept {
  return impedanceActive() ? PHASECHORD_INVALID : sendOpcode(CAN_HEARTBEAT, 0);
}

phasechord_status Axis::sendStop() noexcept { return sendOpcode(CAN_STOP, 0); }

phasechord_status Axis::requestFeedback() noexcept {
  if (impedanceActive() && !starting_) {
    return PHASECHORD_INVALID;
  }
  return sendProbe();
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
  if (text.empty() || text.size() >= kCommandCapacity || !printable) {
    return fail(PHASECHORD_INVALID,
                "command must be 1 to 127 printable ASCII characters");
  }
  if (const auto status = transact(text); status != PHASECHORD_OK) {
    reply_[0] = '\0';
    return status;
  }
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
  refresh();  // 按最新状态判断，例如刚急停或触发故障之后。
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
  (void)poll({});  // 先收完旧帧，避免把它们当成这次请求的反馈。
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
    if (poll(left) == PHASECHORD_LINK_DOWN) {
      return fail(PHASECHORD_LINK_DOWN, linkDownText());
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
  if (status == PHASECHORD_REJECTED || status == PHASECHORD_BUSY) {
    return status;
  }
  // 从这里起固件可能已经开桥：没收到回复也按已启动处理，等回复时链路断开也一样。
  mode_ = mode;
  engaged_ = starting_ = true;
  if (status == PHASECHORD_OK) {
    status = confirmStart(kNames[index]);
  }
  starting_ = false;
  if (status != PHASECHORD_OK) {
    // stop 没发出去时轴可能仍在运行，留给 stop() 或析构函数再停。
    engaged_ = sendStop() != PHASECHORD_OK;
  }
  return status;
}

phasechord_status Axis::confirmStart(std::string_view mode_name) noexcept {
  const auto deadline = Clock::now() + kBridgeTimeout;
  do {
    // 命令超时从启动被受理时开始计。阻抗模式的心跳会被拒绝，只能尽快确认。
    if (!impedanceActive()) {
      (void)sendOpcode(CAN_HEARTBEAT, 0);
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
  (void)poll({});
  auto next = Clock::now();
  auto seen = feedback_.state_at_ns;
  for (;;) {
    // stop 可重复受理，定时重发即可同时覆盖丢帧和查询停机进度。
    if (Clock::now() >= next) {
      if (sendStop() == PHASECHORD_LINK_DOWN) {
        return fail(PHASECHORD_LINK_DOWN, linkDownText());
      }
      next += kStopInterval;
    }
    if (poll(kStopInterval) == PHASECHORD_LINK_DOWN) {
      return fail(PHASECHORD_LINK_DOWN, linkDownText());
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
