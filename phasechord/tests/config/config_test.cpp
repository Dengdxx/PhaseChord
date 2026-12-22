/** @file config_test.cpp
 *  @brief 覆盖配置校验、Flash 布局和 CRC、双页回退、旧版迁移及中断写入。
 */

#include "config/config.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>
#include <limits>

#include "board/measurement.h"
#include "board/pwm_timing.h"
#include "config/config_firmware_fields_generated.hpp"

namespace {

using phasechord::AxisConfig;
constexpr std::size_t kPageSize = phasechord::kConfigPageSize;
constexpr std::size_t kMarkerOffset = kPageSize - 8;
// 头部为 magic/版本/长度/序号/CRC 各 4 字节。
constexpr std::size_t kHeaderBytes = 20;
constexpr std::size_t kV1Scalars = 44, kV2Scalars = 64, kV3Scalars = 68,
                      kV4Scalars = 69, kV5Scalars = 70, kV6Scalars = 71,
                      kV7Scalars = 72, kV8Scalars = 73;
// v8 起两张校正表均为每格 2 字节（int16）共 4 * kTableSize 字节。
constexpr std::size_t kPayloadBytes =
    kV8Scalars * 4 + 4 * AxisConfig::kTableSize;
constexpr std::size_t kEncoderOffset = kHeaderBytes + kV8Scalars * 4;
constexpr std::size_t kCoggingOffset =
    kEncoderOffset + 2 * AxisConfig::kTableSize;
constexpr std::int16_t ScaleLegacyEnc(int v) {
  const int scaled =
      v >= 0 ? (v * 32767 + 63) / 127 : -((-v * 32767 + 63) / 127);
  return static_cast<std::int16_t>(std::clamp(scaled, -32767, 32767));
}
using Page = std::array<std::uint8_t, kPageSize>;

// 模拟双页 Flash：擦除置 0xff、按双字编程、禁止重复编程，并可注入指定操作失败。
struct FakeFlash {
  std::array<Page, phasechord::kConfigPageCount> pages;
  // 每个双字只允许编程一次，重复写入违反 Flash 语义。
  std::array<std::array<bool, kPageSize / 8>, phasechord::kConfigPageCount> programmed{};
  int operation_count = 0;
  int fail_at = -1;
  int unreadable_page = -1;
  std::size_t unreadable_offset = 0;
  bool partial_failure = false;

  FakeFlash() {
    for (auto& page : pages) { page.fill(0xff); }
  }

  phasechord::ConfigFlashIo io() { return {this, Read, Erase, Program}; }

  static bool Read(void* context, unsigned page, std::size_t offset, void* dst,
                   std::size_t length) {
    const auto& flash = *static_cast<FakeFlash*>(context);
    assert(page < flash.pages.size());
    assert(offset + length <= kPageSize);
    if (static_cast<int>(page) == flash.unreadable_page &&
        offset <= flash.unreadable_offset && flash.unreadable_offset < offset + length) {
      return false;
    }
    std::memcpy(dst, flash.pages[page].data() + offset, length);
    return true;
  }

  static bool Erase(void* context, unsigned page) {
    auto& flash = *static_cast<FakeFlash*>(context);
    assert(page < flash.pages.size());
    if (flash.operation_count++ == flash.fail_at) {
      if (flash.partial_failure) {
        std::memset(flash.pages[page].data(), 0xff, kPageSize / 2);
      }
      return false;
    }
    flash.pages[page].fill(0xff);
    flash.programmed[page].fill(false);
    return true;
  }

  static bool Program(void* context, unsigned page, std::size_t offset, std::uint64_t word) {
    auto& flash = *static_cast<FakeFlash*>(context);
    assert(page < flash.pages.size());
    assert(offset % 8 == 0 && offset + 8 <= kPageSize);
    assert(!flash.programmed[page][offset / 8]);
    const bool fail = flash.operation_count++ == flash.fail_at;
    const std::size_t count = fail ? (flash.partial_failure ? 4 : 0) : 8;
    for (std::size_t i = 0; i < count; ++i) {
      assert(flash.pages[page][offset + i] == 0xff);
      flash.pages[page][offset + i] = static_cast<std::uint8_t>(word >> (8 * i));
    }
    flash.programmed[page][offset / 8] = count != 0;
    return !fail;
  }
};

std::uint32_t ReadWord(const Page& page, std::size_t pos) {
  std::uint32_t result = 0;
  for (unsigned i = 0; i < 4; ++i) {
    result |= static_cast<std::uint32_t>(page[pos + i]) << (8 * i);
  }
  return result;
}

void WriteWord(Page& page, std::size_t pos, std::uint32_t word) {
  for (unsigned i = 0; i < 4; ++i) { page[pos + i] = static_cast<std::uint8_t>(word >> (8 * i)); }
}

void FixCrc(Page& page) {
  // 等价的 MSB-first 实现：每个输入/输出字节都按位反射。
  std::uint32_t crc = 0xffffffffu;
  for (std::size_t i = 0; i < kHeaderBytes + ReadWord(page, 8); ++i) {
    if (i >= 16 && i < 20) { continue; }
    for (unsigned bit = 0; bit < 8; ++bit) {
      const bool feedback = ((crc >> 31) ^ (page[i] >> bit)) & 1u;
      crc <<= 1;
      if (feedback) { crc ^= 0x04c11db7u; }
    }
  }
  std::uint32_t reflected = 0;
  for (unsigned i = 0; i < 32; ++i) { reflected |= ((crc >> i) & 1u) << (31 - i); }
  WriteWord(page, 16, ~reflected);
}

void TestValidation() {
  // 默认 AxisConfig 可以包含未配置的零值，但必须通过结构校验。
  AxisConfig config;
  assert(phasechord::ConfigValid(config));
  assert(config.pole_pairs == 0 && config.commutation_calibrated == 0);
  assert(config.phase_resistance_ohm == 0 && config.phase_inductance_h == 0);
  assert(config.bus_voltage_v == 0 && config.torque_constant_nm_per_a == 0);
  assert(config.current_limit_a == 0 && config.trip_current_a == 0);
  assert(config.current_zero_valid_mask == 0);
  assert(config.current_gain_a_per_count[0] == G431_DEFAULT_AMPS_PER_COUNT);
  assert(config.outer_loop_mode == AxisConfig::kOuterLoopCascade);
  assert(config.cascade_position_kp == 0 && config.velocity_kp == 0 &&
         config.velocity_ki == 0 && config.velocity_integral_limit_nm == 0 &&
         config.can_fd == 1 && config.position_filter_hz == 0 &&
         config.trajectory_decel_turns_s2 == 0);

  assert(phasechord::ConfigSet(config, "pwm_hz", 40000));
  assert(!phasechord::ConfigSet(config, "pwm_hz", 25000));
  assert(phasechord::ConfigSet(config, "direction", -1));
  assert(!phasechord::ConfigSet(config, "direction", 0));
  assert(!phasechord::ConfigSet(config, "pole_pairs", 7.5f));
  assert(!phasechord::ConfigSet(config, "command_timeout_ms", 10001));
  assert(!phasechord::ConfigSet(config, "can_node_id", 128));
  assert(!phasechord::ConfigSet(config, "gain_a", 0));
  assert(!phasechord::ConfigSet(config, "current_limit_a", -1));
  assert(!phasechord::ConfigSet(config, "bus_voltage_v", std::numeric_limits<float>::infinity()));
  assert(!phasechord::ConfigSet(config, "electrical_offset_rad", std::numeric_limits<float>::quiet_NaN()));
  assert(!phasechord::ConfigSet(config, "unknown", 3));
  assert(!phasechord::ConfigSet(config, "outer_loop_mode", .5f));
  assert(!phasechord::ConfigSet(config, "outer_loop_mode", 2));
  assert(!phasechord::ConfigSet(config, "cascade_position_kp", -1));
  assert(!phasechord::ConfigSet(config, "velocity_kp", 100001));
  assert(!phasechord::ConfigSet(config, "velocity_ki",
                                std::numeric_limits<float>::infinity()));
  assert(!phasechord::ConfigSet(config, "velocity_integral_limit_nm", -1));
  assert(!phasechord::ConfigSet(config, "can_fd", 2));
  assert(!phasechord::ConfigSet(config, "can_fd", .5f));
  assert(phasechord::ConfigSet(config, "can_fd", 0));
  assert(!phasechord::ConfigSet(config, "position_filter_hz", -0.1f));
  assert(!phasechord::ConfigSet(config, "position_filter_hz", 200.1f));
  assert(!phasechord::ConfigSet(config, "position_filter_hz",
                                std::numeric_limits<float>::quiet_NaN()));
  assert(!phasechord::ConfigSet(config, "trajectory_decel_turns_s2", -0.1f));
  assert(
      !phasechord::ConfigSet(config, "trajectory_decel_turns_s2", 100000.1f));
  assert(!phasechord::ConfigSet(config, "trajectory_decel_turns_s2",
                                std::numeric_limits<float>::quiet_NaN()));
  assert(phasechord::ConfigSet(config, "outer_loop_mode",
                               AxisConfig::kOuterLoopCombined));
  assert(phasechord::ConfigSet(config, "cascade_position_kp", 4));
  assert(phasechord::ConfigSet(config, "velocity_kp", .01f));
  assert(phasechord::ConfigSet(config, "velocity_ki", .02f));
  assert(phasechord::ConfigSet(config, "velocity_integral_limit_nm", .35f));
  assert(phasechord::ConfigSet(config, "position_filter_hz", 0.0f));
  assert(phasechord::ConfigSet(config, "position_filter_hz", 200.0f));
  assert(phasechord::ConfigSet(config, "trajectory_decel_turns_s2", 0.0f));
  assert(phasechord::ConfigSet(config, "trajectory_decel_turns_s2", 100000.0f));
  assert(phasechord::ConfigValid(config));

  float value = 0;
  assert(phasechord::ConfigGet(config, "outer_loop_mode", value) && value == 0);
  assert(phasechord::ConfigGet(config, "cascade_position_kp", value) &&
         value == 4);
  assert(phasechord::ConfigGet(config, "velocity_kp", value) && value == .01f);
  assert(phasechord::ConfigGet(config, "velocity_ki", value) && value == .02f);
  assert(phasechord::ConfigGet(config, "velocity_integral_limit_nm", value) &&
         value == .35f);
  assert(phasechord::ConfigGet(config, "can_fd", value) && value == 0);
  assert(phasechord::ConfigGet(config, "position_filter_hz", value) &&
         value == 200.0f);
  assert(phasechord::ConfigGet(config, "trajectory_decel_turns_s2", value) &&
         value == 100000.0f);
  config.current_zero_valid_mask = 7;
  assert(!phasechord::ConfigSet(config, "current_zero_valid_mask", 0));
  assert(phasechord::ConfigSet(config, "offset_b", config.current_offset_counts[1]));
  assert(config.current_zero_valid_mask == 7);
  assert(phasechord::ConfigSet(config, "offset_b", 2032.5f));
  assert(phasechord::ConfigSet(config, "gain_b", -.008f));
  assert(phasechord::ConfigGet(config, "offset_b", value) && value == 2032.5f);
  assert(phasechord::ConfigGet(config, "gain_b", value) && value == -.008f);
  assert(phasechord::ConfigGet(config, "current_zero_valid_mask", value) && value == 5);
  assert(!phasechord::ConfigGet(config, "unknown", value));
  config.commutation_calibrated = config.encoder_correction_enabled = config.cogging_enabled = 1;
  assert(phasechord::ConfigSet(config,"direction",config.direction));
  assert(config.commutation_calibrated && config.encoder_correction_enabled && config.cogging_enabled);
  assert(phasechord::ConfigSet(config,"direction",-config.direction));
  assert(!config.commutation_calibrated && !config.encoder_correction_enabled && !config.cogging_enabled);
  config.commutation_calibrated = config.cogging_enabled = 1;
  assert(phasechord::ConfigSet(config,"pole_pairs",4));
  assert(!config.commutation_calibrated && !config.cogging_enabled);
  config.commutation_calibrated = config.cogging_enabled = 1;
  assert(phasechord::ConfigSet(config,"electrical_offset_rad",.2f));
  assert(!config.commutation_calibrated && !config.cogging_enabled);
  // F7：禁止经 ConfigSet
  // 伪造换相已标定，允许清零；补偿开关启用须满足比例与换相前提。
  assert(!phasechord::ConfigSet(config, "commutation_calibrated", 1));
  assert(config.commutation_calibrated == 0);
  config.encoder_correction_scale_turns = 0.0f;
  config.encoder_correction_enabled = 0;
  assert(!phasechord::ConfigSet(config, "encoder_correction_enabled", 1));
  config.encoder_correction_scale_turns = 0.01f;
  assert(phasechord::ConfigSet(config, "encoder_correction_enabled", 1));
  assert(phasechord::ConfigSet(config, "encoder_correction_enabled", 0));
  config.cogging_scale_a = 0.2f;
  config.cogging_enabled = 0;
  assert(!phasechord::ConfigSet(config, "cogging_enabled", 1));
  config.commutation_calibrated = 1;
  config.cogging_scale_a = 0.0f;
  assert(!phasechord::ConfigSet(config, "cogging_enabled", 1));
  config.cogging_scale_a = 0.2f;
  assert(phasechord::ConfigSet(config, "cogging_enabled", 1));
  assert(phasechord::ConfigSet(config, "cogging_enabled", 0));
  config.cogging_enabled = 1;
  assert(phasechord::ConfigSet(config, "commutation_calibrated", 0));
  assert(config.commutation_calibrated == 0 && config.cogging_enabled == 0);
  assert(phasechord::ConfigSet(config, "commutation_calibrated", 0));
  config.commutation_calibrated = 1;
  assert(!phasechord::ConfigSet(config, "commutation_calibrated", 1));
  config.current_zero_valid_mask = 8;
  assert(!phasechord::ConfigValid(config));
  config.current_zero_valid_mask = 5;
  assert(phasechord::ConfigSet(config, "min_duty", .1f));
  assert(!phasechord::ConfigValid(config));

  auto narrow = AxisConfig{};
  narrow.adc_min_counts = 2400;
  assert(phasechord::ConfigValid(narrow));
  narrow.current_zero_valid_mask = 1;
  assert(!phasechord::ConfigValid(narrow));  // 已标定的零偏必须仍落在 ADC 窗口内。
  narrow.current_offset_counts[0] = 2400;
  assert(phasechord::ConfigValid(narrow));

  FakeFlash flash;
  assert(!phasechord::ConfigSave(flash.io(), config));
  assert(flash.operation_count == 0);
}

void TestLayoutAndRoundTrip() {
  FakeFlash flash;
  AxisConfig config;
  config.phase_resistance_ohm = 3.25f;
  config.current_zero_valid_mask = 7;
  assert(!phasechord::ConfigLoad(flash.io(), config));
  assert(config.phase_resistance_ohm == 0 && config.current_zero_valid_mask == 0);

  config.phase_resistance_ohm = 3.25f;
  config.current_offset_counts[2] = 2052.0f;
  config.current_gain_a_per_count[1] = -.008f;
  config.current_zero_valid_mask = 7;
  config.direction = -1;
  config.can_node_id = 127;
  config.adc_min_counts = 32;
  config.resistance_feedforward_enabled = 1;
  config.phase_inductance_h = .001f;
  config.friction_negative_nm = .03f;
  config.following_timeout_ms = 200;
  config.outer_loop_mode = AxisConfig::kOuterLoopCombined;
  config.cascade_position_kp = 2.5f;
  config.velocity_kp = .5f;
  config.velocity_ki = .125f;
  config.velocity_integral_limit_nm = .25f;
  config.can_fd = 0;
  config.position_filter_hz = 12.5f;
  config.trajectory_decel_turns_s2 = 24.0f;
  config.viscous_nm_s_per_turn = 0.002f;
  config.encoder_correction[0] = -32768;
  config.encoder_correction[255] = 32767;
  config.cogging[0] = -32768;
  config.cogging[255] = 32767;
  assert(phasechord::ConfigSave(flash.io(), config));
  const Page& raw = flash.pages[0];
  // v8 记录在标量区末尾追加粘性阻尼前馈，并升级编码器表为 int16。
  assert(std::memcmp(raw.data(), "KCFG", 4) == 0);
  assert(ReadWord(raw, 4) == phasechord::kConfigVersion &&
         ReadWord(raw, 8) == kPayloadBytes && ReadWord(raw, 12) == 1);
  assert(ReadWord(raw, kHeaderBytes + 8 * 4) == 0xffffffffu);
  assert(ReadWord(raw, kHeaderBytes + 64 * 4) == 0);
  assert(ReadWord(raw, kHeaderBytes + 65 * 4) == 0x40200000u);
  assert(ReadWord(raw, kHeaderBytes + 66 * 4) == 0x3f000000u);
  assert(ReadWord(raw, kHeaderBytes + 67 * 4) == 0x3e000000u);
  assert(ReadWord(raw, kHeaderBytes + 68 * 4) == 0x3e800000u);
  assert(ReadWord(raw, kHeaderBytes + 69 * 4) == 0);
  assert(ReadWord(raw, kHeaderBytes + 70 * 4) == 0x41480000u);
  assert(ReadWord(raw, kHeaderBytes + 71 * 4) == 0x41c00000u);
  assert(ReadWord(raw, kHeaderBytes + 72 * 4) == 0x3b03126fu);
  // 两张 int16 表按小端有符号原样编码，-32768 为 0x8000、32767 为 0x7fff。
  assert(raw[kEncoderOffset] == 0 && raw[kEncoderOffset + 1] == 0x80);
  assert(raw[kEncoderOffset + 510] == 0xff &&
         raw[kEncoderOffset + 511] == 0x7f);
  assert(raw[kCoggingOffset] == 0 && raw[kCoggingOffset + 1] == 0x80);
  assert(raw[kCoggingOffset + 510] == 0xff && raw[kCoggingOffset + 511] == 0x7f);
  assert(std::memcmp(raw.data() + kMarkerOffset, "KCOMMIT!", 8) == 0);
  for (std::size_t i = kHeaderBytes + kPayloadBytes; i < kMarkerOffset; ++i) {
    assert(raw[i] == 0xff);
  }
  Page recalculated = raw;
  FixCrc(recalculated);
  assert(recalculated == raw);

  AxisConfig loaded;
  assert(phasechord::ConfigLoad(flash.io(), loaded));
  assert(loaded.phase_resistance_ohm == config.phase_resistance_ohm);
  assert(loaded.current_offset_counts[2] == config.current_offset_counts[2]);
  assert(loaded.current_gain_a_per_count[1] == config.current_gain_a_per_count[1]);
  assert(loaded.current_zero_valid_mask == config.current_zero_valid_mask);
  assert(loaded.adc_min_counts == 32 && loaded.resistance_feedforward_enabled == 1);
  assert(loaded.friction_negative_nm == config.friction_negative_nm && loaded.following_timeout_ms == 200);
  assert(loaded.direction == config.direction && loaded.can_node_id == config.can_node_id);
  assert(loaded.outer_loop_mode == config.outer_loop_mode);
  assert(loaded.cascade_position_kp == config.cascade_position_kp);
  assert(loaded.velocity_kp == config.velocity_kp &&
         loaded.velocity_ki == config.velocity_ki &&
         loaded.velocity_integral_limit_nm ==
             config.velocity_integral_limit_nm &&
         loaded.can_fd == config.can_fd &&
         loaded.position_filter_hz == config.position_filter_hz &&
         loaded.trajectory_decel_turns_s2 == config.trajectory_decel_turns_s2);
  assert(std::memcmp(loaded.encoder_correction, config.encoder_correction,
                     sizeof(config.encoder_correction)) == 0);
  assert(std::memcmp(loaded.cogging, config.cogging, sizeof(config.cogging)) == 0);
}

void TestFallback() {
  FakeFlash saved;
  AxisConfig config;
  config.bus_voltage_v = 8;
  assert(phasechord::ConfigSave(saved.io(), config));
  config.bus_voltage_v = 9;
  assert(phasechord::ConfigSave(saved.io(), config));
  assert(phasechord::ConfigLoad(saved.io(), config) && config.bus_voltage_v == 9);

  // 依次破坏头字段、负载首尾和提交标记，任何一页失效都必须回退到另一页。
  for (const std::size_t offset : {0u, 4u, 8u, 12u, 16u, 20u, 940u, 2040u}) {
    FakeFlash damaged = saved;
    damaged.pages[1][offset] ^= 1;
    assert(phasechord::ConfigLoad(damaged.io(), config) && config.bus_voltage_v == 8);
  }
  for (const auto offset : {kMarkerOffset, kEncoderOffset}) {
    FakeFlash damaged = saved;
    damaged.unreadable_page = 1;
    damaged.unreadable_offset = offset;
    // 模拟 ECC 不可读：标记或编码器表区域读失败也按该页无效处理。
    assert(phasechord::ConfigLoad(damaged.io(), config) && config.bus_voltage_v == 8);
  }

  FakeFlash unknown = saved;
  // 不支持的版本号使该页无效；两页都无效时恢复默认值。
  WriteWord(unknown.pages[1], 4, phasechord::kConfigVersion + 1);
  FixCrc(unknown.pages[1]);
  assert(phasechord::ConfigLoad(unknown.io(), config) && config.bus_voltage_v == 8);
  WriteWord(unknown.pages[0], 8, kPayloadBytes - 4);
  FixCrc(unknown.pages[0]);
  assert(!phasechord::ConfigLoad(unknown.io(), config) && config.bus_voltage_v == 0);

  FakeFlash invalid = saved;
  WriteWord(invalid.pages[1], kHeaderBytes + 16 * 4, 0x7fc00000u);  // Vbus NaN
  FixCrc(invalid.pages[1]);
  assert(phasechord::ConfigLoad(invalid.io(), config) && config.bus_voltage_v == 8);
}

void TestLegacyUpgrade(std::uint32_t version, std::size_t fields) {
  FakeFlash flash;
  AxisConfig config;
  config.bus_voltage_v = 12;
  config.phase_resistance_ohm = 0.8f;
  config.position_kp = .25f;
  config.position_ki = .05f;
  config.position_kd = .01f;
  config.adc_min_counts = 16;
  config.resistance_feedforward_enabled = 1;
  config.outer_loop_mode = AxisConfig::kOuterLoopCombined;
  config.cascade_position_kp = 3;
  config.velocity_kp = .09f;
  config.velocity_ki = .08f;
  config.velocity_integral_limit_nm = .4f;
  config.can_fd = 0;
  config.position_filter_hz = 12.0f;
  config.trajectory_decel_turns_s2 = 18.0f;
  config.viscous_nm_s_per_turn = 0.003f;
  config.encoder_correction[192] = -67;
  config.cogging[255] = 23456;
  assert(phasechord::ConfigSave(flash.io(), config));
  Page& legacy = flash.pages[0];
  // 重建旧版 v1–v7 布局（int8 编码器表 + int16 齿槽表）。
  constexpr auto tables = 3 * AxisConfig::kTableSize;
  const auto table_offset = kHeaderBytes + 4 * fields;
  const auto record_size = table_offset + tables;
  std::uint8_t legacy_enc[AxisConfig::kTableSize]{};
  legacy_enc[192] = static_cast<std::uint8_t>(static_cast<std::int8_t>(-67));
  std::uint8_t legacy_cog[2 * AxisConfig::kTableSize]{};
  std::memcpy(legacy_cog, legacy.data() + kCoggingOffset, sizeof(legacy_cog));
  std::memcpy(legacy.data() + table_offset, legacy_enc, sizeof(legacy_enc));
  std::memcpy(legacy.data() + table_offset + AxisConfig::kTableSize, legacy_cog,
              sizeof(legacy_cog));
  std::fill(legacy.begin() + record_size, legacy.begin() + kMarkerOffset, 0xff);
  WriteWord(legacy, 4, version);
  WriteWord(legacy, 8, record_size - kHeaderBytes);
  FixCrc(legacy);
  flash.unreadable_page = 0;
  flash.unreadable_offset = record_size;  // 未使用的字不需要可读。
  AxisConfig loaded = config;
  assert(
      !phasechord::ConfigDecodeRecord(legacy.data(), record_size - 1, loaded));
  assert(loaded.outer_loop_mode == AxisConfig::kOuterLoopCombined &&
         loaded.velocity_integral_limit_nm == .4f && loaded.can_fd == 0);
  assert(phasechord::ConfigDecodeRecord(legacy.data(), record_size, loaded));
  assert(loaded.viscous_nm_s_per_turn == 0.0f);
  if (version < 3) {
    assert(loaded.outer_loop_mode == AxisConfig::kOuterLoopCascade &&
           loaded.velocity_ki == 0 && loaded.velocity_integral_limit_nm == 0 &&
           loaded.position_filter_hz == 0 &&
           loaded.trajectory_decel_turns_s2 == 0);
  } else {
    assert(loaded.outer_loop_mode == AxisConfig::kOuterLoopCombined &&
           loaded.cascade_position_kp == 3 && loaded.velocity_kp == .09f &&
           loaded.velocity_ki == .08f &&
           loaded.velocity_integral_limit_nm == (version >= 4 ? .4f : 0) &&
           loaded.position_filter_hz == (version >= 6 ? 12.0f : 0) &&
           loaded.trajectory_decel_turns_s2 == (version >= 7 ? 18.0f : 0));
  }
  assert(loaded.can_fd == (version >= 5 ? 0u : 1u));
  loaded = config;
  assert(phasechord::ConfigLoad(flash.io(), loaded));
  assert(loaded.phase_resistance_ohm == config.phase_resistance_ohm && loaded.bus_voltage_v == 12);
  assert(loaded.position_kp == config.position_kp &&
         loaded.position_ki == config.position_ki &&
         loaded.position_kd == config.position_kd);
  assert(loaded.encoder_correction[192] == ScaleLegacyEnc(-67) &&
         loaded.cogging[255] == 23456);
  assert(loaded.adc_min_counts == (version == 1 ? 1 : 16) &&
         loaded.adc_max_counts == 4094);
  assert(loaded.resistance_feedforward_enabled == (version == 1 ? 0u : 1u));
  if (version < 3) {
    assert(loaded.outer_loop_mode == AxisConfig::kOuterLoopCascade);
    assert(loaded.cascade_position_kp == 0 && loaded.velocity_kp == 0 &&
           loaded.velocity_ki == 0 && loaded.velocity_integral_limit_nm == 0 &&
           loaded.position_filter_hz == 0 &&
           loaded.trajectory_decel_turns_s2 == 0);
  } else {
    assert(loaded.outer_loop_mode == AxisConfig::kOuterLoopCombined);
    assert(loaded.cascade_position_kp == 3 && loaded.velocity_kp == .09f &&
           loaded.velocity_ki == .08f &&
           loaded.velocity_integral_limit_nm == (version >= 4 ? .4f : 0) &&
           loaded.position_filter_hz == (version >= 6 ? 12.0f : 0) &&
           loaded.trajectory_decel_turns_s2 == (version >= 7 ? 18.0f : 0));
  }
  assert(loaded.can_fd == (version >= 5 ? 0u : 1u));
  const auto original = legacy;
  loaded.velocity_kp = .03f;
  loaded.velocity_integral_limit_nm = .2f;
  loaded.can_fd = 0;
  loaded.position_filter_hz = 15.0f;
  loaded.trajectory_decel_turns_s2 = 22.0f;
  loaded.viscous_nm_s_per_turn = 0.004f;
  flash.operation_count = 0;
  flash.fail_at = 3;
  assert(!phasechord::ConfigSave(flash.io(), loaded));
  assert(phasechord::ConfigLoad(flash.io(), loaded) &&
         loaded.velocity_kp == (version < 3 ? 0.0f : .09f) &&
         loaded.velocity_integral_limit_nm == (version >= 4 ? .4f : 0) &&
         loaded.can_fd == (version >= 5 ? 0u : 1u) &&
         loaded.position_filter_hz == (version >= 6 ? 12.0f : 0) &&
         loaded.trajectory_decel_turns_s2 == (version >= 7 ? 18.0f : 0) &&
         loaded.viscous_nm_s_per_turn == 0.0f);
  flash.fail_at = -1;
  loaded.velocity_kp = .03f;
  loaded.velocity_integral_limit_nm = .2f;
  loaded.can_fd = 0;
  loaded.position_filter_hz = 15.0f;
  loaded.trajectory_decel_turns_s2 = 22.0f;
  loaded.viscous_nm_s_per_turn = 0.004f;
  assert(phasechord::ConfigSave(flash.io(), loaded));
  assert(flash.pages[0] == original &&
         ReadWord(flash.pages[1], 4) == phasechord::kConfigVersion);
  assert(phasechord::ConfigLoad(flash.io(), loaded) &&
         loaded.velocity_kp == .03f &&
         loaded.velocity_integral_limit_nm == .2f && loaded.can_fd == 0 &&
         loaded.position_filter_hz == 15.0f &&
         loaded.trajectory_decel_turns_s2 == 22.0f &&
         loaded.viscous_nm_s_per_turn == 0.004f);
  assert(loaded.encoder_correction[192] == ScaleLegacyEnc(-67) &&
         loaded.cogging[255] == 23456);
}

void TestSequenceWrap() {
  // 序号按 uint32 递增，UINT32_MAX 之后回绕到 0；旧页仍可作为回退。
  FakeFlash flash;
  AxisConfig config;
  config.bus_voltage_v = 8;
  assert(phasechord::ConfigSave(flash.io(), config));
  WriteWord(flash.pages[0], 12, UINT32_MAX - 1);
  FixCrc(flash.pages[0]);
  config.bus_voltage_v = 9;
  assert(phasechord::ConfigSave(flash.io(), config));
  assert(ReadWord(flash.pages[1], 12) == UINT32_MAX);
  assert(phasechord::ConfigLoad(flash.io(), config) && config.bus_voltage_v == 9);
  config.bus_voltage_v = 10;
  assert(phasechord::ConfigSave(flash.io(), config));
  assert(ReadWord(flash.pages[0], 12) == 0);
  assert(phasechord::ConfigLoad(flash.io(), config) && config.bus_voltage_v == 10);
  flash.pages[0][kMarkerOffset] ^= 1;
  assert(phasechord::ConfigLoad(flash.io(), config) && config.bus_voltage_v == 9);
}

void TestInterruptedSave() {
  FakeFlash saved;
  AxisConfig config;
  config.bus_voltage_v = 8;
  assert(phasechord::ConfigSave(saved.io(), config));
  config.bus_voltage_v = 9;
  assert(phasechord::ConfigSave(saved.io(), config));
  config.bus_voltage_v = 10;

  FakeFlash completed = saved;
  completed.operation_count = 0;
  assert(phasechord::ConfigSave(completed.io(), config));
  assert(completed.pages[1] == saved.pages[1]);
  // 遍历擦除和每个双字编程点，分别模拟完全未写入与半写失败；未提交的新页必须回退到旧页。
  for (int step = 0; step < completed.operation_count; ++step) {
    for (const bool partial : {false, true}) {
      FakeFlash interrupted = saved;
      interrupted.operation_count = 0;
      interrupted.fail_at = step;
      interrupted.partial_failure = partial;
      assert(!phasechord::ConfigSave(interrupted.io(), config));
      assert(interrupted.operation_count == step + 1);
      assert(interrupted.pages[1] == saved.pages[1]);
      AxisConfig loaded;
      assert(phasechord::ConfigLoad(interrupted.io(), loaded) && loaded.bus_voltage_v == 9);
      interrupted.fail_at = -1;
      assert(phasechord::ConfigSave(interrupted.io(), config));
      assert(interrupted.pages == completed.pages);
    }
  }

  FakeFlash empty;
  // 最后一笔提交标记半写失败时，空 Flash 上不存在任何有效记录。
  empty.fail_at = completed.operation_count - 1;
  empty.partial_failure = true;
  assert(!phasechord::ConfigSave(empty.io(), config));
  assert(!phasechord::ConfigLoad(empty.io(), config) && config.bus_voltage_v == 0);
}

void TestSchemaBaseline() {
  static constexpr const char* kOriginalKeys[73] = {
      "pwm_hz",
      "deadtime_ns",
      "deadline_margin_ns",
      "sample_fraction",
      "min_duty",
      "pll_filter_hz",
      "angle_delay_us",
      "pole_pairs",
      "direction",
      "electrical_offset_rad",
      "phase_resistance_ohm",
      "phase_inductance_h",
      "current_bandwidth_hz",
      "torque_constant_nm_per_a",
      "current_limit_a",
      "trip_current_a",
      "bus_voltage_v",
      "position_kp",
      "position_ki",
      "position_kd",
      "position_integral_limit_nm",
      "torque_limit_nm",
      "velocity_limit_turns_s",
      "stop_ramp_a_s",
      "command_timeout_ms",
      "commutation_calibrated",
      "offset_a",
      "offset_b",
      "offset_c",
      "gain_a",
      "gain_b",
      "gain_c",
      "current_zero_valid_mask",
      "calibration_voltage_v",
      "calibration_current_a",
      "calibration_speed_turns_s",
      "calibration_settle_s",
      "deadtime_comp_v",
      "deadtime_blend_a",
      "encoder_correction_enabled",
      "cogging_enabled",
      "encoder_correction_scale_turns",
      "cogging_scale_a",
      "can_node_id",
      "adc_min_counts",
      "adc_max_counts",
      "calibration_resistance_max_beta_ratio",
      "calibration_resistance_target_a",
      "trajectory_velocity_turns_s",
      "trajectory_accel_turns_s2",
      "following_position_turns",
      "following_velocity_turns_s",
      "following_timeout_ms",
      "soft_min_turns",
      "soft_max_turns",
      "soft_velocity_turns_s",
      "iq_slew_a_s",
      "resistance_feedforward_enabled",
      "inductance_feedforward_enabled",
      "back_emf_feedforward_enabled",
      "inertia_kg_m2",
      "friction_positive_nm",
      "friction_negative_nm",
      "friction_blend_turns_s",
      "outer_loop_mode",
      "cascade_position_kp",
      "velocity_kp",
      "velocity_ki",
      "velocity_integral_limit_nm",
      "can_fd",
      "position_filter_hz",
      "trajectory_decel_turns_s2",
      "viscous_nm_s_per_turn",
  };
  static_assert(phasechord::config_schema::kFieldCount == 73);
  assert(phasechord::config_schema::VersionFieldCount(0) == 0);
  assert(phasechord::config_schema::VersionFieldCount(1) == 44);
  assert(phasechord::config_schema::VersionFieldCount(2) == 64);
  assert(phasechord::config_schema::VersionFieldCount(3) == 68);
  assert(phasechord::config_schema::VersionFieldCount(4) == 69);
  assert(phasechord::config_schema::VersionFieldCount(5) == 70);
  assert(phasechord::config_schema::VersionFieldCount(6) == 71);
  assert(phasechord::config_schema::VersionFieldCount(7) == 72);
  assert(phasechord::config_schema::VersionFieldCount(8) == 73);
  assert(phasechord::config_schema::VersionFieldCount(9) == 0);

  AxisConfig defaults_cfg;
  for (std::size_t i = 0; i < phasechord::config_schema::kFieldCount; ++i) {
    assert(std::strcmp(phasechord::config_schema::kFields[i].key,
                       kOriginalKeys[i]) == 0);
    float value = 0;
    assert(phasechord::ConfigGet(defaults_cfg, kOriginalKeys[i], value));
  }

  // 冻结基线 A：默认 v4 配置与 sequence=0 的线格式魔数、版本、长度与 CRC-32。
  std::array<std::uint8_t, phasechord::kConfigRecordSize> rec_a{};
  phasechord::ConfigEncodeRecord(defaults_cfg, rec_a.data(), 0);
  assert(std::memcmp(rec_a.data(), "KCFG", 4) == 0);
  assert(ReadWord(Page{}, 0) == 0);  // 保持未使用 helper 告警静默。
  auto read_le32 = [](const std::uint8_t* ptr) {
    return static_cast<std::uint32_t>(ptr[0]) |
           (static_cast<std::uint32_t>(ptr[1]) << 8) |
           (static_cast<std::uint32_t>(ptr[2]) << 16) |
           (static_cast<std::uint32_t>(ptr[3]) << 24);
  };
  auto write_le32 = [](std::uint8_t* ptr, std::uint32_t val) {
    for (unsigned b = 0; b < 4; ++b) {
      ptr[b] = static_cast<std::uint8_t>(val >> (8 * b));
    }
  };
  assert(read_le32(rec_a.data() + 4) == 8u);
  assert(read_le32(rec_a.data() + 8) == kPayloadBytes);
  assert(read_le32(rec_a.data() + 12) == 0u);
  {
    Page page_a_v4{};
    page_a_v4.fill(0xff);
    std::memcpy(page_a_v4.data(), rec_a.data(), kHeaderBytes + 4 * kV4Scalars);
    const std::size_t tables = 3 * AxisConfig::kTableSize;
    std::memset(page_a_v4.data() + kHeaderBytes + 4 * kV4Scalars, 0, tables);
    write_le32(page_a_v4.data() + 4, 4u);
    write_le32(page_a_v4.data() + 8,
               static_cast<std::uint32_t>(4 * kV4Scalars + tables));
    FixCrc(page_a_v4);
    assert(ReadWord(page_a_v4, 16) == 0x30da2823u);
  }

  // 冻结基线 B：覆盖 v1/v2/v3/v4 边界字段与 v5/v6/v7/v8 新字段，
  // 核对旧版线格式字节与冻结 CRC-32 不变。
  AxisConfig baseline_b;
  baseline_b.direction = -1;
  baseline_b.current_gain_a_per_count[0] = -0.008f;
  baseline_b.can_node_id = 23;
  baseline_b.adc_min_counts = 16;
  baseline_b.friction_blend_turns_s = 0.02f;
  baseline_b.outer_loop_mode = AxisConfig::kOuterLoopCombined;
  baseline_b.cascade_position_kp = 2.5f;
  baseline_b.velocity_kp = 0.5f;
  baseline_b.velocity_ki = 0.125f;
  baseline_b.velocity_integral_limit_nm = 0.25f;
  baseline_b.can_fd = 0;
  baseline_b.position_filter_hz = 12.5f;
  baseline_b.trajectory_decel_turns_s2 = 24.0f;
  baseline_b.viscous_nm_s_per_turn = 0.005f;
  baseline_b.encoder_correction[0] = -32768;
  baseline_b.encoder_correction[255] = 32767;
  baseline_b.cogging[0] = -32768;
  baseline_b.cogging[255] = 32767;

  std::array<std::uint8_t, phasechord::kConfigRecordSize> rec_b{};
  phasechord::ConfigEncodeRecord(baseline_b, rec_b.data(), 0);
  assert(read_le32(rec_b.data() + kHeaderBytes + 0 * 4) == 0x00004e20u);
  assert(read_le32(rec_b.data() + kHeaderBytes + 8 * 4) == 0xffffffffu);
  assert(read_le32(rec_b.data() + kHeaderBytes + 29 * 4) == 0xbc03126fu);
  assert(read_le32(rec_b.data() + kHeaderBytes + 30 * 4) == 0x3c040000u);
  assert(read_le32(rec_b.data() + kHeaderBytes + 43 * 4) == 0x00000017u);
  assert(read_le32(rec_b.data() + kHeaderBytes + 44 * 4) == 0x00000010u);
  assert(read_le32(rec_b.data() + kHeaderBytes + 63 * 4) == 0x3ca3d70au);
  assert(read_le32(rec_b.data() + kHeaderBytes + 64 * 4) == 0x00000000u);
  assert(read_le32(rec_b.data() + kHeaderBytes + 68 * 4) == 0x3e800000u);
  assert(read_le32(rec_b.data() + kHeaderBytes + 69 * 4) == 0x00000000u);
  assert(read_le32(rec_b.data() + kHeaderBytes + 70 * 4) == 0x41480000u);
  assert(read_le32(rec_b.data() + kHeaderBytes + 71 * 4) == 0x41c00000u);
  assert(read_le32(rec_b.data() + kHeaderBytes + 72 * 4) == 0x3ba3d70au);
  AxisConfig decoded_b{};
  assert(phasechord::ConfigDecodeRecord(rec_b.data(), rec_b.size(), decoded_b));
  assert(decoded_b.can_fd == 0 && decoded_b.position_filter_hz == 12.5f &&
         decoded_b.trajectory_decel_turns_s2 == 24.0f &&
         decoded_b.viscous_nm_s_per_turn == 0.005f);

  // 旧版 v1–v7 的表布局为 int8 编码器表 + int16 齿槽表。
  std::array<std::uint8_t, 3 * AxisConfig::kTableSize> legacy_b_tables{};
  legacy_b_tables[0] = 0x80;
  legacy_b_tables[255] = 0x7f;
  std::memcpy(legacy_b_tables.data() + AxisConfig::kTableSize,
              rec_b.data() + kCoggingOffset, 2 * AxisConfig::kTableSize);

  struct LegacyCase {
    std::uint32_t version;
    std::size_t scalars;
    std::uint32_t expected_crc;
  };
  static constexpr LegacyCase kLegacyCases[] = {
      {1u, kV1Scalars, 0x8ce48e8du},
      {2u, kV2Scalars, 0x64f23ae6u},
      {3u, kV3Scalars, 0xf89eb75du},
      {4u, kV4Scalars, 0xe0537348u},
  };
  for (const auto& entry : kLegacyCases) {
    Page page{};
    page.fill(0xff);
    std::memcpy(page.data(), rec_b.data(), kHeaderBytes + 4 * entry.scalars);
    constexpr std::size_t tables = 3 * AxisConfig::kTableSize;
    std::memcpy(page.data() + kHeaderBytes + 4 * entry.scalars,
                legacy_b_tables.data(), tables);
    const std::size_t payload = 4 * entry.scalars + tables;
    write_le32(page.data() + 4, entry.version);
    write_le32(page.data() + 8, static_cast<std::uint32_t>(payload));
    FixCrc(page);
    assert(ReadWord(page, 16) == entry.expected_crc);
    AxisConfig decoded{};
    assert(phasechord::ConfigDecodeRecord(page.data(), kHeaderBytes + payload,
                                          decoded));
    assert(decoded.direction == -1 && decoded.can_node_id == 23);
    assert(decoded.encoder_correction[0] == -32767 &&
           decoded.encoder_correction[255] == 32767);
    assert(decoded.cogging[0] == -32768 && decoded.cogging[255] == 32767);
    if (entry.version >= 2) {
      assert(decoded.adc_min_counts == 16 &&
             decoded.friction_blend_turns_s == 0.02f);
    } else {
      assert(decoded.adc_min_counts == 1 &&
             decoded.friction_blend_turns_s == 0.01f);
    }
    if (entry.version >= 3) {
      assert(decoded.outer_loop_mode == AxisConfig::kOuterLoopCombined &&
             decoded.cascade_position_kp == 2.5f &&
             decoded.velocity_integral_limit_nm ==
                 (entry.version >= 4 ? 0.25f : 0.0f));
    } else {
      assert(decoded.outer_loop_mode == AxisConfig::kOuterLoopCascade &&
             decoded.cascade_position_kp == 0.0f);
    }
    assert(decoded.can_fd == 1 && decoded.position_filter_hz == 0.0f &&
           decoded.trajectory_decel_turns_s2 == 0.0f &&
           decoded.viscous_nm_s_per_turn == 0.0f);
  }
  {
    Page page_v5{};
    page_v5.fill(0xff);
    std::memcpy(page_v5.data(), rec_b.data(), kHeaderBytes + 4 * kV5Scalars);
    constexpr std::size_t tables = 3 * AxisConfig::kTableSize;
    std::memcpy(page_v5.data() + kHeaderBytes + 4 * kV5Scalars,
                legacy_b_tables.data(), tables);
    const std::size_t payload = 4 * kV5Scalars + tables;
    write_le32(page_v5.data() + 4, 5u);
    write_le32(page_v5.data() + 8, static_cast<std::uint32_t>(payload));
    FixCrc(page_v5);
    AxisConfig decoded{};
    assert(phasechord::ConfigDecodeRecord(page_v5.data(),
                                          kHeaderBytes + payload, decoded));
    assert(decoded.can_fd == 0 && decoded.position_filter_hz == 0.0f &&
           decoded.trajectory_decel_turns_s2 == 0.0f &&
           decoded.viscous_nm_s_per_turn == 0.0f);
  }
  {
    Page page_v6{};
    page_v6.fill(0xff);
    std::memcpy(page_v6.data(), rec_b.data(), kHeaderBytes + 4 * kV6Scalars);
    constexpr std::size_t tables = 3 * AxisConfig::kTableSize;
    std::memcpy(page_v6.data() + kHeaderBytes + 4 * kV6Scalars,
                legacy_b_tables.data(), tables);
    const std::size_t payload = 4 * kV6Scalars + tables;
    write_le32(page_v6.data() + 4, 6u);
    write_le32(page_v6.data() + 8, static_cast<std::uint32_t>(payload));
    FixCrc(page_v6);
    AxisConfig decoded{};
    assert(phasechord::ConfigDecodeRecord(page_v6.data(),
                                          kHeaderBytes + payload, decoded));
    assert(decoded.can_fd == 0 && decoded.position_filter_hz == 12.5f &&
           decoded.trajectory_decel_turns_s2 == 0.0f &&
           decoded.viscous_nm_s_per_turn == 0.0f);
  }
  {
    Page page_v7{};
    page_v7.fill(0xff);
    std::memcpy(page_v7.data(), rec_b.data(), kHeaderBytes + 4 * kV7Scalars);
    constexpr std::size_t tables = 3 * AxisConfig::kTableSize;
    std::memcpy(page_v7.data() + kHeaderBytes + 4 * kV7Scalars,
                legacy_b_tables.data(), tables);
    const std::size_t payload = 4 * kV7Scalars + tables;
    write_le32(page_v7.data() + 4, 7u);
    write_le32(page_v7.data() + 8, static_cast<std::uint32_t>(payload));
    FixCrc(page_v7);
    AxisConfig decoded{};
    assert(phasechord::ConfigDecodeRecord(page_v7.data(),
                                          kHeaderBytes + payload, decoded));
    assert(decoded.can_fd == 0 && decoded.position_filter_hz == 12.5f &&
           decoded.trajectory_decel_turns_s2 == 24.0f &&
           decoded.viscous_nm_s_per_turn == 0.0f &&
           decoded.encoder_correction[0] == -32767 &&
           decoded.encoder_correction[255] == 32767);
  }
}

}  // namespace

int main() {
  TestSchemaBaseline();
  TestValidation();
  TestLayoutAndRoundTrip();
  TestFallback();
  TestLegacyUpgrade(1, kV1Scalars);
  TestLegacyUpgrade(2, kV2Scalars);
  TestLegacyUpgrade(3, kV3Scalars);
  TestLegacyUpgrade(4, kV4Scalars);
  TestLegacyUpgrade(5, kV5Scalars);
  TestLegacyUpgrade(6, kV6Scalars);
  TestLegacyUpgrade(7, kV7Scalars);
  TestSequenceWrap();
  TestInterruptedSave();
}
