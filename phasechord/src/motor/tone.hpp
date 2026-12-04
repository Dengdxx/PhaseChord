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

  /** 开始或改写一个通道的音。channel 须小于 kChannels，
   * frequency_hz 须在 (0, sample_hz / 2) 内，amplitude_v 须为正，
   * duration_ms 不超过 10000，sample_hz 为 Step 的实际调用频率。
   * 通道静音时从正弦过零起音；正在发声时保留相位和当前包络，避免电压阶跃。 */
  void Start(unsigned channel, float frequency_hz, float amplitude_v,
             std::uint32_t duration_ms, float sample_hz) {
    auto& c = channels_[channel];
    if (!c.active) {
      c.phase = 0;
    }
    c.increment = static_cast<std::uint32_t>(
        frequency_hz / sample_hz * 4294967296.0f + 0.5f);
    c.frequency_hz = frequency_hz;
    c.target_v = amplitude_v;
    // 步长按新旧幅值的较大者取，
    // 改写成更小的幅值后过渡和释放仍在约 2 ms 内完成。
    c.envelope_step_v = (c.level_v > amplitude_v ? c.level_v : amplitude_v) /
                        (kEnvelopeS * sample_hz);
    c.remaining_steps = static_cast<std::uint32_t>(
        static_cast<float>(duration_ms) * 0.001f * sample_hz + 0.5f);
    c.active = active_ = true;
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
  void Reset() { *this = {}; }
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
   * 每个激活通道只有查表、乘加和比较。Release 须融合进 SRAM 采样钩子；
   * 仅靠类内定义的隐式 inline，LTO 仍会把它留成 Flash 里的独立函数。 */
#if defined(__arm__)
  [[gnu::always_inline]]
#endif
  float Step() {
    if (!active_) {
      return 0.0f;
    }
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
  // 64 点整周期正弦，快环查表不得读 Flash。去掉 const 不够：
  // LTO 证明它无人改写后仍会放进只读段，所以在目标板上指定 .data 下的段名，
  // 由链接脚本放进 SRAM。
  // 运行期不得改写。
#if defined(__arm__)
  [[gnu::section(".data.phasechord_tone_sine")]]
#endif
  static inline float kSine[64] = {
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
};

}  // namespace phasechord
