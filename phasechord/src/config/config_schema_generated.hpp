/** @file config_schema_generated.hpp
 *  @brief 由 tools/generate_config_tables.py 自动生成，请勿手工修改。
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace phasechord::config_schema {

inline constexpr std::uint32_t kVersion = 8;
inline constexpr std::size_t kTableSize = 256;
inline constexpr std::size_t kHeaderBytes = 20;
inline constexpr std::size_t kFieldCount = 73;
inline constexpr std::size_t VersionTableBytes(std::uint32_t version) {
  return (version >= 8u ? 4u : 3u) * kTableSize;
}
inline constexpr std::size_t kRecordSize =
    kHeaderBytes + 4 * kFieldCount + VersionTableBytes(kVersion);
inline constexpr float kNominalCurrentGain = 3.3f / (4096.0f * 0.005f * 20.0f);

struct VersionPrefix {
  std::uint32_t version;
  std::size_t field_count;
};

inline constexpr VersionPrefix kVersionPrefixes[] = {
    {1u, 44u}, {2u, 64u}, {3u, 68u}, {4u, 69u},
    {5u, 70u}, {6u, 71u}, {7u, 72u}, {8u, 73u},
};

inline constexpr std::size_t VersionFieldCount(std::uint32_t version) {
  for (const auto& entry : kVersionPrefixes) {
    if (entry.version == version) {
      return entry.field_count;
    }
  }
  return 0;
}

enum class FieldKind : std::uint8_t {
  kFloat,
  kUnsigned,
  kDirection,
  kRate,
  kGain,
  kZeroMask,
};

struct FirmwareField {
  const char* key;
  float minimum;
  float maximum;
  std::uint16_t offset;
  FieldKind kind;
};

namespace defaults {
inline constexpr std::uint32_t kPwmHz = 20000u;
inline constexpr std::uint32_t kDeadtimeNs = 200u;
inline constexpr std::uint32_t kDeadlineMarginNs = 2000u;
inline constexpr float kSampleFraction = 0.9f;
inline constexpr float kMinDuty = 0.15f;
inline constexpr float kPllFilterHz = 400.0f;
inline constexpr float kAngleDelayUs = 0.0f;
inline constexpr std::uint32_t kPolePairs = 0u;
inline constexpr std::int32_t kDirection = 1;
inline constexpr float kElectricalOffsetRad = 0.0f;
inline constexpr float kPhaseResistanceOhm = 0.0f;
inline constexpr float kPhaseInductanceH = 0.0f;
inline constexpr float kCurrentBandwidthHz = 200.0f;
inline constexpr float kTorqueConstantNmPerA = 0.0f;
inline constexpr float kCurrentLimitA = 0.0f;
inline constexpr float kTripCurrentA = 0.0f;
inline constexpr float kBusVoltageV = 0.0f;
inline constexpr float kPositionKp = 0.0f;
inline constexpr float kPositionKi = 0.0f;
inline constexpr float kPositionKd = 0.0f;
inline constexpr float kPositionIntegralLimitNm = 0.0f;
inline constexpr float kTorqueLimitNm = 0.0f;
inline constexpr float kVelocityLimitTurnsS = 0.0f;
inline constexpr float kStopRampAS = 1.0f;
inline constexpr std::uint32_t kCommandTimeoutMs = 500u;
inline constexpr std::uint32_t kCommutationCalibrated = 0u;
inline constexpr float kOffsetA = 2048.0f;
inline constexpr float kOffsetB = 2048.0f;
inline constexpr float kOffsetC = 2048.0f;
inline constexpr float kGainA = kNominalCurrentGain;
inline constexpr float kGainB = kNominalCurrentGain;
inline constexpr float kGainC = kNominalCurrentGain;
inline constexpr std::uint32_t kCurrentZeroValidMask = 0u;
inline constexpr float kCalibrationVoltageV = 0.0f;
inline constexpr float kCalibrationCurrentA = 0.0f;
inline constexpr float kCalibrationSpeedTurnsS = 0.1f;
inline constexpr float kCalibrationSettleS = 0.2f;
inline constexpr float kDeadtimeCompV = 0.0f;
inline constexpr float kDeadtimeBlendA = 0.1f;
inline constexpr std::uint32_t kEncoderCorrectionEnabled = 0u;
inline constexpr std::uint32_t kCoggingEnabled = 0u;
inline constexpr float kEncoderCorrectionScaleTurns = 0.0f;
inline constexpr float kCoggingScaleA = 0.0f;
inline constexpr std::uint32_t kCanNodeId = 1u;
inline constexpr std::uint32_t kAdcMinCounts = 1u;
inline constexpr std::uint32_t kAdcMaxCounts = 4094u;
inline constexpr float kCalibrationResistanceMaxBetaRatio = 0.0f;
inline constexpr float kCalibrationResistanceTargetA = 0.0f;
inline constexpr float kTrajectoryVelocityTurnsS = 0.0f;
inline constexpr float kTrajectoryAccelTurnsS2 = 0.0f;
inline constexpr float kFollowingPositionTurns = 0.0f;
inline constexpr float kFollowingVelocityTurnsS = 0.0f;
inline constexpr std::uint32_t kFollowingTimeoutMs = 0u;
inline constexpr float kSoftMinTurns = 0.0f;
inline constexpr float kSoftMaxTurns = 0.0f;
inline constexpr float kSoftVelocityTurnsS = 0.0f;
inline constexpr float kIqSlewAS = 0.0f;
inline constexpr std::uint32_t kResistanceFeedforwardEnabled = 0u;
inline constexpr std::uint32_t kInductanceFeedforwardEnabled = 0u;
inline constexpr std::uint32_t kBackEmfFeedforwardEnabled = 0u;
inline constexpr float kInertiaKgM2 = 0.0f;
inline constexpr float kFrictionPositiveNm = 0.0f;
inline constexpr float kFrictionNegativeNm = 0.0f;
inline constexpr float kFrictionBlendTurnsS = 0.01f;
inline constexpr std::uint32_t kOuterLoopMode = 1u;
inline constexpr float kCascadePositionKp = 0.0f;
inline constexpr float kVelocityKp = 0.0f;
inline constexpr float kVelocityKi = 0.0f;
inline constexpr float kVelocityIntegralLimitNm = 0.0f;
inline constexpr std::uint32_t kCanFd = 1u;
inline constexpr float kPositionFilterHz = 0.0f;
inline constexpr float kTrajectoryDecelTurnsS2 = 0.0f;
inline constexpr float kViscousNmSPerTurn = 0.0f;
}  // namespace defaults

inline constexpr std::array<std::uint32_t, 3> kAllowedPwmHz{{
    20000u,
    30000u,
    40000u,
}};

}  // namespace phasechord::config_schema
