/** @file tone.hpp
 *  @brief 音频注入用的整数相位累加多通道单音发生器，纯逻辑，不访问硬件。
 */

#pragma once

#include <cstdint>

namespace phasechord {

/** 生成沿 q 轴注入的定时长正弦电压，各通道独立计时并带线性起音和释放包络，
 * 输出求和。
 *
 * 调用方须串行化访问：固件前台在控制锁内调用 Start、Stop、Reset 和各查询，
 * 快环每拍调用 Step。参数范围由轴层在受理时校验，本类不重复检查。*/
class ToneGenerator {
 public:
  static constexpr unsigned kChannels = 4;

  /** 锁外预计算好的单音步进参数，供控制锁内无除法启用。 */
  struct Prepared {
    std::uint32_t increment = 0;
    std::uint32_t remaining_steps = 0;
    float frequency_hz = 0.0f;
    float amplitude_v = 0.0f;
    float inv_envelope_steps = 0.0f;
  };

  /** 预计算单音步进参数，不含硬件或状态访问。 */
  static Prepared Prepare(float frequency_hz, float amplitude_v,
                          std::uint32_t duration_ms, float sample_hz) {
    Prepared p;
    p.increment = static_cast<std::uint32_t>(
        frequency_hz / sample_hz * 4294967296.0f + 0.5f);
    p.remaining_steps = static_cast<std::uint32_t>(
        static_cast<float>(duration_ms) * 0.001f * sample_hz + 0.5f);
    p.frequency_hz = frequency_hz;
    p.amplitude_v = amplitude_v;
    p.inv_envelope_steps = 1.0f / (kEnvelopeS * sample_hz);
    return p;
  }

  /** 应用已通过 Prepare 计算的参数，不在控制锁内执行浮点除法。 */
  void ApplyPrepared(unsigned channel, const Prepared& p) {
    auto& c = channels_[channel];
    if (!c.active) {
      c.phase = 0;
    }
    c.increment = p.increment;
    c.frequency_hz = p.frequency_hz;
    c.target_v = p.amplitude_v;
    // 步长按新旧幅值的较大者取，
    // 改写成更小的幅值后过渡和释放仍在约 2 ms 内完成。
    c.envelope_step_v = (c.level_v > p.amplitude_v ? c.level_v : p.amplitude_v) *
                        p.inv_envelope_steps;
    c.remaining_steps = p.remaining_steps;
    c.active = active_ = true;
  }

  /** 开始或改写一个通道的音。channel 须小于 kChannels，
   * frequency_hz 须在 (0, sample_hz / 2) 内，amplitude_v 须为正，
   * duration_ms 不超过 10000，sample_hz 为 Step 的实际调用频率。
   * 通道静音时从正弦过零起音；正在发声时保留相位和当前包络，避免电压阶跃。 */
  void Start(unsigned channel, float frequency_hz, float amplitude_v,
             std::uint32_t duration_ms, float sample_hz) {
    ApplyPrepared(channel,
                  Prepare(frequency_hz, amplitude_v, duration_ms, sample_hz));
  }
  // 提前结束全部通道：已在发声的通道走释放至零，尚未输出幅值的通道直接结束。
  void Stop() {
    bool any = false;
    for (auto& c : channels_) {
      c.target_v = 0.0f;
      c.remaining_steps = 0;
      if (c.level_v == 0.0f) {
        c.active = false;
      }
      any |= c.active;
    }
    active_ = any;
  }
  // 立即静音，不走释放。用于关桥、故障和停机。
  void Reset() {
    if (!active_) {
      return;
    }
    // 仅清激活与包络字段，避免 *this = {} 触发整块字节清零拖长临界区与 ISR。
    active_ = false;
    for (auto& c : channels_) {
      c.active = false;
      c.remaining_steps = 0;
      c.level_v = 0.0f;
      c.target_v = 0.0f;
    }
  }
  // 任一通道在发声或释放。
  bool active() const { return active_; }
  // 通道此刻起可能输出的最大幅值（V）：当前包络与目标的较大者，未激活时为 0。
  float amplitude_v(unsigned channel) const {
    const auto& c = channels_[channel];
    if (!c.active) {
      return 0.0f;
    }
    return c.level_v > c.target_v ? c.level_v : c.target_v;
  }
  // 通道最近一次 Start 的频率（Hz）；仅在 amplitude_v 非零时有意义。
  float frequency_hz(unsigned channel) const {
    return channels_[channel].frequency_hz;
  }

  /** 返回本拍各通道之和的 q 轴电压（V）并推进一拍；全部未激活时返回 0。
   * 静音快路径内联进 CCMRAM 采样钩子，未发声时零 Flash 访问；
   * 仅在通道激活时调用位于 Flash 的 StepActive()，不占用黄金 CCMRAM。 */
#if defined(__arm__)
  [[gnu::always_inline]]
#endif
  float Step() {
    if (!active_) {
      return 0.0f;
    }
    return StepActive();
  }

 private:
  struct Channel {
    std::uint32_t phase = 0;  // 2³² 对应一个周期，高 6 位为波表索引。
    std::uint32_t increment = 0;
    std::uint32_t remaining_steps = 0;  // 距开始释放的拍数；0 表示已在释放。
    float level_v = 0.0f;               // 当前包络幅值，V。
    float target_v = 0.0f;
    float envelope_step_v = 0.0f;  // 包络每拍变化量，V。
    float frequency_hz = 0.0f;     // 仅供前台核对限值，快环不读。
    bool active = false;
  };
  static constexpr float kEnvelopeS = 0.002f;  // 起音和释放时长，抑制咔哒声。
  // 64 点整周期正弦，仅在 StepActive() 激活发声时查表，
  // 留在 Flash .rodata 以释放 DMA-SRAM。
  static constexpr float kSine[64] = {
      0.0f,          0.0980171403f,  0.195090322f,  0.290284677f,
      0.382683432f,  0.471396737f,   0.555570233f,  0.634393284f,
      0.707106781f,  0.773010453f,   0.831469612f,  0.881921264f,
      0.923879533f,  0.956940336f,   0.98078528f,   0.995184727f,
      1.0f,          0.995184727f,   0.98078528f,   0.956940336f,
      0.923879533f,  0.881921264f,   0.831469612f,  0.773010453f,
      0.707106781f,  0.634393284f,   0.555570233f,  0.471396737f,
      0.382683432f,  0.290284677f,   0.195090322f,  0.0980171403f,
      0.0f,          -0.0980171403f, -0.195090322f, -0.290284677f,
      -0.382683432f, -0.471396737f,  -0.555570233f, -0.634393284f,
      -0.707106781f, -0.773010453f,  -0.831469612f, -0.881921264f,
      -0.923879533f, -0.956940336f,  -0.98078528f,  -0.995184727f,
      -1.0f,         -0.995184727f,  -0.98078528f,  -0.956940336f,
      -0.923879533f, -0.881921264f,  -0.831469612f, -0.773010453f,
      -0.707106781f, -0.634393284f,  -0.555570233f, -0.471396737f,
      -0.382683432f, -0.290284677f,  -0.195090322f, -0.0980171403f,
  };

  Channel channels_[kChannels]{};
  bool active_ = false;

  /** 发声激活期间的波表合成、包络推进与到期停音，留在 Flash 执行。 */
#if defined(__arm__)
  [[gnu::noinline]]
#endif
  float StepActive() {
    float output_v = 0.0f;
    bool any = false;
    for (auto& c : channels_) {
      if (!c.active) {
        continue;
      }
      output_v += c.level_v * kSine[c.phase >> 26];
      c.phase += c.increment;  // 依靠无符号溢出回绕。
      if (c.remaining_steps != 0 && --c.remaining_steps == 0) {
        c.target_v = 0.0f;
      }
      const float error_v = c.target_v - c.level_v;
      if (error_v > c.envelope_step_v) {
        c.level_v += c.envelope_step_v;
      } else if (error_v < -c.envelope_step_v) {
        c.level_v -= c.envelope_step_v;
      } else {
        c.level_v = c.target_v;
        c.active = c.target_v != 0.0f;
      }
      any |= c.active;
    }
    active_ = any;
    return output_v;
  }
};

}  // namespace phasechord
