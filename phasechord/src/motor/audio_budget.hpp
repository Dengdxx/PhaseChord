/** @file audio_budget.hpp
 *  @brief
 * 电机音频注入（单音、和弦、提示音与实时流）共用的安全预算与纹波估算公式。
 */

#pragma once

#include <algorithm>
#include <cmath>

namespace phasechord {

/** 音频注入当前有效相电压与估算电流纹波上限。 */
template <typename Real>
struct AudioBudget {
  Real max_volts{};
  Real max_ripple_a{};
  bool idle_exclusive = false;
};

/** 推导音频注入安全预算所需的已装载配置参数。 */
template <typename Real>
struct AudioBudgetParams {
  Real bus_voltage_v{};
  Real min_duty{};
  Real deadtime_comp_v{};
  Real current_limit_a{};
  Real trip_current_a{};
};

/** 按轴是否处于空闲独占发声（idle / tone，Iq = 0）计算共享音频安全预算。
 * 空闲独占时取可用相压 75% 与 0.75 * min(current_limit_a, trip_current_a)；
 * 闭环叠加时取可用相压 25% 与 0.5 * (trip_current_a - current_limit_a)。
 * 非有限或负上限均安全钳位为零，不对底层寄存器产生副作用。 */
template <typename Real>
inline AudioBudget<Real> ComputeAudioBudget(
    const AudioBudgetParams<Real>& params, bool idle_exclusive) {
  constexpr Real kInvSqrt3 = Real(0.57735026918962576451);
  // 线性组合中任一非有限输入均会传播为 NaN/Inf，由结果处的 isfinite 统一钳位。
  const Real available_v =
      ((Real(1) - Real(2) * params.min_duty) * params.bus_voltage_v -
       Real(2) * params.deadtime_comp_v) *
      kInvSqrt3;
  const Real clamped_v = std::isfinite(available_v) && available_v > Real(0)
                             ? available_v
                             : Real(0);
  const Real max_volts = clamped_v * (idle_exclusive ? Real(0.75) : Real(0.25));

  const Real raw_ripple_a =
      idle_exclusive
          ? (std::isfinite(params.current_limit_a) &&
                     std::isfinite(params.trip_current_a)
                 ? std::min(params.current_limit_a, params.trip_current_a) *
                       Real(0.75)
                 : Real(0))
          : (params.trip_current_a - params.current_limit_a) * Real(0.5);
  const Real max_ripple_a =
      std::isfinite(raw_ripple_a) && raw_ripple_a > Real(0) ? raw_ripple_a
                                                            : Real(0);
  return {max_volts, max_ripple_a, idle_exclusive};
}

/** 按开环 RL 模型估算给定音频幅值与频率产生的相电流纹波（A）。
 * 电机旋转时逆 Park 调制会产生 |f_audio - f_elec| 下边带，按有效频差估算；
 * 输入频率、幅值或阻抗不合法（非有限或非正）时安全返回 0。 */
template <typename Real>
inline Real EstimateAudioRippleA(Real frequency_hz, Real amplitude_v,
                                 Real phase_resistance_ohm,
                                 Real phase_inductance_h,
                                 Real elec_speed_hz = Real(0)) {
  constexpr Real kTwoPi = Real(6.28318530717958647692);
  // 用非反逻辑比较一次拒绝 NaN、-Inf 及非正/负值；其余 +Inf 与溢出由末尾
  // isfinite 兜底。
  if (!(frequency_hz > Real(0)) || !(amplitude_v > Real(0)) ||
      !(phase_resistance_ohm >= Real(0)) || !(phase_inductance_h >= Real(0))) {
    return Real(0);
  }
  const Real speed_hz =
      std::isfinite(elec_speed_hz) ? std::abs(elec_speed_hz) : Real(0);
  const Real effective_hz =
      frequency_hz > speed_hz ? frequency_hz - speed_hz : Real(0);
  const Real reactance = kTwoPi * effective_hz * phase_inductance_h;
  const Real impedance = std::sqrt(phase_resistance_ohm * phase_resistance_ohm +
                                   reactance * reactance);
  const Real ripple = impedance > Real(0) ? amplitude_v / impedance : Real(0);
  return std::isfinite(ripple) && ripple > Real(0) ? ripple : Real(0);
}

}  // namespace phasechord
