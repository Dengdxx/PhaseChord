#pragma once

#include <cstddef>
#include <cstdint>

namespace phasechord {

struct AxisConfig {
  static constexpr std::size_t kTableSize = 256;
  static constexpr float kNominalCurrentGain = 3.3f / (4096.0f * .005f * 20.0f);

  std::uint32_t pwm_hz = 20000;
  std::uint32_t deadtime_ns = 200;
  std::uint32_t deadline_margin_ns = 2000;
  float sample_fraction = .9f;
  float min_duty = .15f;
  float pll_filter_hz = 400.0f;
  float angle_delay_us = 0.0f;
  std::uint32_t pole_pairs = 0;
  std::int32_t direction = 1;
  float electrical_offset_rad = 0.0f;
  float phase_resistance_ohm = 0.0f;
  float phase_inductance_h = 0.0f;
  float current_bandwidth_hz = 200.0f;
  float torque_constant_nm_per_a = 0.0f;
  float current_limit_a = 0.0f;
  float trip_current_a = 0.0f;
  float bus_voltage_v = 0.0f;
  float position_kp = 0.0f;
  float position_ki = 0.0f;
  float position_kd = 0.0f;
  float position_integral_limit_nm = 0.0f;
  float torque_limit_nm = 0.0f;
  float velocity_limit_turns_s = 0.0f;
  float stop_ramp_a_s = 1.0f;
  std::uint32_t command_timeout_ms = 500;
  std::uint32_t commutation_calibrated = 0;
  float current_offset_counts[3] = {2048.0f, 2048.0f, 2048.0f};
  float current_gain_a_per_count[3] = {kNominalCurrentGain, kNominalCurrentGain,
                                      kNominalCurrentGain};
  std::uint32_t current_zero_valid_mask = 0;
  float calibration_voltage_v = 0.0f;
  float calibration_current_a = 0.0f;
  float calibration_speed_turns_s = .1f;
  float calibration_settle_s = .2f;
  float deadtime_comp_v = 0.0f;
  float deadtime_blend_a = .1f;
  std::uint32_t encoder_correction_enabled = 0;
  std::uint32_t cogging_enabled = 0;
  float encoder_correction_scale_turns = 0.0f;
  float cogging_scale_a = 0.0f;
  std::int8_t encoder_correction[kTableSize]{};
  std::int16_t cogging[kTableSize]{};
  std::uint32_t can_node_id = 1;
  std::uint32_t adc_min_counts = 1;
  std::uint32_t adc_max_counts = 4094;
  float calibration_resistance_max_beta_ratio = 0;
  float calibration_resistance_target_a = 0;
  float trajectory_velocity_turns_s = 0;
  float trajectory_accel_turns_s2 = 0;
  float following_position_turns = 0;
  float following_velocity_turns_s = 0;
  std::uint32_t following_timeout_ms = 0;
  float soft_min_turns = 0;
  float soft_max_turns = 0;
  float soft_velocity_turns_s = 0;
  float iq_slew_a_s = 0;
  std::uint32_t resistance_feedforward_enabled = 0;
  std::uint32_t inductance_feedforward_enabled = 0;
  std::uint32_t back_emf_feedforward_enabled = 0;
  float inertia_kg_m2 = 0;
  float friction_positive_nm = 0;
  float friction_negative_nm = 0;
  float friction_blend_turns_s = 0.01f;
};

bool ConfigValid(const AxisConfig& config);
bool ConfigGet(const AxisConfig& config, const char* key, float& value);
bool ConfigSet(AxisConfig& config, const char* key, float value);

constexpr std::uint32_t kConfigVersion = 2;
constexpr std::size_t kConfigRecordSize = 20 + 4 * 64 + 3 * AxisConfig::kTableSize;
// The v2 flash record, before doubleword padding and the commit marker.
void ConfigEncodeRecord(const AxisConfig& config, std::uint8_t* record, std::uint32_t sequence = 0);
bool ConfigDecodeRecord(const std::uint8_t* record, AxisConfig& config);

constexpr std::size_t kConfigPageSize = 2048;
constexpr unsigned kConfigPageCount = 2;

// Page indices are zero-based within the reserved region. Program writes one
// aligned doubleword with its least significant byte at the lowest address.
struct ConfigFlashIo {
  void* context;
  bool (*read)(void*, unsigned page, std::size_t offset, void*, std::size_t length);
  bool (*erase)(void*, unsigned page);
  bool (*program)(void*, unsigned page, std::size_t offset, std::uint64_t value);
};

// Loads defaults if no supported record is readable.
bool ConfigLoad(const ConfigFlashIo& io, AxisConfig& config);
// Run from foreground after disabling outputs and pausing acquisition.
bool ConfigSave(const ConfigFlashIo& io, const AxisConfig& config);

}  // namespace phasechord
