/** @file axis_controller_internal.hpp
 *  @brief 共享轴控制器快环与前台冷路径拆分文件共用的常量和无副作用判定函数。
 */

#pragma once

#include <algorithm>
#include <cmath>

#include "motor/axis_controller.hpp"

#if defined(__arm__) && defined(__clang__)
#define PHASECHORD_COLD_CTRL __attribute__((minsize))
#else
#define PHASECHORD_COLD_CTRL
#endif

namespace phasechord::axis_detail {

constexpr float kInvSqrt3 = 0.5773502692f;
constexpr float kTwoPi = 6.2831853072f;

// 闭环齿槽校准与编码器高阶滑行精修均复用位置/速度伺服通道。
inline bool UsesServoCalibration(CalibrationKind kind) {
  return kind == CalibrationKind::kCogging ||
         kind == CalibrationKind::kEncoderRefine;
}

// 这里只检查快照的可用标志；前台调用方在交给控制器前另行判断时间戳是否超期。
inline bool Fresh(const G431_Snapshot& s) {
  return s.running && s.current_tick_valid && s.pwm_period_ticks != 0;
}

// 由 A/B 两相重构 C 相，取三相绝对电流峰值用于软件过流检查。
inline float PhasePeak(const G431_Snapshot& s) {
  return std::max({std::abs(s.phase[0].amps), std::abs(s.phase[1].amps),
                   std::abs(s.phase[0].amps + s.phase[1].amps)});
}

}  // namespace phasechord::axis_detail
