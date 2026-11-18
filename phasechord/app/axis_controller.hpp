#pragma once

#include "app/config.hpp"
#include "board/g431_io.h"
#include "control/calibration.hpp"
#include "control/servo.hpp"

namespace phasechord {

enum class AxisState { kIdle, kPwmTest, kCurrent, kPosition, kCalibration, kStopping, kFault };
enum class AxisFault {
  kNone, kBoard, kSample, kEncoder, kOvercurrent, kOverspeed, kCommandTimeout,
  kControl, kCalibration, kEmergencyStop, kFollowingError
};
enum class AxisRequestKind {
  kStartCurrent, kStartPosition, kCurrentTarget, kMove, kVelocity, kStop,
  kEmergencyStop, kClear, kHeartbeat, kPwmTest, kCalibrate, kSetPositionReference,
  kFeedforwardTorque
};
struct AxisRequest {
  AxisRequestKind kind;
  float value = 0.0f;
  float duty[3] = {0.5f, 0.5f, 0.5f};
  uint32_t duration_ms = 0;
  bool remote = false;
  CalibrationKind calibration = CalibrationKind::kNone;
};
struct AxisOutput {
  bool enable = false;
  bool disable = false;
  bool commit = false;
  float duty_a = 0.5f, duty_b = 0.5f, duty_c = 0.5f;
};
struct AxisStatus {
  AxisState state = AxisState::kIdle;
  AxisFault fault = AxisFault::kNone;
  PositionEstimate position{};
  ServoCurrentOutput current{};
  uint32_t continuity_losses = 0;
  uint32_t fault_cycle = 0, fault_tick = 0;
  float fault_ia = 0.0f, fault_ib = 0.0f;
  uint16_t fault_encoder = 0;
  float calibration_progress = 0.0f;
  CalibrationFailure calibration_failure = CalibrationFailure::kNone;
  bool position_reference_valid = false;
  float referenced_position_turns = 0.0f;
  float reference_velocity_turns_s = 0.0f;
  float reference_acceleration_turns_s2 = 0.0f;
  float following_position_error_turns = 0.0f;
  float following_velocity_error_turns_s = 0.0f;
};
ServoSinCos SoftwareSinCos(float radians);
using SinCosFunction = ServoSinCos (*)(float radians);

class AxisController {
 public:
  bool Configure(const AxisConfig& config);
  bool Request(const AxisRequest& request, const G431_Snapshot& sample, const char** blocker = nullptr);
  // A null result means the controller accepts this start or calibration.
  const char* ReadyBlocker(const AxisRequest& request, const G431_Snapshot& sample) const;
  AxisOutput Step(const G431_Snapshot& sample, SinCosFunction sincos = SoftwareSinCos);
  void Trip(AxisFault fault, const G431_Snapshot& sample);
  void InvalidateSample(const G431_Snapshot& sample);
  bool ConsumeCalibration(AxisConfig& config);
  const AxisStatus& status() const { return status_; }
  const ResistanceDiagnostics& resistance_diagnostics() const { return calibration_.resistance_diagnostics(); }
  bool idle() const { return status_.state == AxisState::kIdle; }
  bool calibration_pending() const { return calibration_pending_; }
 private:
  struct Position {
    int64_t whole = 0;
    float fraction = 0.0f;
    float roundoff = 0.0f;
    void Advance(float turns);
    float Difference(const Position& other) const;
  };
  const char* DriveBlocker(const G431_Snapshot& sample, bool commutation, bool position) const;
  const char* CalibrationBlocker(CalibrationKind kind, const G431_Snapshot& sample,
                                 CalibrationSettings& settings) const;
  bool StartCalibration(CalibrationKind kind, const G431_Snapshot& sample, const char** blocker);
  Position MeasuredPosition() const;
  bool SoftTravelEnabled() const;
  bool TrajectoryEnabled() const;
  void UpdateReference(float dt);
  bool FollowingError(float dt);
  void UpdateCurrentLimits();
  AxisOutput Voltage(float alpha, float beta) const;
  void ResetDrive();
  AxisConfig config_{};
  PositionEstimator estimator_{};
  Servo servo_{ServoConfig{}};
  Calibration calibration_{};
  CoggingTable cogging_{};
  AxisStatus status_{};
  float iq_target_ = 0.0f, iq_command_ = 0.0f, velocity_target_ = 0.0f, feedforward_torque_nm_ = 0.0f;
  Position target_{}, goal_{}, position_reference_{};
  float position_reference_value_ = 0.0f;
  bool tracking_move_ = false;
  float outer_elapsed_ = 0.0f, outer_phase_ = 0.0f;
  float following_elapsed_ = -1.0f;  // Negative until a violation is observed.
  float test_duty_[3] = {0.5f, 0.5f, 0.5f};
  uint32_t test_start_tick_ = 0, test_duration_ticks_ = 0, last_command_tick_ = 0;
  float last_alpha_v_ = 0.0f, previous_alpha_v_ = 0.0f;
  bool remote_ = false, configured_ = false, calibration_pending_ = false, calibration_output_off_ = false;
};
const char* AxisStateName(AxisState state);
}  // namespace phasechord
