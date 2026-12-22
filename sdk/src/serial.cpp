/** @file serial.cpp
 *  @brief 实现串口的打开与收发、文本实时命令以及回执的认领和对齐。
 */
#include "serial.hpp"

#include <asm/termbits.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <new>

#include "communication/can_protocol.h"
#include "names.hpp"
#include "reply_json.hpp"
#include "text.hpp"

namespace phasechord::sdk_core {
namespace {

using namespace std::chrono_literals;

constexpr auto kReplyTimeout = 1s;
// 实时命令的回执超过这么久没到即视为丢失，远大于正常的串口往返时间。
constexpr auto kLostTimeout = 100ms;
// 持续发送时回执错位不会表现为超时，靠定期标记发现。
constexpr auto kCheckInterval = 100ms;
constexpr auto kRefreshTimeout = 100ms;

// 标记轮流使用不同的键，迟到的旧标记回执不会被认成新的。板子长时间不回复时重发
// 间隔逐次加倍，键用完一轮要数秒。
constexpr std::array<std::string_view, 8> kMarkerKeys{"pole_pairs",
                                                      "bus_voltage_v",
                                                      "current_limit_a",
                                                      "command_timeout_ms",
                                                      "trip_current_a",
                                                      "torque_limit_nm",
                                                      "velocity_limit_turns_s",
                                                      "phase_resistance_ohm"};

// 负刚度的阻抗设定：固件必然拒绝它，但仍回传测量值，不改变状态也不刷新命令超时。
constexpr std::string_view kProbeLine = "impedance 0 0 -1 0 0\n";

// 固件在行损坏或超长时的回复，此时无法知道丢了几条命令。
constexpr std::string_view kReceiveError = "receive error or long line; retry";

/** 判断整行是否恰好是一个 JSON 对象。丢字节后两行可能连成一行。固件回复的字符串
 *  里没有花括号。 */
bool wholeObject(std::string_view text) noexcept {
  int depth = 0;
  for (std::size_t i = 0; i < text.size() && text.front() == '{'; ++i) {
    if (text[i] == '{') {
      ++depth;
    } else if (text[i] == '}' && --depth == 0) {
      return i + 1 == text.size();
    }
  }
  return false;
}

template <class T>
bool parseNumber(std::string_view json, std::string_view key, T& out) noexcept {
  const auto text = replyField(json, key).value_or("");
  const auto [end, error] =
      std::from_chars(text.data(), text.data() + text.size(), out);
  return error == std::errc{} && end == text.data() + text.size();
}

/** 解析 impedance 命令的回复。 */
bool parseMotion(std::string_view json, CanImpedanceFeedback& out) noexcept {
  const auto state = std::ranges::find(
      kStateNames, replyField(json, "state").value_or(""),
      [](const char* name) { return std::string_view(name); });
  const auto valid = replyField(json, "valid").value_or("");
  unsigned fault = 0;
  if (state == kStateNames.end() || valid.size() != 7 ||
      !parseNumber(json, "fault", fault) ||
      !parseNumber(json, "q", out.position_rad) ||
      !parseNumber(json, "omega", out.velocity_rad_s) ||
      !parseNumber(json, "iq", out.iq_a)) {
    return false;
  }
  out.state = static_cast<std::uint8_t>(state - kStateNames.begin());
  out.fault = static_cast<std::uint8_t>(fault);
  // 形如 [1,1,0]。
  out.position_valid = valid[1] == '1';
  out.velocity_valid = valid[3] == '1';
  out.iq_valid = valid[5] == '1';
  out.accepted = replyField(json, "ok") == "true";
  return true;
}

}  // namespace

// ---- 端口 ----

std::expected<int, int> SerialBus::open(const char* path) noexcept {
  const int fd = ::open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) {
    return std::unexpected(errno);
  }
  // 直接用内核接口。glibc 2.42 改了波特率常量的取值，按新头文件编译、链接旧版
  // 符号的预编译包会因 cfsetispeed() 返回 EINVAL。
  struct termios settings{};
  if (::ioctl(fd, TCGETS, &settings) == 0) {
    // 原始模式：不做任何输入输出转换、回显和流控。
    settings.c_iflag = settings.c_oflag = settings.c_lflag = 0;
    settings.c_cflag = B921600 | CS8 | CLOCAL | CREAD;
    // 没有数据时 read() 返回 EAGAIN，返回 0 只表示端口已挂断。
    settings.c_cc[VMIN] = 1;
    settings.c_cc[VTIME] = 0;
    if (::ioctl(fd, TCSETS, &settings) == 0 &&
        ::ioctl(fd, TCFLSH, TCIOFLUSH) == 0) {
      return fd;
    }
  }
  const int error = errno;
  ::close(fd);
  return std::unexpected(error);
}

int SerialBus::createAxis(std::uint8_t node, Axis*& out) noexcept {
  if (node != 0) {
    return EINVAL;
  }
  if (axis_) {
    return EEXIST;
  }
  auto* axis = new (std::nothrow) SerialAxis(*this);
  if (!axis) {
    return ENOMEM;
  }
  axis_ = axis;
  out = axis;
  return 0;
}

void SerialBus::detach(const SerialAxis& axis) noexcept {
  if (axis_ == &axis) {
    axis_ = nullptr;
  }
}

phasechord_status SerialBus::send(std::string_view line) noexcept {
  if (link_down_) {
    return PHASECHORD_LINK_DOWN;
  }
  const auto written = ::write(fd_, line.data(), line.size());
  if (written == static_cast<ssize_t>(line.size())) {
    return PHASECHORD_OK;
  }
  if (written >= 0 || errno == EAGAIN || errno == EINTR) {
    return PHASECHORD_BUSY;
  }
  link_down_ = true;
  return PHASECHORD_LINK_DOWN;
}

phasechord_status SerialBus::sendUrgent(std::string_view line) const noexcept {
  // 可能在信号处理函数里调用，须保留被打断代码的 errno。
  const int saved_errno = errno;
  auto status = PHASECHORD_OK;
  for (int waits = 0; !line.empty();) {
    const auto written = ::write(fd_, line.data(), line.size());
    if (written > 0) {
      line.remove_prefix(static_cast<std::size_t>(written));
      continue;
    }
    if (written < 0 && errno != EAGAIN && errno != EINTR) {
      status = PHASECHORD_LINK_DOWN;
      break;
    }
    // 缓冲已满，或另一线程正在写同一端口（非阻塞的 tty 此时返回 EAGAIN）。
    if (++waits > 100) {
      status = PHASECHORD_BUSY;
      break;
    }
    const timespec pause{0, 1'000'000};
    ::nanosleep(&pause, nullptr);
  }
  errno = saved_errno;
  return status;
}

phasechord_status SerialBus::poll(std::chrono::nanoseconds timeout) noexcept {
  const bool ready = wait(timeout);
  std::array<char, 256> buffer;
  while (ready && !link_down_) {
    const auto size = ::read(fd_, buffer.data(), buffer.size());
    if (size < 0 && (errno == EAGAIN || errno == EINTR)) {
      break;
    }
    if (size <= 0) {
      link_down_ = true;
      break;
    }
    const auto now = Clock::now();
    for (ssize_t i = 0; i < size; ++i) {
      if (const auto line = lines_.push(buffer[i]); line && axis_) {
        axis_->onLine(*line, now);
      }
    }
    if (size < static_cast<ssize_t>(buffer.size())) {
      break;
    }
  }
  if (axis_) {
    axis_->onIdle(Clock::now());
  }
  if (link_down_) {
    return PHASECHORD_LINK_DOWN;
  }
  return ready ? PHASECHORD_OK : PHASECHORD_TIMEOUT;
}

// ---- 实时调用 ----

SerialAxis::SerialAxis(SerialBus& bus) noexcept
    : bus_(bus), resync_timeout_(kLostTimeout) {}

SerialAxis::~SerialAxis() {
  if (engaged()) {
    // 回执无需认领；开头的控制字符让固件丢弃可能残留的半行。
    (void)bus_.sendUrgent("\x03\nstop\n");
  }
  bus_.detach(*this);
}

phasechord_status SerialAxis::setImpedance(
    const phasechord_impedance_target& target) noexcept {
  const CanImpedanceCommand command{
      target.position_rad, target.velocity_rad_s, target.stiffness_nm_per_rad,
      target.damping_nm_s_per_rad, target.torque_ff_nm};
  // 参数要求与 CAN 一致，直接借用其编码函数的检查。
  std::array<std::uint8_t, CAN_IMPEDANCE_COMMAND_SIZE> unused;
  if (!CanImpedance_EncodeCommand(&command, unused.data())) {
    return PHASECHORD_INVALID;
  }
  return post(
      Kind::kImpedance,
      Text("impedance ", command.position_rad, " ", command.velocity_rad_s, " ",
           command.stiffness_nm_per_rad, " ", command.damping_nm_s_per_rad, " ",
           command.feedforward_torque_nm, "\n"));
}

phasechord_status SerialAxis::sendOpcode(std::uint8_t opcode,
                                         float value) noexcept {
  if (!std::isfinite(value)) {
    return PHASECHORD_INVALID;
  }
  switch (opcode) {
    case CAN_IQ:
      return post(Kind::kSetpoint, Text("iq ", value, "\n"));
    case CAN_VELOCITY:
      return post(Kind::kSetpoint, Text("velocity ", value, "\n"));
    case CAN_MOVE:
      return post(Kind::kSetpoint, Text("move ", value, "\n"));
    case CAN_TORQUE_FF:
      return post(Kind::kSetpoint, Text("torque_ff ", value, "\n"));
    case CAN_HEARTBEAT:
      return post(Kind::kPlain, "ping\n");
    case CAN_STOP:
      return post(Kind::kPlain, "stop\n");
    default:
      return PHASECHORD_INVALID;
  }
}

phasechord_status SerialAxis::sendProbe() noexcept {
  return post(Kind::kProbe, kProbeLine);
}

phasechord_status SerialAxis::sendStop() noexcept {
  // stop 的回执不带状态，另读一次。
  const auto status = sendOpcode(CAN_STOP, 0);
  (void)sendProbe();
  return status;
}

phasechord_status SerialAxis::emergencyStop() const noexcept {
  // 前导换行结束可能残留的半行，让 estop 独立成行。
  const auto status = bus_.sendUrgent("\nestop\n");
  if (status == PHASECHORD_OK) {
    emergency_stops_.fetch_add(1);
  }
  return status;
}

phasechord_status SerialAxis::post(Kind kind, std::string_view line) noexcept {
  if (bus_.linkDown()) {
    return PHASECHORD_LINK_DOWN;
  }
  // 对齐期间不清楚固件缓冲里还积压多少，暂停发送。心跳和停机很短，且启动失败时
  // 须能立即停机，故不受此限。
  const bool resyncing =
      kind != Kind::kPlain && count_ > 0 && pending_[0].kind == Kind::kResync;
  const auto commands = std::count_if(
      pending_.begin(), pending_.begin() + count_,
      [](const Pending& entry) { return entry.kind < Kind::kCheck; });
  if (resyncing || static_cast<std::size_t>(commands) >= kPendingLimit) {
    return PHASECHORD_BUSY;
  }
  const auto status = bus_.send(line);
  if (status == PHASECHORD_OK) {
    push(kind, 0);
  }
  return status;
}

// ---- 回执 ----

void SerialAxis::push(Kind kind, std::uint8_t key) noexcept {
  const auto now = Clock::now();
  if (count_ == 0) {
    aligned_at_ = now;
  }
  // post() 的上限和对齐时清空队列保证放得下。
  pending_[count_++] = {kind, key, now};
}

void SerialAxis::pop(std::size_t count) noexcept {
  std::shift_left(pending_.begin(), pending_.begin() + count_, count);
  count_ -= count;
}

bool SerialAxis::has(Kind kind) const noexcept {
  return std::any_of(
      pending_.begin(), pending_.begin() + count_,
      [kind](const Pending& entry) { return entry.kind == kind; });
}

void SerialAxis::sendMarker(Kind kind) noexcept {
  const auto key = static_cast<std::uint8_t>(next_key_++ % kMarkerKeys.size());
  // 失步时板上可能留着半行，用控制字符让固件丢弃它。
  const auto prefix = std::string_view(kind == Kind::kResync ? "\x03\n" : "");
  // 发送失败时照样登记，超时后会重发。
  (void)bus_.send(Text(prefix, "get ", kMarkerKeys[key], "\n"));
  push(kind, key);
}

void SerialAxis::realign() noexcept {
  // 被放弃的命令的回执都早于标记的回执，到达时一并丢弃。
  count_ = 0;
  sendMarker(Kind::kResync);
}

void SerialAxis::noticeEmergencyStop() noexcept {
  const auto stops = emergency_stops_.load();
  if (stops == seen_emergency_stops_) {
    return;
  }
  seen_emergency_stops_ = stops;
  // 急停可能插在任意两条命令之间，它的回执无法按顺序认领。之后读一次故障状态。
  realign();
  if (bus_.send(kProbeLine) == PHASECHORD_OK) {
    push(Kind::kProbe, 0);
  }
}

void SerialAxis::onLine(const SerialLine& line,
                        Clock::time_point now) noexcept {
  noticeEmergencyStop();
  if (count_ == 0 || line.kind == SerialLineKind::kStream ||
      line.kind == SerialLineKind::kAudioFeedback) {
    return;
  }
  const auto json = line.text;
  if (const auto key = replyField(json, "key")) {
    for (std::size_t i = 0; i < count_; ++i) {
      const auto& entry = pending_[i];
      if ((entry.kind == Kind::kCheck || entry.kind == Kind::kResync) &&
          kMarkerKeys[entry.key] == *key) {
        pop(i + 1);
        aligned_at_ = now;
        resync_timeout_ = kLostTimeout;
        return;
      }
    }
  }
  const auto kind = pending_[0].kind;
  // 队首是标记时，别的回复属于已放弃的命令；标记回复若丢失则由超时处理。
  if (kind == Kind::kResync) {
    return;
  }
  if (!wholeObject(json) || replyField(json, "error") == kReceiveError) {
    realign();
    return;
  }
  if (kind == Kind::kCheck) {
    return;
  }
  // 回复形式与队首命令不符，说明已经错位。管理命令的回复形式不限。
  const bool motion = replyField(json, "q").has_value();
  if (kind == Kind::kImpedance || kind == Kind::kProbe) {
    CanImpedanceFeedback feedback{};
    if (!parseMotion(json, feedback)) {
      realign();
      return;
    }
    onMotion(feedback, kind == Kind::kImpedance, now);
  } else if (kind == Kind::kCommand) {
    const auto size = std::min(json.size(), reply_.size() - 1);
    std::ranges::copy(json.substr(0, size), reply_.data());
    reply_[size] = '\0';
    answered_ = true;
  } else if (motion) {
    realign();
    return;
  } else if (kind == Kind::kSetpoint) {
    onSetpoint(replyField(json, "ok") == "true");
  }
  pop(1);
}

void SerialAxis::onIdle(Clock::time_point now) noexcept {
  noticeEmergencyStop();
  if (count_ == 0) {
    return;
  }
  const auto& head = pending_[0];
  const auto limit =
      head.kind == Kind::kCommand  ? Clock::duration(kReplyTimeout)
      : head.kind == Kind::kResync ? resync_timeout_
                                   : Clock::duration(kLostTimeout);
  if (now - head.sent_at > limit) {
    if (head.kind == Kind::kResync) {
      resync_timeout_ =
          std::min<Clock::duration>(2 * resync_timeout_, kReplyTimeout);
    }
    realign();
  } else if (now - aligned_at_ > kCheckInterval && !has(Kind::kCheck) &&
             !has(Kind::kResync) && !has(Kind::kCommand)) {
    aligned_at_ = now;
    sendMarker(Kind::kCheck);
  }
}

// ---- 管理调用 ----

phasechord_status SerialAxis::poll(std::chrono::nanoseconds timeout) noexcept {
  return bus_.poll(timeout);
}

phasechord_status SerialAxis::drain(Clock::time_point deadline) noexcept {
  auto status = bus_.poll({});
  while (status != PHASECHORD_LINK_DOWN && count_ > 0) {
    if (Clock::now() >= deadline) {
      return PHASECHORD_TIMEOUT;
    }
    status = bus_.poll(1ms);
  }
  return status == PHASECHORD_LINK_DOWN ? status : PHASECHORD_OK;
}

void SerialAxis::refresh() noexcept {
  // 状态只随回执更新，收完在途回执后缓存才反映此前的命令。
  (void)drain(Clock::now() + kRefreshTimeout);
}

phasechord_status SerialAxis::synchronize() noexcept {
  realign();
  const auto status = drain(Clock::now() + kReplyTimeout);
  if (status == PHASECHORD_LINK_DOWN) {
    return fail(status, linkDownText());
  }
  if (status != PHASECHORD_OK) {
    return fail(status, "no reply from the board");
  }
  return status;
}

phasechord_status SerialAxis::transact(std::string_view text) noexcept {
  const auto deadline = Clock::now() + kReplyTimeout;
  // 回执没有序号，先收完在途回执，之后的下一条才能认作本命令的。
  auto status = drain(deadline);
  if (status == PHASECHORD_OK) {
    status = bus_.send(Text(text, "\n"));
  }
  if (status != PHASECHORD_OK) {
    const char* reason = status == PHASECHORD_BUSY ? "serial port is busy"
                                                   : "no reply from the board";
    return fail(status,
                status == PHASECHORD_LINK_DOWN ? linkDownText() : reason);
  }
  answered_ = false;
  push(Kind::kCommand, 0);
  // onIdle() 按 kReplyTimeout 放弃等不到回执的命令。
  while (!answered_ && has(Kind::kCommand)) {
    if (bus_.poll(10ms) == PHASECHORD_LINK_DOWN) {
      return fail(PHASECHORD_LINK_DOWN, linkDownText());
    }
  }
  return answered_ ? PHASECHORD_OK
                   : fail(PHASECHORD_TIMEOUT, "no reply from the board");
}

}  // namespace phasechord::sdk_core
