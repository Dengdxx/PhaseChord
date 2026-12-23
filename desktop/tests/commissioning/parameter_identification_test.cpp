/** @file parameter_identification_test.cpp
 *  @brief 死区电压、电流环电磁/机械参数与带载机械参数辨识的单元测试。
 */

#include "commissioning/parameter_identification.hpp"

#include <QCoreApplication>
#include <QList>
#include <QPair>
#include <QStringList>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>

#include "cli/cli.hpp"
#include "communication/stream_wire.h"

using namespace Qt::StringLiterals;

namespace {

void Require(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
  }
}

bool Near(double a, double b, double tol) { return std::abs(a - b) <= tol; }

// 生成满足 vq = Ke * n + R * iq + sgn(n)*Vdt 与 τ = J*α + sgn(n)*fc + B*n
// 的合成样本。
QList<commissioning::MechanicsSample> MakeSyntheticSamples(
    double kt, double r_ohm, double v_dt, double j, double f_pos, double f_neg,
    double b_visc, double tick_hz) {
  constexpr double kTwoPi = 6.2831853071795864769;
  const double ke_turns = (4.0 * std::acos(-1.0) / 3.0) * kt;
  const double dt = 0.002;  // 500 Hz
  const quint32 dt_ticks = static_cast<quint32>(std::llround(dt * tick_hz));

  QList<commissioning::MechanicsSample> samples;
  quint32 tick = 10000;
  double vel = 0.0;

  auto run_phase = [&](double iq_cmd, int steps) {
    for (int i = 0; i < steps; ++i) {
      const double dir = vel >= 0.0 ? 1.0 : -1.0;
      const double f_coul = vel >= 0.0 ? f_pos : -f_neg;
      const double tau =
          kt * iq_cmd - (std::abs(vel) > 0.05 ? f_coul : 0.0) - b_visc * vel;
      const double accel_rad_s2 = tau / j;
      const double vq = ke_turns * vel + r_ohm * iq_cmd +
                        (std::abs(vel) > 0.05 ? dir * v_dt : 0.0);

      commissioning::MechanicsSample m;
      m.tick = tick;
      m.state = 2;
      m.position_valid = true;
      m.velocity = vel;
      m.iq = iq_cmd;
      m.vq = vq;
      samples.append(m);

      vel += (accel_rad_s2 / kTwoPi) * dt;
      tick += dt_ticks;
    }
  };

  // 正反向各做加速脉冲 + 零电流主动滑行。
  run_phase(0.35, 160);
  run_phase(0.0, 260);
  vel = 0.0;
  run_phase(-0.35, 160);
  run_phase(0.0, 260);
  return samples;
}

class MockConsole final : public bench::Console {
 public:
  QStringList commands;
  double deadtime_comp_v = 0.03;
  double cogging_enabled = 1.0;
  double kt_written = 0.0;
  double inertia_written = 0.0;
  double vkp_written = 0.0;
  double dt_written = -1.0;
  bool fail_on_stream = false;
  bool return_bad_deadtime_data = false;

  double active_open_loop_v = 0.0;
  bool open_loop_active = false;
  double injected_i_offset_a = 0.0;
  double active_iq = 0.0;
  double sim_vel = 0.0;
  quint32 sim_tick = 100;
  bench::StreamCallback stream_cb;
  bool streaming = false;

  void open(const QString&) override {}
  bool emergencyStop() override { return true; }
  void setStreamCallback(bench::StreamCallback cb) override {
    stream_cb = std::move(cb);
  }
  void pumpStream(int) override {
    if (!streaming || !stream_cb) return;
    constexpr double kTwoPi = 6.2831853071795864769;
    constexpr double kKt = 0.0362;
    constexpr double kR = 3.17;
    constexpr double kJ = 1.85e-5;
    constexpr double kF = 0.00062;
    const double ke_turns = (4.0 * std::acos(-1.0) / 3.0) * kKt;
    for (int i = 0; i < 6; ++i) {
      StreamSample s{};
      s.tick = sim_tick;
      s.state = open_loop_active ? 7 : 2;
      s.flags = STREAM_FLAG_PWM | STREAM_FLAG_FRESH |
                STREAM_FLAG_ENCODER_VALID | STREAM_FLAG_POSITION_VALID;
      if (open_loop_active) {
        double i_true = 0.0;
        if (active_open_loop_v > 0.0) {
          i_true = std::max(0.0, (active_open_loop_v - 0.0289) / kR);
        } else if (active_open_loop_v < 0.0) {
          i_true = -std::max(0.0, (-active_open_loop_v - 0.0289) / kR);
        }
        s.iq = i_true + injected_i_offset_a;
        s.velocity = 0.0;
      } else {
        const double tau =
            kKt * active_iq -
            (std::abs(sim_vel) > 0.05 ? (sim_vel >= 0.0 ? kF : -kF) : 0.0);
        sim_vel += (tau / kJ / kTwoPi) * 0.002;
        s.velocity = sim_vel;
        s.iq = active_iq;
        s.vq = ke_turns * sim_vel + kR * active_iq +
               (std::abs(sim_vel) > 0.05 ? (sim_vel >= 0.0 ? 0.022 : -0.022)
                                         : 0.0);
      }
      stream_cb(s);
      sim_tick += 340000U;  // 2 ms @ 170 MHz
    }
  }

  bench::Row exchange(const QString& command, int = 500) override {
    commands.append(command);
    if (command == u"status"_s) {
      return {{u"ok"_s, true},
              {u"state"_s, u"idle"_s},
              {u"pwm"_s, false},
              {u"armed"_s, false},
              {u"zero_active"_s, false},
              {u"fault"_s, 0},
              {u"board_fault"_s, 0},
              {u"position_whole"_s, 0},
              {u"position_turn"_s, 0.0},
              {u"iq"_s, [&] {
                 if (return_bad_deadtime_data) return 0.01;
                 double i_true = 0.0;
                 if (active_open_loop_v > 0.0) {
                   i_true = std::max(0.0, (active_open_loop_v - 0.0289) / 3.17);
                 } else if (active_open_loop_v < 0.0) {
                   i_true =
                       -std::max(0.0, (-active_open_loop_v - 0.0289) / 3.17);
                 }
                 return i_true + injected_i_offset_a;
               }()}};
    }
    if (command == u"stream on 200"_s || command == u"stream on 500"_s) {
      if (fail_on_stream)
        return {{u"ok"_s, false}, {u"error"_s, u"disabled"_s}};
      streaming = true;
      return {{u"ok"_s, true}};
    }
    if (command == u"stream off"_s) {
      streaming = false;
      return {{u"ok"_s, true}};
    }
    if (command.startsWith(u"open_loop "_s)) {
      const auto parts = command.split(' ');
      active_open_loop_v = parts.value(1).toDouble();
      return {{u"ok"_s, true}};
    }
    if (command.startsWith(u"iq "_s)) {
      active_iq = command.mid(3).toDouble();
      return {{u"ok"_s, true}};
    }
    if (command == u"stop"_s) {
      open_loop_active = false;
      active_open_loop_v = 0.0;
      active_iq = 0.0;
      return {{u"ok"_s, true}};
    }
    if (command.startsWith(u"set deadtime_comp_v "_s)) {
      deadtime_comp_v = command.mid(20).toDouble();
      dt_written = deadtime_comp_v;
      return {{u"ok"_s, true}};
    }
    if (command.startsWith(u"set cogging_enabled "_s)) {
      cogging_enabled = command.mid(20).toDouble();
      return {{u"ok"_s, true}};
    }
    if (command.startsWith(u"set torque_constant_nm_per_a "_s)) {
      kt_written = command.mid(29).toDouble();
      return {{u"ok"_s, true}};
    }
    if (command.startsWith(u"set inertia_kg_m2 "_s)) {
      inertia_written = command.mid(18).toDouble();
      return {{u"ok"_s, true}};
    }
    if (command.startsWith(u"set velocity_kp "_s)) {
      vkp_written = command.mid(16).toDouble();
      return {{u"ok"_s, true}};
    }
    if (command == u"start open_loop"_s) {
      open_loop_active = true;
      return {{u"ok"_s, true}};
    }
    if (command.startsWith(u"set "_s) || command == u"start current"_s) {
      return {{u"ok"_s, true}};
    }
    return {{u"ok"_s, true}, {u"value"_s, 0.0}};
  }
};

void TestDeadtimeFit() {
  // Vβ = 3.17 * Iβ + 0.0289 -> Vdt_phase = (√3 / 2) * 0.0289 ≈ 0.025 V
  const QList<QPair<double, double>> pts{
      {0.25, (0.25 - 0.0289) / 3.17}, {0.45, (0.45 - 0.0289) / 3.17},
      {0.65, (0.65 - 0.0289) / 3.17}, {0.85, (0.85 - 0.0289) / 3.17},
      {1.05, (1.05 - 0.0289) / 3.17},
  };
  const auto ok = commissioning::fitDeadtimeFromPlateaus(pts, 3.17, 0.050);
  Require(ok.ok, "deadtime fit should succeed");
  Require(Near(ok.deadtime_comp_v, 0.025, 0.001), "deadtime value mismatch");
  Require(ok.r2 > 0.999, "deadtime R2 should be ~1");

  // 理论上限钳位
  const auto clamped = commissioning::fitDeadtimeFromPlateaus(pts, 3.17, 0.018);
  Require(clamped.ok && Near(clamped.deadtime_comp_v, 0.018, 1e-6),
          "deadtime must clamp to theoretical max");

  // 偏离已标定电阻过大时拒绝
  const auto bad_r = commissioning::fitDeadtimeFromPlateaus(pts, 1.0, 0.050);
  Require(!bad_r.ok, "deadtime fit must reject large R mismatch");

  // 点数不足时拒绝
  const auto too_few =
      commissioning::fitDeadtimeFromPlateaus(pts.mid(0, 2), 3.17, 0.050);
  Require(!too_few.ok, "deadtime fit must reject < 3 plateaus");

  // 双向拟合：即使存在 +25 mA 电流零偏与 +15 mV
  // 静态电压偏置，仍应准确还原死区。
  {
    constexpr double kR = 3.17;
    constexpr double kVjump = 0.0289;
    constexpr double kVbias = 0.015;
    constexpr double kIoff = 0.025;
    QList<QPair<double, double>> bipolar;
    for (const double v_mag : {0.30, 0.48, 0.66, 0.84, 1.02}) {
      const double vp = v_mag;
      const double vn = -v_mag;
      bipolar.append({vp, (vp - kVbias - kVjump) / kR + kIoff});
      bipolar.append({vn, (vn - kVbias + kVjump) / kR + kIoff});
    }
    const auto bi = commissioning::fitDeadtimeFromPlateaus(bipolar, kR, 0.050);
    Require(bi.ok, "bipolar deadtime fit should succeed");
    Require(bi.points == 10, "bipolar fit should keep all 10 points");
    Require(Near(bi.deadtime_comp_v, 0.025, 0.001),
            "bipolar deadtime value mismatch");
    Require(Near(bi.r_eff_ohm, kR, 0.01), "bipolar r_eff mismatch");
    Require(bi.r2 > 0.999, "bipolar R2 should be ~1");
    Require(Near(bi.current_offset_a, kIoff - kVbias / kR, 0.001),
            "bipolar current_offset_a mismatch");
  }

  // 非正或过小截距必须拒绝，不能钳位成 0 V 返回成功。
  {
    constexpr double kR = 3.17;
    QList<QPair<double, double>> neg_bi;
    for (const double v_mag : {0.30, 0.48, 0.66, 0.84, 1.02}) {
      neg_bi.append({v_mag, (v_mag + 0.010) / kR});
      neg_bi.append({-v_mag, (-v_mag - 0.010) / kR});
    }
    Require(!commissioning::fitDeadtimeFromPlateaus(neg_bi, kR, 0.050).ok,
            "bipolar fit must reject negative v_jump");

    QList<QPair<double, double>> uni_shifted;
    for (const double v : {0.25, 0.45, 0.65, 0.85, 1.05}) {
      uni_shifted.append({v, (v - 0.0289) / kR + 0.020});
    }
    Require(!commissioning::fitDeadtimeFromPlateaus(uni_shifted, kR, 0.050).ok,
            "unipolar fit wiped out by +20 mA offset must reject");
  }

  // 正反向拟合电阻差异过大时拒绝。
  {
    QList<QPair<double, double>> asym;
    for (const double v_mag : {0.30, 0.48, 0.66, 0.84, 1.02}) {
      asym.append({v_mag, (v_mag - 0.0289) / 3.17});
      asym.append({-v_mag, (-v_mag + 0.0289) / 4.20});
    }
    Require(!commissioning::fitDeadtimeFromPlateaus(asym, 3.17, 0.050).ok,
            "bipolar fit must reject asymmetric branch resistance");
  }
}

void TestElectromechanicalFit() {
  constexpr double kTickHz = 170000000.0;
  constexpr double kKt = 0.0362;
  constexpr double kR = 3.17;
  constexpr double kJ = 1.84e-5;
  constexpr double kFp = 0.00063;
  constexpr double kFn = 0.00061;
  constexpr double kB = 2.6e-5;

  auto samples =
      MakeSyntheticSamples(kKt, kR, 0.024, kJ, kFp, kFn, kB, kTickHz);
  // 混入限压坏点应被自动剔除。
  commissioning::MechanicsSample bad{};
  bad.state = 2;
  bad.position_valid = true;
  bad.voltage_limited = true;
  bad.velocity = 10.0;
  bad.vq = 99.0;
  samples.append(bad);

  const auto res =
      commissioning::fitElectromechanical(samples, kR, kTickHz, 2.0);
  Require(res.ok, "electromechanical fit should succeed");
  Require(Near(res.kt_nm_per_a, kKt, 0.001), "Kt recovery mismatch");
  Require(res.kt_r2 > 0.99, "Kt R2 should be high");
  Require(Near(res.inertia_kg_m2, kJ, 1.5e-6), "inertia recovery mismatch");
  Require(Near(res.friction_positive_nm, kFp, 2.0e-4),
          "positive friction mismatch");
  Require(Near(res.friction_negative_nm, kFn, 2.0e-4),
          "negative friction mismatch");
  Require(res.suggested_velocity_kp > 0.0 && res.suggested_velocity_ki > 0.0,
          "velocity loop suggestions must be positive");

  // 验证自定义目标速度环带宽能按比例缩放 Kp，并正确回填 target_velocity_bw_hz。
  const auto res_10 =
      commissioning::fitElectromechanical(samples, kR, kTickHz, 2.0, 10.0);
  const auto res_35 =
      commissioning::fitElectromechanical(samples, kR, kTickHz, 2.0, 35.0);
  Require(res_10.ok && res_35.ok, "custom bandwidth fit should succeed");
  Require(Near(res_10.target_velocity_bw_hz, 10.0, 1e-6) &&
              Near(res_35.target_velocity_bw_hz, 35.0, 1e-6),
          "target_velocity_bw_hz must echo configured bandwidth");
  Require(Near(res_35.suggested_velocity_kp / res_10.suggested_velocity_kp, 3.5,
               0.05),
          "suggested velocity_kp must scale linearly with target bandwidth");
}

void TestRecommendedVelocityBandwidth() {
  Require(Near(commissioning::recommendedVelocityBandwidthHz(200.0, 350.0),
               28.5, 1e-6),
          "recommended bw for cbw=200, pll=350 should be 28.5 Hz");
  Require(Near(commissioning::recommendedVelocityBandwidthHz(400.0, 350.0),
               35.0, 1e-6),
          "recommended bw for cbw=400, pll=350 should be 35.0 Hz");
  Require(
      Near(commissioning::recommendedVelocityBandwidthHz(0.0, 0.0), 25.0, 1e-6),
      "recommended bw with unset limits should default to 25.0 Hz");
  Require(Near(commissioning::recommendedVelocityBandwidthHz(50.0, 0.0), 10.0,
               1e-6),
          "recommended bw should clamp to lower bound 10.0 Hz");
}

void TestElectromechanicalFitRealistic() {
  constexpr double kTwoPi = 6.2831853071795864769;
  constexpr double kTickHz = 170000000.0;
  constexpr double kKt = 0.0362;
  constexpr double kR = 3.17;
  constexpr double kJ = 3.1e-6;
  constexpr double kFp = 0.89e-3;
  constexpr double kFn = 0.80e-3;
  constexpr double kB = 2.6e-5;
  constexpr double kVdt = 0.024;
  const double ke_turns = (4.0 * std::acos(-1.0) / 3.0) * kKt;
  constexpr double kDt = 0.002;
  constexpr int kSubSteps = 20;
  const quint32 dt_ticks = static_cast<quint32>(std::llround(kDt * kTickHz));

  std::mt19937 rng(12345);
  std::normal_distribution<double> vel_noise(0.0, 0.10);

  QList<commissioning::MechanicsSample> samples;
  quint32 tick = 10000;
  double vel = 0.0;
  double theta = 0.0;

  auto step_sample = [&](double iq_cmd) {
    const double dir = vel >= 0.0 ? 1.0 : -1.0;
    const double vq = ke_turns * vel + kR * iq_cmd +
                      (std::abs(vel) > 0.05 ? dir * kVdt : 0.0);
    const double vel_meas =
        vel + vel_noise(rng) + 0.08 * std::sin(kTwoPi * 8.0 * theta);

    commissioning::MechanicsSample m;
    m.tick = tick;
    m.state = 2;
    m.position_valid = true;
    m.velocity = vel_meas;
    m.iq = iq_cmd;
    m.vq = vq;
    samples.append(m);

    const double sub_dt = kDt / kSubSteps;
    for (int s = 0; s < kSubSteps; ++s) {
      const double f_coul = vel >= 0.0 ? kFp : -kFn;
      const double tau =
          kKt * iq_cmd - (std::abs(vel) > 0.05 ? f_coul : 0.0) - kB * vel;
      const double accel_rad_s2 = tau / kJ;
      vel += (accel_rad_s2 / kTwoPi) * sub_dt;
      theta += vel * sub_dt;
    }
    tick += dt_ticks;
  };

  const std::array<double, 8> signs{1.0, -1.0, 1.0, -1.0, 1.0, -1.0, 1.0, -1.0};
  for (double sign : signs) {
    vel = 0.0;
    for (int i = 0; i < 400 && std::abs(vel) < 15.0; ++i) {
      step_sample(sign * 0.10);
    }
    for (int i = 0; i < 800 && std::abs(vel) > 0.5; ++i) {
      step_sample(0.0);
    }
  }

  const auto res =
      commissioning::fitElectromechanical(samples, kR, kTickHz, 1.2);
  if (!res.ok) {
    std::fprintf(stderr, "realistic fit error: %s\n",
                 res.error.toUtf8().constData());
  }
  Require(res.ok, "realistic electromechanical fit should succeed");
  std::fprintf(
      stderr, "realistic fit: kt=%.5f J=%.4e fp=%.4e fn=%.4e b=%.4e win=%d\n",
      res.kt_nm_per_a, res.inertia_kg_m2, res.friction_positive_nm,
      res.friction_negative_nm, res.viscous_nm_s_per_turn, res.mech_windows);
  Require(Near(res.kt_nm_per_a, kKt, 0.01 * kKt),
          "realistic Kt recovery mismatch (>1%)");
  Require(Near(res.inertia_kg_m2, kJ, 0.10 * kJ),
          "realistic J recovery mismatch (>10%)");
  Require(Near(res.friction_positive_nm, kFp, 0.10e-3),
          "realistic positive friction mismatch (>0.10 mN·m)");
  Require(Near(res.friction_negative_nm, kFn, 0.10e-3),
          "realistic negative friction mismatch (>0.10 mN·m)");
  Require(res.viscous_nm_s_per_turn >= 1.3e-5 &&
              res.viscous_nm_s_per_turn <= 3.9e-5,
          "realistic viscous damping out of [1.3e-5, 3.9e-5]");
  const double mean_coulomb =
      0.5 * (res.friction_positive_nm + res.friction_negative_nm);
  const double expected_blend =
      std::clamp(2.0 * mean_coulomb / res.suggested_velocity_kp, 0.05, 1.0);
  Require(Near(res.suggested_friction_blend_turns_s, expected_blend, 1e-9),
          "suggested_friction_blend_turns_s mismatch");
  Require(Near(res.toJson()[u"suggested_friction_blend_turns_s"_s].toDouble(),
               expected_blend, 1e-9),
          "toJson missing suggested_friction_blend_turns_s");
}

constexpr double kLoadKt = 0.0362;
constexpr double kLoadTickHz = 170000000.0;
constexpr double kLoadCoggingA = 0.03;

struct LoadModel {
  double inertia = 2.0e-4;
  double viscous = 4.0e-4;
  double friction_positive = 3.0e-3;
  double friction_negative = 2.5e-3;
  double constant_torque = 0.0;
  double balanced_gravity = 0.0;  // 随转角变化、由 torque_ff 抵消的力矩幅值。
};

// 某一时刻的转角（turn）、速度（turn/s）与加速度（turn/s²）。
struct Motion {
  double position;
  double velocity;
  double accel;
};

struct LoadNoise {
  double position_turns = 0.0;
  double velocity_turns_s = 0.0;
  double iq_a = 0.0;
};

std::array<qint16, 256> LoadCoggingTable() {
  std::array<qint16, 256> table{};
  for (size_t i = 0; i < table.size(); ++i) {
    const double angle = 2.0 * std::acos(-1.0) * i / table.size();
    table[i] = static_cast<qint16>(
        std::lround(32767.0 * (0.7 * std::sin(28.0 * angle) +
                               0.3 * std::sin(4.0 * angle + 1.0))));
  }
  return table;
}

// 拆成整圈与 [0, 1) 内的单精度小数；舍入到 1.0 时进位，与固件归一化一致。
void SetPosition(commissioning::MechanicsSample& s, double turns) {
  s.position_whole = static_cast<qint32>(std::floor(turns));
  s.position_turn = static_cast<float>(turns - std::floor(turns));
  if (s.position_turn >= 1.0F) {
    ++s.position_whole;
    s.position_turn = 0.0F;
  }
}

double LoadCoggingCurrent(const std::array<qint16, 256>& table, double turn) {
  const double node = turn * table.size();
  const auto left = static_cast<size_t>(node);
  const double next = table[(left + 1) % table.size()];
  return kLoadCoggingA / 32767.0 *
         (table[left] + (node - left) * (next - table[left]));
}

// 按 500 Hz 采样给定运动并追加到 samples，力矩满足带载模型，iq 含齿槽补偿电流。
// 遥测速度滞后 2 ms，与 400 Hz PLL 相当。各段之间留 0.1 s 间隔。
template <typename MotionAt>
void AppendLoadMotion(QList<commissioning::MechanicsSample>& samples,
                      const LoadModel& model, double seconds,
                      MotionAt motion_at, const LoadNoise& noise = {},
                      unsigned seed = 1) {
  constexpr double kDt = 0.002;
  constexpr double kVelocityLagS = 0.002;
  const double two_pi = 2.0 * std::acos(-1.0);
  const auto table = LoadCoggingTable();
  std::mt19937 rng(seed);
  std::normal_distribution<double> gauss;
  // 起点靠近 32 位计数上限，采样过程会跨越回绕。
  quint32 tick =
      samples.isEmpty()
          ? 0xFFF00000U
          : samples.last().tick + static_cast<quint32>(0.1 * kLoadTickHz);
  for (int i = 0; i * kDt <= seconds; ++i) {
    const Motion m = motion_at(i * kDt);
    const double gravity =
        model.balanced_gravity * std::sin(two_pi * (m.position + 0.125));
    const double torque = model.inertia * two_pi * m.accel +
                          model.viscous * m.velocity +
                          (m.velocity > 0.0 ? model.friction_positive
                                            : -model.friction_negative) +
                          model.constant_torque + gravity;

    commissioning::MechanicsSample s;
    s.torque_ff = gravity;
    SetPosition(s, m.position);
    s.iq = torque / kLoadKt + LoadCoggingCurrent(table, s.position_turn) +
           noise.iq_a * gauss(rng);
    SetPosition(s, m.position + noise.position_turns * gauss(rng));
    s.tick = tick;
    s.state = 3;
    s.position_valid = true;
    s.velocity = motion_at(i * kDt - kVelocityLagS).velocity +
                 noise.velocity_turns_s * gauss(rng);
    samples.append(s);
    tick += static_cast<quint32>(kDt * kLoadTickHz);
  }
}

// 绕零位往复的正弦，转角会跨越编码器零点。
auto SineMotion(double amplitude, double freq_hz) {
  return [=](double t) {
    const double w = 2.0 * std::acos(-1.0) * freq_hz;
    return Motion{amplitude * std::sin(w * t), amplitude * w * std::cos(w * t),
                  -amplitude * w * w * std::sin(w * t)};
  };
}

QList<commissioning::MechanicsSample> MakeLoadSamples(
    const LoadModel& model, const LoadNoise& noise = {}, unsigned seed = 1) {
  QList<commissioning::MechanicsSample> samples;
  AppendLoadMotion(samples, model, 6.0, SineMotion(0.1, 1.0), noise, seed);
  AppendLoadMotion(samples, model, 4.0, SineMotion(0.1, 2.0), noise, seed + 1);
  return samples;
}

commissioning::LoadFitResult FitLoad(
    const QList<commissioning::MechanicsSample>& samples) {
  return commissioning::fitLoadMechanics(samples, kLoadKt, kLoadTickHz,
                                         LoadCoggingTable(), kLoadCoggingA);
}

// 四个参数的最大相对误差。
double LoadFitError(const commissioning::LoadFitResult& fit,
                    const LoadModel& model) {
  return std::max(
      {std::abs(fit.inertia_kg_m2 / model.inertia - 1.0),
       std::abs(fit.viscous_nm_s_per_turn / model.viscous - 1.0),
       std::abs(fit.friction_positive_nm / model.friction_positive - 1.0),
       std::abs(fit.friction_negative_nm / model.friction_negative - 1.0)});
}

void TestLoadFit() {
  const LoadModel model;
  const auto clean = MakeLoadSamples(model);
  const auto exact = FitLoad(clean);
  std::fprintf(stderr, "load fit: err=%.2e rms=%.2e win=%d/%d %s\n",
               LoadFitError(exact, model), exact.torque_rms_nm,
               exact.windows_positive, exact.windows_negative,
               exact.error.toUtf8().constData());
  Require(exact.ok, "exact load fit should succeed");
  Require(LoadFitError(exact, model) < 1e-3,
          "exact load model must be recovered within 1e-3");

  const auto uncompensated = commissioning::fitLoadMechanics(
      clean, kLoadKt, kLoadTickHz, LoadCoggingTable(), 0.0);
  Require(uncompensated.torque_rms_nm > 10.0 * exact.torque_rms_nm,
          "cogging current must be removed from measured iq");

  // 重力大于摩擦且随转角变化，由外部前馈抵消；扣除前馈后各参数不受影响。
  LoadModel balanced = model;
  balanced.balanced_gravity = 0.012;
  auto compensated = MakeLoadSamples(balanced);
  const auto gravity_free = FitLoad(compensated);
  Require(gravity_free.ok && LoadFitError(gravity_free, model) < 1e-3,
          "gravity balanced by torque_ff must not bias the load fit");
  for (auto& s : compensated) s.torque_ff = 0.0;
  Require(!FitLoad(compensated).ok,
          "the same gravity must break the fit when torque_ff is not reported");

  // 限幅、故障、低速、其他状态与位置无效的样本带有错误电流，须全部作废。
  auto dirty = clean;
  for (qsizetype i = 0; i < dirty.size(); ++i) {
    auto& s = dirty[i];
    switch (i % 500) {
      case 60:
        s.voltage_limited = true;
        break;
      case 140:
        s.current_limited = true;
        break;
      case 220:
        s.fault = 1;
        break;
      case 300:
        s.board_fault = 1;
        break;
      case 380:
        s.state = 5;
        break;
      case 460:
        s.position_valid = false;
        break;
      default:
        if (std::abs(s.velocity) >= 0.05) continue;
    }
    s.iq = 2.0;
  }
  const auto cleaned = FitLoad(dirty);
  Require(cleaned.ok && LoadFitError(cleaned, model) < 1e-3,
          "invalid samples must not enter any window");
  Require(cleaned.windows_positive < exact.windows_positive &&
              cleaned.windows_negative < exact.windows_negative,
          "windows containing invalid samples must be dropped");

  // 换向附近的样本丢失后，前后样本间隔仍小于断段门限，窗口不得跨越换向。
  auto reversed = clean;
  reversed.removeIf([](const commissioning::MechanicsSample& s) {
    return std::abs(s.velocity) < 0.05;
  });
  const auto split = FitLoad(reversed);
  Require(split.ok && LoadFitError(split, model) < 1e-3,
          "windows must not span a direction reversal");

  // 1 LSB 位置噪声、0.05 turn/s 速度噪声与 10 mA 电流噪声。
  const auto noisy = FitLoad(MakeLoadSamples(model, {6.1e-5, 0.05, 0.010}, 7));
  std::fprintf(stderr, "noisy load fit: J=%.4e B=%.4e f+=%.4e f-=%.4e\n",
               noisy.inertia_kg_m2, noisy.viscous_nm_s_per_turn,
               noisy.friction_positive_nm, noisy.friction_negative_nm);
  Require(noisy.ok, "noisy load fit should succeed");
  Require(Near(noisy.inertia_kg_m2, model.inertia, 0.05 * model.inertia),
          "noisy inertia must stay within 5%");
  Require(Near(noisy.friction_positive_nm, model.friction_positive,
               0.05 * model.friction_positive) &&
              Near(noisy.friction_negative_nm, model.friction_negative,
                   0.05 * model.friction_negative),
          "noisy friction must stay within 5%");
  // 黏滞力矩在峰值速度时只占总力矩约一成，相对误差更大。
  Require(
      Near(noisy.viscous_nm_s_per_turn, model.viscous, 0.30 * model.viscous),
      "noisy viscous term must stay within 30%");
}

void TestLoadFitRejections() {
  const auto rejects = [](const commissioning::LoadFitResult& fit,
                          const QString& reason, const char* message) {
    if (fit.ok || !fit.error.contains(reason)) {
      std::fprintf(stderr, "ok=%d error=%s\n", fit.ok,
                   fit.error.toUtf8().constData());
    }
    Require(!fit.ok && fit.error.contains(reason), message);
  };
  const LoadModel model;

  // 一个完整周期内每向只有一段；1.7 Hz 时恰有 8 个窗口，1.8 Hz 时只有 7 个。
  const auto one_cycle = [&](double freq_hz) {
    QList<commissioning::MechanicsSample> samples;
    AppendLoadMotion(samples, model, 1.0 / freq_hz, [=](double t) {
      return SineMotion(0.1, freq_hz)(t - 0.25 / freq_hz);
    });
    return FitLoad(samples);
  };
  const auto enough = one_cycle(1.7);
  std::fprintf(stderr, "one cycle: %d/%d %s\n", enough.windows_positive,
               enough.windows_negative, enough.error.toUtf8().constData());
  Require(
      enough.ok && enough.windows_positive == 8 && enough.windows_negative == 8,
      "8 windows per direction must be accepted");
  const auto few = one_cycle(1.8);
  Require(few.windows_positive == 7 && few.windows_negative == 7,
          "1.8 Hz cycle should yield 7 windows per direction");
  rejects(few, u"有效窗口不足"_s, "7 windows per direction must be rejected");

  QList<commissioning::MechanicsSample> steady;
  for (const double speed : {0.5, -0.5, 1.0, -1.0}) {
    AppendLoadMotion(steady, model, 1.0,
                     [=](double t) { return Motion{speed * t, speed, 0.0}; });
  }
  rejects(FitLoad(steady), u"加速度变化跨度不足"_s,
          "constant speed must be rejected");

  // 速度按指数增长时加速度与速度成正比，J 与 B 无法区分。
  QList<commissioning::MechanicsSample> collinear;
  for (const double sign : {1.0, -1.0}) {
    AppendLoadMotion(collinear, model, 0.8, [=](double t) {
      const double v = sign * 0.2 * std::exp(3.0 * t);
      return Motion{v / 3.0, v, 3.0 * v};
    });
  }
  rejects(FitLoad(collinear), u"激励不足以区分"_s,
          "collinear excitation must be rejected");

  auto inverted = MakeLoadSamples(model);
  for (auto& s : inverted) s.iq = -s.iq;
  rejects(FitLoad(inverted), u"惯量不为正"_s,
          "negative inertia must be rejected");

  LoadModel gravity;
  gravity.constant_torque = 4.0e-3;
  rejects(FitLoad(MakeLoadSamples(gravity)), u"拟合摩擦为负"_s,
          "negative friction must be rejected");

  LoadModel negative_viscous;
  negative_viscous.viscous = -1.0e-3;
  rejects(FitLoad(MakeLoadSamples(negative_viscous)), u"黏滞阻尼显著为负"_s,
          "significantly negative viscous term must be rejected");

  // 误差量级的负阻尼按 0 处理，不影响其余参数。
  LoadModel nearly_zero;
  nearly_zero.viscous = -1.0e-5;
  const auto clamped = FitLoad(MakeLoadSamples(nearly_zero));
  Require(clamped.ok && clamped.viscous_nm_s_per_turn == 0.0,
          "slightly negative viscous term must be clamped to zero");
  Require(Near(clamped.inertia_kg_m2, nearly_zero.inertia,
               0.01 * nearly_zero.inertia),
          "clamping viscous term must keep inertia");
}

void TestOnlineIsolationAndRestore() {
  std::atomic_bool cancel{false};
  const QJsonObject params{
      {u"phase_resistance_ohm"_s, 3.17},
      {u"bus_voltage_v"_s, 12.4},
      {u"current_limit_a"_s, 2.0},
      {u"deadtime_ns"_s, 200.0},
      {u"pwm_hz"_s, 20000.0},
      {u"min_duty"_s, 0.15},
      {u"deadtime_comp_v"_s, 0.030},
      {u"cogging_enabled"_s, 1},
  };

  // 死区成功路径（500 Hz 推流与 status 轮询回退各测一次）：
  // 先置零，存在 +25 mA 电流零偏仍能通过 12 档端点加权双向扫频准确拟合，
  // 且不受 0.6 V 扫转电压限制。
  for (const bool fail_stream : {false, true}) {
    MockConsole mock;
    mock.fail_on_stream = fail_stream;
    mock.injected_i_offset_a = 0.025;
    QJsonObject dt_params = params;
    dt_params.insert(u"calibration_voltage_v"_s, 0.6);
    dt_params.insert(u"calibration_current_a"_s, 0.5);
    const auto res =
        commissioning::runDeadtimeIdentification(mock, dt_params, cancel, true);
    Require(res.ok, "online deadtime run should succeed");
    Require(res.points == 12,
            "butterfly bipolar deadtime sweep should keep all 12 points");
    Require(mock.commands.contains(u"stream on 500"_s),
            "deadtime sweep must request 500 Hz streaming");
    bool has_neg_cmd = false;
    for (const auto& cmd : mock.commands) {
      if (cmd.startsWith(u"open_loop -"_s)) {
        has_neg_cmd = true;
        break;
      }
    }
    Require(has_neg_cmd, "bipolar deadtime sweep must send negative open_loop");
    Require(mock.commands.contains(u"set deadtime_comp_v 0"_s),
            "must zero deadtime before sweep");
    Require(Near(mock.deadtime_comp_v, 0.025, 0.002),
            "must write fitted deadtime");
    Require(Near(res.current_offset_a, 0.025, 0.002),
            "must estimate injected current offset");
  }

  // 死区失败路径：必须恢复原 deadtime_comp_v。
  {
    MockConsole mock;
    mock.fail_on_stream = true;
    mock.return_bad_deadtime_data = true;
    const auto res =
        commissioning::runDeadtimeIdentification(mock, params, cancel, true);
    Require(!res.ok, "bad deadtime data must fail");
    Require(Near(mock.deadtime_comp_v, 0.030, 1e-6),
            "must restore original deadtime on failure");
  }

  // 电磁/机械在线辨识：临时关闭齿槽补偿，完成后恢复原齿槽开关并写入
  // Kt/J/velocity_kp。
  {
    MockConsole mock;
    const auto res = commissioning::runElectromechanicalIdentification(
        mock, params, 170000000.0, true, cancel, true);
    Require(res.ok, "online electromechanical identify should succeed");
    Require(mock.commands.contains(u"set cogging_enabled 0"_s),
            "must disable cogging during identification");
    Require(Near(mock.cogging_enabled, 1.0, 1e-6),
            "must restore original cogging_enabled");
    Require(Near(mock.kt_written, 0.0362, 0.002), "must write Kt");
    Require(Near(mock.inertia_written, 1.85e-5, 3e-6), "must write inertia");
    Require(mock.vkp_written > 0.0, "must write velocity_kp when requested");
  }
}

}  // namespace

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  TestDeadtimeFit();
  TestRecommendedVelocityBandwidth();
  TestElectromechanicalFit();
  TestElectromechanicalFitRealistic();
  TestLoadFit();
  TestLoadFitRejections();
  TestOnlineIsolationAndRestore();
  std::printf("parameter_identification_test PASS\n");
  return 0;
}
