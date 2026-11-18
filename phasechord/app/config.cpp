#include "app/config.hpp"
#include "board/pwm_timing.h"

#include <cmath>
#include <cstring>
#include <limits>

namespace phasechord {
namespace {

enum class Kind { kFloat, kUnsigned, kDirection, kRate, kGain, kZeroMask };

struct Field {
  const char* key;
  std::size_t offset;
  float minimum;
  float maximum;
  Kind kind;
};

#define FIELD(member, low, high, kind) \
  {#member, offsetof(AxisConfig, member), low, high, Kind::kind}
#define PHASE_FIELD(key, member, index, low, high, kind) \
  {key, offsetof(AxisConfig, member) + index * sizeof(float), low, high, Kind::kind}

// Both versions place their scalar fields before the two correction tables.
constexpr Field kFields[] = {
  FIELD(pwm_hz, 20000, 40000, kRate),
  FIELD(deadtime_ns, 1, G431_PWM_MAX_DEADTIME_NS, kUnsigned),
  FIELD(deadline_margin_ns, G431_PWM_MIN_MARGIN_NS, 24999, kUnsigned),
  FIELD(sample_fraction, .5f, .99f, kFloat),
  FIELD(min_duty, .0001f, .4999f, kFloat),
  FIELD(pll_filter_hz, 0, 3000, kFloat),
  FIELD(angle_delay_us, 0, 25, kFloat),
  FIELD(pole_pairs, 0, 256, kUnsigned),
  FIELD(direction, -1, 1, kDirection),
  FIELD(electrical_offset_rad, -6.2831855f, 6.2831855f, kFloat),
  FIELD(phase_resistance_ohm, 0, 10000, kFloat),
  FIELD(phase_inductance_h, 0, 10, kFloat),
  FIELD(current_bandwidth_hz, 1, 5000, kFloat),
  FIELD(torque_constant_nm_per_a, 0, 100, kFloat),
  FIELD(current_limit_a, 0, 100, kFloat),
  FIELD(trip_current_a, 0, 100, kFloat),
  FIELD(bus_voltage_v, 0, 100, kFloat),
  FIELD(position_kp, 0, 100000, kFloat),
  FIELD(position_ki, 0, 100000, kFloat),
  FIELD(position_kd, 0, 100000, kFloat),
  FIELD(position_integral_limit_nm, 0, 1000, kFloat),
  FIELD(torque_limit_nm, 0, 1000, kFloat),
  FIELD(velocity_limit_turns_s, 0, 1000, kFloat),
  FIELD(stop_ramp_a_s, .001f, 10000, kFloat),
  FIELD(command_timeout_ms, 1, 10000, kUnsigned),
  FIELD(commutation_calibrated, 0, 1, kUnsigned),
  PHASE_FIELD("offset_a", current_offset_counts, 0, 1, 4094, kFloat),
  PHASE_FIELD("offset_b", current_offset_counts, 1, 1, 4094, kFloat),
  PHASE_FIELD("offset_c", current_offset_counts, 2, 1, 4094, kFloat),
  PHASE_FIELD("gain_a", current_gain_a_per_count, 0, -.1f, .1f, kGain),
  PHASE_FIELD("gain_b", current_gain_a_per_count, 1, -.1f, .1f, kGain),
  PHASE_FIELD("gain_c", current_gain_a_per_count, 2, -.1f, .1f, kGain),
  FIELD(current_zero_valid_mask, 0, 7, kZeroMask),
  FIELD(calibration_voltage_v, 0, 100, kFloat),
  FIELD(calibration_current_a, 0, 100, kFloat),
  FIELD(calibration_speed_turns_s, 0, 100, kFloat),
  FIELD(calibration_settle_s, 0, 60, kFloat),
  FIELD(deadtime_comp_v, 0, 100, kFloat),
  FIELD(deadtime_blend_a, .0001f, 100, kFloat),
  FIELD(encoder_correction_enabled, 0, 1, kUnsigned),
  FIELD(cogging_enabled, 0, 1, kUnsigned),
  FIELD(encoder_correction_scale_turns, 0, .25f, kFloat),
  FIELD(cogging_scale_a, 0, 100, kFloat),
  FIELD(can_node_id, 1, 127, kUnsigned),
  FIELD(adc_min_counts, 1, 4094, kUnsigned),
  FIELD(adc_max_counts, 1, 4094, kUnsigned),
  FIELD(calibration_resistance_max_beta_ratio, 0, 10, kFloat),
  FIELD(calibration_resistance_target_a, 0, 100, kFloat),
  FIELD(trajectory_velocity_turns_s, 0, 1000, kFloat),
  FIELD(trajectory_accel_turns_s2, 0, 100000, kFloat),
  FIELD(following_position_turns, 0, 1000, kFloat),
  FIELD(following_velocity_turns_s, 0, 1000, kFloat),
  FIELD(following_timeout_ms, 0, 10000, kUnsigned),
  FIELD(soft_min_turns, -1000, 1000, kFloat),
  FIELD(soft_max_turns, -1000, 1000, kFloat),
  FIELD(soft_velocity_turns_s, 0, 1000, kFloat),
  FIELD(iq_slew_a_s, 0, 10000, kFloat),
  FIELD(resistance_feedforward_enabled, 0, 1, kUnsigned),
  FIELD(inductance_feedforward_enabled, 0, 1, kUnsigned),
  FIELD(back_emf_feedforward_enabled, 0, 1, kUnsigned),
  FIELD(inertia_kg_m2, 0, 1000, kFloat),
  FIELD(friction_positive_nm, 0, 1000, kFloat),
  FIELD(friction_negative_nm, 0, 1000, kFloat),
  FIELD(friction_blend_turns_s, 1e-06f, 1000, kFloat),
};

#undef PHASE_FIELD
#undef FIELD

const Field* FindField(const char* key) {
  for (const auto& field : kFields) {
    if (std::strcmp(key, field.key) == 0) { return &field; }
  }
  return nullptr;
}

template <typename T>
T GetAt(const AxisConfig& config, const Field& field) {
  T result;
  std::memcpy(&result, reinterpret_cast<const unsigned char*>(&config) + field.offset,
              sizeof(result));
  return result;
}

template <typename T>
void SetAt(AxisConfig& config, const Field& field, T value) {
  std::memcpy(reinterpret_cast<unsigned char*>(&config) + field.offset, &value,
              sizeof(value));
}

float FieldValue(const AxisConfig& config, const Field& field) {
  switch (field.kind) {
    case Kind::kFloat:
    case Kind::kGain:
      return GetAt<float>(config, field);
    case Kind::kDirection:
      return static_cast<float>(GetAt<std::int32_t>(config, field));
    default:
      return static_cast<float>(GetAt<std::uint32_t>(config, field));
  }
}

bool FieldValid(const Field& field, float value) {
  if (!std::isfinite(value) || value < field.minimum || value > field.maximum) {
    return false;
  }
  switch (field.kind) {
    case Kind::kGain:
      return std::fabs(value) >= .00001f;
    case Kind::kDirection:
      return value == -1.0f || value == 1.0f;
    case Kind::kRate:
      return value == 20000.0f || value == 30000.0f || value == 40000.0f;
    case Kind::kUnsigned:
    case Kind::kZeroMask:
      return value == static_cast<float>(static_cast<std::uint32_t>(value));
    case Kind::kFloat:
      return true;
  }
  return false;
}

constexpr std::uint32_t kMagic = 0x4746434b;  // KCFG
constexpr std::size_t kV1FieldCount = 44;
constexpr std::uint64_t kCommitMarker = 0x2154494d4d4f434b;  // KCOMMIT!
constexpr std::size_t kDoublewordBytes = 8;
constexpr std::size_t kMarkerOffset = kConfigPageSize - kDoublewordBytes;
constexpr std::size_t kCrcOffset = 16;
constexpr std::size_t kHeaderBytes = 20;
constexpr std::size_t kFieldCount = sizeof(kFields) / sizeof(kFields[0]);
constexpr std::size_t PayloadBytes(std::size_t fields) {
  return 4 * fields + 3 * AxisConfig::kTableSize;
}
constexpr std::size_t kPayloadBytes = PayloadBytes(kFieldCount);
constexpr std::size_t kRecordBytes = kHeaderBytes + kPayloadBytes;
static_assert(kRecordBytes == kConfigRecordSize, "Transfer and flash use the same record");
static_assert(kRecordBytes <= kMarkerOffset, "Configuration must fit in a flash page");
static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559,
              "Configuration uses binary32 float");

template <typename UInt>
UInt ReadLittleEndian(const std::uint8_t* src) {
  UInt result = 0;
  for (std::size_t i = 0; i < sizeof(result); ++i) {
    result |= static_cast<UInt>(src[i]) << (8 * i);
  }
  return result;
}

template <typename UInt>
void WriteLittleEndian(std::uint8_t* dst, UInt value) {
  for (std::size_t i = 0; i < sizeof(value); ++i) {
    dst[i] = static_cast<std::uint8_t>(value >> (8 * i));
  }
}

void Encode(const AxisConfig& config, std::uint8_t* dst) {
  for (const auto& field : kFields) {
    WriteLittleEndian(dst, GetAt<std::uint32_t>(config, field));
    dst += 4;
  }
  for (const auto entry : config.encoder_correction) {
    *dst++ = static_cast<std::uint8_t>(entry);
  }
  for (const auto entry : config.cogging) {
    WriteLittleEndian(dst, static_cast<std::uint16_t>(entry));
    dst += 2;
  }
}

void Decode(AxisConfig& config, const std::uint8_t* src, std::size_t fields) {
  if (fields == kV1FieldCount) { config = AxisConfig{}; }
  for (std::size_t i = 0; i < fields; ++i) {
    SetAt(config, kFields[i], ReadLittleEndian<std::uint32_t>(src));
    src += 4;
  }
  for (auto& entry : config.encoder_correction) {
    const int raw = *src++;
    entry = static_cast<std::int8_t>(raw < 0x80 ? raw : raw - 0x100);
  }
  for (auto& entry : config.cogging) {
    const int raw = ReadLittleEndian<std::uint16_t>(src);
    entry = static_cast<std::int16_t>(raw < 0x8000 ? raw : raw - 0x10000);
    src += 2;
  }
}

std::uint32_t UpdateCrc(std::uint32_t crc, const std::uint8_t* data, std::size_t size) {
  for (std::size_t i = 0; i < size; ++i) {
    crc ^= data[i];
    for (unsigned bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
  }
  return crc;
}

std::uint32_t RecordCrc(const std::uint8_t* record, std::size_t size) {
  const auto header_crc = UpdateCrc(0xffffffffu, record, kCrcOffset);
  return ~UpdateCrc(header_crc, record + kHeaderBytes, size);
}

struct Slot {
  unsigned page;
  std::uint32_t sequence;
  bool valid;
};

Slot ReadSlot(const ConfigFlashIo& io, unsigned page, AxisConfig& config,
              std::uint8_t* record) {
  std::uint8_t marker[kDoublewordBytes];
  if (!io.read(io.context, page, kMarkerOffset, marker, sizeof(marker)) ||
      ReadLittleEndian<std::uint64_t>(marker) != kCommitMarker ||
      !io.read(io.context, page, 0, record, kHeaderBytes) ||
      ReadLittleEndian<std::uint32_t>(record) != kMagic) {
    return {page, 0, false};
  }
  const auto version = ReadLittleEndian<std::uint32_t>(record + 4);
  const auto fields = version == 1 ? kV1FieldCount : kFieldCount;
  const auto size = PayloadBytes(fields);
  if ((version != 1 && version != kConfigVersion) || ReadLittleEndian<std::uint32_t>(record + 8) != size ||
      !io.read(io.context, page, kHeaderBytes, record + kHeaderBytes, size) ||
      ReadLittleEndian<std::uint32_t>(record + kCrcOffset) != RecordCrc(record, size)) {
    return {page, 0, false};
  }
  Decode(config, record + kHeaderBytes, fields);
  return {page, ReadLittleEndian<std::uint32_t>(record + 12), ConfigValid(config)};
}

Slot NewestSlot(const ConfigFlashIo& io, AxisConfig* config, std::uint8_t* record) {
  Slot newest{};
  AxisConfig candidate;
  for (unsigned page = 0; page < kConfigPageCount; ++page) {
    const Slot slot = ReadSlot(io, page, candidate, record);
    const auto difference = slot.sequence - newest.sequence;
    if (slot.valid && (!newest.valid || (difference != 0 && difference < 0x80000000u))) {
      newest = slot;
      if (config != nullptr) { *config = candidate; }
    }
  }
  return newest;
}

}  // namespace

void ConfigEncodeRecord(const AxisConfig& config, std::uint8_t* record, std::uint32_t sequence) {
  WriteLittleEndian(record, kMagic);
  WriteLittleEndian(record + 4, kConfigVersion);
  WriteLittleEndian(record + 8, static_cast<std::uint32_t>(kPayloadBytes));
  WriteLittleEndian(record + 12, sequence);
  Encode(config, record + kHeaderBytes);
  WriteLittleEndian(record + kCrcOffset, RecordCrc(record, kPayloadBytes));
}

bool ConfigDecodeRecord(const std::uint8_t* record, AxisConfig& config) {
  if (ReadLittleEndian<std::uint32_t>(record) != kMagic ||
      ReadLittleEndian<std::uint32_t>(record + 4) != kConfigVersion ||
      ReadLittleEndian<std::uint32_t>(record + 8) != kPayloadBytes ||
      ReadLittleEndian<std::uint32_t>(record + kCrcOffset) != RecordCrc(record, kPayloadBytes)) {
    return false;
  }
  Decode(config, record + kHeaderBytes, kFieldCount);
  return ConfigValid(config);
}

bool ConfigValid(const AxisConfig& config) {
  for (const auto& field : kFields) {
    if (!FieldValid(field, FieldValue(config, field))) { return false; }
  }
  if (config.adc_min_counts >= config.adc_max_counts ||
      ((config.soft_min_turns != 0 || config.soft_max_turns != 0) &&
       config.soft_min_turns >= config.soft_max_turns) ||
      (config.soft_velocity_turns_s > 0 && config.soft_velocity_turns_s >= config.velocity_limit_turns_s) ||
      (config.trajectory_velocity_turns_s > 0 && config.velocity_limit_turns_s > 0 &&
       config.trajectory_velocity_turns_s > config.velocity_limit_turns_s) ||
      (config.back_emf_feedforward_enabled && (config.torque_constant_nm_per_a == 0 || config.pole_pairs == 0))) {
    return false;
  }
  for (unsigned i = 0; i < 3; ++i) {
    if ((config.current_zero_valid_mask & (1U << i)) &&
        (config.current_offset_counts[i] < config.adc_min_counts ||
         config.current_offset_counts[i] > config.adc_max_counts)) { return false; }
  }
  const G431_PwmConfig pwm{config.pwm_hz, config.deadtime_ns, config.deadline_margin_ns,
                          config.sample_fraction, config.min_duty};
  G431_PwmTiming timing;
  return G431_PwmMakeTiming(&pwm, &timing);
}

bool ConfigGet(const AxisConfig& config, const char* key, float& value) {
  const Field* field = FindField(key);
  if (field == nullptr) { return false; }
  value = FieldValue(config, *field);
  return true;
}

bool ConfigSet(AxisConfig& config, const char* key, float value) {
  const Field* field = FindField(key);
  if (field == nullptr || field->kind == Kind::kZeroMask || !FieldValid(*field, value)) {
    return false;
  }
  if (value == FieldValue(config, *field)) { return true; }

  if (field->offset == offsetof(AxisConfig, direction) ||
      field->offset == offsetof(AxisConfig, pole_pairs) ||
      field->offset == offsetof(AxisConfig, electrical_offset_rad)) {
    config.commutation_calibrated = 0;
    config.cogging_enabled = 0;
    if (field->offset == offsetof(AxisConfig, direction)) { config.encoder_correction_enabled = 0; }
  }

  constexpr auto offset_start = offsetof(AxisConfig, current_offset_counts);
  if (field->offset >= offset_start && field->offset < offset_start + 3 * sizeof(float)) {
    const auto phase = (field->offset - offset_start) / sizeof(float);
    config.current_zero_valid_mask &= ~(1u << phase);
  }
  switch (field->kind) {
    case Kind::kFloat:
    case Kind::kGain:
      SetAt(config, *field, value);
      break;
    case Kind::kDirection:
      SetAt(config, *field, static_cast<std::int32_t>(value));
      break;
    default:
      SetAt(config, *field, static_cast<std::uint32_t>(value));
      break;
  }
  return true;
}

bool ConfigLoad(const ConfigFlashIo& io, AxisConfig& config) {
  std::uint8_t record[kRecordBytes];
  if (NewestSlot(io, &config, record).valid) { return true; }
  config = AxisConfig{};
  return false;
}

bool ConfigSave(const ConfigFlashIo& io, const AxisConfig& config) {
  if (!ConfigValid(config)) { return false; }

  constexpr auto aligned_size = (kRecordBytes + kDoublewordBytes - 1) & ~(kDoublewordBytes - 1);
  std::uint8_t record[aligned_size];
  const Slot current = NewestSlot(io, nullptr, record);
  const unsigned page = current.valid ? 1u - current.page : 0u;
  const auto sequence = current.valid ? current.sequence + 1u : 1u;
  ConfigEncodeRecord(config, record, sequence);
  std::memset(record + kRecordBytes, 0xff, aligned_size - kRecordBytes);

  if (!io.erase(io.context, page)) { return false; }
  for (std::size_t offset = 0; offset < aligned_size; offset += kDoublewordBytes) {
    const auto word = ReadLittleEndian<std::uint64_t>(record + offset);
    if (!io.program(io.context, page, offset, word)) { return false; }
  }
  return io.program(io.context, page, kMarkerOffset, kCommitMarker);
}

}  // namespace phasechord
