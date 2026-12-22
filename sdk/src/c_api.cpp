/** @file c_api.cpp
 *  @brief sdk.h 的导出函数，只做类型转换并转发给 Bus 和 Axis。
 */
#include <unistd.h>

#include <cerrno>
#include <new>
#include <numbers>

#include "axis.hpp"
#include "bus.hpp"
#include "communication/can_protocol.h"
#include "names.hpp"
#include "phasechord/sdk.h"
#include "serial.hpp"

using phasechord::sdk_core::Axis;
using phasechord::sdk_core::Bus;
using phasechord::sdk_core::CanBus;
using phasechord::sdk_core::SerialBus;

namespace {

constexpr float kTurnsPerRad = static_cast<float>(0.5 / std::numbers::pi);

// sdk.h 的不透明句柄就是内部基类指针。
Bus* core(phasechord_bus* bus) { return reinterpret_cast<Bus*>(bus); }
const Bus* core(const phasechord_bus* bus) {
  return reinterpret_cast<const Bus*>(bus);
}
Axis* core(phasechord_axis* axis) { return reinterpret_cast<Axis*>(axis); }
const Axis* core(const phasechord_axis* axis) {
  return reinterpret_cast<const Axis*>(axis);
}

// 打开描述符并交给总线对象，返回 0 或 errno。
template <class T>
int openBus(const char* name, phasechord_bus** out) {
  const auto fd = T::open(name);
  if (!fd) {
    return fd.error();
  }
  // 库以 -fno-exceptions 编译，普通 new 失败会直接终止调用方的进程。
  auto* bus = new (std::nothrow) T(*fd);
  if (!bus) {
    ::close(*fd);
    return ENOMEM;
  }
  *out = reinterpret_cast<phasechord_bus*>(static_cast<Bus*>(bus));
  return 0;
}

}  // namespace

extern "C" {

int phasechord_bus_open(const char* interface_name, phasechord_bus** out) {
  return openBus<CanBus>(interface_name, out);
}

int phasechord_serial_open(const char* path, phasechord_bus** out) {
  return openBus<SerialBus>(path, out);
}

void phasechord_bus_close(phasechord_bus* bus) { delete core(bus); }

int phasechord_bus_fd(const phasechord_bus* bus) { return core(bus)->fd(); }

phasechord_status phasechord_bus_poll(phasechord_bus* bus, int64_t timeout_ns) {
  return core(bus)->poll(std::chrono::nanoseconds(timeout_ns));
}

int phasechord_axis_create(phasechord_bus* bus, uint8_t node_id,
                           phasechord_axis** out) {
  Axis* axis = nullptr;
  if (const int error = core(bus)->createAxis(node_id, axis)) {
    return error;
  }
  *out = reinterpret_cast<phasechord_axis*>(axis);
  return 0;
}

void phasechord_axis_destroy(phasechord_axis* axis) { delete core(axis); }

const char* phasechord_axis_error(const phasechord_axis* axis) {
  return core(axis)->error();
}

const char* phasechord_axis_reply(const phasechord_axis* axis) {
  return core(axis)->reply();
}

phasechord_status phasechord_axis_connect(phasechord_axis* axis) {
  return core(axis)->connect();
}

phasechord_status phasechord_axis_command(phasechord_axis* axis,
                                          const char* line) {
  return core(axis)->command(line);
}

phasechord_status phasechord_axis_get_parameter(phasechord_axis* axis,
                                                const char* key,
                                                double* value) {
  return core(axis)->getParameter(key, *value);
}

phasechord_status phasechord_axis_set_parameter(phasechord_axis* axis,
                                                const char* key, double value) {
  return core(axis)->setParameter(key, value);
}

phasechord_status phasechord_axis_save(phasechord_axis* axis) {
  return core(axis)->command("save");
}

phasechord_status phasechord_axis_set_reference(phasechord_axis* axis,
                                                double position_rad) {
  return core(axis)->setReference(position_rad);
}

phasechord_status phasechord_axis_start(phasechord_axis* axis,
                                        phasechord_mode mode) {
  return core(axis)->start(mode);
}

phasechord_status phasechord_axis_stop(phasechord_axis* axis,
                                       int64_t timeout_ns) {
  return core(axis)->stop(std::chrono::nanoseconds(timeout_ns));
}

phasechord_status phasechord_axis_clear_fault(phasechord_axis* axis) {
  return core(axis)->command("clear");
}

phasechord_status phasechord_axis_set_impedance(
    phasechord_axis* axis, const phasechord_impedance_target* target) {
  return core(axis)->setImpedance(*target);
}

phasechord_status phasechord_axis_set_current(phasechord_axis* axis,
                                              float iq_a) {
  return core(axis)->sendOpcode(CAN_IQ, iq_a);
}

phasechord_status phasechord_axis_set_velocity(phasechord_axis* axis,
                                               float velocity_rad_s) {
  return core(axis)->sendOpcode(CAN_VELOCITY, velocity_rad_s * kTurnsPerRad);
}

phasechord_status phasechord_axis_move_by(phasechord_axis* axis,
                                          float delta_rad) {
  return core(axis)->sendOpcode(CAN_MOVE, delta_rad * kTurnsPerRad);
}

phasechord_status phasechord_axis_set_torque_feedforward(phasechord_axis* axis,
                                                         float torque_nm) {
  return core(axis)->sendOpcode(CAN_TORQUE_FF, torque_nm);
}

phasechord_status phasechord_axis_keep_alive(phasechord_axis* axis) {
  return core(axis)->keepAlive();
}

phasechord_status phasechord_axis_request_feedback(phasechord_axis* axis) {
  return core(axis)->requestFeedback();
}

phasechord_status phasechord_axis_emergency_stop(const phasechord_axis* axis) {
  return core(axis)->emergencyStop();
}

void phasechord_axis_get_feedback(const phasechord_axis* axis,
                                  phasechord_feedback* out) {
  *out = core(axis)->feedback();
}

const char* phasechord_status_name(phasechord_status status) {
  return phasechord::sdk_core::lookupName(phasechord::sdk_core::kStatusNames,
                                          static_cast<std::size_t>(status));
}

const char* phasechord_state_name(phasechord_state state) {
  return phasechord::sdk_core::lookupName(phasechord::sdk_core::kStateNames,
                                          static_cast<std::size_t>(state));
}

const char* phasechord_fault_name(phasechord_fault fault) {
  return phasechord::sdk_core::faultName(static_cast<std::size_t>(fault));
}

}  // extern "C"
