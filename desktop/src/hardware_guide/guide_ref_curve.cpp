/** @file guide_ref_curve.cpp
 *  @brief 外环参考曲线计算、边界预检、命令格式化与最小二乘谐波解调实现。
 */

#include "hardware_guide/guide_ref_curve.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

using namespace Qt::StringLiterals;

namespace guide {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
constexpr double kTriEdgeRatio = 0.2;
constexpr double kMinFreqHz = 0.05;
constexpr double kMaxFreqHz = 15.0;
constexpr double kMinChirpDurationS = 1.0;

struct Hann {
  double w = 1.0;
  double wd = 0.0;
  double wdd = 0.0;
  bool inSteady = true;
};

struct TriPos {
  double g = 0.0;
  double gd = 0.0;
  double gdd = 0.0;
};

struct TriVel {
  double y = 0.0;
  double yd = 0.0;
};

Hann EvalHann(double tSec, double rampSec) {
  const double ramp = std::max(0.0, rampSec);
  if (ramp <= 0.0 || tSec >= ramp) {
    return {1.0, 0.0, 0.0, true};
  }
  if (tSec <= 0.0) {
    const double k = kPi / ramp;
    return {0.0, 0.0, 0.5 * k * k, false};
  }
  const double k = kPi / ramp;
  const double angle = k * tSec;
  return {0.5 * (1.0 - std::cos(angle)), 0.5 * k * std::sin(angle),
          0.5 * k * k * std::cos(angle), false};
}

// 解析梯形速度周期三角波：C¹ 位置连续、有限拐角加速度 ±Vc / τe。
TriPos EvalTrapezoidPositionWave(double tSec, double amp, double freq) {
  const double period = 1.0 / std::max(1e-4, freq);
  double tau = std::fmod(tSec, period);
  if (tau < 0.0) {
    tau += period;
  }
  const double te = (kTriEdgeRatio * period) / 4.0;
  const double vc = (4.0 * freq * amp) / (1.0 - 0.5 * kTriEdgeRatio);
  const double ac = vc / std::max(1e-9, te);
  const double q1 = period / 4.0 - te;
  const double q2 = period / 4.0 + te;
  const double q3 = (3.0 * period) / 4.0 - te;
  const double q4 = (3.0 * period) / 4.0 + te;
  if (tau < q1) {
    return {vc * tau, vc, 0.0};
  }
  if (tau < q2) {
    const double d = tau - q1;
    return {vc * q1 + vc * d - 0.5 * ac * d * d, vc - ac * d, -ac};
  }
  if (tau < q3) {
    const double d = tau - q2;
    return {vc * q1 - vc * d, -vc, 0.0};
  }
  if (tau < q4) {
    const double d = tau - q3;
    return {-vc * q1 - vc * d + 0.5 * ac * d * d, -vc + ac * d, ac};
  }
  const double d = tau - q4;
  return {-vc * q1 + vc * d, vc, 0.0};
}

TriVel EvalNormalizedTriangleWave(double tSec, double freq) {
  double u = std::fmod(tSec * freq, 1.0);
  if (u < 0.0) {
    u += 1.0;
  }
  if (u < 0.25) {
    return {4.0 * u, 4.0 * freq};
  }
  if (u < 0.75) {
    return {2.0 - 4.0 * u, -4.0 * freq};
  }
  return {4.0 * u - 4.0, 4.0 * freq};
}

QString FormatCompact(double value, int maxDecimals = 3) {
  if (!std::isfinite(value) || std::abs(value) < 1e-9) {
    return u"0"_s;
  }
  QString text = QString::number(value, 'f', maxDecimals);
  if (text.contains(u'.')) {
    while (text.endsWith(u'0')) {
      text.chop(1);
    }
    if (text.endsWith(u'.')) {
      text.chop(1);
    }
  }
  if (text == u"-0"_s) {
    return u"0"_s;
  }
  return text;
}

bool Solve3x3Pair(const std::array<std::array<double, 3>, 3>& a,
                  const std::array<double, 3>& bRef,
                  const std::array<double, 3>& bVal,
                  std::array<double, 3>& outRef,
                  std::array<double, 3>& outVal) {
  std::array<std::array<double, 5>, 3> m{};
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 3; ++c) {
      m[r][c] = a[r][c];
    }
    m[r][3] = bRef[r];
    m[r][4] = bVal[r];
  }
  for (int col = 0; col < 3; ++col) {
    int piv = col;
    for (int r = col + 1; r < 3; ++r) {
      if (std::abs(m[r][col]) > std::abs(m[piv][col])) {
        piv = r;
      }
    }
    if (std::abs(m[piv][col]) < 1e-12) {
      return false;
    }
    if (piv != col) {
      std::swap(m[col], m[piv]);
    }
    const double div = m[col][col];
    for (int j = col; j < 5; ++j) {
      m[col][j] /= div;
    }
    for (int r = 0; r < 3; ++r) {
      if (r == col) {
        continue;
      }
      const double factor = m[r][col];
      for (int j = col; j < 5; ++j) {
        m[r][j] -= factor * m[col][j];
      }
    }
  }
  outRef = {m[0][3], m[1][3], m[2][3]};
  outVal = {m[0][4], m[1][4], m[2][4]};
  return true;
}

struct HarmonicCoeffs {
  double dc = 0.0;
  double sin = 0.0;
  double cos = 0.0;
};

struct HarmonicPair {
  HarmonicCoeffs ref;
  HarmonicCoeffs val;
};

// 单遍累加正余弦基底并同步解出参考与实测基频分量，避免重复计算三角函数。
std::optional<HarmonicPair> FitHarmonicPair(
    const std::vector<const RefCurveSample*>& samples, double omega) {
  double n = 0.0;
  double s1 = 0.0, s2 = 0.0, c1 = 0.0, c2 = 0.0, sc = 0.0;
  double r0 = 0.0, r1 = 0.0, r2 = 0.0;
  double v0 = 0.0, v1 = 0.0, v2 = 0.0;
  for (const auto* pt : samples) {
    if (!std::isfinite(pt->ref) || !std::isfinite(pt->val)) {
      continue;
    }
    const double th = omega * pt->t;
    const double sn = std::sin(th);
    const double cs = std::cos(th);
    n += 1.0;
    s1 += sn;
    c1 += cs;
    s2 += sn * sn;
    c2 += cs * cs;
    sc += sn * cs;
    r0 += pt->ref;
    r1 += pt->ref * sn;
    r2 += pt->ref * cs;
    v0 += pt->val;
    v1 += pt->val * sn;
    v2 += pt->val * cs;
  }
  if (n < 6.0) {
    return std::nullopt;
  }
  std::array<double, 3> refCoeffs{};
  std::array<double, 3> valCoeffs{};
  if (!Solve3x3Pair({{{{n, s1, c1}}, {{s1, s2, sc}}, {{c1, sc, c2}}}},
                    {r0, r1, r2}, {v0, v1, v2}, refCoeffs, valCoeffs)) {
    return std::nullopt;
  }
  return HarmonicPair{{refCoeffs[0], refCoeffs[1], refCoeffs[2]},
                      {valCoeffs[0], valCoeffs[1], valCoeffs[2]}};
}

}  // namespace

RefCurvePoint evaluateRefCurve(RefCurveKind kind, bool isVelocity, double tSec,
                               double durationSec,
                               const SpinRefCurveConfig& cfg) {
  const double rampSec = std::max(0.0, cfg.rampSec);
  const double t = std::max(0.0, tSec);
  const double amp =
      std::max(0.0, isVelocity ? cfg.velAmpRps : cfg.posAmpTurns);
  const double bias = isVelocity ? cfg.velBiasRps : 0.0;

  if (kind == RefCurveKind::Chirp) {
    const double span = std::max(kMinChirpDurationS, durationSec);
    const double f0 = std::max(kMinFreqHz, cfg.chirpStartHz);
    const double f1 = std::max(f0 + 0.01, cfg.chirpEndHz);
    const double k = (f1 - f0) / span;
    const double instHz = t <= span ? (f0 + k * t) : f1;
    const double phi =
        t <= span
            ? kTwoPi * (f0 * t + 0.5 * k * t * t)
            : kTwoPi * (f0 * span + 0.5 * k * span * span + f1 * (t - span));
    const double phid = kTwoPi * instHz;
    const double phidd = t <= span ? kTwoPi * k : 0.0;
    const Hann env = EvalHann(t, rampSec);
    const double sinP = std::sin(phi);
    const double cosP = std::cos(phi);
    if (isVelocity) {
      const double vb = bias + amp * sinP;
      const double vbd = amp * phid * cosP;
      return {std::nullopt, env.w * vb, env.wd * vb + env.w * vbd, instHz,
              env.inSteady};
    }
    const double g = amp * sinP;
    const double gd = amp * phid * cosP;
    const double gdd = amp * (phidd * cosP - phid * phid * sinP);
    return {env.w * g, env.wd * g + env.w * gd,
            env.wdd * g + 2.0 * env.wd * gd + env.w * gdd, instHz,
            env.inSteady};
  }

  const double freq = std::max(kMinFreqHz, cfg.freqHz);
  const Hann env = EvalHann(t, rampSec);

  if (kind == RefCurveKind::Triangle) {
    if (isVelocity) {
      const TriVel tri = EvalNormalizedTriangleWave(t, freq);
      const double vb = bias + amp * tri.y;
      const double vbd = amp * tri.yd;
      return {std::nullopt, env.w * vb, env.wd * vb + env.w * vbd, freq,
              env.inSteady};
    }
    const TriPos triPos = EvalTrapezoidPositionWave(t, amp, freq);
    return {env.w * triPos.g, env.wd * triPos.g + env.w * triPos.gd,
            env.wdd * triPos.g + 2.0 * env.wd * triPos.gd + env.w * triPos.gdd,
            freq, env.inSteady};
  }

  // Sine
  const double omega = kTwoPi * freq;
  const double sinW = std::sin(omega * t);
  const double cosW = std::cos(omega * t);
  if (isVelocity) {
    const double vb = bias + amp * sinW;
    const double vbd = amp * omega * cosW;
    return {std::nullopt, env.w * vb, env.wd * vb + env.w * vbd, freq,
            env.inSteady};
  }
  const double g = amp * sinW;
  const double gd = amp * omega * cosW;
  const double gdd = -amp * omega * omega * sinW;
  return {env.w * g, env.wd * g + env.w * gd,
          env.wdd * g + 2.0 * env.wd * gd + env.w * gdd, freq, env.inSteady};
}

QString formatRefCurveCommand(RefCurveKind kind, bool isVelocity,
                              double durationSec,
                              const SpinRefCurveConfig& cfg) {
  const QString ffTag = cfg.feedforward ? u"ff=1"_s : u"ff=0"_s;
  const double amp = isVelocity ? cfg.velAmpRps : cfg.posAmpTurns;
  if (kind == RefCurveKind::Chirp) {
    const double dur = std::max(kMinChirpDurationS, durationSec);
    if (isVelocity) {
      return u"ref chirp vel %1 %2 %3 %4 %5 %6"_s.arg(
          FormatCompact(amp), FormatCompact(cfg.chirpStartHz),
          FormatCompact(cfg.chirpEndHz), FormatCompact(dur, 1),
          FormatCompact(cfg.velBiasRps), ffTag);
    }
    return u"ref chirp pos %1 %2 %3 %4 %5"_s.arg(
        FormatCompact(amp), FormatCompact(cfg.chirpStartHz),
        FormatCompact(cfg.chirpEndHz), FormatCompact(dur, 1), ffTag);
  }
  const QString typeTag = kind == RefCurveKind::Triangle ? u"tri"_s : u"sine"_s;
  if (isVelocity) {
    return u"ref %1 vel %2 %3 %4 %5"_s.arg(
        typeTag, FormatCompact(amp), FormatCompact(cfg.freqHz),
        FormatCompact(cfg.velBiasRps), ffTag);
  }
  return u"ref %1 pos %2 %3 %4"_s.arg(typeTag, FormatCompact(amp),
                                      FormatCompact(cfg.freqHz), ffTag);
}

QString formatRefCurveFeedforwardCommand(bool enabled) {
  return enabled ? u"ref ff 1"_s : u"ref ff 0"_s;
}

RefCurveValidation validateRefCurve(RefCurveKind kind, bool isVelocity,
                                    const QJsonObject& appliedParams,
                                    bool cascade, double durationSec,
                                    const SpinRefCurveConfig& cfg) {
  const double span = std::max(kMinChirpDurationS, durationSec);
  const QString cmdText = formatRefCurveCommand(kind, isVelocity, span, cfg);
  double peakPos = 0.0;
  double peakVel = 0.0;
  double peakAcc = 0.0;

  const auto fail = [&](const QString& field, const QString& code,
                        const QString& message) {
    return RefCurveValidation{false,   field,   code,    message, QString{},
                              cmdText, peakPos, peakVel, peakAcc};
  };

  const double amp = isVelocity ? cfg.velAmpRps : cfg.posAmpTurns;
  const QString ampField = isVelocity ? u"velAmpRps"_s : u"posAmpTurns"_s;
  if (!std::isfinite(amp) || amp <= 0.0 || (!isVelocity && amp > 1000.0)) {
    return fail(ampField, u"ref_amp"_s, u"幅值必须大于 0"_s);
  }
  if (isVelocity && !std::isfinite(cfg.velBiasRps)) {
    return fail(u"velBiasRps"_s, u"ref_bias"_s, u"偏置中心必须为有限数"_s);
  }
  if (kind == RefCurveKind::Chirp) {
    if (!std::isfinite(cfg.chirpStartHz) || cfg.chirpStartHz < kMinFreqHz ||
        cfg.chirpStartHz > kMaxFreqHz) {
      return fail(u"chirpStartHz"_s, u"ref_freq"_s,
                  u"起始频率须在 [0.05, 15] Hz 内"_s);
    }
    if (!std::isfinite(cfg.chirpEndHz) || cfg.chirpEndHz < kMinFreqHz ||
        cfg.chirpEndHz > kMaxFreqHz) {
      return fail(u"chirpEndHz"_s, u"ref_freq"_s,
                  u"终止频率须在 [0.05, 15] Hz 内"_s);
    }
    if (!(cfg.chirpEndHz > cfg.chirpStartHz)) {
      return fail(u"chirpEndHz"_s, u"ref_chirp_order"_s,
                  u"扫频终止频率须高于起始频率"_s);
    }
  } else {
    if (!std::isfinite(cfg.freqHz) || cfg.freqHz < kMinFreqHz ||
        cfg.freqHz > kMaxFreqHz) {
      return fail(u"freqHz"_s, u"ref_freq"_s, u"频率须在 [0.05, 15] Hz 内"_s);
    }
  }

  peakPos = isVelocity ? 0.0 : amp;
  if (kind == RefCurveKind::Chirp) {
    const double fMax = std::max(cfg.chirpStartHz, cfg.chirpEndHz);
    const double omegaMax = kTwoPi * fMax;
    const double sweepRate = (cfg.chirpEndHz - cfg.chirpStartHz) / span;
    if (isVelocity) {
      peakVel = std::abs(cfg.velBiasRps) + amp;
      peakAcc = omegaMax * amp;
    } else {
      peakVel = omegaMax * amp;
      peakAcc = omegaMax * omegaMax * amp + kTwoPi * std::abs(sweepRate) * amp;
    }
  } else if (kind == RefCurveKind::Triangle) {
    if (isVelocity) {
      peakVel = std::abs(cfg.velBiasRps) + amp;
      peakAcc = 4.0 * cfg.freqHz * amp;
    } else {
      const double period = 1.0 / cfg.freqHz;
      const double te = (kTriEdgeRatio * period) / 4.0;
      const double vc = (4.0 * cfg.freqHz * amp) / (1.0 - 0.5 * kTriEdgeRatio);
      peakVel = vc;
      peakAcc = vc / te;
    }
  } else {
    const double omega = kTwoPi * cfg.freqHz;
    if (isVelocity) {
      peakVel = std::abs(cfg.velBiasRps) + amp;
      peakAcc = omega * amp;
    } else {
      peakVel = omega * amp;
      peakAcc = omega * omega * amp;
    }
  }

  const double hardVel =
      appliedParams.value(u"velocity_limit_turns_s"_s).toDouble(0.0);
  const double trajVel =
      appliedParams.value(u"trajectory_velocity_turns_s"_s).toDouble(0.0);
  const double trajAcc =
      appliedParams.value(u"trajectory_accel_turns_s2"_s).toDouble(0.0);
  const QString badFreqField =
      kind == RefCurveKind::Chirp ? u"chirpEndHz"_s : u"freqHz"_s;

  if (!isVelocity && cascade) {
    if (appliedParams.contains(u"cascade_position_kp"_s) &&
        appliedParams.value(u"cascade_position_kp"_s).toDouble() <= 0.0) {
      return fail(ampField, u"cascade_position_kp"_s,
                  u"串联位置比例增益 cascade_position_kp 未配置"_s);
    }
    if (trajVel > 0.0 && !(peakVel < trajVel)) {
      return fail(badFreqField, u"trajectory_velocity_turns_s"_s,
                  u"峰值速度 v_pk %1 rev/s ≥ 移动限速 %2 rev/s"_s
                      .arg(peakVel, 0, 'f', 2)
                      .arg(trajVel, 0, 'f', 2));
    }
    if (hardVel > 0.0 && !(peakVel < hardVel)) {
      return fail(badFreqField, u"velocity_limit"_s,
                  u"峰值速度 v_pk %1 rev/s ≥ 超速阈值 %2 rev/s"_s
                      .arg(peakVel, 0, 'f', 2)
                      .arg(hardVel, 0, 'f', 2));
    }
  } else if (!isVelocity) {
    if (hardVel > 0.0 && peakVel > hardVel) {
      return fail(badFreqField, u"velocity_limit"_s,
                  u"峰值速度 v_pk %1 rev/s > 超速阈值 %2 rev/s"_s
                      .arg(peakVel, 0, 'f', 2)
                      .arg(hardVel, 0, 'f', 2));
    }
  } else {
    const bool tooFast = cascade ? !(peakVel < hardVel) : peakVel > hardVel;
    if (hardVel > 0.0 && tooFast) {
      return fail(ampField, u"velocity_limit"_s,
                  u"峰值速度 v_pk %1 rev/s %2 超速阈值 %3 rev/s"_s
                      .arg(peakVel, 0, 'f', 2)
                      .arg(cascade ? u"≥"_s : u">"_s)
                      .arg(hardVel, 0, 'f', 2));
    }
  }

  // 检查已知软行程开关。
  if (appliedParams.contains(u"soft_min_turns"_s) &&
      appliedParams.contains(u"soft_max_turns"_s)) {
    const double softMin = appliedParams.value(u"soft_min_turns"_s).toDouble();
    const double softMax = appliedParams.value(u"soft_max_turns"_s).toDouble();
    if (softMin < softMax) {
      if (isVelocity) {
        return fail(ampField, u"soft_travel"_s,
                    u"已启用软行程保护，不支持周期定速参考曲线"_s);
      }
      if (2.0 * amp > (softMax - softMin)) {
        return fail(ampField, u"soft_travel"_s,
                    u"位置曲线峰峰值超出了软行程允许范围"_s);
      }
    }
  }

  QString warning;
  if (trajAcc > 0.0 && peakAcc > trajAcc * 1.05) {
    warning = u"峰值加速度 %1 rev/s² 高于轨迹加速度 %2，可能触及限矩"_s
                  .arg(peakAcc, 0, 'f', 1)
                  .arg(trajAcc, 0, 'f', 1);
  }
  return {true, {}, {}, {}, warning, cmdText, peakPos, peakVel, peakAcc};
}

RefCurveMetrics computeRefCurveMetrics(const QVector<RefCurveSample>& samples,
                                       RefCurveKind kind, double freqHz,
                                       double rampSec) {
  std::vector<const RefCurveSample*> valid;
  valid.reserve(static_cast<size_t>(samples.size()));
  for (const auto& s : samples) {
    if (std::isfinite(s.t) && std::isfinite(s.val) && std::isfinite(s.ref)) {
      valid.push_back(&s);
    }
  }
  if (valid.empty()) {
    return {};
  }

  const double ramp = std::max(0.0, rampSec);
  std::vector<const RefCurveSample*> steady;
  steady.reserve(valid.size());
  for (const auto* s : valid) {
    if (s->t >= ramp) {
      steady.push_back(s);
    }
  }
  const bool inSteady = steady.size() >= 8;
  const auto& active = inSteady ? steady : valid;

  double peakErr = 0.0;
  double sumSq = 0.0;
  bool saturated = false;
  for (const auto* s : active) {
    const double e = s->val - s->ref;
    peakErr = std::max(peakErr, std::abs(e));
    sumSq += e * e;
    saturated |= s->limited;
  }

  RefCurveMetrics m;
  m.hasData = true;
  m.inSteady = inSteady;
  m.sampleCount = static_cast<int>(valid.size());
  m.peakErr = peakErr;
  m.rmsErr = std::sqrt(sumSq / static_cast<double>(active.size()));
  m.saturated = saturated;

  const double freq = std::max(kMinFreqHz, freqHz);
  const double steadySpan =
      steady.size() >= 2 ? (steady.back()->t - steady.front()->t) : 0.0;
  if (kind == RefCurveKind::Sine && steady.size() >= 10 &&
      steadySpan >= 0.75 / freq) {
    const double omega = kTwoPi * freq;
    if (const auto fit = FitHarmonicPair(steady, omega)) {
      const double refAmp = std::hypot(fit->ref.sin, fit->ref.cos);
      const double valAmp = std::hypot(fit->val.sin, fit->val.cos);
      if (refAmp > 1e-6) {
        m.hasHarmonic = true;
        m.ampRatioPct = (valAmp / refAmp) * 100.0;
        const double phiRef = std::atan2(-fit->ref.cos, fit->ref.sin);
        const double phiVal = std::atan2(-fit->val.cos, fit->val.sin);
        double lagRad = phiVal - phiRef;
        while (lagRad <= -kPi) {
          lagRad += kTwoPi;
        }
        while (lagRad > kPi) {
          lagRad -= kTwoPi;
        }
        m.phaseLagDeg = (lagRad * 180.0) / kPi;
        m.phaseLagMs = (lagRad / omega) * 1000.0;
      }
    }
  }
  return m;
}

QList<RefCurvePreset> refCurvePresetsFor(RefCurveKind kind, bool isVelocity,
                                         const SpinRefCurveConfig& current) {
  if (kind == RefCurveKind::Chirp) {
    auto pStd = current;
    pStd.posAmpTurns = 0.12;
    pStd.velAmpRps = 2.5;
    pStd.velBiasRps = 0.0;
    pStd.chirpStartHz = 0.2;
    pStd.chirpEndHz = 3.0;
    auto pWide = current;
    pWide.posAmpTurns = 0.12;
    pWide.velAmpRps = 2.5;
    pWide.velBiasRps = 3.0;
    pWide.chirpStartHz = 0.2;
    pWide.chirpEndHz = 6.0;
    return {
        {u"std"_s, u"0.2→3Hz"_s,
         u"线性扫频 0.2 → 3.0 Hz，观察闭环幅值衰减与谐振"_s, pStd},
        {u"wide"_s, u"0.2→6Hz"_s,
         u"宽频扫频 0.2 → 6.0 Hz，测试外环带宽与限流边界"_s, pWide},
    };
  }
  if (isVelocity) {
    auto pZero = current;
    pZero.velAmpRps = 3.0;
    pZero.velBiasRps = 0.0;
    pZero.freqHz = 0.5;
    auto pBias = current;
    pBias.velAmpRps = 2.0;
    pBias.velBiasRps = 4.0;
    pBias.freqHz = 0.8;
    auto pFast = current;
    pFast.velAmpRps = 2.0;
    pFast.velBiasRps = 3.0;
    pFast.freqHz = 2.0;
    return {
        {u"zero"_s, u"过零 ±3"_s,
         u"零偏置正反往复：0 ± 3 rev/s · 0.5 Hz，暴露过零静摩擦死区"_s, pZero},
        {u"bias"_s, u"偏置 4±2"_s,
         u"直流偏置避开零速：4 ± 2 rev/s · 0.8 Hz，观察纯线性速度环跟随"_s,
         pBias},
        {u"fast"_s, u"高频 2Hz"_s,
         u"2 Hz 速度跟随：3 ± 2 rev/s · 2.0 Hz，测试速度环响应与惯量前馈"_s,
         pFast},
    };
  }
  auto pSlow = current;
  pSlow.posAmpTurns = 0.5;
  pSlow.freqHz = 0.2;
  auto pStd = current;
  pStd.posAmpTurns = 0.5;
  pStd.freqHz = 0.5;
  auto pFast = current;
  pFast.posAmpTurns = 0.25;
  pFast.freqHz = 2.0;
  return {
      {u"slow"_s, u"慢速 0.2Hz"_s,
       u"低频正弦/三角：±0.5 rev · 0.2 Hz，观察低速换向摩擦与齿槽"_s, pSlow},
      {u"std"_s, u"标准 0.5Hz"_s,
       u"中频跟随：±0.5 rev · 0.5 Hz，对比有/无前馈的相位滞后"_s, pStd},
      {u"fast"_s, u"高频 2Hz"_s,
       u"较高带宽：±0.25 rev · 2.0 Hz，测试位置环带宽与加速度前馈"_s, pFast},
  };
}

}  // namespace guide
