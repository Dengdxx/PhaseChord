/** @file wire_test.cpp
 *  @brief 核对 SDK 收发的字节、单位换算、协议枚举，以及链路错误的归类。
 *
 *  不经过固件代码：期望值是文档中的字节向量，另一端由测试直接读写帧。
 */
#include <fcntl.h>
#include <linux/can/error.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <bit>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

#include "check.hpp"
#include "fake_socketcan.hpp"
#include "motor/axis_controller.hpp"
#include "phasechord/sdk.hpp"
extern "C" {
#include "communication/can_protocol.h"
}

using namespace phasechord::sdk;
using namespace std::chrono_literals;
using Bytes = std::vector<std::uint8_t>;

namespace {

canfd_frame receive(int peer) {
  canfd_frame frame{};
  CHECK(::recv(peer, &frame, sizeof(frame), 0) == CANFD_MTU);
  return frame;
}

void transmit(int peer, std::uint32_t id, const Bytes& data) {
  canfd_frame frame{};
  frame.can_id = id;
  frame.len = static_cast<std::uint8_t>(data.size());
  std::memcpy(frame.data, data.data(), data.size());
  CHECK(::send(peer, &frame, CANFD_MTU, 0) == CANFD_MTU);
}

void transmitError(int peer, canid_t error) {
  can_frame frame{};
  frame.can_id = CAN_ERR_FLAG | error;
  frame.len = CAN_ERR_DLC;
  CHECK(::send(peer, &frame, CAN_MTU, 0) == CAN_MTU);
}

void expectFrame(int peer, std::uint32_t id, const Bytes& data) {
  const auto frame = receive(peer);
  CHECK(frame.can_id == id);
  CHECK(frame.flags == CANFD_BRS);
  CHECK(Bytes(frame.data, frame.data + frame.len) == data);
}

void expectOpcode(int peer, std::uint8_t opcode, float value) {
  const auto raw = std::bit_cast<std::array<std::uint8_t, 4>>(value);
  expectFrame(peer, 0x201, {opcode, 0, 0, 0, raw[0], raw[1], raw[2], raw[3]});
}

void setpoints() {
  const int peer = fake_can::makeBus();
  CanBus bus("can0");
  Axis axis(bus, 1);

  // docs/impedance-control.md 的独立向量。
  ImpedanceTarget target;
  target.position_rad = 12.5f;
  target.velocity_rad_s = -35.25f;
  target.stiffness_nm_per_rad = 4.75f;
  target.damping_nm_s_per_rad = 0.125f;
  target.torque_ff_nm = -1.25f;
  CHECK(axis.setImpedance(target) == Status::kOk);
  expectFrame(peer, 0x101,
              {0x00, 0x00, 0x48, 0x41, 0x00, 0x00, 0x0d, 0xc2, 0x00, 0x00,
               0x98, 0x40, 0x00, 0x00, 0x00, 0x3e, 0x00, 0x00, 0xa0, 0xbf});

  constexpr float kTurn = 2 * std::numbers::pi_v<float>;
  CHECK(axis.setCurrent(-1.5f) == Status::kOk);
  expectOpcode(peer, CAN_IQ, -1.5f);
  CHECK(axis.setVelocity(2 * kTurn) == Status::kOk);
  expectOpcode(peer, CAN_VELOCITY, 2.0f);
  CHECK(axis.moveBy(-kTurn) == Status::kOk);
  expectOpcode(peer, CAN_MOVE, -1.0f);
  CHECK(axis.setTorqueFeedforward(0.25f) == Status::kOk);
  expectOpcode(peer, CAN_TORQUE_FF, 0.25f);
  CHECK(axis.keepAlive() == Status::kOk);
  expectOpcode(peer, CAN_HEARTBEAT, 0);
  CHECK(axis.emergencyStop() == Status::kOk);
  expectOpcode(peer, CAN_ESTOP, 0);
  CHECK(axis.requestFeedback() == Status::kOk);
  expectFrame(peer, 0x101, {0,    0,    0, 0, 0, 0, 0, 0, 0, 0,
                            0x80, 0xbf, 0, 0, 0, 0, 0, 0, 0, 0});

  // 非法参数在本地拒绝，不发帧。
  const float nan = std::numeric_limits<float>::quiet_NaN();
  target.stiffness_nm_per_rad = -1;
  CHECK(axis.setImpedance(target) == Status::kInvalid);
  CHECK(axis.setCurrent(nan) == Status::kInvalid);
  CHECK(axis.command("") == Status::kInvalid);
  CHECK(axis.command("get\nstop") == Status::kInvalid);
  CHECK(axis.command(std::string(128, 'x')) == Status::kInvalid);
  canfd_frame none;
  CHECK(::recv(peer, &none, sizeof(none), MSG_DONTWAIT) < 0);
  ::close(peer);
}

void feedback() {
  const int peer = fake_can::makeBus();
  CanBus bus("can0");
  Axis first(bus, 1), second(bus, 127);
  CHECK(!first.feedback().usable(1h));
  CHECK(fake_can::filterAccepts(0x181) && fake_can::filterAccepts(0x281) &&
        fake_can::filterAccepts(0x381) && fake_can::filterAccepts(0x1ff));
  CHECK(!fake_can::filterAccepts(0x101) && !fake_can::filterAccepts(0x182) &&
        !fake_can::filterAccepts(0x481) &&
        !fake_can::filterAccepts(0x181 | CAN_EFF_FLAG));

  // docs/impedance-control.md 的独立向量。
  const Bytes sample{0x08, 0x05, 0x0f, 0x00, 0x00, 0x00, 0x48, 0x41,
                     0x00, 0x00, 0xc8, 0x42, 0x00, 0x00, 0x1c, 0xc1};
  const auto before = Clock::now();
  transmit(peer, 0x181, sample);
  CHECK(bus.poll() == Status::kOk);
  Feedback in = first.feedback();
  CHECK(in.state == State::kImpedance && in.fault == Fault::kOverspeed);
  CHECK(in.position_rad == 12.5f && in.velocity_rad_s == 100.0f &&
        in.iq_a == -9.75f);
  CHECK(in.position_valid && in.velocity_valid && in.iq_valid);
  CHECK(!in.setpoint_rejected);
  CHECK(in.motion_at >= before && in.motion_at <= Clock::now());
  CHECK(!in.usable(1h));  // 有故障。
  CHECK(second.feedback().motion_at == Clock::time_point());

  // 一次 poll() 收完超过一批的帧，并按节点分派；最后一帧生效。
  Bytes moving = sample;
  moving[1] = 0;
  for (std::uint8_t i = 0; i < 20; ++i) {
    transmit(peer, 0x181, moving);
    transmit(peer, 0x2ff, {3, i, CAN_STATUS, 1, 0, 0, 0, 0});
  }
  CHECK(bus.poll() == Status::kOk);
  CHECK(first.feedback().usable(1h) && !first.feedback().usable(0ns));
  CHECK(static_cast<int>(second.feedback().fault) == 19);

  // 设定值回执决定 setpoint_rejected，心跳和状态回执不影响它。
  transmit(peer, 0x281, {3, 0, CAN_TORQUE_FF, 0, 0, 0, 0, 0});
  CHECK(bus.poll() == Status::kOk && first.feedback().setpoint_rejected);
  transmit(peer, 0x281, {3, 0, CAN_HEARTBEAT, 1, 0, 0, 0, 0});
  CHECK(bus.poll() == Status::kOk && first.feedback().setpoint_rejected);
  transmit(peer, 0x281, {3, 0, CAN_VELOCITY, 1, 0, 0, 0, 0});
  CHECK(bus.poll() == Status::kOk && !first.feedback().setpoint_rejected);
  // 探测必然被拒，不算设定值被拒；之后的阻抗设定被拒则要报告。
  Bytes rejected = moving;
  rejected[2] = 0x0e;
  CHECK(first.requestFeedback() == Status::kOk);
  transmit(peer, 0x181, rejected);
  CHECK(bus.poll() == Status::kOk && !first.feedback().setpoint_rejected);
  CHECK(first.setImpedance({}) == Status::kOk);
  transmit(peer, 0x181, rejected);
  CHECK(bus.poll() == Status::kOk && first.feedback().setpoint_rejected);

  // 长度不符或保留位非零的帧不更新反馈。
  const auto last = first.feedback().motion_at;
  transmit(peer, 0x181, Bytes(8, 0));
  rejected[2] = 0xf0;
  transmit(peer, 0x181, rejected);
  CHECK(bus.poll() == Status::kOk && first.feedback().motion_at == last);
  ::close(peer);
}

void linkErrors() {
  const int peer = fake_can::makeBus();
  CanBus bus("can0");
  Axis axis(bus, 1);
  CHECK(bus.poll() == Status::kOk);
  CHECK(bus.poll(1ms) == Status::kTimeout);

  fake_can::failSend(ENOBUFS);
  CHECK(axis.setCurrent(0) == Status::kBusy);
  CHECK(axis.command("status") == Status::kTimeout);
  fake_can::failSend(ENETDOWN);
  errno = 0;
  CHECK(axis.emergencyStop() == Status::kLinkDown);
  CHECK(errno == 0);
  CHECK(axis.stop(1s) == Status::kLinkDown);
  CHECK(axis.command("status") == Status::kLinkDown);
  CHECK(std::strlen(axis.error()) > 0 && std::strlen(axis.reply()) == 0);
  fake_can::failSend(0);
  fake_can::failNextReceive(ENETDOWN);
  CHECK(bus.poll() == Status::kLinkDown);
  CHECK(bus.poll() == Status::kOk);

  // Bus-Off 持续报告，直到驱动重启控制器。
  transmitError(peer, CAN_ERR_BUSOFF);
  CHECK(bus.poll() == Status::kLinkDown);
  CHECK(bus.poll(1ms) == Status::kLinkDown);
  CHECK(axis.command("status") == Status::kLinkDown);
  transmitError(peer, CAN_ERR_RESTARTED);
  CHECK(bus.poll() == Status::kOk);
  ::close(peer);
}

/** 用脚本回复一条管理命令，reply 须为 8 到 62 字节，由一个单帧送出。 */
Status exchange(int peer, Axis& axis, std::string_view reply,
                Status (*call)(Axis&)) {
  std::thread board([peer, reply] {
    while (receive(peer).can_id != 0x301) {
    }
    // CAN FD 单帧须使用能容纳内容的最短合法长度。
    std::size_t size = 12;
    while (size < reply.size() + 2) {
      size += size < 24 ? 4 : size < 32 ? 8 : 16;
    }
    Bytes data(size, 0);
    data[1] = static_cast<std::uint8_t>(reply.size());
    std::ranges::copy(reply, data.begin() + 2);
    transmit(peer, 0x381, data);
  });
  const Status status = call(axis);
  board.join();
  return status;
}

void replies() {
  int peer = fake_can::makeBus();
  const int flags = 0;  // 脚本线程用阻塞接收。
  CHECK(::fcntl(peer, F_SETFL, flags) == 0);
  CanBus bus("can0");
  Axis axis(bus, 1);

  CHECK(exchange(peer, axis, "{\"ok\":true,\"fw\":7}\n",
                 [](Axis& a) { return a.connect(); }) == Status::kProtocol);
  CHECK(std::string_view(axis.error()).find('7') != std::string_view::npos);
  CHECK(exchange(peer, axis, "{\"ok\":true}\n",
                 [](Axis& a) { return a.connect(); }) == Status::kProtocol);
  CHECK(exchange(peer, axis, "{\"ok\":false,\"error\":\"a, b\"}\n",
                 [](Axis& a) { return a.save(); }) == Status::kRejected);
  CHECK(std::string_view(axis.error()) == "a, b");
  CHECK(std::string_view(axis.reply()) == "{\"ok\":false,\"error\":\"a, b\"}");
  CHECK(exchange(peer, axis, "not a JSON line",
                 [](Axis& a) { return a.save(); }) == Status::kProtocol);
  // 嵌套对象里的同名键不算顶层字段。
  CHECK(exchange(peer, axis, "{\"x\":{\"value\":1},\"ok\":true,\"value\":2.5}",
                 [](Axis& a) {
                   double value = 0;
                   const Status status = a.getParameter("k", value);
                   CHECK(value == 2.5);
                   return status;
                 }) == Status::kOk);
  CHECK(exchange(peer, axis, "{\"ok\":true,\"value\":null}", [](Axis& a) {
          double value;
          return a.getParameter("k", value);
        }) == Status::kProtocol);
  ::close(peer);
}

int openError(const char* name) {
  try {
    CanBus bus(name);
  } catch (const std::system_error& error) {
    return error.code().value();
  }
  return 0;
}

void construction() {
  CHECK(openError("can0") == EAFNOSUPPORT);
  int peer = fake_can::makeBus();
  CHECK(openError("missing") == ENODEV);
  ::close(peer);
  peer = fake_can::makeBus();
  CHECK(openError("a-name-longer-than-ifnamsiz") == ENODEV);
  ::close(peer);
  peer = fake_can::makeBus();
  CHECK(openError("classic0") == EPROTONOSUPPORT);
  ::close(peer);

  peer = fake_can::makeBus();
  CanBus bus("can0");
  phasechord_bus* raw_bus = nullptr;
  CHECK(phasechord_bus_open("can0", &raw_bus) == EAFNOSUPPORT && !raw_bus);
  Axis axis(bus, 1);
  for (const int node : {0, 1, 128, 255}) {
    int error = 0;
    try {
      Axis invalid(bus, static_cast<std::uint8_t>(node));
    } catch (const std::system_error& thrown) {
      error = thrown.code().value();
    }
    CHECK(error == (node == 1 ? EEXIST : EINVAL));
  }
  // 重复创建失败不影响原有的轴；销毁后可重新创建。
  transmit(peer, 0x281, {6, 1, 0, 1, 0, 0, 0, 0});
  CHECK(bus.poll() == Status::kOk && axis.feedback().state == State::kFault);
  { Axis other(bus, 2); }
  Axis again(bus, 2);
  ::close(peer);
}

template <class Sdk, class Firmware>
constexpr bool same(Sdk sdk, Firmware firmware) {
  return static_cast<int>(sdk) == static_cast<int>(firmware);
}

// 固件枚举改动而 SDK 未跟上时在编译期失败。
using phasechord::AxisFault;
using phasechord::AxisState;
static_assert(same(State::kIdle, AxisState::kIdle));
static_assert(same(State::kPwmTest, AxisState::kPwmTest));
static_assert(same(State::kCurrent, AxisState::kCurrent));
static_assert(same(State::kPosition, AxisState::kPosition));
static_assert(same(State::kCalibration, AxisState::kCalibration));
static_assert(same(State::kStopping, AxisState::kStopping));
static_assert(same(State::kFault, AxisState::kFault));
static_assert(same(State::kOpenLoop, AxisState::kOpenLoop));
static_assert(same(State::kImpedance, AxisState::kImpedance));
static_assert(same(State::kTone, AxisState::kTone));
static_assert(same(Fault::kNone, AxisFault::kNone));
static_assert(same(Fault::kBoard, AxisFault::kBoard));
static_assert(same(Fault::kSample, AxisFault::kSample));
static_assert(same(Fault::kEncoder, AxisFault::kEncoder));
static_assert(same(Fault::kOvercurrent, AxisFault::kOvercurrent));
static_assert(same(Fault::kOverspeed, AxisFault::kOverspeed));
static_assert(same(Fault::kCommandTimeout, AxisFault::kCommandTimeout));
static_assert(same(Fault::kControl, AxisFault::kControl));
static_assert(same(Fault::kCalibration, AxisFault::kCalibration));
static_assert(same(Fault::kEmergencyStop, AxisFault::kEmergencyStop));
static_assert(same(Fault::kFollowingError, AxisFault::kFollowingError));

void names() {
  CHECK(std::string_view(name(Status::kInvalid)) == "invalid");
  CHECK(std::string_view(name(State::kTone)) == "tone");
  CHECK(std::string_view(name(Fault::kFollowingError)) == "following_error");
  CHECK(std::string_view(name(static_cast<Fault>(11))) == "unknown");
}

}  // namespace

int main() {
  setpoints();
  feedback();
  linkErrors();
  replies();
  construction();
  names();
}
