/** @file audio_budget_test.cpp
 *  @brief 音频安全预算与纹波估算主机测试：覆盖有限性与非法阻抗钳位。
 */

#include "motor/audio_budget.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace {

void Check(bool condition, const char* description) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", description);
    std::exit(EXIT_FAILURE);
  }
}

void Near(double actual, double expected, double tol, const char* description) {
  if (!(std::abs(actual - expected) <= tol)) {
    std::fprintf(stderr, "%s: got %.10g, expected %.10g\n", description, actual,
                 expected);
    std::exit(EXIT_FAILURE);
  }
}

template <typename Real>
void TestComputeAudioBudget() {
  const Real inf = std::numeric_limits<Real>::infinity();
  const Real nan = std::numeric_limits<Real>::quiet_NaN();

  // 正常空闲独占与闭环叠加预算。
  const phasechord::AudioBudgetParams<Real> normal{Real(24), Real(0.05),
                                                   Real(0.5), Real(2), Real(5)};
  const auto idle = phasechord::ComputeAudioBudget(normal, true);
  const Real avail =
      ((Real(1) - Real(2) * Real(0.05)) * Real(24) - Real(2) * Real(0.5)) *
      Real(0.57735026918962576451);
  Near(idle.max_volts, avail * Real(0.75), 1e-4, "idle max_volts");
  Near(idle.max_ripple_a, Real(1.5), 1e-5, "idle max_ripple_a");

  const auto overlay = phasechord::ComputeAudioBudget(normal, false);
  Near(overlay.max_volts, avail * Real(0.25), 1e-4, "overlay max_volts");
  Near(overlay.max_ripple_a, Real(1.5), 1e-5, "overlay max_ripple_a");

  // 任意非有限电压输入均钳位为零。
  for (const Real bad : {inf, -inf, nan}) {
    auto p = normal;
    p.bus_voltage_v = bad;
    Check(phasechord::ComputeAudioBudget(p, true).max_volts == Real(0),
          "non-finite bus_voltage_v clamps max_volts");
    p = normal;
    p.min_duty = bad;
    Check(phasechord::ComputeAudioBudget(p, false).max_volts == Real(0),
          "non-finite min_duty clamps max_volts");
    p = normal;
    p.deadtime_comp_v = bad;
    Check(phasechord::ComputeAudioBudget(p, false).max_volts == Real(0),
          "non-finite deadtime_comp_v clamps max_volts");
  }

  // 闭环叠加与空闲独占下非有限电流阈值均钳位为零。
  for (const Real bad : {inf, -inf, nan}) {
    auto p = normal;
    p.trip_current_a = bad;
    Check(phasechord::ComputeAudioBudget(p, true).max_ripple_a == Real(0),
          "idle non-finite trip_current_a clamps max_ripple_a");
    Check(phasechord::ComputeAudioBudget(p, false).max_ripple_a == Real(0),
          "overlay non-finite trip_current_a clamps max_ripple_a");
    p = normal;
    p.current_limit_a = bad;
    Check(phasechord::ComputeAudioBudget(p, true).max_ripple_a == Real(0),
          "idle non-finite current_limit_a clamps max_ripple_a");
    Check(phasechord::ComputeAudioBudget(p, false).max_ripple_a == Real(0),
          "overlay non-finite current_limit_a clamps max_ripple_a");
  }

  // 电流差值溢出也须钳位为零。
  auto overflow_p = normal;
  overflow_p.trip_current_a = std::numeric_limits<Real>::max();
  overflow_p.current_limit_a = -std::numeric_limits<Real>::max();
  Check(
      phasechord::ComputeAudioBudget(overflow_p, false).max_ripple_a == Real(0),
      "overflowing current headroom clamps max_ripple_a");
}

template <typename Real>
void TestEstimateAudioRippleA() {
  const Real inf = std::numeric_limits<Real>::infinity();
  const Real nan = std::numeric_limits<Real>::quiet_NaN();

  const Real ripple = phasechord::EstimateAudioRippleA(
      Real(1000), Real(2), Real(0.8), Real(0.001), Real(0));
  Check(std::isfinite(ripple) && ripple > Real(0), "normal ripple valid");

  // 非有限或非正输入返回 0。
  for (const Real bad : {inf, -inf, nan, Real(0), Real(-1)}) {
    Check(phasechord::EstimateAudioRippleA(bad, Real(1), Real(1),
                                           Real(0.001)) == Real(0),
          "invalid frequency returns 0");
    Check(phasechord::EstimateAudioRippleA(Real(500), bad, Real(1),
                                           Real(0.001)) == Real(0),
          "invalid amplitude returns 0");
  }
  for (const Real bad : {inf, -inf, nan, Real(-0.1)}) {
    Check(phasechord::EstimateAudioRippleA(Real(500), Real(1), bad,
                                           Real(0.001)) == Real(0),
          "invalid resistance returns 0");
    Check(phasechord::EstimateAudioRippleA(Real(500), Real(1), Real(1), bad) ==
              Real(0),
          "invalid inductance returns 0");
  }
  // 极小正阻抗导致除法溢出时返回 0。
  Check(phasechord::EstimateAudioRippleA(
            Real(100), std::numeric_limits<Real>::max(),
            std::numeric_limits<Real>::denorm_min(), Real(0)) == Real(0),
        "ripple division overflow returns 0");
  // 阻抗平方溢出时返回 0。
  Check(phasechord::EstimateAudioRippleA(Real(100), Real(1),
                                         std::numeric_limits<Real>::max(),
                                         Real(0)) == Real(0),
        "impedance overflow returns 0");
  // 非有限电频率退回 0（按静止估算）。
  const Real static_ripple = phasechord::EstimateAudioRippleA(
      Real(1000), Real(2), Real(0.8), Real(0.001), Real(0));
  Near(phasechord::EstimateAudioRippleA(Real(1000), Real(2), Real(0.8),
                                        Real(0.001), inf),
       static_ripple, 1e-6, "non-finite elec_speed_hz treated as 0");
}

}  // namespace

int main() {
  TestComputeAudioBudget<float>();
  TestComputeAudioBudget<double>();
  TestEstimateAudioRippleA<float>();
  TestEstimateAudioRippleA<double>();
  return 0;
}
