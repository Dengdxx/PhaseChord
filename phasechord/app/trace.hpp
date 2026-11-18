#pragma once
#include "app/axis_controller.hpp"

namespace phasechord {
struct TraceRecord {
  uint32_t tick, cycle;
  float ia, ib, id, iq, iq_ref, da, db, dc, position, velocity;
  float reference_velocity, reference_acceleration, position_error;
  uint8_t state, fault, voltage_limited, current_limited;
};
class TraceCapture {
 public:
  static constexpr unsigned kSize = 64;
  bool Arm(unsigned decimation, bool wait_for_command) {
    if (decimation == 0 || decimation > 10000 || active_) { return false; }
    decimation_ = decimation; skip_ = 0; count_ = 0;
    waiting_ = wait_for_command; active_ = !wait_for_command; return true;
  }
  void Trigger() { if (waiting_) { waiting_ = false; active_ = true; } }
  void Sample(const G431_Snapshot& sample, const AxisStatus& axis) {
    if (!active_ || skip_++ % decimation_) { return; }
    const auto& c = axis.current;
    records_[count_++] = {sample.current_tick, sample.cycle, sample.phase[0].amps,
      sample.phase[1].amps, c.id_a, c.iq_a, c.iq_target_a, c.duty_a, c.duty_b, c.duty_c,
      axis.position.fractional_turns, axis.position.velocity_turns_s,
      axis.reference_velocity_turns_s, axis.reference_acceleration_turns_s2, axis.following_position_error_turns,
      static_cast<uint8_t>(axis.state), static_cast<uint8_t>(axis.fault),
      static_cast<uint8_t>(c.voltage_limited), static_cast<uint8_t>(c.current_limited)};
    if (count_ == kSize) { active_ = false; }
  }
  bool Read(unsigned index, TraceRecord& out) const {
    if (active_ || waiting_ || index >= count_) { return false; }
    out = records_[index]; return true;
  }
  unsigned count() const { return count_; }
  bool ready() const { return !active_ && !waiting_ && count_ != 0; }
 private:
  TraceRecord records_[kSize]{};
  unsigned count_ = 0, decimation_ = 1, skip_ = 0;
  bool active_ = false, waiting_ = false;
};
}  // namespace phasechord
