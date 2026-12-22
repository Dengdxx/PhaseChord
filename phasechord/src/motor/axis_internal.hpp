/** @file axis_internal.hpp
 *  @brief axis.cpp 与 axis_command.cpp 共享的内部状态、控制锁守卫与辅助接口。
 */

#pragma once

#include <cstddef>
#include <cstdint>

#include "board/critical.h"
#include "config/config_transfer.hpp"
#include "motor/axis_controller.hpp"
#include "motor/axis_observation.hpp"
#if PHASECHORD_AUDIO
#include "motor/tone_sequence.hpp"
#endif

#ifndef PHASECHORD_CORDIC_PRECISION_CYCLES
#define PHASECHORD_CORDIC_PRECISION_CYCLES 6
#endif

// 仅用于非快环前台入口：axis.cpp 为快环启用了 -O2，用 minsize 避免冷路径膨胀。
#ifndef PHASECHORD_FG_OPT
#if defined(__clang__) && defined(__arm__)
#define PHASECHORD_FG_OPT __attribute__((minsize, noinline))
#else
#define PHASECHORD_FG_OPT
#endif
#endif

namespace phasechord::axis_app {

/** @brief RAII 守卫，成对封装 G431_AxisLock()/G431_ControlUnlock()；不可与
 *  G431_ControlLock() 混用。
 */
class AxisLockGuard {
 public:
  AxisLockGuard() : mask_(G431_AxisLock()), locked_(true) {}
  ~AxisLockGuard() { unlock(); }
  AxisLockGuard(const AxisLockGuard&) = delete;
  AxisLockGuard& operator=(const AxisLockGuard&) = delete;
  AxisLockGuard(AxisLockGuard&&) = delete;
  AxisLockGuard& operator=(AxisLockGuard&&) = delete;

  void unlock() {
    if (locked_) {
      locked_ = false;
      G431_ControlUnlock(mask_);
    }
  }

 private:
  uint32_t mask_;
  bool locked_;
};

struct Observation {
  G431_Snapshot sample;
  phasechord::AxisStatus axis;
  bool fresh;
};

extern phasechord::AxisConfig config;
extern phasechord::ConfigTransfer config_transfer;
extern phasechord::AxisController axis;
#if PHASECHORD_AUDIO
extern phasechord::ToneSequencer melody;
#endif
extern bool started, config_loaded, config_error, zero_requested;
extern bool stream_enabled, stream_has_sent, stream_torque_ff;
extern uint32_t stream_hz, stream_period_ticks, stream_last_tick;
extern uint16_t stream_seq;
#if PHASECHORD_AUDIO
extern bool audio_feedback_active;
extern uint32_t audio_last_packet_tick, audio_feedback_last_tick;
#endif
extern const phasechord::ConfigFlashIo flash;

Observation Observe();
bool ApplyConfig(bool invalidate_transfer = true);
bool ApplyMechanics();
bool ConfigTransferReady();
bool ApplyTransferredConfig();
G431_RequestSnapshot GetRequestSample();
void FreezeHistoryIfFaulted(const phasechord::AxisStatus& status,
                            G431_Fault board_fault);
bool Dispatch(const phasechord::AxisRequest& request,
              const char** blocker = nullptr);
phasechord::AxisReadyObservation QueryReady(
    const phasechord::AxisRequest& request);
#if PHASECHORD_AUDIO
bool DispatchTone(phasechord::AxisRequest& request,
                  const char** blocker = nullptr);
bool AdvanceMelody(const char** blocker = nullptr);
#endif

}  // namespace phasechord::axis_app
