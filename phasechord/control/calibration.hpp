#pragma once

#include "position_estimator.hpp"

#include <array>
#include <cstdint>

namespace phasechord {

constexpr std::uint16_t kCoggingTableSize = 256;
using CoggingTable = std::array<std::int16_t, kCoggingTableSize>;

enum class CalibrationKind { kNone, kResistance, kInductance, kCommutation, kEncoderCorrection, kCogging };
enum class CalibrationState { kIdle, kRunning, kComplete, kFailed };
enum class CalibrationFailure {
  kNone, kSettings, kCancelled, kTimeout, kInvalidSample, kOvercurrent, kMotion, kInsufficientResponse,
};
enum class CalibrationDrive { kOff, kVoltage, kPosition };

struct CalibrationSettings {
  float voltage_v = 0.0f;  // Maximum alpha-beta magnitude. R/L use half and full voltage.
  float max_current_a = 0.0f;  // Absolute limit per phase and for the alpha-beta current vector.
  float min_current_a = 0.0f;  // Minimum current excursion for R/L.
  float phase_resistance_ohm = 0.0f;  // Required for L.
  float resistance_max_beta_ratio = 0.0f;  // Maximum |mean Iβ| / |mean Iα| per R point; zero disables.
  float resistance_target_a = 0.0f;  // Full current target for R; zero selects fixed voltage.
  float timeout_s = 0.0f;
  float settle_s = 0.0f;
  float average_s = 0.0f;  // At each R or cogging point, or total time measuring L.
  float pulse_s = 0.0f;  // Half-period of the L excitation.
  float sweep_electrical_turns_s = 0.0f;
  std::uint16_t pole_pairs = 0;
  float position_tolerance_turns = 0.0f;  // Cogging hold; must be below half a bin.
  float velocity_tolerance_turns_s = 0.0f;  // R/L and cogging acquisition.
};

struct CalibrationInput {
  float dt_s = 0.0f;  // Time between successive current measurements.
  float phase_a_a = 0.0f;
  float phase_b_a = 0.0f;
  // Average alpha voltage across that same interval, including any PWM update in it.
  float applied_alpha_v = 0.0f;
  bool applied_voltage_valid = false;
  std::uint16_t encoder_raw = 0;
  PositionEstimate position{};
  float iq_a = 0.0f;  // Measured at this sample with the current Park angle, for cogging.
  bool current_valid = false;
  bool encoder_valid = false;
};

struct CalibrationAction {
  CalibrationDrive drive = CalibrationDrive::kOff;
  float alpha_v = 0.0f;
  float beta_v = 0.0f;
  std::int64_t position_whole_turns = 0;
  float position_fractional_turns = 0.0f;
};

struct CalibrationResult {
  float phase_resistance_ohm = 0.0f;
  float phase_inductance_h = 0.0f;
  std::int8_t direction = 0;
  float electrical_offset_rad = 0.0f;
  std::array<std::int8_t, PositionEstimatorConfig::correction_size> encoder_table{};
  float encoder_scale_turns = 0.0f;  // Full-scale magnitude, corresponding to 127.
  CoggingTable cogging_table{};
  float cogging_scale_a = 0.0f;  // Full-scale magnitude, corresponding to 32767.
};

struct ResistancePoint {
  float mean_alpha_a = 0.0f;
  float mean_beta_a = 0.0f;
  float mean_alpha_v = 0.0f;
  bool valid = false;
};

struct ResistanceDiagnostics {
  ResistancePoint low;
  ResistancePoint high;
};

// Corrected mechanical fraction in [0, 1), in the same coordinate as calibration.
float CoggingCurrent(const CoggingTable& table, float scale_a, float fractional_turns);

class Calibration {
 public:
  static const char* SettingsBlocker(CalibrationKind kind, const CalibrationSettings& settings);
  bool Start(CalibrationKind kind, const CalibrationSettings& settings);
  CalibrationAction Step(const CalibrationInput& input);
  void Cancel();
  CalibrationState state() const { return state_; }
  CalibrationFailure failure() const { return failure_; }
  CalibrationKind kind() const { return kind_; }
  float progress() const;
  const CalibrationResult* result() const { return state_ == CalibrationState::kComplete ? &result_ : nullptr; }
  const ResistanceDiagnostics& resistance_diagnostics() const { return resistance_diagnostics_; }

 private:
  enum class Stage { kBegin, kSettle, kMeasure, kSweep, kReverseSettle, kReverseSweep, kReduce, kQuantize };

  CalibrationAction Fail(CalibrationFailure failure);
  CalibrationAction StepResistance(const CalibrationInput& input, float beta_a);
  CalibrationAction StepInductance(const CalibrationInput& input);
  CalibrationAction StepEncoder(const CalibrationInput& input);
  CalibrationAction StepCogging(const CalibrationInput& input);
  CalibrationAction StepTable();
  void ChangeStage(Stage stage);
  CalibrationAction Voltage(float alpha_v, float beta_v = 0.0f) const;
  CalibrationAction SweepVoltage() const;
  CalibrationAction CoggingPosition() const;

  CalibrationSettings settings_{};
  CalibrationResult result_{};
  ResistanceDiagnostics resistance_diagnostics_{};
  CalibrationState state_ = CalibrationState::kIdle;
  CalibrationFailure failure_ = CalibrationFailure::kNone;
  CalibrationKind kind_ = CalibrationKind::kNone;
  Stage stage_ = Stage::kBegin;
  float elapsed_s_ = 0.0f;
  float elapsed_roundoff_s_ = 0.0f;
  float stage_s_ = 0.0f;
  float measurement_s_ = 0.0f;
  float sum_ = 0.0f;
  float sum_square_ = 0.0f;
  float other_sum_ = 0.0f;
  float sum_beta_ = 0.0f;
  float first_current_a_ = 0.0f;
  float first_voltage_v_ = 0.0f;
  float resistance_voltage_v_ = 0.0f;
  float resistance_lower_voltage_v_ = 0.0f;
  float resistance_upper_voltage_v_ = 0.0f;
  float previous_current_a_ = 0.0f;
  float minimum_current_a_ = 0.0f;
  float maximum_current_a_ = 0.0f;
  bool high_voltage_ = false;
  bool capturing_encoder_ = false;
  std::int64_t position_origin_turns_ = 0;
  int cogging_start_grid_ = 0;
  float sweep_turns_ = 0.0f;
  float previous_sweep_turns_ = 0.0f;
  float sweep_raw_start_turns_ = 0.0f;
  int next_encoder_grid_ = 0;
  float raw_turns_ = 0.0f;
  std::uint16_t previous_raw_ = 0;
  std::int8_t direction_ = 0;
  std::uint16_t point_ = 0;
  std::uint16_t captured_ = 0;
  float table_mean_ = 0.0f;
  float table_scale_ = 0.0f;
  std::array<float, PositionEstimatorConfig::correction_size> table_{};
};

}  // namespace phasechord
