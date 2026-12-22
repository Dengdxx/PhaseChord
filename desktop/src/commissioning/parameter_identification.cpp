/** @file parameter_identification.cpp
 *  @brief 实现锁轴死区电压、电流环电磁/机械参数与带载机械参数的辨识。
 */

#include "parameter_identification.hpp"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QThread>
#include <algorithm>
#include <array>
#include <cmath>
#include <exception>

#include "cli/cli.hpp"
#include "communication/stream_wire.h"
#include "motor/calibration.hpp"

using namespace Qt::StringLiterals;

namespace commissioning {
namespace {

constexpr double kTwoPi = 6.2831853071795864769;
constexpr double kSqrt3 = 1.7320508075688772935;
constexpr double kSqrt3Over2 = 0.8660254037844386468;

struct Window {
  double seconds = 0.0;
  double accel = 0.0;
  double torque = 0.0;
  double mean_vel = 0.0;
};

// 正、反向各自的积分窗口，下标 0 为正向。
using DirectionWindows = std::array<QList<Window>, 2>;

// 模型 τ = J·α + B·ω ± c± 的时长加权最小二乘解。
struct MechanicsSolution {
  double inertia = 0.0;
  double viscous = 0.0;
  std::array<double, 2> friction{};
  double accel_spread = 0.0;  // 分方向去均值后的加速度 RMS，rad/s²。
  // 法方程行列式与 Σα²·Σω² 之比，[0, 1]。越接近 0，J、B 与摩擦越难区分。
  double conditioning = 0.0;
  double torque_rms = 0.0;  // 力矩残差 RMS，N·m。
};

void CheckCanceled(const std::atomic_bool& cancel) {
  if (cancel.load()) {
    bench::fail(u"辨识任务已取消。"_s);
  }
}

bench::Row CallChecked(bench::Console& port, const QString& cmd,
                       int timeout_ms = 500) {
  const auto reply = port.exchange(cmd, timeout_ms);
  if (!reply.value(u"ok"_s).toBool()) {
    bench::fail(u"命令 %1 被拒绝（%2）。"_s.arg(
        cmd, reply.value(u"error"_s).toString(u"应答无效"_s)));
  }
  return reply;
}

bool FlagTrue(const bench::Row& row, const QString& key) {
  const auto v = row.value(key);
  return v.isBool() ? v.toBool() : (v.isDouble() && v.toDouble() != 0.0);
}

bool ReportsStopped(const bench::Row& status) {
  const auto state = status.value(u"state"_s).toString();
  return status.value(u"ok"_s).toBool() &&
         (state == u"idle"_s || state == u"fault"_s) &&
         !FlagTrue(status, u"pwm"_s) && !FlagTrue(status, u"armed"_s) &&
         !FlagTrue(status, u"zero_active"_s);
}

void WaitUntilStopped(bench::Console& port) {
  try {
    port.exchange(u"stop"_s, 500);
  } catch (const std::exception&) {
    // 尽力停机，后续状态检查决定是否继续报错。
  }
  QElapsedTimer timer;
  timer.start();
  while (timer.elapsed() < 1200) {
    try {
      const auto st = port.exchange(u"status"_s, 500);
      if (ReportsStopped(st)) return;
    } catch (const std::exception&) {
      break;
    }
    QThread::msleep(20);
  }
}

void TryRestoreParam(bench::Console& port, const QString& key, double val) {
  try {
    port.exchange(u"set %1 %2"_s.arg(key, bench::decimal(val)), 500);
  } catch (const std::exception&) {
    // 尽力恢复临时隔离参数，避免掩盖原始失败原因。
  }
}

double ReadParamOrDefault(bench::Console& port, const QJsonObject& params,
                          const QString& key, double fallback) {
  if (params.contains(key) && params.value(key).isDouble() &&
      std::isfinite(params.value(key).toDouble())) {
    return params.value(key).toDouble();
  }
  const auto reply = port.exchange(u"get "_s + key, 500);
  if (reply.value(u"ok"_s).toBool() && reply.value(u"value"_s).isDouble()) {
    return reply.value(u"value"_s).toDouble();
  }
  return fallback;
}

double UnwrapTurn(const bench::Row& st) {
  return st.value(u"position_whole"_s).toDouble() +
         st.value(u"position_turn"_s).toDouble();
}

// 对正反向分别去均值计算共享斜率 Ke = d(vq - R*iq) / dn，以消去常值死区偏置。
bool FitKtSlope(const QList<MechanicsSample>& samples, double r_ohm,
                bool low_iq_only, double* out_kt, double* out_r2,
                double* out_rms, int* out_count) {
  struct Point {
    double n = 0.0;
    double e = 0.0;
  };
  std::array<QList<Point>, 2> groups;
  for (const auto& s : samples) {
    if (s.state != 2 || s.fault != 0 || s.board_fault != 0 ||
        s.voltage_limited || s.current_limited || !s.position_valid) {
      continue;
    }
    if (!std::isfinite(s.velocity) || !std::isfinite(s.iq) ||
        !std::isfinite(s.vq)) {
      continue;
    }
    if (std::abs(s.velocity) < 0.8) continue;
    if (low_iq_only && std::abs(s.iq) > 0.18) continue;
    const double e = s.vq - r_ohm * s.iq;
    groups[s.velocity > 0.0 ? 0 : 1].append({s.velocity, e});
  }

  for (const auto& g : groups) {
    if (g.size() < 10) return false;
    double n_min = g.first().n;
    double n_max = g.first().n;
    for (const auto& pt : g) {
      n_min = std::min(n_min, pt.n);
      n_max = std::max(n_max, pt.n);
    }
    if (n_max - n_min < 1.0) return false;
  }

  std::array<double, 2> mean_n{};
  std::array<double, 2> mean_e{};
  int total = 0;
  for (size_t i = 0; i < 2; ++i) {
    for (const auto& pt : groups[i]) {
      mean_n[i] += pt.n;
      mean_e[i] += pt.e;
    }
    mean_n[i] /= groups[i].size();
    mean_e[i] /= groups[i].size();
    total += groups[i].size();
  }

  double sxx = 0.0;
  double sxy = 0.0;
  double syy = 0.0;
  for (size_t i = 0; i < 2; ++i) {
    for (const auto& pt : groups[i]) {
      const double dx = pt.n - mean_n[i];
      const double dy = pt.e - mean_e[i];
      sxx += dx * dx;
      sxy += dx * dy;
      syy += dy * dy;
    }
  }
  if (!(sxx > 1e-9) || !(syy > 1e-9)) return false;
  const double ke_turns = sxy / sxx;
  if (!(ke_turns > 0.0) || !std::isfinite(ke_turns)) return false;

  double sse = 0.0;
  for (size_t i = 0; i < 2; ++i) {
    for (const auto& pt : groups[i]) {
      const double r = (pt.e - mean_e[i]) - ke_turns * (pt.n - mean_n[i]);
      sse += r * r;
    }
  }
  const double r2 = 1.0 - sse / syy;
  const double kt = (3.0 / (2.0 * kTwoPi)) * ke_turns;
  if (!(kt > 0.0) || !std::isfinite(kt) || !std::isfinite(r2)) return false;

  *out_kt = kt;
  *out_r2 = r2;
  *out_rms = std::sqrt(sse / total);
  *out_count = total;
  return true;
}

// 取指定状态下无故障、未限幅且速度不低于 min_speed（turn/s）的样本，在剔除
// 样本、换向、tick 异常或间隔超过 15 ms 处断开；返回的每段至少含 2 个样本。
QList<QList<MechanicsSample>> SplitSegments(
    const QList<MechanicsSample>& samples, int state, double min_speed,
    double tick_hz) {
  constexpr double kMaxDtS = 0.015;
  QList<QList<MechanicsSample>> segments;
  bool has_prev = false;
  MechanicsSample prev{};
  auto close_segment = [&] {
    if (!segments.isEmpty() && segments.last().size() < 2) {
      segments.removeLast();
    }
  };

  for (const auto& s : samples) {
    if (s.state != state || s.fault != 0 || s.board_fault != 0 ||
        s.voltage_limited || s.current_limited || !s.position_valid ||
        !std::isfinite(s.velocity) || !std::isfinite(s.iq) ||
        std::abs(s.velocity) < min_speed) {
      has_prev = false;
      continue;
    }
    const quint32 ticks = has_prev ? (s.tick - prev.tick) : 0;
    const double dt = ticks / tick_hz;
    if (!has_prev || ticks == 0 || ticks >= 0x80000000U || dt > kMaxDtS ||
        (s.velocity > 0.0) != (prev.velocity > 0.0)) {
      close_segment();
      segments.append(QList<MechanicsSample>{s});
    } else {
      segments.last().append(s);
    }
    prev = s;
    has_prev = true;
  }
  close_segment();
  return segments;
}

// 分方向去均值后做时长加权最小二乘，一次分离 J、粘性阻尼 B 与正反向库仑摩擦。
// 两个方向都须有窗口。with_viscous 为 false 时固定 B = 0；为 true 但加速度与
// 速度共线、无法分离 J 与 B 时，J、B 保持为 0。
MechanicsSolution SolveMechanics(const DirectionWindows& dirs,
                                 bool with_viscous) {
  std::array<Window, 2> means;
  double total_sec = 0.0;
  double saa = 0.0;
  double sab = 0.0;
  double sbb = 0.0;
  double sat = 0.0;
  double sbt = 0.0;
  double raw_aa = 0.0;
  double raw_bb = 0.0;
  for (size_t i = 0; i < 2; ++i) {
    auto& m = means[i];
    for (const auto& w : dirs[i]) {
      m.seconds += w.seconds;
      m.accel += w.seconds * w.accel;
      m.torque += w.seconds * w.torque;
      m.mean_vel += w.seconds * w.mean_vel;
    }
    m.accel /= m.seconds;
    m.torque /= m.seconds;
    m.mean_vel /= m.seconds;
    total_sec += m.seconds;
    for (const auto& w : dirs[i]) {
      const double da = w.accel - m.accel;
      const double dv = w.mean_vel - m.mean_vel;
      const double dt = w.torque - m.torque;
      saa += w.seconds * da * da;
      sab += w.seconds * da * dv;
      sbb += w.seconds * dv * dv;
      sat += w.seconds * da * dt;
      sbt += w.seconds * dv * dt;
      raw_aa += w.seconds * w.accel * w.accel;
      raw_bb += w.seconds * w.mean_vel * w.mean_vel;
    }
  }

  MechanicsSolution out;
  out.accel_spread = std::sqrt(saa / total_sec);
  const double det = saa * sbb - sab * sab;
  out.conditioning = det / (raw_aa * raw_bb);
  if (!with_viscous) {
    out.inertia = sat / saa;
  } else if (sbb > 1e-6 && det > 1e-12 * saa * sbb) {
    out.inertia = (sbb * sat - sab * sbt) / det;
    out.viscous = (saa * sbt - sab * sat) / det;
  }

  double sse_t = 0.0;
  for (size_t i = 0; i < 2; ++i) {
    const auto& m = means[i];
    const double intercept =
        m.torque - out.inertia * m.accel - out.viscous * m.mean_vel;
    out.friction[i] = i == 0 ? intercept : -intercept;
    for (const auto& w : dirs[i]) {
      const double res = w.torque - out.inertia * w.accel -
                         out.viscous * w.mean_vel - intercept;
      sse_t += w.seconds * res * res;
    }
  }
  out.torque_rms = std::sqrt(sse_t / total_sec);
  return out;
}

}  // namespace

QJsonObject DeadtimeFitResult::toJson() const {
  return {{u"ok"_s, ok},
          {u"deadtime_comp_v"_s, deadtime_comp_v},
          {u"theoretical_max_v"_s, theoretical_max_v},
          {u"r_eff_ohm"_s, r_eff_ohm},
          {u"current_offset_a"_s, current_offset_a},
          {u"r2"_s, r2},
          {u"rms_v"_s, rms_v},
          {u"points"_s, points},
          {u"error"_s, error}};
}

QJsonObject IdentifyResult::toJson() const {
  return {
      {u"ok"_s, ok},
      {u"kt_nm_per_a"_s, kt_nm_per_a},
      {u"kt_r2"_s, kt_r2},
      {u"kt_rms_v"_s, kt_rms_v},
      {u"kt_samples"_s, kt_samples},
      {u"friction_positive_nm"_s, friction_positive_nm},
      {u"friction_negative_nm"_s, friction_negative_nm},
      {u"viscous_nm_s_per_turn"_s, viscous_nm_s_per_turn},
      {u"inertia_kg_m2"_s, inertia_kg_m2},
      {u"accel_spread_rad_s2"_s, accel_spread_rad_s2},
      {u"torque_rms_nm"_s, torque_rms_nm},
      {u"mech_windows"_s, mech_windows},
      {u"target_velocity_bw_hz"_s, target_velocity_bw_hz},
      {u"suggested_velocity_kp"_s, suggested_velocity_kp},
      {u"suggested_velocity_ki"_s, suggested_velocity_ki},
      {u"suggested_torque_limit_nm"_s, suggested_torque_limit_nm},
      {u"suggested_velocity_limit_turns_s"_s, suggested_velocity_limit_turns_s},
      {u"suggested_friction_blend_turns_s"_s, suggested_friction_blend_turns_s},
      {u"error"_s, error}};
}

QJsonObject LoadFitResult::toJson() const {
  return {{u"ok"_s, ok},
          {u"inertia_kg_m2"_s, inertia_kg_m2},
          {u"viscous_nm_s_per_turn"_s, viscous_nm_s_per_turn},
          {u"friction_positive_nm"_s, friction_positive_nm},
          {u"friction_negative_nm"_s, friction_negative_nm},
          {u"torque_rms_nm"_s, torque_rms_nm},
          {u"windows_positive"_s, windows_positive},
          {u"windows_negative"_s, windows_negative},
          {u"error"_s, error}};
}

MechanicsSample toMechanicsSample(const StreamSample& s) {
  MechanicsSample m;
  m.tick = s.tick;
  m.state = s.state;
  m.fault = s.fault;
  m.board_fault = s.board_fault;
  m.voltage_limited = (s.flags & STREAM_FLAG_VOLTAGE_LIMITED) != 0;
  m.current_limited = (s.flags & STREAM_FLAG_CURRENT_LIMITED) != 0;
  m.position_valid = (s.flags & STREAM_FLAG_POSITION_VALID) != 0;
  m.position_whole = s.position_whole;
  m.position_turn = s.position_turn;
  m.velocity = s.velocity;
  m.iq = s.iq;
  m.vq = s.vq;
  m.torque_ff = s.torque_ff;
  return m;
}

DeadtimeFitResult fitDeadtimeFromPlateaus(
    const QList<QPair<double, double>>& v_i_points, double expected_r_ohm,
    double theoretical_max_v) {
  DeadtimeFitResult out;
  out.theoretical_max_v = theoretical_max_v > 0.0 ? theoretical_max_v : 0.0;

  QList<QPair<double, double>> raw_pos;
  QList<QPair<double, double>> raw_neg;
  for (const auto& pt : v_i_points) {
    if (!std::isfinite(pt.first) || !std::isfinite(pt.second)) continue;
    if (pt.first > 0.0) {
      raw_pos.append(pt);
    } else if (pt.first < 0.0) {
      raw_neg.append(pt);
    }
  }

  double r_eff = 0.0;
  double v_jump = 0.0;
  double r2 = 0.0;
  double rms_v = 0.0;
  double current_offset_a = 0.0;

  if (!raw_neg.isEmpty()) {
    if (raw_pos.size() < 3 || raw_neg.size() < 3) {
      out.error = u"正反向有效死区平台点不足（各方向需 ≥ 3 点）。"_s;
      return out;
    }

    auto mean_current = [](const QList<QPair<double, double>>& pts) {
      double sum = 0.0;
      for (const auto& pt : pts) sum += pt.second;
      return sum / pts.size();
    };
    const double i_off_rough =
        0.5 * (mean_current(raw_pos) + mean_current(raw_neg));

    QList<QPair<double, double>> pos;
    QList<QPair<double, double>> neg;
    for (const auto& pt : raw_pos) {
      if (pt.second - i_off_rough >= 0.04) pos.append(pt);
    }
    for (const auto& pt : raw_neg) {
      if (pt.second - i_off_rough <= -0.04) neg.append(pt);
    }
    out.points = pos.size() + neg.size();
    if (pos.size() < 3 || neg.size() < 3) {
      out.error = u"正反向有效死区平台点不足（各方向需 ≥ 3 点）。"_s;
      return out;
    }

    auto branch_stats = [](const QList<QPair<double, double>>& pts) {
      struct Stats {
        double i_min = 0.0;
        double i_max = 0.0;
        double mean_v = 0.0;
        double mean_i = 0.0;
        double svv = 0.0;
        double svi = 0.0;
        double sii = 0.0;
      } st;
      st.i_min = st.i_max = pts.first().second;
      for (const auto& pt : pts) {
        st.i_min = std::min(st.i_min, pt.second);
        st.i_max = std::max(st.i_max, pt.second);
        st.mean_v += pt.first;
        st.mean_i += pt.second;
      }
      st.mean_v /= pts.size();
      st.mean_i /= pts.size();
      for (const auto& pt : pts) {
        const double dv = pt.first - st.mean_v;
        const double di = pt.second - st.mean_i;
        st.svv += dv * dv;
        st.svi += dv * di;
        st.sii += di * di;
      }
      return st;
    };

    const auto sp = branch_stats(pos);
    const auto sn = branch_stats(neg);
    if (sp.i_max - sp.i_min < 0.06 || sn.i_max - sn.i_min < 0.06) {
      out.error = u"死区扫描电流跨度不足（正反向各自需 ≥ 0.06 A）。"_s;
      return out;
    }
    if (!(sp.svv > 1e-9) || !(sn.svv > 1e-9) || !((sp.sii + sn.sii) > 1e-9)) {
      out.error = u"死区电压与电流数据缺乏变化。"_s;
      return out;
    }

    // 以无噪声指令电压 V 为自变量做 I-on-V 共斜率回归，消除稀释偏差。
    const double g_pos = sp.svi / sp.svv;
    const double g_neg = sn.svi / sn.svv;
    const double g = (sp.svi + sn.svi) / (sp.svv + sn.svv);
    if (!(g > 1e-6) || !(g_pos > 1e-6) || !(g_neg > 1e-6)) {
      out.error = u"死区电压与电流响应方向或幅值异常。"_s;
      return out;
    }

    r_eff = 1.0 / g;
    const double r_pos = 1.0 / g_pos;
    const double r_neg = 1.0 / g_neg;
    if (std::abs(r_pos - r_neg) > 0.15 * r_eff) {
      out.error =
          u"正反向拟合电阻差异过大（+%1 Ω / -%2 Ω），请检查锁轴刚性与夹具间隙。"_s
              .arg(r_pos, 0, 'f', 3)
              .arg(r_neg, 0, 'f', 3);
      return out;
    }

    const double b_pos = sp.mean_i - g * sp.mean_v;
    const double b_neg = sn.mean_i - g * sn.mean_v;
    v_jump = 0.5 * (b_neg - b_pos) / g;
    current_offset_a = 0.5 * (b_pos + b_neg);

    double sse_i = 0.0;
    for (const auto& pt : pos) {
      const double err = pt.second - (g * pt.first + b_pos);
      sse_i += err * err;
    }
    for (const auto& pt : neg) {
      const double err = pt.second - (g * pt.first + b_neg);
      sse_i += err * err;
    }
    r2 = 1.0 - sse_i / (sp.sii + sn.sii);
    rms_v = r_eff * std::sqrt(sse_i / out.points);
  } else {
    QList<QPair<double, double>> usable;
    for (const auto& pt : raw_pos) {
      if (pt.second < 0.04) continue;
      usable.append(pt);
    }
    out.points = usable.size();
    if (usable.size() < 3) {
      out.error = u"有效死区平台点不足（需 ≥ 3 点且 Iβ ≥ 0.04 A）。"_s;
      return out;
    }

    double i_min = usable.first().second;
    double i_max = usable.first().second;
    double mean_i = 0.0;
    double mean_v = 0.0;
    for (const auto& pt : usable) {
      i_min = std::min(i_min, pt.second);
      i_max = std::max(i_max, pt.second);
      mean_v += pt.first;
      mean_i += pt.second;
    }
    if (i_max - i_min < 0.08) {
      out.error = u"死区扫描电流跨度不足（需 ≥ 0.08 A）。"_s;
      return out;
    }
    mean_v /= usable.size();
    mean_i /= usable.size();

    double svv = 0.0;
    double svi = 0.0;
    double sii = 0.0;
    for (const auto& pt : usable) {
      const double dv = pt.first - mean_v;
      const double di = pt.second - mean_i;
      svv += dv * dv;
      svi += dv * di;
      sii += di * di;
    }
    if (!(svv > 1e-9) || !(sii > 1e-9)) {
      out.error = u"死区电压与电流数据缺乏变化。"_s;
      return out;
    }

    const double g = svi / svv;
    if (!(g > 1e-6)) {
      out.error = u"死区电压与电流响应方向或幅值异常。"_s;
      return out;
    }
    r_eff = 1.0 / g;
    const double b = mean_i - g * mean_v;
    v_jump = -b / g;
    double sse_i = 0.0;
    for (const auto& pt : usable) {
      const double err = pt.second - (g * pt.first + b);
      sse_i += err * err;
    }
    r2 = 1.0 - sse_i / sii;
    rms_v = r_eff * std::sqrt(sse_i / usable.size());
  }

  out.r_eff_ohm = r_eff;
  out.current_offset_a = current_offset_a;
  out.r2 = r2;
  out.rms_v = rms_v;

  if (!std::isfinite(r_eff) || !std::isfinite(v_jump) || !std::isfinite(r2) ||
      !std::isfinite(current_offset_a)) {
    out.error = u"死区拟合出现非有限值。"_s;
    return out;
  }
  if (r2 < 0.98) {
    out.error = u"死区拟合线性度不足（R² = %1 < 0.98）。"_s.arg(r2, 0, 'f', 4);
    return out;
  }
  if (expected_r_ohm > 0.0 &&
      (r_eff < 0.65 * expected_r_ohm || r_eff > 1.45 * expected_r_ohm)) {
    out.error = u"拟合电阻 %1 Ω 偏离已标定值 %2 Ω 过大，请检查锁轴与温漂。"_s
                    .arg(r_eff, 0, 'f', 3)
                    .arg(expected_r_ohm, 0, 'f', 3);
    return out;
  }

  // 幅值不变 Clarke 下 β 轴死区压降近似 (2/√3) * Vdt_phase，故换算回每相值。
  double comp_v = kSqrt3Over2 * v_jump;
  if (!(comp_v > 0.002)) {
    out.error =
        u"拟合死区电压无效（%1 mV ≤ 2 mV），可能存在锁轴松动或采样异常，已保留原值。"_s
            .arg(comp_v * 1000.0, 0, 'f', 2);
    return out;
  }
  if (out.theoretical_max_v > 0.0 && comp_v > out.theoretical_max_v) {
    comp_v = out.theoretical_max_v;
  }
  out.deadtime_comp_v = comp_v;
  out.ok = true;
  return out;
}

double recommendedVelocityBandwidthHz(double current_bandwidth_hz,
                                      double pll_filter_hz) {
  bool has_limit = false;
  double bw = 35.0;
  if (current_bandwidth_hz > 0.0 && std::isfinite(current_bandwidth_hz)) {
    bw = std::min(bw, current_bandwidth_hz / 7.0);
    has_limit = true;
  }
  if (pll_filter_hz > 0.0 && std::isfinite(pll_filter_hz)) {
    bw = std::min(bw, pll_filter_hz / 10.0);
    has_limit = true;
  }
  if (!has_limit) return 25.0;
  bw = std::clamp(bw, 10.0, 35.0);
  return std::round(bw * 2.0) / 2.0;
}

IdentifyResult fitElectromechanical(const QList<MechanicsSample>& samples,
                                    double phase_resistance_ohm, double tick_hz,
                                    double current_limit_a,
                                    double target_velocity_bw_hz) {
  IdentifyResult out;
  if (!(tick_hz > 0.0) || !std::isfinite(tick_hz)) {
    out.error = u"板卡计数时钟 tick_hz 无效。"_s;
    return out;
  }
  if (!(phase_resistance_ohm >= 0.0) || !std::isfinite(phase_resistance_ohm)) {
    out.error = u"相电阻无效。"_s;
    return out;
  }

  double kt = 0.0;
  double kt_r2 = 0.0;
  double kt_rms = 0.0;
  int kt_count = 0;
  bool kt_ok = FitKtSlope(samples, phase_resistance_ohm, true, &kt, &kt_r2,
                          &kt_rms, &kt_count);
  if (!kt_ok) {
    kt_ok = FitKtSlope(samples, phase_resistance_ohm, false, &kt, &kt_r2,
                       &kt_rms, &kt_count);
  }
  if (!kt_ok) {
    out.error =
        u"Kt 拟合样本不足或转速跨度不够（需正反向各 ≥ 10 点且跨度 ≥ 1 rev/s）。"_s;
    return out;
  }
  out.kt_nm_per_a = kt;
  out.kt_r2 = kt_r2;
  out.kt_rms_v = kt_rms;
  out.kt_samples = kt_count;
  if (kt_r2 < 0.90) {
    out.error =
        u"Kt 拟合优度不足（R² = %1 < 0.90），请确认空载无外力干扰。"_s.arg(
            kt_r2, 0, 'f', 4);
    return out;
  }

  // 使用 60 ms 重叠积分窗（步长 5 样本，500 Hz 下约 10 ms）：
  // 配合较柔和的拉速脉冲，让加速段与滑行段覆盖同一速度区间，
  // 同时用长窗压低端点速度噪声对加速度与粘性阻尼估计的放大。
  constexpr double kSpanS = 0.060;
  constexpr double kMinSpeed = 0.5;
  constexpr qsizetype kStride = 5;
  struct CumPoint {
    double t = 0.0;
    double vel = 0.0;
    double q = 0.0;
    double w = 0.0;
  };
  DirectionWindows dirs;
  for (const auto& seg : SplitSegments(samples, 2, kMinSpeed, tick_hz)) {
    QList<CumPoint> pts{{0.0, seg[0].velocity, 0.0, 0.0}};
    for (qsizetype i = 1; i < seg.size(); ++i) {
      const auto& prev = seg[i - 1];
      const auto& s = seg[i];
      const double dt = (s.tick - prev.tick) / tick_hz;
      const auto& back = pts.constLast();
      pts.append({back.t + dt, s.velocity, back.q + dt * 0.5 * (prev.iq + s.iq),
                  back.w + dt * 0.5 * (prev.velocity + s.velocity)});
    }
    qsizetype k = 1;
    for (qsizetype i = 0; i < pts.size(); i += kStride) {
      if (k <= i) k = i + 1;
      while (k < pts.size() && (pts[k].t - pts[i].t) < kSpanS) {
        ++k;
      }
      if (k >= pts.size()) break;
      const double sec = pts[k].t - pts[i].t;
      dirs[seg[0].velocity > 0.0 ? 0 : 1].append(
          {sec, kTwoPi * (pts[k].vel - pts[i].vel) / sec,
           kt * (pts[k].q - pts[i].q) / sec, (pts[k].w - pts[i].w) / sec});
    }
  }

  if (dirs[0].size() < 2 || dirs[1].size() < 2) {
    out.error = u"机械参数拟合窗口不足（需正反向各 ≥ 2 个 60 ms 窗口）。"_s;
    return out;
  }
  out.mech_windows = static_cast<int>(dirs[0].size() + dirs[1].size());
  auto fit = SolveMechanics(dirs, true);
  const double spread = fit.accel_spread;
  out.accel_spread_rad_s2 = spread;
  if (!(spread >= 1.0) || !std::isfinite(spread)) {
    out.error =
        u"加速度变化跨度不足（%1 rad/s² < 1.0）。"_s.arg(spread, 0, 'f', 2);
    return out;
  }
  if (!(fit.inertia > 0.0) || !(fit.viscous >= 0.0)) {
    fit = SolveMechanics(dirs, false);
  }
  const double inertia = fit.inertia;
  const auto& friction = fit.friction;
  out.inertia_kg_m2 = inertia;
  out.friction_positive_nm = friction[0];
  out.friction_negative_nm = friction[1];
  out.torque_rms_nm = fit.torque_rms;
  out.viscous_nm_s_per_turn = fit.viscous;

  if (!std::isfinite(inertia) || !(inertia > 0.0) ||
      !std::isfinite(friction[0]) || !std::isfinite(friction[1]) ||
      friction[0] < 0.0 || friction[1] < 0.0) {
    out.error =
        u"辨识结果符号不符合空载物理约束（J=%1, f+=%2, f-=%3），请检查空载与换相。"_s
            .arg(inertia, 0, 'g', 4)
            .arg(friction[0], 0, 'g', 4)
            .arg(friction[1], 0, 'g', 4);
    return out;
  }

  // 基于实测 J 与目标速度环带宽推导速度环初值（单位对应固件 N·m/(turn/s)），
  // 积分转角取目标带宽的 1/5（fv / 5）。
  const double bw =
      (target_velocity_bw_hz > 0.0 && std::isfinite(target_velocity_bw_hz))
          ? std::clamp(target_velocity_bw_hz, 3.0, 80.0)
          : 25.0;
  const double kp = std::clamp(kTwoPi * kTwoPi * bw * inertia, 0.0005, 5.0);
  const double ki = std::clamp(0.20 * kTwoPi * bw * kp, 0.005, 20.0);
  out.target_velocity_bw_hz = bw;
  out.suggested_velocity_kp = kp;
  out.suggested_velocity_ki = ki;
  const double ilim = current_limit_a > 0.0 ? current_limit_a : 1.0;
  out.suggested_torque_limit_nm = std::max(0.05, 0.8 * kt * ilim);
  out.suggested_velocity_limit_turns_s = 20.0;
  const double mean_coulomb = 0.5 * (friction[0] + friction[1]);
  out.suggested_friction_blend_turns_s =
      (kp > 0.0 && mean_coulomb > 0.0)
          ? std::clamp(2.0 * mean_coulomb / kp, 0.05, 1.0)
          : 0.10;
  out.ok = true;
  return out;
}

LoadFitResult fitLoadMechanics(const QList<MechanicsSample>& samples,
                               double kt_nm_per_a, double tick_hz,
                               const std::array<qint16, 256>& cogging_counts,
                               double cogging_scale_a) {
  constexpr int kPositionState = 3;
  constexpr double kSpanS = 0.060;
  constexpr double kMinSpeed = 0.05;
  constexpr int kMinWindows = 8;
  constexpr double kMinAccelSpread = 1.0;
  constexpr double kMinConditioning = 0.01;
  constexpr double kMaxNegativeViscousShare = 0.10;
  LoadFitResult out;

  // 遥测速度取自 PLL 积分项，比 iq 滞后约 2/ωn（400 Hz 带宽时约 2 ms）。
  // 正弦激励下这段滞后会使 B 偏低 2πJω²·(2/ωn)，常超过 B 本身，因此速度只用来
  // 判断方向和低速，运动量全部由没有一阶滞后的位置求得。
  //
  // 窗口按 φ = sin²(πt/T) 加权。φ 在两端为零，由分部积分 ∫φα dt = -∫φ'ω dt，
  // 用相邻位置的平均速度即可求得平均角加速度，不需要对速度求导。
  // 相邻窗口重叠一半，使段内各样本的权重之和一致。
  const float amps_per_count = static_cast<float>(cogging_scale_a / 32767.0);
  const auto motor_torque = [&](const MechanicsSample& s) {
    return kt_nm_per_a * (s.iq - phasechord::CoggingCurrentFromCounts(
                                     cogging_counts.data(), amps_per_count,
                                     s.position_turn)) -
           s.torque_ff;
  };
  const auto turns = [](const MechanicsSample& s) {
    return s.position_whole + static_cast<double>(s.position_turn);
  };
  const auto elapsed = [&](const MechanicsSample& from,
                           const MechanicsSample& to) {
    return (to.tick - from.tick) / tick_hz;
  };
  DirectionWindows dirs;
  for (const auto& seg :
       SplitSegments(samples, kPositionState, kMinSpeed, tick_hz)) {
    qsizetype begin = 0;
    while (true) {
      qsizetype end = begin + 1;
      while (end < seg.size() && elapsed(seg[begin], seg[end]) < kSpanS) ++end;
      if (end >= seg.size()) break;
      const double span = elapsed(seg[begin], seg[end]);
      const auto weight = [&](const MechanicsSample& s) {
        const double x = std::sin(0.5 * kTwoPi * elapsed(seg[begin], s) / span);
        return x * x;
      };
      Window w;
      for (qsizetype i = begin; i < end; ++i) {
        const auto& a = seg[i];
        const auto& b = seg[i + 1];
        const double dt = elapsed(a, b);
        const double phi_a = weight(a);
        const double phi_b = weight(b);
        const double area = 0.5 * (phi_a + phi_b) * dt;
        const double vel = (turns(b) - turns(a)) / dt;
        w.seconds += area;
        w.accel -= kTwoPi * vel * (phi_b - phi_a);
        w.mean_vel += vel * area;
        w.torque +=
            0.5 * (phi_a * motor_torque(a) + phi_b * motor_torque(b)) * dt;
      }
      w.accel /= w.seconds;
      w.mean_vel /= w.seconds;
      w.torque /= w.seconds;
      dirs[seg[0].velocity > 0.0 ? 0 : 1].append(w);
      while (elapsed(seg[begin], seg[end]) > 0.5 * span) ++begin;
    }
  }

  out.windows_positive = static_cast<int>(dirs[0].size());
  out.windows_negative = static_cast<int>(dirs[1].size());
  if (out.windows_positive < kMinWindows ||
      out.windows_negative < kMinWindows) {
    out.error =
        u"有效窗口不足（正向 %1、反向 %2，各需 ≥ %3 个 60 ms 窗口），请检查限幅、幅值与频率。"_s
            .arg(out.windows_positive)
            .arg(out.windows_negative)
            .arg(kMinWindows);
    return out;
  }

  auto fit = SolveMechanics(dirs, true);
  if (!(fit.accel_spread >= kMinAccelSpread)) {
    out.error = u"加速度变化跨度不足（%1 rad/s² < %2），请提高幅值或频率。"_s
                    .arg(fit.accel_spread, 0, 'f', 2)
                    .arg(kMinAccelSpread, 0, 'f', 1);
    return out;
  }
  if (!(fit.conditioning >= kMinConditioning)) {
    out.error = u"激励不足以区分惯量、黏滞与摩擦（归一化行列式 %1 < %2）。"_s
                    .arg(fit.conditioning, 0, 'g', 3)
                    .arg(kMinConditioning, 0, 'g', 3);
    return out;
  }
  if (!(fit.inertia > 0.0)) {
    out.error = u"拟合惯量不为正（%1 kg·m²），请检查 Kt 与电流方向。"_s.arg(
        fit.inertia, 0, 'g', 4);
    return out;
  }

  // 小幅负值视为估计误差，按 B = 0 重解；负阻尼力矩超过总力矩的一成则说明
  // 模型不符或数据失真。
  double peak_speed = 0.0;
  double torque_sq = 0.0;
  double seconds = 0.0;
  for (const auto& windows : dirs) {
    for (const auto& w : windows) {
      peak_speed = std::max(peak_speed, std::abs(w.mean_vel));
      torque_sq += w.seconds * w.torque * w.torque;
      seconds += w.seconds;
    }
  }
  if (fit.viscous * peak_speed <
      -kMaxNegativeViscousShare * std::sqrt(torque_sq / seconds)) {
    out.error =
        u"拟合黏滞阻尼显著为负（%1 N·m/(turn/s)），请检查齿槽补偿、外力矩与激励。"_s
            .arg(fit.viscous, 0, 'g', 4);
    return out;
  }
  if (fit.viscous < 0.0) fit = SolveMechanics(dirs, false);

  out.inertia_kg_m2 = fit.inertia;
  out.viscous_nm_s_per_turn = fit.viscous;
  out.friction_positive_nm = fit.friction[0];
  out.friction_negative_nm = fit.friction[1];
  out.torque_rms_nm = fit.torque_rms;
  if (fit.friction[0] < 0.0 || fit.friction[1] < 0.0) {
    out.error =
        u"拟合摩擦为负（f+=%1, f-=%2 N·m），请检查是否有未抵消的恒定外力矩（如重力）。"_s
            .arg(fit.friction[0], 0, 'g', 4)
            .arg(fit.friction[1], 0, 'g', 4);
    return out;
  }
  out.ok = true;
  return out;
}

DeadtimeFitResult runDeadtimeIdentification(
    bench::Console& port, const QJsonObject& params,
    const std::atomic_bool& cancel, bool apply_to_ram,
    const std::function<void(const QJsonObject&)>& progress) {
  DeadtimeFitResult out;
  const double r_ohm =
      ReadParamOrDefault(port, params, u"phase_resistance_ohm"_s, 0.0);
  const double bus_v =
      ReadParamOrDefault(port, params, u"bus_voltage_v"_s, 0.0);
  const double current_limit_a =
      ReadParamOrDefault(port, params, u"current_limit_a"_s, 0.0);
  const double deadtime_ns =
      ReadParamOrDefault(port, params, u"deadtime_ns"_s, 200.0);
  const double pwm_hz = ReadParamOrDefault(port, params, u"pwm_hz"_s, 20000.0);
  const double min_duty = ReadParamOrDefault(port, params, u"min_duty"_s, 0.15);
  const double orig_deadtime_v =
      ReadParamOrDefault(port, params, u"deadtime_comp_v"_s, 0.0);
  const double cal_i =
      ReadParamOrDefault(port, params, u"calibration_current_a"_s, 0.0);

  if (!(r_ohm > 0.0) || !(bus_v > 0.0) || !(current_limit_a > 0.0)) {
    out.error =
        u"死区辨识需要有效的 phase_resistance_ohm、bus_voltage_v 与 current_limit_a。"_s;
    return out;
  }

  // 不再用开环扫转用的 calibration_voltage_v（常仅 0.6 V）钳死死区扫频，
  // 改按适中电流预算与调制余量确定上限，既保证各档进入线性段又抑制锁轴温漂。
  const double v_max_mod = (1.0 - 2.0 * min_duty) * bus_v / kSqrt3;
  const double i_budget =
      cal_i > 0.0 ? std::min(current_limit_a, cal_i) : (0.5 * current_limit_a);
  const double v_cap = std::min(0.75 * i_budget * r_ohm, 0.7 * v_max_mod);
  const double theoretical_max_v = deadtime_ns * 1e-9 * pwm_hz * bus_v;
  out.theoretical_max_v = theoretical_max_v;
  const double v_min = std::min(
      0.40 * v_cap, std::max(0.20 * v_cap, 0.06 * r_ohm + theoretical_max_v));
  if (!(v_cap > 0.20) || !(v_cap > v_min + 0.05)) {
    out.error = u"可用死区扫频电压上限过小（%1 V）。"_s.arg(v_cap, 0, 'f', 3);
    return out;
  }

  bool cleared_deadtime = false;
  bool stream_on = false;
  bool motor_started = false;
  auto cleanup = [&] {
    if (motor_started) {
      try {
        port.exchange(u"open_loop 0 0"_s, 500);
      } catch (const std::exception&) {
      }
      WaitUntilStopped(port);
      motor_started = false;
    }
    if (stream_on) {
      port.setStreamCallback({});
      try {
        port.exchange(u"stream off"_s, 500);
      } catch (const std::exception&) {
      }
      stream_on = false;
    }
  };

  try {
    // 临时置零死区补偿，避免旧值混入拟合导致重复补偿。
    if (orig_deadtime_v != 0.0) {
      CallChecked(port, u"set deadtime_comp_v 0"_s);
      cleared_deadtime = true;
    }
    const auto init_status = CallChecked(port, u"status"_s);
    const double start_turn = UnwrapTurn(init_status);

    CallChecked(port, u"start open_loop"_s);
    motor_started = true;

    const auto stream_reply = port.exchange(u"stream on 500"_s, 500);
    stream_on = stream_reply.value(u"ok"_s).toBool();

    // 蝴蝶式端点加权 ±6 档交错扫频（共 12 档），压低截距方差并抵消温升漂移。
    constexpr std::array<double, 6> kFractions = {0.0, 0.35, 1.0,
                                                  1.0, 0.65, 0.0};
    constexpr size_t kSteps = kFractions.size() * 2;
    QList<QPair<double, double>> plateaus;
    size_t step_idx = 0;

    for (const double frac : kFractions) {
      const double v_mag = v_min + (v_cap - v_min) * frac;
      for (const int sign : {1, -1}) {
        CheckCanceled(cancel);
        const double v_cmd = sign * v_mag;
        const auto cmd_reply =
            port.exchange(u"open_loop %1 0"_s.arg(bench::decimal(v_cmd)));
        if (!cmd_reply.value(u"ok"_s).toBool()) {
          if (v_cmd < 0.0) {
            bench::fail(
                u"固件拒绝负向 open_loop 电压，请先更新并烧录新版固件后再执行双向死区辨识。"_s);
          }
          bench::fail(u"设置 open_loop 电压失败。"_s);
        }

        double i_sum = 0.0;
        int i_count = 0;
        bool faulted = false;
        bool moved = false;

        QElapsedTimer step_timer;
        step_timer.start();
        if (stream_on) {
          port.setStreamCallback([&](const StreamSample& s) {
            if (s.fault != 0 || s.board_fault != 0) faulted = true;
            const double turn = s.position_whole + s.position_turn;
            if (std::abs(turn - start_turn) > 0.004) moved = true;
            if (step_timer.elapsed() >= 80 && std::isfinite(s.iq)) {
              i_sum += s.iq;
              i_count++;
            }
          });
          while (step_timer.elapsed() < 280) {
            CheckCanceled(cancel);
            port.pumpStream(10);
            if (faulted) bench::fail(u"死区扫频期间板卡故障锁存。"_s);
            if (moved)
              bench::fail(
                  u"死区扫频期间检测到轴位移超过 0.004 圈，请重新锁轴。"_s);
          }
          port.setStreamCallback({});
        } else {
          QThread::msleep(80);
          for (int s_idx = 0; s_idx < 8; ++s_idx) {
            CheckCanceled(cancel);
            const auto st = CallChecked(port, u"status"_s);
            if (st.value(u"fault"_s).toInt() != 0 ||
                st.value(u"board_fault"_s).toInt() != 0) {
              bench::fail(u"死区扫频期间板卡故障锁存。"_s);
            }
            const double turn = UnwrapTurn(st);
            if (std::abs(turn - start_turn) > 0.004) {
              bench::fail(
                  u"死区扫频期间检测到轴位移超过 0.004 圈，请重新锁轴。"_s);
            }
            i_sum += st.value(u"iq"_s).toDouble();
            i_count++;
            QThread::msleep(25);
          }
        }

        if (i_count > 0) {
          plateaus.append({v_cmd, i_sum / i_count});
        }
        ++step_idx;
        if (progress) {
          progress(
              {{u"state"_s, u"open_loop"_s},
               {u"pwm"_s, true},
               {u"armed"_s, true},
               {u"cal_progress"_s, static_cast<double>(step_idx) / kSteps}});
        }
      }
    }

    cleanup();
    out = fitDeadtimeFromPlateaus(plateaus, r_ohm, theoretical_max_v);
    if (!out.ok) {
      if (cleared_deadtime) {
        TryRestoreParam(port, u"deadtime_comp_v"_s, orig_deadtime_v);
      }
      return out;
    }

    if (apply_to_ram) {
      CallChecked(port, u"set deadtime_comp_v %1"_s.arg(
                            bench::decimal(out.deadtime_comp_v)));
    } else if (cleared_deadtime) {
      TryRestoreParam(port, u"deadtime_comp_v"_s, orig_deadtime_v);
    }
    return out;
  } catch (const std::exception& error) {
    cleanup();
    if (cleared_deadtime) {
      TryRestoreParam(port, u"deadtime_comp_v"_s, orig_deadtime_v);
    }
    out.ok = false;
    out.error = QString::fromUtf8(error.what());
    return out;
  }
}

IdentifyResult runElectromechanicalIdentification(
    bench::Console& port, const QJsonObject& params, double tick_hz,
    bool apply_loop_init, const std::atomic_bool& cancel, bool apply_to_ram,
    const std::function<void(const QJsonObject&)>& progress,
    double target_velocity_bw_hz) {
  IdentifyResult out;
  const double r_ohm =
      ReadParamOrDefault(port, params, u"phase_resistance_ohm"_s, 0.0);
  const double current_limit_a =
      ReadParamOrDefault(port, params, u"current_limit_a"_s, 0.0);
  const double velocity_limit =
      ReadParamOrDefault(port, params, u"velocity_limit_turns_s"_s, 0.0);
  const double orig_cogging =
      ReadParamOrDefault(port, params, u"cogging_enabled"_s, 0.0);
  const double current_bw_hz =
      ReadParamOrDefault(port, params, u"current_bandwidth_hz"_s, 0.0);
  const double pll_filter_hz =
      ReadParamOrDefault(port, params, u"pll_filter_hz"_s, 0.0);
  const double resolved_bw_hz =
      (target_velocity_bw_hz > 0.0 && std::isfinite(target_velocity_bw_hz))
          ? std::clamp(target_velocity_bw_hz, 3.0, 80.0)
          : recommendedVelocityBandwidthHz(current_bw_hz, pll_filter_hz);

  if (!(r_ohm > 0.0) || !(current_limit_a > 0.0)) {
    out.error =
        u"参数辨识需要有效的 phase_resistance_ohm 与 current_limit_a。"_s;
    return out;
  }
  if (!(tick_hz > 0.0)) {
    tick_hz = 170000000.0;
  }

  bool disabled_cogging = false;
  bool stream_on = false;
  bool motor_started = false;
  auto cleanup = [&] {
    if (motor_started) {
      try {
        port.exchange(u"iq 0"_s, 500);
      } catch (const std::exception&) {
      }
      WaitUntilStopped(port);
      motor_started = false;
    }
    if (stream_on) {
      port.setStreamCallback({});
      try {
        port.exchange(u"stream off"_s, 500);
      } catch (const std::exception&) {
      }
      stream_on = false;
    }
    if (disabled_cogging) {
      TryRestoreParam(port, u"cogging_enabled"_s, orig_cogging);
      disabled_cogging = false;
    }
  };

  try {
    // 临时关闭齿槽补偿，以免已存在的齿槽前馈混入摩擦和惯量拟合。
    if (orig_cogging != 0.0) {
      CallChecked(port, u"set cogging_enabled 0"_s);
      disabled_cogging = true;
    }

    QList<MechanicsSample> samples;
    double latest_vel = 0.0;
    bool latest_vlim = false;
    bool faulted = false;
    port.setStreamCallback([&](const StreamSample& s) {
      const auto m = toMechanicsSample(s);
      samples.append(m);
      latest_vel = s.velocity;
      latest_vlim = m.voltage_limited;
      if (s.fault != 0 || s.board_fault != 0) faulted = true;
    });

    CallChecked(port, u"stream on 500"_s);
    stream_on = true;
    CallChecked(port, u"start current"_s);
    motor_started = true;

    double i_pulse = std::clamp(0.06 * current_limit_a, 0.10, 0.30);
    const double v_target =
        velocity_limit > 0.0 ? std::min(15.0, 0.55 * velocity_limit) : 10.0;
    const std::array<double, 8> signs{1.0, -1.0, 1.0, -1.0,
                                      1.0, -1.0, 1.0, -1.0};

    for (size_t round = 0; round < signs.size(); ++round) {
      CheckCanceled(cancel);
      const double iq_cmd = signs[round] * i_pulse;
      double peak_vel = 0.0;
      bool reached_target = false;
      const qsizetype pulse_start = samples.size();

      // 阶段 1：温和恒流脉冲拉速（每 140 ms 续发避免看门狗超时），
      // 让加速段扫过与滑行段相同的速度区间。
      CallChecked(port, u"iq %1"_s.arg(bench::decimal(iq_cmd)));
      QElapsedTimer phase_timer;
      QElapsedTimer keepalive_timer;
      phase_timer.start();
      keepalive_timer.start();
      while (phase_timer.elapsed() < 1200) {
        CheckCanceled(cancel);
        port.pumpStream(10);
        if (faulted) bench::fail(u"参数辨识拉速期间板卡故障锁存。"_s);
        peak_vel = std::max(peak_vel, std::abs(latest_vel));
        if (std::abs(latest_vel) >= v_target) {
          reached_target = true;
          break;
        }
        if (latest_vlim) break;
        if (keepalive_timer.elapsed() >= 140) {
          CallChecked(port, u"iq %1"_s.arg(bench::decimal(iq_cmd)));
          keepalive_timer.restart();
        }
      }

      // 按采样 tick 计算脉冲实际持续时间，避免仿真或调度延迟影响自适应。
      double pulse_s = 0.0;
      if (samples.size() > pulse_start + 1) {
        const quint32 dt_ticks =
            samples.last().tick - samples[pulse_start].tick;
        if (dt_ticks > 0 && dt_ticks < 0x80000000U) {
          pulse_s = dt_ticks / tick_hz;
        }
      }

      // 阶段 2：主动零电流滑行降速（用于稳定提取 Kt 与负加速度段）。
      CallChecked(port, u"iq 0"_s);
      phase_timer.restart();
      keepalive_timer.restart();
      while (phase_timer.elapsed() < 2200) {
        CheckCanceled(cancel);
        port.pumpStream(10);
        if (faulted) bench::fail(u"参数辨识滑行期间板卡故障锁存。"_s);
        if (phase_timer.elapsed() > 120 && std::abs(latest_vel) <= 0.8) break;
        if (keepalive_timer.elapsed() >= 140) {
          CallChecked(port, u"iq 0"_s);
          keepalive_timer.restart();
        }
      }

      // 每轮自适应调整脉冲电流：拉速过快则降流拉长窗口，拉速不足则升流。
      if (reached_target && pulse_s > 0.0 && pulse_s < 0.08) {
        i_pulse =
            std::max(0.08, i_pulse * std::clamp(pulse_s / 0.12, 0.5, 1.0));
      } else if (peak_vel < 0.5 * v_target) {
        i_pulse = std::min(0.70 * current_limit_a, 1.6 * i_pulse);
      }

      if (progress) {
        progress({{u"state"_s, u"current"_s},
                  {u"pwm"_s, true},
                  {u"armed"_s, true},
                  {u"cal_progress"_s,
                   static_cast<double>(round + 1) / signs.size()}});
      }
    }

    cleanup();
    out = fitElectromechanical(samples, r_ohm, tick_hz, current_limit_a,
                               resolved_bw_hz);
    if (!out.ok) return out;

    if (apply_to_ram) {
      CallChecked(port, u"set torque_constant_nm_per_a %1"_s.arg(
                            bench::decimal(out.kt_nm_per_a)));
      CallChecked(port, u"set friction_positive_nm %1"_s.arg(
                            bench::decimal(out.friction_positive_nm)));
      CallChecked(port, u"set friction_negative_nm %1"_s.arg(
                            bench::decimal(out.friction_negative_nm)));
      CallChecked(port, u"set inertia_kg_m2 %1"_s.arg(
                            bench::decimal(out.inertia_kg_m2)));
      CallChecked(port, u"set viscous_nm_s_per_turn %1"_s.arg(bench::decimal(
                            std::clamp(out.viscous_nm_s_per_turn, 0.0, 10.0))));
      const double effective_kp =
          apply_loop_init
              ? out.suggested_velocity_kp
              : ReadParamOrDefault(port, params, u"velocity_kp"_s, 0.0);
      const double mean_coulomb =
          0.5 * (out.friction_positive_nm + out.friction_negative_nm);
      const double blend =
          (effective_kp > 0.0 && mean_coulomb > 0.0)
              ? std::clamp(2.0 * mean_coulomb / effective_kp, 0.05, 1.0)
              : out.suggested_friction_blend_turns_s;
      CallChecked(
          port, u"set friction_blend_turns_s %1"_s.arg(bench::decimal(blend)));
      if (apply_loop_init) {
        CallChecked(port, u"set velocity_kp %1"_s.arg(
                              bench::decimal(out.suggested_velocity_kp)));
        CallChecked(port, u"set velocity_ki %1"_s.arg(
                              bench::decimal(out.suggested_velocity_ki)));
        CallChecked(port, u"set back_emf_feedforward_enabled 1"_s);
        if (!(ReadParamOrDefault(port, params, u"torque_limit_nm"_s, 0.0) >
              0.0)) {
          CallChecked(port, u"set torque_limit_nm %1"_s.arg(
                                bench::decimal(out.suggested_torque_limit_nm)));
        }
        if (!(velocity_limit > 0.0)) {
          CallChecked(
              port, u"set velocity_limit_turns_s %1"_s.arg(
                        bench::decimal(out.suggested_velocity_limit_turns_s)));
        }
        if (!(ReadParamOrDefault(port, params, u"pll_filter_hz"_s, 0.0) >
              0.0)) {
          CallChecked(port, u"set pll_filter_hz 350"_s);
        }
        if (!(ReadParamOrDefault(port, params, u"cascade_position_kp"_s, 0.0) >
              0.0)) {
          CallChecked(port, u"set cascade_position_kp 10"_s);
        }
        if (!(ReadParamOrDefault(port, params, u"position_kp"_s, 0.0) > 0.0)) {
          CallChecked(port, u"set position_kp 2"_s);
        }
      }
    }
    return out;
  } catch (const std::exception& error) {
    cleanup();
    out.ok = false;
    out.error = QString::fromUtf8(error.what());
    return out;
  }
}

}  // namespace commissioning
