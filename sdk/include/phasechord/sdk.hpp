/** @file sdk.hpp
 *  @brief sdk.h 的 C++ 封装，全部内联，需要 C++11 或更新的标准。
 *
 *  规则只有两条：构造函数失败时抛异常，其余调用返回 Status；单位一律为 SI。
 *  各调用的前提、阻塞行为和安全限制见 sdk.h 中的同名函数。
 */
#ifndef PHASECHORD_SDK_HPP
#define PHASECHORD_SDK_HPP

#include <chrono>
#include <cstdint>
#include <string>
#include <system_error>

#include "phasechord/sdk.h"

#if __cplusplus >= 201703L
#define PHASECHORD_SDK_NODISCARD [[nodiscard]]
#else
#define PHASECHORD_SDK_NODISCARD
#endif

namespace phasechord {
namespace sdk {

using Clock = std::chrono::steady_clock;

enum class PHASECHORD_SDK_NODISCARD Status {
  kOk = PHASECHORD_OK,
  kRejected = PHASECHORD_REJECTED,
  kTimeout = PHASECHORD_TIMEOUT,
  kBusy = PHASECHORD_BUSY,
  kLinkDown = PHASECHORD_LINK_DOWN,
  kProtocol = PHASECHORD_PROTOCOL,
  kInvalid = PHASECHORD_INVALID,
};

enum class Mode {
  kCurrent = PHASECHORD_MODE_CURRENT,
  kPosition = PHASECHORD_MODE_POSITION,
  kImpedance = PHASECHORD_MODE_IMPEDANCE,
};

enum class State : std::uint8_t {
  kIdle = PHASECHORD_STATE_IDLE,
  kPwmTest = PHASECHORD_STATE_PWM_TEST,
  kCurrent = PHASECHORD_STATE_CURRENT,
  kPosition = PHASECHORD_STATE_POSITION,
  kCalibration = PHASECHORD_STATE_CALIBRATION,
  kStopping = PHASECHORD_STATE_STOPPING,
  kFault = PHASECHORD_STATE_FAULT,
  kOpenLoop = PHASECHORD_STATE_OPEN_LOOP,
  kImpedance = PHASECHORD_STATE_IMPEDANCE,
  kTone = PHASECHORD_STATE_TONE,
};

enum class Fault : std::uint8_t {
  kNone = PHASECHORD_FAULT_NONE,
  kBoard = PHASECHORD_FAULT_BOARD,
  kSample = PHASECHORD_FAULT_SAMPLE,
  kEncoder = PHASECHORD_FAULT_ENCODER,
  kOvercurrent = PHASECHORD_FAULT_OVERCURRENT,
  kOverspeed = PHASECHORD_FAULT_OVERSPEED,
  kCommandTimeout = PHASECHORD_FAULT_COMMAND_TIMEOUT,
  kControl = PHASECHORD_FAULT_CONTROL,
  kCalibration = PHASECHORD_FAULT_CALIBRATION,
  kEmergencyStop = PHASECHORD_FAULT_EMERGENCY_STOP,
  kFollowingError = PHASECHORD_FAULT_FOLLOWING_ERROR,
};

inline const char* name(Status value) noexcept {
  return phasechord_status_name(static_cast<phasechord_status>(value));
}
inline const char* name(State value) noexcept {
  return phasechord_state_name(static_cast<phasechord_state>(value));
}
inline const char* name(Fault value) noexcept {
  return phasechord_fault_name(static_cast<phasechord_fault>(value));
}

struct ImpedanceTarget {
  float position_rad = 0;
  float velocity_rad_s = 0;
  float stiffness_nm_per_rad = 0;
  float damping_nm_s_per_rad = 0;
  float torque_ff_nm = 0;
};

/** 最近一次收到的反馈，字段含义见 phasechord_feedback。 */
struct Feedback {
  State state;
  Fault fault;
  bool setpoint_rejected;
  bool position_valid;
  bool velocity_valid;
  bool iq_valid;
  float position_rad;
  float velocity_rad_s;
  float iq_a;
  Clock::time_point state_at;
  Clock::time_point motion_at;

  /** 没有故障，位置和速度都有效，且在 max_age 内收到。
   *  没有机械参考时恒为 false。
   */
  bool usable(std::chrono::nanoseconds max_age) const noexcept {
    return fault == Fault::kNone && position_valid && velocity_valid &&
           Clock::now() - motion_at <= max_age;
  }
};

/** 一条到驱动板的链路，CanBus 和 SerialBus 的公共部分。 */
class Bus {
 public:
  int fd() const noexcept { return phasechord_bus_fd(handle_); }

  Status poll(std::chrono::nanoseconds timeout =
                  std::chrono::nanoseconds::zero()) noexcept {
    return static_cast<Status>(phasechord_bus_poll(handle_, timeout.count()));
  }

 protected:
  Bus(int (*open)(const char*, phasechord_bus**), const std::string& name)
      : handle_(nullptr) {
    const int error = open(name.c_str(), &handle_);
    if (error != 0) {
      throw std::system_error(error, std::generic_category(), name);
    }
  }
  ~Bus() { phasechord_bus_close(handle_); }
  Bus(const Bus&) = delete;
  Bus& operator=(const Bus&) = delete;

 private:
  friend class Axis;
  phasechord_bus* handle_;
};

/** 一个 CAN FD 接口。打开失败时抛出 std::system_error。 */
class CanBus : public Bus {
 public:
  explicit CanBus(const std::string& interface_name)
      : Bus(phasechord_bus_open, interface_name) {}
};

/** 一块板的串口，例如 "/dev/ttyUSB0"。打开失败时抛出 std::system_error。
 *  与 CAN 的行为差异见 sdk.h。 */
class SerialBus : public Bus {
 public:
  explicit SerialBus(const std::string& path)
      : Bus(phasechord_serial_open, path) {}
};

/** 一根轴，生命期须短于 bus。节点号越界或重复时抛出 std::system_error。 */
class Axis {
 public:
  Axis(CanBus& bus, std::uint8_t node_id) : handle_(nullptr) {
    create(bus, node_id, "node_id");
  }
  /** 串口上的轴不用节点号；同一串口创建第二根轴时抛出 std::system_error。 */
  explicit Axis(SerialBus& bus) : handle_(nullptr) {
    create(bus, 0, "serial port");
  }
  ~Axis() { phasechord_axis_destroy(handle_); }
  Axis(const Axis&) = delete;
  Axis& operator=(const Axis&) = delete;

  // 管理调用：阻塞，只在控制循环之外使用。
  Status connect() noexcept { return wrap(phasechord_axis_connect(handle_)); }
  Status command(const std::string& line) noexcept {
    return wrap(phasechord_axis_command(handle_, line.c_str()));
  }
  Status getParameter(const std::string& key, double& value) noexcept {
    return wrap(phasechord_axis_get_parameter(handle_, key.c_str(), &value));
  }
  Status setParameter(const std::string& key, double value) noexcept {
    return wrap(phasechord_axis_set_parameter(handle_, key.c_str(), value));
  }
  Status save() noexcept { return wrap(phasechord_axis_save(handle_)); }
  Status setReference(double position_rad) noexcept {
    return wrap(phasechord_axis_set_reference(handle_, position_rad));
  }
  Status start(Mode mode) noexcept {
    return wrap(
        phasechord_axis_start(handle_, static_cast<phasechord_mode>(mode)));
  }
  Status stop(std::chrono::nanoseconds timeout) noexcept {
    return wrap(phasechord_axis_stop(handle_, timeout.count()));
  }
  Status clearFault() noexcept {
    return wrap(phasechord_axis_clear_fault(handle_));
  }
  const char* error() const noexcept { return phasechord_axis_error(handle_); }
  const char* reply() const noexcept { return phasechord_axis_reply(handle_); }

  // 实时调用：不阻塞、不分配内存、不加锁。
  Status setImpedance(const ImpedanceTarget& target) noexcept {
    const phasechord_impedance_target raw = {
        target.position_rad, target.velocity_rad_s, target.stiffness_nm_per_rad,
        target.damping_nm_s_per_rad, target.torque_ff_nm};
    return wrap(phasechord_axis_set_impedance(handle_, &raw));
  }
  Status setCurrent(float iq_a) noexcept {
    return wrap(phasechord_axis_set_current(handle_, iq_a));
  }
  Status setVelocity(float velocity_rad_s) noexcept {
    return wrap(phasechord_axis_set_velocity(handle_, velocity_rad_s));
  }
  Status moveBy(float delta_rad) noexcept {
    return wrap(phasechord_axis_move_by(handle_, delta_rad));
  }
  Status setTorqueFeedforward(float torque_nm) noexcept {
    return wrap(phasechord_axis_set_torque_feedforward(handle_, torque_nm));
  }
  Status keepAlive() noexcept {
    return wrap(phasechord_axis_keep_alive(handle_));
  }
  Status requestFeedback() noexcept {
    return wrap(phasechord_axis_request_feedback(handle_));
  }
  Status emergencyStop() const noexcept {
    return wrap(phasechord_axis_emergency_stop(handle_));
  }
  Feedback feedback() const noexcept {
    phasechord_feedback raw;
    phasechord_axis_get_feedback(handle_, &raw);
    return {static_cast<State>(raw.state),
            static_cast<Fault>(raw.fault),
            raw.setpoint_rejected,
            raw.position_valid,
            raw.velocity_valid,
            raw.iq_valid,
            raw.position_rad,
            raw.velocity_rad_s,
            raw.iq_a,
            timePoint(raw.state_at_ns),
            timePoint(raw.motion_at_ns)};
  }

 private:
  void create(Bus& bus, std::uint8_t node_id, const char* what) {
    const int error = phasechord_axis_create(bus.handle_, node_id, &handle_);
    if (error != 0) {
      throw std::system_error(error, std::generic_category(), what);
    }
  }
  static Status wrap(phasechord_status status) noexcept {
    return static_cast<Status>(status);
  }
  static Clock::time_point timePoint(std::int64_t ns) noexcept {
    return Clock::time_point(std::chrono::duration_cast<Clock::duration>(
        std::chrono::nanoseconds(ns)));
  }
  phasechord_axis* handle_;
};

}  // namespace sdk
}  // namespace phasechord

#undef PHASECHORD_SDK_NODISCARD

#endif
