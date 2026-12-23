/** @file names.hpp
 *  @brief 状态、故障和调用结果的英文名称。
 */
#pragma once

#include <array>
#include <cstddef>

namespace phasechord::sdk_core {

/** 数组下标与 sdk.h 的枚举值一致；字符串以 NUL 结尾，可直接交给 C 接口。 */
inline constexpr std::array kStatusNames{
    "ok",        "rejected",       "timeout", "busy",
    "link_down", "protocol_error", "invalid"};
inline constexpr std::array kStateNames{
    "idle",     "pwm_test", "current",   "position",  "calibration",
    "stopping", "fault",    "open_loop", "impedance", "tone"};
inline constexpr std::array kFaultNames{
    "none",        "board",          "sample",          "encoder",
    "overcurrent", "overspeed",      "command_timeout", "control",
    "calibration", "emergency_stop", "following_error"};

template <std::size_t N>
constexpr const char* lookupName(const std::array<const char*, N>& names,
                                 std::size_t index) noexcept {
  return index < N ? names[index] : "unknown";
}

constexpr const char* faultName(std::size_t fault) noexcept {
  return lookupName(kFaultNames, fault);
}

}  // namespace phasechord::sdk_core
