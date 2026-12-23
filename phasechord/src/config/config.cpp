/** @file phasechord/src/config/config.cpp
 *  @brief 校验轴配置并实现 Flash 配置记录的编解码和双页提交。
 */

#include "config/config.hpp"

#include <cmath>
#include <cstring>
#include <limits>

#include "board/pwm_timing.h"
#include "communication/crc.h"
#include "config/config_firmware_fields_generated.hpp"

namespace phasechord {
namespace {

using Kind = config_schema::FieldKind;
using Field = config_schema::FirmwareField;
using config_schema::kFields;

static_assert(sizeof(AxisConfig) <= std::numeric_limits<std::uint16_t>::max(),
              "AxisConfig offset must fit in uint16_t");
static_assert(AxisConfig::kOuterLoopCascade ==
                  config_schema::defaults::kOuterLoopMode,
              "outer_loop_mode default mismatch");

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
      for (const std::uint32_t allowed : config_schema::kAllowedPwmHz) {
        if (value == static_cast<float>(allowed)) {
          return true;
        }
      }
      return false;
    case Kind::kUnsigned:
    case Kind::kZeroMask:
      return value == static_cast<float>(static_cast<std::uint32_t>(value));
    case Kind::kFloat:
      return true;
  }
  return false;
}

constexpr std::uint32_t kMagic = 0x4746434b;  // KCFG
// 提交双字最后写入；只有它落盘，记录才算完整（ASCII "KCOMMIT!"）。
constexpr std::uint64_t kCommitMarker = 0x2154494d4d4f434b;  // KCOMMIT!
constexpr std::size_t kDoublewordBytes = 8;
// 记录从页首开始，提交双字固定在页末双字，二者之间的空间不作数据使用。
constexpr std::size_t kMarkerOffset = kConfigPageSize - kDoublewordBytes;
// 头部依次为魔数、版本、负载长度、序号与 CRC；CRC 覆盖 [0,16) 和负载区。
constexpr std::size_t kCrcOffset = 16;
constexpr std::size_t kHeaderBytes = config_schema::kHeaderBytes;
constexpr std::size_t kFieldCount = config_schema::kFieldCount;
constexpr std::size_t PayloadBytes(std::uint32_t version, std::size_t fields) {
  return 4 * fields + config_schema::VersionTableBytes(version);
}
constexpr std::size_t kPayloadBytes = PayloadBytes(kConfigVersion, kFieldCount);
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

// 返回已知版本头部所声明的标量数与版本，魔数、版本或负载长度错误时返回零。
std::size_t HeaderFields(const std::uint8_t* record, std::uint32_t& version) {
  if (ReadLittleEndian<std::uint32_t>(record) != kMagic) {
    return 0;
  }
  version = ReadLittleEndian<std::uint32_t>(record + 4);
  const auto fields = config_schema::VersionFieldCount(version);
  if (fields == 0) {
    return 0;
  }
  return ReadLittleEndian<std::uint32_t>(record + 8) ==
                 PayloadBytes(version, fields)
             ? fields
             : 0;
}

// 纯整数缩放旧版 int8 编码器表到 int16，避免引入浮点与 lround 库调用。
std::int16_t ScaleLegacyEncoderEntry(int v) {
  const int scaled =
      v >= 0 ? (v * 32767 + 63) / 127 : -((-v * 32767 + 63) / 127);
  if (scaled > 32767) return 32767;
  if (scaled < -32767) return -32767;
  return static_cast<std::int16_t>(scaled);
}

// 标量按 kFields 顺序写为 32 位小端，随后是两张 int16 表（编码器表与齿槽表）。
// 先转无符号再写，保证负数的补码表示与旧固件一致。
void Encode(const AxisConfig& config, std::uint8_t* dst) {
  for (const auto& field : kFields) {
    WriteLittleEndian(dst, GetAt<std::uint32_t>(config, field));
    dst += 4;
  }
  for (const auto entry : config.encoder_correction) {
    WriteLittleEndian(dst, static_cast<std::uint16_t>(entry));
    dst += 2;
  }
  for (const auto entry : config.cogging) {
    WriteLittleEndian(dst, static_cast<std::uint16_t>(entry));
    dst += 2;
  }
}

// 旧版本缺少标量区的尾部字段，先恢复默认值再覆盖已有字段。
// v8 起编码器表为 int16 小端补码；v1–v7 为 int8，解码时按 ±127→±32767
// 无损缩放。
void Decode(AxisConfig& config, const std::uint8_t* src, std::uint32_t version,
            std::size_t fields) {
  if (fields != kFieldCount) {
    config = AxisConfig{};
  }
  for (std::size_t i = 0; i < fields; ++i) {
    SetAt(config, kFields[i], ReadLittleEndian<std::uint32_t>(src));
    src += 4;
  }
  if (version >= 8u) {
    for (auto& entry : config.encoder_correction) {
      const int raw = ReadLittleEndian<std::uint16_t>(src);
      entry = static_cast<std::int16_t>(raw < 0x8000 ? raw : raw - 0x10000);
      src += 2;
    }
  } else {
    for (auto& entry : config.encoder_correction) {
      const int raw = *src++;
      const int signed_val = raw < 0x80 ? raw : raw - 0x100;
      entry = ScaleLegacyEncoderEntry(signed_val);
    }
  }
  for (auto& entry : config.cogging) {
    const int raw = ReadLittleEndian<std::uint16_t>(src);
    entry = static_cast<std::int16_t>(raw < 0x8000 ? raw : raw - 0x10000);
    src += 2;
  }
}

// CRC-32/ISO-HDLC：复用公共 CRC 原语，调用方负责初值与最终异或。
std::uint32_t UpdateCrc(std::uint32_t crc, const std::uint8_t* data, std::size_t size) {
  return PhaseChord_Crc32Update(crc, data, size);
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
  std::uint32_t version = 0;
  const auto fields = HeaderFields(record, version);
  const auto size = PayloadBytes(version, fields);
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
  std::uint32_t version = 0;
  const auto fields = HeaderFields(record, version);
  const auto payload = PayloadBytes(version, fields);
  if (fields == 0 || size != kHeaderBytes + payload ||
      ReadLittleEndian<std::uint32_t>(record + kCrcOffset) !=
          RecordCrc(record, payload)) {
    return false;
  }
  Decode(config, record + kHeaderBytes, version, fields);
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

bool ConfigIsMechanics(const char* key) {
  const Field* field = FindField(key);
  if (field == nullptr) {
    return false;
  }
  switch (field->offset) {
    case offsetof(AxisConfig, inertia_kg_m2):
    case offsetof(AxisConfig, friction_positive_nm):
    case offsetof(AxisConfig, friction_negative_nm):
    case offsetof(AxisConfig, friction_blend_turns_s):
    case offsetof(AxisConfig, viscous_nm_s_per_turn):
      return true;
    default:
      return false;
  }
}

bool ConfigSet(AxisConfig& config, const char* key, float value) {
  const Field* field = FindField(key);
  // 零偏有效位由校零流程维护，不能经通用写入通道直接伪造。
  if (field == nullptr || field->kind == Kind::kZeroMask || !FieldValid(*field, value)) {
    return false;
  }
  // 换相已标定标志只能由标定流程置位；允许经 ConfigSet 清零以主动使旧标定失效。
  if (field->offset == offsetof(AxisConfig, commutation_calibrated)) {
    if (value != 0.0f) {
      return false;
    }
    if (config.commutation_calibrated == 0 && config.cogging_enabled == 0) {
      return true;
    }
    config.commutation_calibrated = 0;
    config.cogging_enabled = 0;
    return true;
  }
  // 编码器与齿槽补偿开关保留 0/1 切换以兼容标定后 A/B
  // 对照，但启用须具备对应前提。
  if (field->offset == offsetof(AxisConfig, encoder_correction_enabled) &&
      value != 0.0f && !(config.encoder_correction_scale_turns > 0.0f)) {
    return false;
  }
  if (field->offset == offsetof(AxisConfig, cogging_enabled) && value != 0.0f &&
      (config.commutation_calibrated == 0 ||
       !(config.cogging_scale_a > 0.0f))) {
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
