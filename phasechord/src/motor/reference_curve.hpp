/** @file reference_curve.hpp
 *  @brief 1 kHz
 * 外环参考曲线发生器（正弦、梯形速度三角、线性扫频），纯单精度逻辑，不访问硬件。
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace phasechord {

/** 外环周期/扫频参考曲线波形类型。 */
enum class ReferenceCurveKind : std::uint8_t {
  kNone = 0,
  kSine = 1,
  kTriangle = 2,
  kChirp = 3,
};

/** 参考曲线的作用目标：位置闭环跟踪或直接速度跟踪。 */
enum class ReferenceCurveMode : std::uint8_t {
  kPosition = 0,
  kVelocity = 1,
};

/** 参考曲线配置。角度单位均为机械圈（turn），频率为 Hz，时长为 s。 */
struct ReferenceCurveConfig {
  ReferenceCurveKind kind = ReferenceCurveKind::kNone;
  ReferenceCurveMode mode = ReferenceCurveMode::kPosition;
  float amplitude = 0.0f;    // 正向幅值（turn 或 turn/s），须为正。
  float freq_hz = 0.5f;      // sine / triangle 固定频率（Hz）。
  float start_hz = 0.2f;     // chirp 起始频率（Hz）。
  float end_hz = 3.0f;       // chirp 终止频率（Hz）。
  float duration_s = 10.0f;  // chirp 线性扫频持续时间（s）。
  float bias = 0.0f;         // velocity 模式直流偏置（turn/s）。
  float ramp_s = 0.4f;       // C² 汉宁软起振时长（s）；0 表示关闭软起振。
};

/** 单拍解析参考曲线采样结果。 */
struct ReferenceCurvePoint {
  float position_turns =
      0.0f;  // 相对起点的位置偏移（turn）；velocity 模式下为 0。
  float velocity_turns_s = 0.0f;  // 解析参考速度（turn/s）。
  float acceleration_turns_s2 =
      0.0f;                 // 解析参考加速度（turn/s²），供惯量前馈使用。
  float instant_hz = 0.0f;  // 当前瞬时频率（Hz）。
  bool in_steady = false;   // 软起振包络已完全进入稳态（w == 1）。
};

/** 生成外环参考曲线及其解析一阶/二阶导数，配 C² 汉宁软起振避免零时刻冲击。
 *
 *  全程仅使用单精度浮点（float）以适配 Cortex-M4F 硬件 FPU；相位按周期归一化到
 *  [0, 1) 回绕，避免长时运行产生大时间乘积精度劣化。
 *  调用方须串行化访问（由控制器在持有控制锁或中断上下文下调用）。 */
class ReferenceCurveGenerator {
 public:
  static constexpr float kPi = 3.1415926536f;
  static constexpr float kTwoPi = 6.2831853072f;
  static constexpr float kDefaultRampS = 0.4f;
  // 位置三角波拐角抛物线过渡占比（全周期内的加速+减速圆角总比例），确保 C¹
  // 速度连续。
  static constexpr float kTriEdgeRatio = 0.2f;
  static constexpr float kMinFreqHz = 0.05f;
  static constexpr float kMaxFreqHz = 15.0f;
  static constexpr float kMinChirpDurationS = 1.0f;
  static constexpr float kMaxChirpDurationS = 60.0f;
  static constexpr float kMaxRampS = 5.0f;
  static constexpr float kMaxPositionAmpTurns = 1000.0f;

  /** 校验参考曲线配置。合法返回 nullptr；否则返回静态阻塞原因字符串。 */
  static const char* ConfigBlocker(const ReferenceCurveConfig& cfg) {
    if (cfg.kind == ReferenceCurveKind::kNone ||
        static_cast<std::uint8_t>(cfg.kind) >
            static_cast<std::uint8_t>(ReferenceCurveKind::kChirp)) {
      return "ref_kind";
    }
    if (static_cast<std::uint8_t>(cfg.mode) >
        static_cast<std::uint8_t>(ReferenceCurveMode::kVelocity)) {
      return "ref_kind";
    }
    if (!std::isfinite(cfg.amplitude) || cfg.amplitude <= 0.0f ||
        (cfg.mode == ReferenceCurveMode::kPosition &&
         cfg.amplitude > kMaxPositionAmpTurns)) {
      return "ref_amp";
    }
    if (!std::isfinite(cfg.bias)) {
      return "ref_bias";
    }
    if (!std::isfinite(cfg.ramp_s) || cfg.ramp_s < 0.0f ||
        cfg.ramp_s > kMaxRampS) {
      return "ref_ramp";
    }
    if (cfg.kind == ReferenceCurveKind::kChirp) {
      if (!std::isfinite(cfg.start_hz) || !std::isfinite(cfg.end_hz) ||
          cfg.start_hz < kMinFreqHz || cfg.start_hz > kMaxFreqHz ||
          cfg.end_hz < kMinFreqHz || cfg.end_hz > kMaxFreqHz) {
        return "ref_freq";
      }
      if (!(cfg.end_hz > cfg.start_hz)) {
        return "ref_chirp_order";
      }
      if (!std::isfinite(cfg.duration_s) ||
          cfg.duration_s < kMinChirpDurationS ||
          cfg.duration_s > kMaxChirpDurationS) {
        return "ref_duration";
      }
    } else {
      if (!std::isfinite(cfg.freq_hz) || cfg.freq_hz < kMinFreqHz ||
          cfg.freq_hz > kMaxFreqHz) {
        return "ref_freq";
      }
    }
    return nullptr;
  }

  /** 计算理论稳态峰值速度绝对值（turn/s）。调用前须保证配置已通过
   * ConfigBlocker。 */
  static float PeakVelocity(const ReferenceCurveConfig& cfg) {
    if (cfg.mode == ReferenceCurveMode::kVelocity) {
      return std::abs(cfg.bias) + cfg.amplitude;
    }
    if (cfg.kind == ReferenceCurveKind::kTriangle) {
      return (4.0f * cfg.freq_hz * cfg.amplitude) /
             (1.0f - 0.5f * kTriEdgeRatio);
    }
    const float f_max = cfg.kind == ReferenceCurveKind::kChirp
                            ? std::max(cfg.start_hz, cfg.end_hz)
                            : cfg.freq_hz;
    return kTwoPi * f_max * cfg.amplitude;
  }

  /** 计算理论稳态峰值加速度绝对值（turn/s²）。调用前须保证配置已通过
   * ConfigBlocker。 */
  static float PeakAcceleration(const ReferenceCurveConfig& cfg) {
    if (cfg.kind == ReferenceCurveKind::kChirp) {
      const float omega_max = kTwoPi * std::max(cfg.start_hz, cfg.end_hz);
      const float sweep_rate = (cfg.end_hz - cfg.start_hz) /
                               std::max(kMinChirpDurationS, cfg.duration_s);
      if (cfg.mode == ReferenceCurveMode::kVelocity) {
        return omega_max * cfg.amplitude;
      }
      return omega_max * omega_max * cfg.amplitude +
             kTwoPi * std::abs(sweep_rate) * cfg.amplitude;
    }
    if (cfg.kind == ReferenceCurveKind::kTriangle) {
      if (cfg.mode == ReferenceCurveMode::kVelocity) {
        return 4.0f * cfg.freq_hz * cfg.amplitude;
      }
      const float period = 1.0f / cfg.freq_hz;
      const float te = (kTriEdgeRatio * period) * 0.25f;
      const float vc =
          (4.0f * cfg.freq_hz * cfg.amplitude) / (1.0f - 0.5f * kTriEdgeRatio);
      return vc / te;
    }
    const float omega = kTwoPi * cfg.freq_hz;
    return cfg.mode == ReferenceCurveMode::kVelocity
               ? omega * cfg.amplitude
               : omega * omega * cfg.amplitude;
  }

  /** 启动参考曲线发生器并清零相位与软起振计时。cfg 须通过 ConfigBlocker 校验。
   */
  void Start(const ReferenceCurveConfig& cfg) {
    config_ = cfg;
    phase_cycles_ = 0.0f;
    elapsed_s_ = 0.0f;
    active_ = ConfigBlocker(cfg) == nullptr;
  }

  /** 关闭参考曲线并清空内部状态。 */
  void Reset() { *this = {}; }

  bool active() const { return active_; }
  const ReferenceCurveConfig& config() const { return config_; }
  float elapsed_s() const { return elapsed_s_; }

  /** 按实际外环节拍 dt（s，须有限且非负）推进一步并返回本拍参考点。
   *  未激活或 dt 非法时返回全零点。 */
  ReferenceCurvePoint Step(float dt) {
    if (!active_ || !std::isfinite(dt) || dt < 0.0f) {
      return {};
    }

    float inst_hz = config_.freq_hz;
    float freq_dot = 0.0f;
    float dphase = 0.0f;
    if (config_.kind == ReferenceCurveKind::kChirp) {
      const float dur = std::max(kMinChirpDurationS, config_.duration_s);
      const float sweep_rate = (config_.end_hz - config_.start_hz) / dur;
      const float t0 = elapsed_s_;
      const float t1 = t0 + dt;
      if (t1 <= dur) {
        const float f0 = config_.start_hz + sweep_rate * t0;
        const float f1 = config_.start_hz + sweep_rate * t1;
        dphase = 0.5f * (f0 + f1) * dt;
        inst_hz = f1;
        freq_dot = sweep_rate;
      } else if (t0 < dur) {
        // 跨越扫频终点时按两段精确积分：先升到 end_hz，再以 end_hz
        // 恒频延续，相位连续无跳变。
        const float f0 = config_.start_hz + sweep_rate * t0;
        const float dt1 = dur - t0;
        const float dt2 = t1 - dur;
        dphase = 0.5f * (f0 + config_.end_hz) * dt1 + config_.end_hz * dt2;
        inst_hz = config_.end_hz;
        freq_dot = 0.0f;
      } else {
        dphase = config_.end_hz * dt;
        inst_hz = config_.end_hz;
        freq_dot = 0.0f;
      }
    } else {
      dphase = config_.freq_hz * dt;
    }

    phase_cycles_ += dphase;
    // 在 1 kHz 延迟外环 ISR 内避免调用 Flash 中的 libm floorf。
    if (phase_cycles_ >= 1.0f) {
      if (phase_cycles_ < 2.0f) {
        phase_cycles_ -= 1.0f;
      } else if (phase_cycles_ < 16777216.0f) {
        phase_cycles_ -=
            static_cast<float>(static_cast<std::uint32_t>(phase_cycles_));
      } else {
        phase_cycles_ = 0.0f;
      }
    }

    const float clamp_elapsed =
        std::max(config_.ramp_s, config_.kind == ReferenceCurveKind::kChirp
                                     ? config_.duration_s
                                     : 0.0f) +
        1.0f;
    elapsed_s_ = std::min(clamp_elapsed, elapsed_s_ + dt);

    const Hann env = EvalHann(elapsed_s_, config_.ramp_s);
    const bool is_vel = config_.mode == ReferenceCurveMode::kVelocity;
    const float amp = config_.amplitude;

    if (config_.kind == ReferenceCurveKind::kTriangle) {
      if (is_vel) {
        const TriVel wave = EvalTriVel(phase_cycles_, config_.freq_hz);
        const float vb = config_.bias + amp * wave.y;
        const float vbd = amp * wave.yd;
        return {0.0f, env.w * vb, env.wd * vb + env.w * vbd, inst_hz,
                env.in_steady};
      }
      const TriPos wave = EvalTriPos(phase_cycles_, amp, config_.freq_hz);
      return {env.w * wave.g, env.wd * wave.g + env.w * wave.gd,
              env.wdd * wave.g + 2.0f * env.wd * wave.gd + env.w * wave.gdd,
              inst_hz, env.in_steady};
    }

    // kSine 与 kChirp 共用内联象限正余弦评估与乘积求导，避免 ISR 内调用 Flash
    // libm。
    const SinCos trig = FastSinCosTurns(phase_cycles_);
    const float sin_p = trig.s;
    const float cos_p = trig.c;
    const float phid = kTwoPi * inst_hz;
    if (is_vel) {
      const float vb = config_.bias + amp * sin_p;
      const float vbd = amp * phid * cos_p;
      return {0.0f, env.w * vb, env.wd * vb + env.w * vbd, inst_hz,
              env.in_steady};
    }
    const float phidd = kTwoPi * freq_dot;
    const float g = amp * sin_p;
    const float gd = amp * phid * cos_p;
    const float gdd = amp * (phidd * cos_p - phid * phid * sin_p);
    return {env.w * g, env.wd * g + env.w * gd,
            env.wdd * g + 2.0f * env.wd * gd + env.w * gdd, inst_hz,
            env.in_steady};
  }

 private:
  struct SinCos {
    float s;
    float c;
  };
  struct Hann {
    float w;
    float wd;
    float wdd;
    bool in_steady;
  };
  struct TriPos {
    float g;
    float gd;
    float gdd;
  };
  struct TriVel {
    float y;
    float yd;
  };

  // 使用纯单精度象限归约与泰勒多项式计算 u∈[0, 1) 圈的正余弦，避免在 1 kHz
  // 外环中断路径中触发 Flash 中的软件 sinf/cosf。
  static SinCos FastSinCosTurns(float u) {
    const int q = static_cast<int>(u * 4.0f + 0.5f);
    const float x = (u - static_cast<float>(q) * 0.25f) * kTwoPi;
    const float x2 = x * x;
    const float s =
        x * (1.0f + x2 * (-0.16666667f +
                          x2 * (0.0083333338f +
                                x2 * (-0.00019841270f + 2.7557319e-6f * x2))));
    const float c =
        1.0f + x2 * (-0.5f + x2 * (0.041666668f + x2 * (-0.0013888889f +
                                                        0.000024801587f * x2)));
    switch (q & 3) {
      case 0:
        return {s, c};
      case 1:
        return {c, -s};
      case 2:
        return {-s, -c};
      default:
        return {-c, s};
    }
  }

  static Hann EvalHann(float t_s, float ramp_s) {
    if (!(ramp_s > 0.0f) || t_s >= ramp_s) {
      return {1.0f, 0.0f, 0.0f, true};
    }
    if (t_s <= 0.0f) {
      const float k = kPi / ramp_s;
      return {0.0f, 0.0f, 0.5f * k * k, false};
    }
    const float k = kPi / ramp_s;
    const SinCos trig = FastSinCosTurns(0.5f * (t_s / ramp_s));
    return {0.5f * (1.0f - trig.c), 0.5f * k * trig.s, 0.5f * k * k * trig.c,
            false};
  }

  static TriPos EvalTriPos(float u, float amp, float freq_hz) {
    const float period = 1.0f / freq_hz;
    const float tau = u * period;
    const float te = (kTriEdgeRatio * period) * 0.25f;
    const float vc = (4.0f * freq_hz * amp) / (1.0f - 0.5f * kTriEdgeRatio);
    const float ac = vc / te;
    const float q1 = 0.25f * period - te;
    const float q2 = 0.25f * period + te;
    const float q3 = 0.75f * period - te;
    const float q4 = 0.75f * period + te;
    if (tau < q1) {
      return {vc * tau, vc, 0.0f};
    }
    if (tau < q2) {
      const float d = tau - q1;
      return {vc * q1 + vc * d - 0.5f * ac * d * d, vc - ac * d, -ac};
    }
    if (tau < q3) {
      const float d = tau - q2;
      return {vc * q1 - vc * d, -vc, 0.0f};
    }
    if (tau < q4) {
      const float d = tau - q3;
      return {-vc * q1 - vc * d + 0.5f * ac * d * d, -vc + ac * d, ac};
    }
    const float d = tau - q4;
    return {-vc * q1 + vc * d, vc, 0.0f};
  }

  static TriVel EvalTriVel(float u, float freq_hz) {
    if (u < 0.25f) {
      return {4.0f * u, 4.0f * freq_hz};
    }
    if (u < 0.75f) {
      return {2.0f - 4.0f * u, -4.0f * freq_hz};
    }
    return {4.0f * u - 4.0f, 4.0f * freq_hz};
  }

  ReferenceCurveConfig config_{};
  float phase_cycles_ = 0.0f;
  float elapsed_s_ = 0.0f;
  bool active_ = false;
};

}  // namespace phasechord
