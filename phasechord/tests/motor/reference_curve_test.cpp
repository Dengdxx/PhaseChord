/** @file reference_curve_test.cpp
 *  @brief
 * 参考曲线发生器单元测试：软起振、波形导数一致性、扫频连续性与参数校验。
 */

#include "motor/reference_curve.hpp"

#include <cfenv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace {

using phasechord::ReferenceCurveConfig;
using phasechord::ReferenceCurveGenerator;
using phasechord::ReferenceCurveKind;
using phasechord::ReferenceCurveMode;

void Check(bool condition, const char* description) {
  if (!condition) {
    std::fprintf(stderr, "reference_curve_test failed: %s\n", description);
    std::exit(EXIT_FAILURE);
  }
}

void Near(float value, float expected, float tolerance,
          const char* description) {
  if (!(std::abs(value - expected) <= tolerance)) {
    std::fprintf(stderr, "%s: got %.8g, expected %.8g (tol %.3g)\n",
                 description, static_cast<double>(value),
                 static_cast<double>(expected), static_cast<double>(tolerance));
    std::exit(EXIT_FAILURE);
  }
}

void TestValidationAndPeaks() {
  ReferenceCurveConfig cfg;
  cfg.kind = ReferenceCurveKind::kNone;
  Check(
      std::strcmp(ReferenceCurveGenerator::ConfigBlocker(cfg), "ref_kind") == 0,
      "reject kNone curve");

  cfg.kind = ReferenceCurveKind::kSine;
  cfg.mode = ReferenceCurveMode::kPosition;
  cfg.amplitude = 0.0f;
  Check(
      std::strcmp(ReferenceCurveGenerator::ConfigBlocker(cfg), "ref_amp") == 0,
      "reject zero amplitude");

  cfg.amplitude = 1001.0f;
  Check(
      std::strcmp(ReferenceCurveGenerator::ConfigBlocker(cfg), "ref_amp") == 0,
      "reject oversized position amplitude");

  cfg.amplitude = 0.5f;
  cfg.freq_hz = 0.01f;
  Check(
      std::strcmp(ReferenceCurveGenerator::ConfigBlocker(cfg), "ref_freq") == 0,
      "reject low frequency");

  cfg.freq_hz = 0.5f;
  cfg.bias = std::numeric_limits<float>::quiet_NaN();
  Check(
      std::strcmp(ReferenceCurveGenerator::ConfigBlocker(cfg), "ref_bias") == 0,
      "reject nonfinite bias");

  cfg.bias = 0.0f;
  cfg.ramp_s = -0.1f;
  Check(
      std::strcmp(ReferenceCurveGenerator::ConfigBlocker(cfg), "ref_ramp") == 0,
      "reject negative ramp");

  cfg.ramp_s = 0.4f;
  Check(ReferenceCurveGenerator::ConfigBlocker(cfg) == nullptr,
        "accept valid sine position config");
  Near(ReferenceCurveGenerator::PeakVelocity(cfg),
       ReferenceCurveGenerator::kTwoPi * 0.5f * 0.5f, 1e-5f,
       "sine position peak velocity");

  ReferenceCurveConfig tri = cfg;
  tri.kind = ReferenceCurveKind::kTriangle;
  Near(ReferenceCurveGenerator::PeakVelocity(tri), (4.0f * 0.5f * 0.5f) / 0.9f,
       1e-5f, "triangle position peak velocity");

  ReferenceCurveConfig chirp;
  chirp.kind = ReferenceCurveKind::kChirp;
  chirp.mode = ReferenceCurveMode::kVelocity;
  chirp.amplitude = 2.0f;
  chirp.bias = -3.0f;
  chirp.start_hz = 3.0f;
  chirp.end_hz = 2.0f;
  Check(std::strcmp(ReferenceCurveGenerator::ConfigBlocker(chirp),
                    "ref_chirp_order") == 0,
        "reject non-increasing chirp range");

  chirp.start_hz = 0.2f;
  chirp.end_hz = 3.0f;
  chirp.duration_s = 0.5f;
  Check(std::strcmp(ReferenceCurveGenerator::ConfigBlocker(chirp),
                    "ref_duration") == 0,
        "reject too-short chirp duration");

  chirp.duration_s = 10.0f;
  Check(ReferenceCurveGenerator::ConfigBlocker(chirp) == nullptr,
        "accept valid chirp velocity config");
  Near(ReferenceCurveGenerator::PeakVelocity(chirp), 5.0f, 1e-5f,
       "velocity peak combines abs(bias) + amplitude");
}

void TestSinePositionSoftStartAndDerivatives() {
  ReferenceCurveGenerator gen;
  ReferenceCurveConfig cfg;
  cfg.kind = ReferenceCurveKind::kSine;
  cfg.mode = ReferenceCurveMode::kPosition;
  cfg.amplitude = 0.5f;
  cfg.freq_hz = 1.0f;
  cfg.ramp_s = 0.4f;
  gen.Start(cfg);
  Check(gen.active(), "generator becomes active");

  constexpr float kDt = 0.001f;
  auto prev = gen.Step(kDt);
  Check(!prev.in_steady && std::abs(prev.position_turns) < 1e-4f &&
            std::abs(prev.velocity_turns_s) < 2e-3f,
        "Hann soft-start keeps initial position and velocity near zero");

  float max_vel = 0.0f;
  for (int i = 2; i <= 2000; ++i) {
    const auto pt = gen.Step(kDt);
    // 用相邻两拍验证位置导数≈速度、速度导数≈加速度。
    const float fd_vel = (pt.position_turns - prev.position_turns) / kDt;
    const float avg_vel = 0.5f * (pt.velocity_turns_s + prev.velocity_turns_s);
    Near(fd_vel, avg_vel, 2e-3f, "sine position derivative matches velocity");
    // 汉宁窗在 t = ramp_s 处二阶导存在有限跳变（w'' 从 -0.5 k² 跃迁至
    // 0），跳过该单步跨越点。
    if (pt.in_steady == prev.in_steady) {
      const float fd_acc = (pt.velocity_turns_s - prev.velocity_turns_s) / kDt;
      const float avg_acc =
          0.5f * (pt.acceleration_turns_s2 + prev.acceleration_turns_s2);
      Near(fd_acc, avg_acc, 2e-2f,
           "sine velocity derivative matches acceleration");
    }
    max_vel = std::max(max_vel, std::abs(pt.velocity_turns_s));
    if (i == 395) {
      Check(!pt.in_steady, "remains in soft-start before ramp_s");
    }
    if (i == 402) {
      Check(pt.in_steady, "enters steady state after ramp_s");
    }
    prev = pt;
  }
  Near(max_vel, ReferenceCurveGenerator::PeakVelocity(cfg), 5e-3f,
       "steady sine peak velocity matches formula");
}

void TestTrianglePositionSmoothCorners() {
  ReferenceCurveGenerator gen;
  ReferenceCurveConfig cfg;
  cfg.kind = ReferenceCurveKind::kTriangle;
  cfg.mode = ReferenceCurveMode::kPosition;
  cfg.amplitude = 0.4f;
  cfg.freq_hz = 0.5f;
  cfg.ramp_s = 0.4f;
  gen.Start(cfg);

  constexpr float kDt = 0.001f;
  auto prev = gen.Step(kDt);
  float max_pos = 0.0f;
  for (int i = 2; i <= 3000; ++i) {
    const auto pt = gen.Step(kDt);
    const float fd_vel = (pt.position_turns - prev.position_turns) / kDt;
    const float avg_vel = 0.5f * (pt.velocity_turns_s + prev.velocity_turns_s);
    Near(fd_vel, avg_vel, 3e-3f,
         "trapezoid-velocity triangle position derivative matches velocity");
    max_pos = std::max(max_pos, std::abs(pt.position_turns));
    prev = pt;
  }
  Near(max_pos, cfg.amplitude, 2e-3f,
       "trapezoid-velocity triangle reaches configured peak amplitude");
}

void TestChirpContinuityAndWrap() {
  ReferenceCurveGenerator gen;
  ReferenceCurveConfig cfg;
  cfg.kind = ReferenceCurveKind::kChirp;
  cfg.mode = ReferenceCurveMode::kPosition;
  cfg.amplitude = 0.12f;
  cfg.start_hz = 0.2f;
  cfg.end_hz = 3.0f;
  cfg.duration_s = 2.0f;
  cfg.ramp_s = 0.4f;
  gen.Start(cfg);

  constexpr float kDt = 0.001f;
  auto prev = gen.Step(kDt);
  float hz_before_end = 0.0f;
  float hz_after_end = 0.0f;
  for (int i = 2; i <= 3000; ++i) {
    const auto pt = gen.Step(kDt);
    const float fd_vel = (pt.position_turns - prev.position_turns) / kDt;
    const float avg_vel = 0.5f * (pt.velocity_turns_s + prev.velocity_turns_s);
    Near(fd_vel, avg_vel, 5e-3f,
         "chirp remains continuous across duration_s transition");
    if (i == 1999) {
      hz_before_end = pt.instant_hz;
    }
    if (i == 2005) {
      hz_after_end = pt.instant_hz;
    }
    prev = pt;
  }
  Check(hz_before_end > 2.95f && std::abs(hz_after_end - 3.0f) < 1e-5f,
        "chirp holds end_hz smoothly after duration_s");

  // 验证长时运行相位回绕：连续运行 600 s 仍保持期望正弦幅值与平滑导数。
  ReferenceCurveConfig long_cfg;
  long_cfg.kind = ReferenceCurveKind::kSine;
  long_cfg.mode = ReferenceCurveMode::kVelocity;
  long_cfg.amplitude = 2.0f;
  long_cfg.bias = 3.0f;
  long_cfg.freq_hz = 2.0f;
  long_cfg.ramp_s = 0.4f;
  gen.Start(long_cfg);
  for (int i = 0; i < 600000; ++i) {
    prev = gen.Step(kDt);
  }
  const auto next = gen.Step(kDt);
  Near((next.velocity_turns_s - prev.velocity_turns_s) / kDt,
       0.5f * (next.acceleration_turns_s2 + prev.acceleration_turns_s2), 5e-2f,
       "long run keeps phase accuracy without float time drift");
}

void TestInlineTrigMatchesLibmAndLargeDtWrap() {
  ReferenceCurveGenerator gen;
  ReferenceCurveConfig cfg;
  cfg.kind = ReferenceCurveKind::kSine;
  cfg.mode = ReferenceCurveMode::kPosition;
  cfg.amplitude = 0.75f;
  cfg.freq_hz = 2.5f;
  cfg.ramp_s = 0.4f;
  gen.Start(cfg);

  constexpr float kDt = 0.001f;
  float t = 0.0f;
  float u = 0.0f;
  for (int i = 1; i <= 1000; ++i) {
    const auto pt = gen.Step(kDt);
    t += kDt;
    u += cfg.freq_hz * kDt;
    if (u >= 1.0f) {
      u -= 1.0f;
    }
    const float omega = ReferenceCurveGenerator::kTwoPi * cfg.freq_hz;
    const float phi = ReferenceCurveGenerator::kTwoPi * u;
    const float s = std::sin(phi);
    const float c = std::cos(phi);
    const float g = cfg.amplitude * s;
    const float gd = cfg.amplitude * omega * c;
    const float gdd = -cfg.amplitude * omega * omega * s;
    float w = 1.0f;
    float wd = 0.0f;
    float wdd = 0.0f;
    if (t < cfg.ramp_s) {
      const float k = ReferenceCurveGenerator::kPi / cfg.ramp_s;
      w = 0.5f * (1.0f - std::cos(k * t));
      wd = 0.5f * k * std::sin(k * t);
      wdd = 0.5f * k * k * std::cos(k * t);
    }
    Near(pt.position_turns, w * g, 1e-6f,
         "inline trig sine position matches std::sin/cos");
    Near(pt.velocity_turns_s, wd * g + w * gd, 2e-5f,
         "inline trig sine velocity matches std::sin/cos");
    Near(pt.acceleration_turns_s2, wdd * g + 2.0f * wd * gd + w * gdd, 5e-4f,
         "inline trig sine acceleration matches std::sin/cos");
  }

  // 验证单步跨越多周期（dphase >= 2.0）时相位回绕仍落回期望解析相位。
  cfg.ramp_s = 0.0f;
  cfg.freq_hz = 10.0f;
  gen.Start(cfg);
  const auto jump = gen.Step(0.225f);  // 2.25 个周期 -> 相位 0.25 -> sin = +1
  Near(jump.position_turns, cfg.amplitude, 1e-5f,
       "multi-cycle dt step wraps phase accurately");
}

bool Same(const phasechord::ReferenceCurvePoint& x,
          const phasechord::ReferenceCurvePoint& y) {
  // 逐字段精确比较：派生值若在 Start() 时算错，后续每拍都会偏离。
  return x.position_turns == y.position_turns &&
         x.velocity_turns_s == y.velocity_turns_s &&
         x.acceleration_turns_s2 == y.acceleration_turns_s2 &&
         x.instant_hz == y.instant_hz && x.in_steady == y.in_steady;
}

void TestZeroRampKeepsFloatingEnvironmentClean() {
  for (const auto kind :
       {ReferenceCurveKind::kSine, ReferenceCurveKind::kTriangle,
        ReferenceCurveKind::kChirp}) {
    for (const auto mode :
         {ReferenceCurveMode::kPosition, ReferenceCurveMode::kVelocity}) {
      ReferenceCurveConfig cfg;
      cfg.kind = kind;
      cfg.mode = mode;
      cfg.amplitude = 0.5f;
      cfg.ramp_s = 0.0f;
      Check(ReferenceCurveGenerator::ConfigBlocker(cfg) == nullptr,
            "zero ramp is a valid config");

      ReferenceCurveGenerator gen;
      Check(std::feclearexcept(FE_ALL_EXCEPT) == 0,
            "clear floating exceptions before zero-ramp Start");
      gen.Start(cfg);
      Check(gen.active(), "zero-ramp config becomes active");
      // 未使用的派生值也不能除零；仅检查采样点会漏掉 Start() 的异常。
      Check(std::fetestexcept(FE_DIVBYZERO | FE_INVALID | FE_OVERFLOW) == 0,
            "zero-ramp Start avoids floating exceptions");
      const auto pt = gen.Step(0.0f);
      Check(pt.in_steady && std::isfinite(pt.position_turns) &&
                std::isfinite(pt.velocity_turns_s) &&
                std::isfinite(pt.acceleration_turns_s2),
            "zero ramp starts with finite steady output");
      Check(std::fetestexcept(FE_DIVBYZERO | FE_INVALID | FE_OVERFLOW) == 0,
            "zero-ramp Step avoids floating exceptions");
    }
  }
}

void TestTriangleVelocitySkipsPositionDerived() {
  ReferenceCurveConfig cfg;
  cfg.kind = ReferenceCurveKind::kTriangle;
  cfg.mode = ReferenceCurveMode::kVelocity;
  cfg.amplitude = std::numeric_limits<float>::max() / 8.0f;
  cfg.freq_hz = 1.0f;
  Check(ReferenceCurveGenerator::ConfigBlocker(cfg) == nullptr,
        "large triangle velocity amplitude is valid");

  ReferenceCurveGenerator gen;
  Check(std::feclearexcept(FE_ALL_EXCEPT) == 0,
        "clear floating exceptions before triangle velocity Start");
  gen.Start(cfg);
  // 该幅值的速度参考与导数有限，未使用的位置圆角加速度却会溢出。
  Check(std::fetestexcept(FE_DIVBYZERO | FE_INVALID | FE_OVERFLOW) == 0,
        "triangle velocity Start skips unused overflowing position values");
  const auto pt = gen.Step(1.0f);
  Check(pt.in_steady && pt.position_turns == 0.0f &&
            std::isfinite(pt.velocity_turns_s) &&
            std::isfinite(pt.acceleration_turns_s2),
        "large triangle velocity amplitude has finite steady output");
  Check(std::fetestexcept(FE_DIVBYZERO | FE_INVALID | FE_OVERFLOW) == 0,
        "large triangle velocity Step avoids floating exceptions");
}

void TestDerivedRefreshOnStart() {
  ReferenceCurveConfig chirp;
  chirp.kind = ReferenceCurveKind::kChirp;
  chirp.mode = ReferenceCurveMode::kPosition;
  chirp.amplitude = 0.12f;
  chirp.start_hz = 0.2f;
  chirp.end_hz = 3.0f;
  chirp.duration_s = 1.0f;
  chirp.ramp_s = 0.2f;
  ReferenceCurveConfig tri;
  tri.kind = ReferenceCurveKind::kTriangle;
  tri.mode = ReferenceCurveMode::kVelocity;
  tri.amplitude = 0.4f;
  tri.freq_hz = 0.5f;
  tri.bias = 0.3f;
  tri.ramp_s = 0.2f;

  ReferenceCurveGenerator reused, fresh;
  // 先跑另一条曲线，再启动扫频：缓存须按新配置重建，而不是沿用三角波的分界值。
  reused.Start(tri);
  for (int i = 0; i < 700; ++i) reused.Step(0.001f);
  reused.Start(chirp);
  fresh.Start(chirp);
  for (int i = 0; i < 3000; ++i) {
    Check(Same(reused.Step(0.001f), fresh.Step(0.001f)),
          "chirp derived values refresh on Start");
  }

  // 切回三角波，覆盖周期、四个圆角分界和匀速段速度（位置与速度两种模式）。
  for (const auto mode :
       {ReferenceCurveMode::kPosition, ReferenceCurveMode::kVelocity}) {
    chirp.mode = mode;
    tri.mode = mode;
    reused.Start(chirp);
    for (int i = 0; i < 900; ++i) reused.Step(0.001f);
    reused.Start(tri);
    fresh.Start(tri);
    for (int i = 0; i < 2000; ++i) {
      Check(Same(reused.Step(0.001f), fresh.Step(0.001f)),
            "triangle derived values refresh on Start");
    }
  }
  // 非法配置不激活，也不使用可能残留的派生值。
  chirp.start_hz = 3.0f;
  reused.Start(chirp);
  const auto zero = reused.Step(0.001f);
  Check(!reused.active() && zero.position_turns == 0.0f &&
            zero.velocity_turns_s == 0.0f &&
            zero.acceleration_turns_s2 == 0.0f && !zero.in_steady,
        "rejected config stays inactive");
}
}  // namespace

int main() {
  TestValidationAndPeaks();
  TestSinePositionSoftStartAndDerivatives();
  TestTrianglePositionSmoothCorners();
  TestChirpContinuityAndWrap();
  TestInlineTrigMatchesLibmAndLargeDtWrap();
  TestZeroRampKeepsFloatingEnvironmentClean();
  TestTriangleVelocitySkipsPositionDerived();
  TestDerivedRefreshOnStart();
  return 0;
}
