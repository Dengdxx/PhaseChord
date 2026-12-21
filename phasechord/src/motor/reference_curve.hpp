/** @file reference_curve.hpp
 *  @brief 1 kHz
 * 外环参考曲线发生器（正弦、梯形速度三角、线性扫频），纯单精度逻辑，不访问硬件。
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <type_traits>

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

  /** 仅供调度器快照与原子提交使用的可变相位状态。 */
  struct State {
    float phase_cycles = 0.0f;
    float elapsed_s = 0.0f;
  };

  /** 只依赖配置的派生常量，供延迟外环快照无共享读取。 */
  struct Derived {
    // 软起振时长（s），0 表示关闭。
    float ramp_s = 0.0f;
    // 起振包络复用的 0.5 * pi / ramp_s 与 0.5 * (pi / ramp_s)^2。
    float hann_half_k = 0.0f;
    float hann_half_k_sq = 0.0f;
    // 实际生效的扫频时长（s）与频率斜率（Hz/s）。
    float chirp_duration_s = 0.0f;
    float chirp_sweep_rate = 0.0f;
    // 起振与扫频都结束后仍按每拍推进的时长上限（s）。
    float elapsed_limit_s = 0.0f;
    // 三角波周期（s）与四个圆角分界时刻（s）。
    float triangle_period = 0.0f;
    float triangle_q1 = 0.0f, triangle_q2 = 0.0f, triangle_q3 = 0.0f,
          triangle_q4 = 0.0f;
    // 速度模式匀速段幅值（turn/s），未乘 amp。
    float triangle_velocity = 0.0f;
    // 位置模式匀速段速度（turn/s）与圆角段加速度（turn/s²），已含 amp。
    float triangle_corner_vel = 0.0f;
    float triangle_corner_acc = 0.0f;
  };

 private:
#if defined(__arm__)
  using AliasWord = std::uint32_t __attribute__((__may_alias__));
  // 按 32 位字拷贝 POD 子结构，避免 -Oz/nano libc 的逐字节 memcpy 拖长轴锁临界区。
  static void CopyWords(void* dst, const void* src, std::size_t bytes) {
    auto* d = static_cast<volatile AliasWord*>(dst);
    const auto* s = static_cast<const volatile AliasWord*>(src);
    for (std::size_t i = 0; i < bytes / sizeof(AliasWord); ++i) {
      d[i] = s[i];
    }
  }
#endif

 public:
  /** 锁外预计算好的参考曲线参数与派生常量，供控制锁内 O(1) 启用。 */
  struct Prepared {
    ReferenceCurveConfig config{};
    float peak_velocity = 0.0f;
    bool valid = false;

   private:
    friend class ReferenceCurveGenerator;
    Derived derived{};
  };

  /** 在控制锁外校验 cfg 并预计算峰值速度与派生常量；
   *  成功返回 nullptr，失败时清空 out 并返回静态原因字符串。 */
  static const char* Prepare(const ReferenceCurveConfig& cfg, Prepared& out) {
    out = {};
    if (const char* reason = ConfigBlocker(cfg)) {
      return reason;
    }
    out.config = cfg;
    out.peak_velocity = PeakVelocity(cfg);
    out.derived = BuildDerived(cfg);
    out.valid = true;
    return nullptr;
  }

  /** 应用已通过 Prepare 的参数并清零相位，不在锁内执行校验或浮点除法。 */
  void ApplyPrepared(const Prepared& prepared) {
    if (!prepared.valid) {
      Reset();
      return;
    }
#if defined(__arm__)
    static_assert(std::is_trivially_copyable_v<ReferenceCurveConfig>);
    static_assert(std::is_trivially_copyable_v<Derived>);
    static_assert(sizeof(config_) % sizeof(AliasWord) == 0);
    static_assert(sizeof(derived_) % sizeof(AliasWord) == 0);
    static_assert(alignof(ReferenceCurveConfig) >= alignof(AliasWord));
    static_assert(alignof(Derived) >= alignof(AliasWord));
    CopyWords(&config_, &prepared.config, sizeof(config_));
    CopyWords(&derived_, &prepared.derived, sizeof(derived_));
#else
    config_ = prepared.config;
    derived_ = prepared.derived;
#endif
    phase_cycles_ = 0.0f;
    elapsed_s_ = 0.0f;
    active_ = true;
  }

  /** 启动参考曲线发生器并清零相位与软起振计时。cfg 须通过 ConfigBlocker 校验。
   */
  void Start(const ReferenceCurveConfig& cfg) {
    Prepared prepared{};
    if (Prepare(cfg, prepared) == nullptr) {
      ApplyPrepared(prepared);
    } else {
      config_ = cfg;
      phase_cycles_ = 0.0f;
      elapsed_s_ = 0.0f;
      derived_ = Derived{};
      active_ = false;
    }
  }

  /** 关闭参考曲线并清空内部状态。 */
  void Reset() {
    // 空闲时已处于零状态，跳过无谓清零；避免 *this = {}
    // 对派生缓存做大块字节清零。
    if (!active_ && elapsed_s_ == 0.0f &&
        config_.kind == ReferenceCurveKind::kNone) {
      return;
    }
    active_ = false;
    phase_cycles_ = 0.0f;
    elapsed_s_ = 0.0f;
    config_ = {};
  }

  bool active() const { return active_; }
  const ReferenceCurveConfig& config() const { return config_; }
  const Derived& derived() const { return derived_; }
  float elapsed_s() const { return elapsed_s_; }
  State CaptureState() const { return {phase_cycles_, elapsed_s_}; }
  void CommitState(const State& state) {
    phase_cycles_ = state.phase_cycles;
    elapsed_s_ = state.elapsed_s;
  }

  /** 无副作用推进一份参考曲线状态快照，仅读取传入的配置与派生常量快照。
   *  dt 非法时返回全零点且不修改 state。 */
  static ReferenceCurvePoint EvaluateStep(float dt,
                                          const ReferenceCurveConfig& cfg,
                                          const Derived& derived,
                                          State& state) {
    if (!std::isfinite(dt) || dt < 0.0f) {
      return {};
    }

    float inst_hz = cfg.freq_hz;
    float freq_dot = 0.0f;
    float dphase = 0.0f;
    if (cfg.kind == ReferenceCurveKind::kChirp) {
      const float dur = derived.chirp_duration_s;
      const float sweep_rate = derived.chirp_sweep_rate;
      const float t0 = state.elapsed_s;
      const float t1 = t0 + dt;
      if (t1 <= dur) {
        const float f0 = cfg.start_hz + sweep_rate * t0;
        const float f1 = cfg.start_hz + sweep_rate * t1;
        dphase = 0.5f * (f0 + f1) * dt;
        inst_hz = f1;
        freq_dot = sweep_rate;
      } else if (t0 < dur) {
        // 跨越扫频终点时按两段精确积分：先升到 end_hz，再以 end_hz
        // 恒频延续，相位连续无跳变。
        const float f0 = cfg.start_hz + sweep_rate * t0;
        const float dt1 = dur - t0;
        const float dt2 = t1 - dur;
        dphase = 0.5f * (f0 + cfg.end_hz) * dt1 + cfg.end_hz * dt2;
        inst_hz = cfg.end_hz;
        freq_dot = 0.0f;
      } else {
        dphase = cfg.end_hz * dt;
        inst_hz = cfg.end_hz;
        freq_dot = 0.0f;
      }
    } else {
      dphase = cfg.freq_hz * dt;
    }

    state.phase_cycles += dphase;
    // 在 1 kHz 延迟外环 ISR 内避免调用 Flash 中的 libm floorf。
    if (state.phase_cycles >= 1.0f) {
      if (state.phase_cycles < 2.0f) {
        state.phase_cycles -= 1.0f;
      } else if (state.phase_cycles < 16777216.0f) {
        state.phase_cycles -=
            static_cast<float>(static_cast<std::uint32_t>(state.phase_cycles));
      } else {
        state.phase_cycles = 0.0f;
      }
    }

    const float clamp_elapsed = derived.elapsed_limit_s;
    state.elapsed_s = std::min(clamp_elapsed, state.elapsed_s + dt);

    const Hann env = EvalHann(derived, state.elapsed_s);
    const bool is_vel = cfg.mode == ReferenceCurveMode::kVelocity;
    const float amp = cfg.amplitude;

    if (cfg.kind == ReferenceCurveKind::kTriangle) {
      if (is_vel) {
        const TriVel wave = EvalTriVel(derived, state.phase_cycles);
        const float vb = cfg.bias + amp * wave.y;
        const float vbd = amp * wave.yd;
        return {0.0f, env.w * vb, env.wd * vb + env.w * vbd, inst_hz,
                env.in_steady};
      }
      const TriPos wave = EvalTriPos(derived, state.phase_cycles);
      return {env.w * wave.g, env.wd * wave.g + env.w * wave.gd,
              env.wdd * wave.g + 2.0f * env.wd * wave.gd + env.w * wave.gdd,
              inst_hz, env.in_steady};
    }

    // kSine 与 kChirp 共用内联象限正余弦评估与乘积求导，避免 ISR 内调用 Flash
    // libm。
    const SinCos trig = FastSinCosTurns(state.phase_cycles);
    const float sin_p = trig.s;
    const float cos_p = trig.c;
    const float phid = kTwoPi * inst_hz;
    if (is_vel) {
      const float vb = cfg.bias + amp * sin_p;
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

  /** 无副作用推进一份参考曲线状态快照；只读 Start() 写入的派生常量。
   *  调用方须保证期间未再次调用 Start()；dt 非法时返回全零点且不修改 state。
   */
  ReferenceCurvePoint EvaluateStep(float dt, const ReferenceCurveConfig& cfg,
                                   State& state) const {
    return EvaluateStep(dt, cfg, derived_, state);
  }

  /** 按实际外环节拍 dt（s，须有限且非负）推进一步并返回本拍参考点。
   *  未激活或 dt 非法时返回全零点。 */
  ReferenceCurvePoint Step(float dt) {
    if (!active_) {
      return {};
    }
    State state = CaptureState();
    const ReferenceCurvePoint point = EvaluateStep(dt, config_, state);
    if (std::isfinite(dt) && dt >= 0.0f) {
      CommitState(state);
    }
    return point;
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

  static Derived BuildDerived(const ReferenceCurveConfig& cfg) {
    Derived derived{};
    derived.ramp_s = cfg.ramp_s;
    if (cfg.ramp_s > 0.0f) {
      const float k = kPi / cfg.ramp_s;
      derived.hann_half_k = 0.5f * k;
      derived.hann_half_k_sq = 0.5f * k * k;
    }
    if (cfg.kind == ReferenceCurveKind::kChirp) {
      derived.chirp_duration_s = std::max(kMinChirpDurationS, cfg.duration_s);
      derived.chirp_sweep_rate =
          (cfg.end_hz - cfg.start_hz) / derived.chirp_duration_s;
    }
    if (cfg.kind == ReferenceCurveKind::kTriangle) {
      if (cfg.mode == ReferenceCurveMode::kVelocity) {
        derived.triangle_velocity = 4.0f * cfg.freq_hz;
      } else {
        const float period = 1.0f / cfg.freq_hz;
        const float edge_s = (kTriEdgeRatio * period) * 0.25f;
        derived.triangle_period = period;
        derived.triangle_corner_vel = (4.0f * cfg.freq_hz * cfg.amplitude) /
                                      (1.0f - 0.5f * kTriEdgeRatio);
        derived.triangle_corner_acc = derived.triangle_corner_vel / edge_s;
        derived.triangle_q1 = 0.25f * period - edge_s;
        derived.triangle_q2 = 0.25f * period + edge_s;
        derived.triangle_q3 = 0.75f * period - edge_s;
        derived.triangle_q4 = 0.75f * period + edge_s;
      }
    }
    derived.elapsed_limit_s =
        std::max(cfg.ramp_s,
                 cfg.kind == ReferenceCurveKind::kChirp ? cfg.duration_s
                                                        : 0.0f) +
        1.0f;
    return derived;
  }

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

  static Hann EvalHann(const Derived& d, float t_s) {
    if (!(d.ramp_s > 0.0f) || t_s >= d.ramp_s) {
      return {1.0f, 0.0f, 0.0f, true};
    }
    if (t_s <= 0.0f) {
      return {0.0f, 0.0f, d.hann_half_k_sq, false};
    }
    const SinCos trig = FastSinCosTurns(0.5f * (t_s / d.ramp_s));
    return {0.5f * (1.0f - trig.c), d.hann_half_k * trig.s,
            d.hann_half_k_sq * trig.c, false};
  }

  static TriPos EvalTriPos(const Derived& d, float u) {
    const float tau = u * d.triangle_period;
    if (tau < d.triangle_q1) {
      return {d.triangle_corner_vel * tau, d.triangle_corner_vel, 0.0f};
    }
    if (tau < d.triangle_q2) {
      const float x = tau - d.triangle_q1;
      return {d.triangle_corner_vel * d.triangle_q1 +
                  d.triangle_corner_vel * x -
                  0.5f * d.triangle_corner_acc * x * x,
              d.triangle_corner_vel - d.triangle_corner_acc * x,
              -d.triangle_corner_acc};
    }
    if (tau < d.triangle_q3) {
      const float x = tau - d.triangle_q2;
      return {d.triangle_corner_vel * d.triangle_q1 - d.triangle_corner_vel * x,
              -d.triangle_corner_vel, 0.0f};
    }
    if (tau < d.triangle_q4) {
      const float x = tau - d.triangle_q3;
      return {-d.triangle_corner_vel * d.triangle_q1 -
                  d.triangle_corner_vel * x +
                  0.5f * d.triangle_corner_acc * x * x,
              -d.triangle_corner_vel + d.triangle_corner_acc * x,
              d.triangle_corner_acc};
    }
    const float x = tau - d.triangle_q4;
    return {-d.triangle_corner_vel * d.triangle_q1 + d.triangle_corner_vel * x,
            d.triangle_corner_vel, 0.0f};
  }

  static TriVel EvalTriVel(const Derived& d, float u) {
    if (u < 0.25f) {
      return {4.0f * u, d.triangle_velocity};
    }
    if (u < 0.75f) {
      return {2.0f - 4.0f * u, -d.triangle_velocity};
    }
    return {4.0f * u - 4.0f, d.triangle_velocity};
  }

  ReferenceCurveConfig config_{};
  Derived derived_{};
  float phase_cycles_ = 0.0f;
  float elapsed_s_ = 0.0f;
  bool active_ = false;
};

}  // namespace phasechord
