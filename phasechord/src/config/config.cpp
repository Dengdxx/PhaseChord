/** @file phasechord/src/config/config.cpp
 *  @brief 校验轴配置并实现 Flash 配置记录的编解码和双页提交。
 */

#include "config/config.hpp"
#include "board/pwm_timing.h"

#include <cmath>
#include <cstring>
#include <limits>

namespace phasechord {
namespace {

// 键值的磁盘/传输类型决定读取时的解释方式与额外的取值约束。
enum class Kind : std::uint8_t {
  kFloat,
  kUnsigned,
  kDirection,
  kRate,
  kGain,
  kZeroMask
};

// 一个可按名访问的标量：offset 从 AxisConfig 起始处按字节计。
// minimum/maximum 是字段的通用取值范围，Kind 再附加整数、符号或枚举约束。
struct Field {
  const char* key;
  float minimum;
  float maximum;
  std::uint16_t offset;
  Kind kind;
};
static_assert(sizeof(AxisConfig) <= std::numeric_limits<std::uint16_t>::max(),
              "AxisConfig offset must fit in uint16_t");

// 键名即成员名；PHASE_FIELD 用于数组元素，键名与成员名不同。
#define FIELD(member, low, high, kind) \
  {#member, low, high,                 \
   static_cast<std::uint16_t>(offsetof(AxisConfig, member)), Kind::kind}
#define PHASE_FIELD(key, member, index, low, high, kind)     \
  {key, low, high,                                           \
   static_cast<std::uint16_t>(offsetof(AxisConfig, member) + \
                              index * sizeof(float)),        \
   Kind::kind}

// 字段顺序也是标量区的序列化顺序。演进格式时保留旧字段位置，并同步更新版本和读写逻辑。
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

    // v3 扩展保留前 64 项的顺序。
    FIELD(outer_loop_mode, 0, 1, kUnsigned),
    FIELD(cascade_position_kp, 0, 100000, kFloat),
    FIELD(velocity_kp, 0, 100000, kFloat),
    FIELD(velocity_ki, 0, 100000, kFloat),
    // v4 扩展保留前 68 项的顺序。
    FIELD(velocity_integral_limit_nm, 0, 1000, kFloat),
    // v5 扩展保留前 69 项的顺序。
    FIELD(can_fd, 0, 1, kUnsigned),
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

// 按字段类型从结构体中取值；对外统一为 float，整数与方向也在此转换。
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

// 先做有限性与范围检查，再按 Kind 排除非整数、零增益、非法方向和非标称 PWM 频率。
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
constexpr std::size_t kV2FieldCount = 64;
constexpr std::size_t kV3FieldCount = 68;
constexpr std::size_t kV4FieldCount = 69;
// 提交双字最后写入；只有它落盘，记录才算完整（ASCII "KCOMMIT!"）。
constexpr std::uint64_t kCommitMarker = 0x2154494d4d4f434b;  // KCOMMIT!
constexpr std::size_t kDoublewordBytes = 8;
// 记录从页首开始，提交双字固定在页末双字，二者之间的空间不作数据使用。
constexpr std::size_t kMarkerOffset = kConfigPageSize - kDoublewordBytes;
// 头部依次为魔数、版本、负载长度、序号与 CRC；CRC 覆盖 [0,16) 和负载区。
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

// 返回已知版本头部所声明的标量数，魔数、版本或负载长度错误时返回零。
std::size_t HeaderFields(const std::uint8_t* record) {
  if (ReadLittleEndian<std::uint32_t>(record) != kMagic) {
    return 0;
  }
  std::size_t fields;
  switch (ReadLittleEndian<std::uint32_t>(record + 4)) {
    case 1:
      fields = kV1FieldCount;
      break;
    case 2:
      fields = kV2FieldCount;
      break;
    case 3:
      fields = kV3FieldCount;
      break;
    case 4:
      fields = kV4FieldCount;
      break;
    case kConfigVersion:
      fields = kFieldCount;
      break;
    default:
      return 0;
  }
  return ReadLittleEndian<std::uint32_t>(record + 8) == PayloadBytes(fields)
             ? fields
             : 0;
}

// 标量按 kFields 顺序写为 32 位小端，随后是 int8 编码器表和 int16 齿槽表。
// 先转无符号再写，保证负数的补码表示与旧固件一致。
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

// 旧版本缺少标量区的尾部字段，先恢复默认值再覆盖已有字段。
// 两张表在各版本中布局相同，均按补码还原有符号值。
void Decode(AxisConfig& config, const std::uint8_t* src, std::size_t fields) {
  if (fields != kFieldCount) {
    config = AxisConfig{};
  }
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

// CRC-32/ISO-HDLC：反射多项式 0xEDB88320，逐位处理，调用方负责初值与最终异或。
std::uint32_t UpdateCrc(std::uint32_t crc, const std::uint8_t* data, std::size_t size) {
  for (std::size_t i = 0; i < size; ++i) {
    crc ^= data[i];
    for (unsigned bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
  }
  return crc;
}

// CRC 字段本身、对齐填充与提交双字都不参与计算；size 是本版本负载长度。
std::uint32_t RecordCrc(const std::uint8_t* record, std::size_t size) {
  const auto header_crc = UpdateCrc(0xffffffffu, record, kCrcOffset);
  return ~UpdateCrc(header_crc, record + kHeaderBytes, size);
}

// 一页候选记录：valid 表示提交标记、头部、负载与字段范围全部通过。
struct Slot {
  unsigned page;
  std::uint32_t sequence;
  bool valid;
};

// 先查提交双字，标记无效时跳过该页，否则再核对记录的魔数、版本、长度和 CRC。
// read 失败（如 ECC 错误）按无效处理，由调用方尝试另一页。
Slot ReadSlot(const ConfigFlashIo& io, unsigned page, AxisConfig& config,
              std::uint8_t* record) {
  std::uint8_t marker[kDoublewordBytes];
  if (!io.read(io.context, page, kMarkerOffset, marker, sizeof(marker)) ||
      ReadLittleEndian<std::uint64_t>(marker) != kCommitMarker ||
      !io.read(io.context, page, 0, record, kHeaderBytes)) {
    return {page, 0, false};
  }
  const auto fields = HeaderFields(record);
  const auto size = PayloadBytes(fields);
  if (fields == 0 ||
      !io.read(io.context, page, kHeaderBytes, record + kHeaderBytes, size) ||
      !ConfigDecodeRecord(record, kHeaderBytes + size, config)) {
    return {page, 0, false};
  }
  return {page, ReadLittleEndian<std::uint32_t>(record + 12), true};
}

// 32 位序号按模差比较，差值在 1..0x7FFFFFFF 内才算更新，可跨 0xFFFFFFFF 回绕。
// 序号相同或恰差 0x80000000 时保留先遍历到的页 0。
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

bool ConfigDecodeRecord(const std::uint8_t* record, std::size_t size,
                        AxisConfig& config) {
  if (size < kHeaderBytes) {
    return false;
  }
  const auto fields = HeaderFields(record);
  const auto payload = PayloadBytes(fields);
  if (fields == 0 || size != kHeaderBytes + payload ||
      ReadLittleEndian<std::uint32_t>(record + kCrcOffset) !=
          RecordCrc(record, payload)) {
    return false;
  }
  Decode(config, record + kHeaderBytes, fields);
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
  // 零偏有效位由校零流程维护，不能经通用写入通道直接伪造。
  if (field == nullptr || field->kind == Kind::kZeroMask || !FieldValid(*field, value)) {
    return false;
  }
  if (value == FieldValue(config, *field)) { return true; }

  // 换相相位改变后旧标定不再可信：清除换相有效位并关闭依赖相位的齿槽补偿；
  // 方向翻转还会改变编码器误差表坐标，故同时关闭该表。
  if (field->offset == offsetof(AxisConfig, direction) ||
      field->offset == offsetof(AxisConfig, pole_pairs) ||
      field->offset == offsetof(AxisConfig, electrical_offset_rad)) {
    config.commutation_calibrated = 0;
    config.cogging_enabled = 0;
    if (field->offset == offsetof(AxisConfig, direction)) { config.encoder_correction_enabled = 0; }
  }

  // 手工改动某相零偏后，该相原有的零点不再成立，清掉对应有效位。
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

  // 记录尾部用 0xFF 补齐到双字边界，提交双字最后写。
  constexpr auto aligned_size = (kRecordBytes + kDoublewordBytes - 1) & ~(kDoublewordBytes - 1);
  std::uint8_t record[aligned_size];
  const Slot current = NewestSlot(io, nullptr, record);
  const unsigned page = current.valid ? 1u - current.page : 0u;
  const auto sequence = current.valid ? current.sequence + 1u : 1u;
  ConfigEncodeRecord(config, record, sequence);
  std::memset(record + kRecordBytes, 0xff, aligned_size - kRecordBytes);

  // 擦除失败可能留下目标页的旧提交标记；擦除成功后各双字只编程一次。
  if (!io.erase(io.context, page)) { return false; }
  for (std::size_t offset = 0; offset < aligned_size; offset += kDoublewordBytes) {
    const auto word = ReadLittleEndian<std::uint64_t>(record + offset);
    if (!io.program(io.context, page, offset, word)) { return false; }
  }
  // 回调报错时提交标记也可能已写入，加载时以整条记录的校验结果和序号为准。
  return io.program(io.context, page, kMarkerOffset, kCommitMarker);
}

}  // namespace phasechord
