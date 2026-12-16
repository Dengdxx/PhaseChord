/** @file position_filter_test.cpp
 *  @brief
 * 验证临界阻尼二阶位置输入滤波器的指数逼近、阶跃、斜坡、变步长与制动性质。
 */

#include "motor/position_filter.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>
#include <vector>

namespace {

using phasechord::PositionFilterOutput;
using phasechord::PositionInputFilter;

constexpr float kTwoPi = 6.2831853072f;
constexpr float kInvE = 0.3678794412f;

void Near(float actual, float expected, float tolerance) {
  assert(std::isfinite(actual));
  assert(std::abs(actual - expected) <= tolerance);
}

void TestExpNegAndGuards() {
  assert(PositionInputFilter::ExpNeg(std::numeric_limits<float>::quiet_NaN()) ==
         0.0f);
  assert(PositionInputFilter::ExpNeg(std::numeric_limits<float>::infinity()) ==
         0.0f);
  assert(PositionInputFilter::ExpNeg(-std::numeric_limits<float>::infinity()) ==
         0.0f);
  assert(PositionInputFilter::ExpNeg(0.0f) == 1.0f);
  assert(PositionInputFilter::ExpNeg(-3.5f) == 1.0f);
  assert(PositionInputFilter::ExpNeg(20.0f) == 0.0f);
  assert(PositionInputFilter::ExpNeg(50.0f) == 0.0f);

  float prev = 1.0f;
  for (int i = 1; i < 200; ++i) {
    const float x = 0.1f * static_cast<float>(i);
    const float approx = PositionInputFilter::ExpNeg(x);
    const float exact = std::exp(-x);
    assert(approx <= prev);
    prev = approx;
    const float rel_err = std::abs(approx - exact) / std::max(exact, 1e-7f);
    assert(rel_err < 5e-6f);
  }

  // Step 对非有限或非正带宽/步长均应返回零输出且 settled=false。
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();
  for (const auto& bad : std::vector<PositionFilterOutput>{
           PositionInputFilter::Step(nan, 0.0f, 10.0f, 0.001f),
           PositionInputFilter::Step(1.0f, inf, 10.0f, 0.001f),
           PositionInputFilter::Step(1.0f, 0.0f, 0.0f, 0.001f),
           PositionInputFilter::Step(1.0f, 0.0f, -5.0f, 0.001f),
           PositionInputFilter::Step(1.0f, 0.0f, 10.0f, 0.0f),
           PositionInputFilter::Step(1.0f, 0.0f, 10.0f, -0.001f),
           PositionInputFilter::Step(1.0f, 0.0f, inf, 0.001f),
           PositionInputFilter::Step(1.0f, 0.0f, 10.0f, inf),
       }) {
    assert(bad.delta_turns == 0.0f && bad.velocity_turns_s == 0.0f &&
           bad.acceleration_turns_s2 == 0.0f && !bad.settled);
  }
}

void TestStepResponseAnalyticAndSettling() {
  constexpr float kStepTurns = 2.0f;
  constexpr float kBandwidthHz = 10.0f;
  constexpr float kOmega = kTwoPi * kBandwidthHz;
  constexpr float kDt = 0.001f;

  double pos = 0.0;
  float vel = 0.0f;
  float peak_vel = 0.0f;
  float peak_time = 0.0f;
  bool settled = false;
  double prev_pos = 0.0;
  for (int k = 1; k <= 1000; ++k) {
    const float remaining = static_cast<float>(kStepTurns - pos);
    const auto out =
        PositionInputFilter::Step(remaining, vel, kBandwidthHz, kDt);
    pos += out.delta_turns;
    vel = out.velocity_turns_s;
    const float t = static_cast<float>(k) * kDt;
    if (k == 1) {
      // 阶跃首拍允许加速度有限非零跳变（不承诺 jerk 有界）。
      assert(std::isfinite(out.acceleration_turns_s2) &&
             out.acceleration_turns_s2 > 1000.0f);
    }
    assert(pos >= prev_pos);
    assert(pos <= kStepTurns + 1e-6);
    prev_pos = pos;
    if (vel > peak_vel) {
      peak_vel = vel;
      peak_time = t;
    }
    if (!out.settled && k <= 200) {
      const float e = std::exp(-kOmega * t);
      const float exact_pos = kStepTurns * (1.0f - (1.0f + kOmega * t) * e);
      const float exact_vel = kStepTurns * kOmega * kOmega * t * e;
      const float exact_acc =
          kStepTurns * kOmega * kOmega * (1.0f - kOmega * t) * e;
      Near(static_cast<float>(pos), exact_pos, 5e-5f);
      Near(vel, exact_vel, 5e-4f);
      Near(out.acceleration_turns_s2, exact_acc, 5e-2f);
    }
    if (out.settled) {
      settled = true;
      assert(std::abs(static_cast<float>(pos) - kStepTurns) <= 1e-6f &&
             vel == 0.0f && out.acceleration_turns_s2 == 0.0f);
      break;
    }
  }
  assert(settled);
  Near(peak_time, 1.0f / kOmega, 0.0015f);
  Near(peak_vel, kStepTurns * kOmega * kInvE, 0.05f);
}

void TestRampLag() {
  constexpr float kCmdVel = 3.0f;
  constexpr float kBandwidthHz = 12.0f;
  constexpr float kOmega = kTwoPi * kBandwidthHz;
  constexpr float kDt = 0.001f;

  double pos = 0.0;
  float vel = 0.0f;
  float acc = 0.0f;
  for (int k = 1; k <= 500; ++k) {
    const float cmd_pos = kCmdVel * static_cast<float>(k) * kDt;
    const auto out = PositionInputFilter::Step(
        static_cast<float>(cmd_pos - pos), vel, kBandwidthHz, kDt);
    pos += out.delta_turns;
    vel = out.velocity_turns_s;
    acc = out.acceleration_turns_s2;
  }
  // 离散阶梯指令 (ZOH) 相对连续斜坡额外超前 0.5*dt，稳态滞后为 (2/ω -
  // 0.5*dt)*v。
  const float expected_zoh_lag = (2.0f / kOmega - 0.5f * kDt) * kCmdVel;
  Near(static_cast<float>(kCmdVel * 0.5 - pos), expected_zoh_lag, 2e-4f);
  Near(vel, kCmdVel, 3e-3f);
  Near(acc, -0.5f * kOmega * kOmega * kCmdVel * kDt, 0.5f);

  // 小步长下离散阶梯逼近连续斜坡，稳态滞后收敛到理论值 2*v/ω。
  constexpr float kFineDt = 0.0001f;
  double pos_fine = 0.0;
  float vel_fine = 0.0f;
  for (int k = 1; k <= 5000; ++k) {
    const float cmd_pos = kCmdVel * static_cast<float>(k) * kFineDt;
    const auto out =
        PositionInputFilter::Step(static_cast<float>(cmd_pos - pos_fine),
                                  vel_fine, kBandwidthHz, kFineDt);
    pos_fine += out.delta_turns;
    vel_fine = out.velocity_turns_s;
  }
  Near(static_cast<float>(kCmdVel * 0.5 - pos_fine), (2.0f / kOmega) * kCmdVel,
       3e-4f);
  Near(vel_fine, kCmdVel, 5e-4f);
}

void TestVariableDtAndDropouts() {
  constexpr float kGoal = 1.5f;
  constexpr float kBandwidthHz = 8.0f;

  double pos_uniform = 0.0;
  float vel_uniform = 0.0f;
  float acc_uniform = 0.0f;
  for (int k = 0; k < 50; ++k) {
    const auto out =
        PositionInputFilter::Step(static_cast<float>(kGoal - pos_uniform),
                                  vel_uniform, kBandwidthHz, 0.001f);
    pos_uniform += out.delta_turns;
    vel_uniform = out.velocity_turns_s;
    acc_uniform = out.acceleration_turns_s2;
  }

  // 总时长同为 50 ms 的非均匀/大跨度掉帧步长序列应得到一致连续终态。
  const float dts[] = {0.001f, 0.004f, 0.010f, 0.002f, 0.020f, 0.003f, 0.010f};
  double pos_var = 0.0;
  float vel_var = 0.0f;
  float acc_var = 0.0f;
  for (float dt : dts) {
    const auto out = PositionInputFilter::Step(
        static_cast<float>(kGoal - pos_var), vel_var, kBandwidthHz, dt);
    pos_var += out.delta_turns;
    vel_var = out.velocity_turns_s;
    acc_var = out.acceleration_turns_s2;
    assert(pos_var <= kGoal + 1e-6);
  }
  Near(static_cast<float>(pos_var), static_cast<float>(pos_uniform), 1e-4f);
  Near(vel_var, vel_uniform, 1e-4f);
  Near(acc_var, acc_uniform, 1e-2f);

  // 超大掉帧（λ >= 20）直接干净吸附不超调。
  const auto huge_dt = PositionInputFilter::Step(0.75f, 4.0f, 20.0f, 0.5f);
  assert(huge_dt.settled && huge_dt.delta_turns == 0.75f &&
         huge_dt.velocity_turns_s == 0.0f &&
         huge_dt.acceleration_turns_s2 == 0.0f);
}

void TestMonotonicBrakingIdentity() {
  constexpr float kV0 = 5.0f;
  constexpr float kBandwidthHz = 10.0f;
  constexpr float kOmega = kTwoPi * kBandwidthHz;
  constexpr float kGoal = kV0 / kOmega;
  constexpr float kDt = 0.001f;

  float pos = 0.0f;
  float vel = kV0;
  for (int k = 1; k <= 400; ++k) {
    const auto out =
        PositionInputFilter::Step(kGoal - pos, vel, kBandwidthHz, kDt);
    pos += out.delta_turns;
    const float next_vel = out.velocity_turns_s;
    assert(next_vel >= 0.0f && next_vel <= vel + 1e-5f);
    assert(pos <= kGoal + 1e-6f);
    vel = next_vel;
    if (!out.settled && k <= 150) {
      Near(vel, kV0 * std::exp(-kOmega * static_cast<float>(k) * kDt), 5e-4f);
    }
  }
  Near(pos, kGoal, 1e-5f);
}

}  // namespace

int main() {
  TestExpNegAndGuards();
  TestStepResponseAnalyticAndSettling();
  TestRampLag();
  TestVariableDtAndDropouts();
  TestMonotonicBrakingIdentity();
  return 0;
}
