/** @file audio_stream.hpp
 *  @brief 快环 SRAM 无锁音频样本环形缓冲、Q16 线性重采样与连续热限幅器。
 */

#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace phasechord {

/** 单生产者（前台）/ 单消费者（快环）连续音频流播放器，纯逻辑，不访问硬件。
 *
 * 样本缓冲和状态驻留 SRAM；Step() 仅将静音检查内联进 CCMRAM 采样钩子（未播放时
 * 零 Flash 访问），重采样与热限幅主体 StepActive() 留在 Flash 以节省黄金
 * CCMRAM， 不含浮点开方或整数除法，以 2 ms 平滑包络起音、释放和欠载淡出。
 */
class AudioStreamPlayer {
 public:
  static constexpr std::size_t kCapacity = 1024;
  static constexpr std::size_t kMask = kCapacity - 1U;
  static constexpr std::size_t kPrimeSamples = 256;
  static constexpr float kEnvelopeS = 0.002f;

  AudioStreamPlayer() = default;
#if !defined(__arm__)
  AudioStreamPlayer(const AudioStreamPlayer& other) { *this = other; }
  AudioStreamPlayer& operator=(const AudioStreamPlayer& other) {
    if (this == &other) {
      return *this;
    }
    std::copy(other.samples_, other.samples_ + kCapacity, samples_);
    write_idx_.store(other.write_idx_.load(std::memory_order_relaxed),
                     std::memory_order_relaxed);
    read_idx_.store(other.read_idx_.load(std::memory_order_relaxed),
                    std::memory_order_relaxed);
    underruns_.store(other.underruns_.load(std::memory_order_relaxed),
                     std::memory_order_relaxed);
    state_.store(other.state_.load(std::memory_order_relaxed),
                 std::memory_order_relaxed);
    active_.store(other.active_.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
    eof_received_.store(other.eof_received_.load(std::memory_order_relaxed),
                        std::memory_order_relaxed);
    phase_q16_ = other.phase_q16_;
    step_q16_ = other.step_q16_;
    amplitude_v_ = other.amplitude_v_;
    envelope_ = other.envelope_;
    envelope_step_ = other.envelope_step_;
    rms2_ = other.rms2_;
    rms_alpha_ = other.rms_alpha_;
    target_rms2_ = other.target_rms2_;
    min_thermal_scale_ = other.min_thermal_scale_;
    thermal_scale_ = other.thermal_scale_;
    thermal_step_ = other.thermal_step_;
    last_sample_ = other.last_sample_;
    d_axis_ = other.d_axis_;
    in_underrun_ = other.in_underrun_;
    drops_ = other.drops_;
    rx_packets_ = other.rx_packets_;
    last_seq_ = other.last_seq_;
    return *this;
  }
#endif

  enum class State : std::uint8_t {
    kIdle = 0,
    kPriming = 1,
    kPlaying = 2,
    kReleasing = 3,
  };

  /** 启动新一轮流播放。须在控制锁内或快环未消费前调用。
   * sample_hz 为输入流采样率，pwm_hz 为 Step 调用频率，amplitude_v 为满幅电压，
   * min_thermal_scale 为持续 RMS 过载时允许降额的最小比例（0.2..1.0），
   * target_rms2 为允许持续维持的归一化均方幅值阈值（(rms_v / amplitude_v)²）。
   */
  void Start(float sample_hz, float amplitude_v, float pwm_hz, bool d_axis,
             float target_rms2 = 1.0f, float min_thermal_scale = 0.25f) {
    read_idx_.store(0U, std::memory_order_relaxed);
    write_idx_.store(0U, std::memory_order_relaxed);
    phase_q16_ = 0U;
    step_q16_ =
        static_cast<std::uint32_t>(sample_hz / pwm_hz * 65536.0f + 0.5f);
    if (step_q16_ == 0U) {
      step_q16_ = 1U;
    }
    amplitude_v_ = amplitude_v;
    d_axis_ = d_axis;
    envelope_ = 0.0f;
    envelope_step_ = std::min(1.0f, 1.0f / (kEnvelopeS * pwm_hz));
    rms2_ = 0.0f;
    rms_alpha_ = std::min(0.01f, 1.0f / pwm_hz);
    target_rms2_ = std::clamp(target_rms2, 0.04f, 1.0f);
    min_thermal_scale_ = std::clamp(min_thermal_scale, 0.1f, 1.0f);
    thermal_scale_ = 1.0f;
    thermal_step_ = std::min(0.05f, 2.0f / pwm_hz);
    last_sample_ = 0;
    in_underrun_ = false;
    underruns_.store(0U, std::memory_order_relaxed);
    drops_ = 0U;
    rx_packets_ = 0U;
    last_seq_ = 0U;
    eof_received_.store(false, std::memory_order_relaxed);
    state_.store(static_cast<std::uint8_t>(State::kPriming),
                 std::memory_order_relaxed);
    active_.store(true, std::memory_order_release);
  }

  /** 请求平滑停止：走 2 ms 释放至零后失活。 */
  void Stop() {
    if (!active_.load(std::memory_order_acquire)) {
      return;
    }
    const auto s = state();
    if (s == State::kPriming || envelope_ == 0.0f) {
      Reset();
      return;
    }
    state_.store(static_cast<std::uint8_t>(State::kReleasing),
                 std::memory_order_release);
  }

  /** 立即静音并清空缓冲。用于 stop、急停与故障。 */
  void Reset() {
    active_.store(false, std::memory_order_release);
    state_.store(static_cast<std::uint8_t>(State::kIdle),
                 std::memory_order_relaxed);
    read_idx_.store(0U, std::memory_order_relaxed);
    write_idx_.store(0U, std::memory_order_relaxed);
    phase_q16_ = 0U;
    envelope_ = 0.0f;
    last_sample_ = 0;
    rms2_ = 0.0f;
    thermal_scale_ = 1.0f;
    in_underrun_ = false;
    eof_received_.store(false, std::memory_order_relaxed);
  }

  /** 前台向 SPSC 环形缓冲写入已解码样本；剩余空间不足整帧时整帧丢弃并计 drop。
   *  eof 为真表示末帧，仅在成功入队后锁存结束标记，此后拒绝续写。
   */
  bool PushSamples(const std::int16_t* data, std::size_t count,
                   std::uint16_t seq, bool eof = false) {
    if (!active_.load(std::memory_order_acquire) ||
        state() == State::kReleasing ||
        eof_received_.load(std::memory_order_relaxed) || !data || count == 0U ||
        count > kCapacity) {
      return false;
    }
    const std::uint32_t w = write_idx_.load(std::memory_order_relaxed);
    const std::uint32_t r = read_idx_.load(std::memory_order_acquire);
    const std::size_t used = static_cast<std::size_t>(w - r);
    const std::size_t free_slots = used <= kCapacity ? (kCapacity - used) : 0U;
    if (free_slots < count) {
      ++drops_;
      return false;
    }
    for (std::size_t i = 0U; i < count; ++i) {
      samples_[(w + i) & kMask] = data[i];
    }
    write_idx_.store(w + static_cast<std::uint32_t>(count),
                     std::memory_order_release);
    if (eof) {
      // 须在 write_idx_ release 之后置位，确保消费者看到 eof 时可见末帧数据。
      eof_received_.store(true, std::memory_order_release);
    }
    ++rx_packets_;
    last_seq_ = seq;
    return true;
  }

  void RecordDrop() { ++drops_; }

  bool active() const { return active_.load(std::memory_order_acquire); }
  bool d_axis() const { return d_axis_; }
  float amplitude_v() const {
    return active_.load(std::memory_order_acquire) ? amplitude_v_ : 0.0f;
  }
  State state() const {
    return static_cast<State>(state_.load(std::memory_order_acquire));
  }
  std::size_t buffered_samples() const {
    if (!active_.load(std::memory_order_acquire)) {
      return 0U;
    }
    const std::uint32_t w = write_idx_.load(std::memory_order_acquire);
    const std::uint32_t r = read_idx_.load(std::memory_order_acquire);
    const std::size_t used = static_cast<std::size_t>(w - r);
    return used <= kCapacity ? used : kCapacity;
  }
  std::uint16_t last_seq() const { return last_seq_; }
  std::uint16_t rx_packets() const { return rx_packets_; }
  std::uint16_t drops() const { return drops_; }
  std::uint16_t underruns() const {
    return underruns_.load(std::memory_order_relaxed);
  }
  float thermal_scale() const { return thermal_scale_; }
  bool thermal_limited() const { return thermal_scale_ < 0.999f; }

  /** 快环每拍步进：仅内联静音检查；激活时调用 Flash 中的 StepActive()。 */
#if defined(__arm__)
  [[gnu::always_inline]]
#endif
  float Step(bool* active_out = nullptr) {
    if (!active_.load(std::memory_order_acquire)) {
      if (active_out) {
        *active_out = false;
      }
      return 0.0f;
    }
    const float sample = StepActive();
    if (active_out) {
      *active_out = active_.load(std::memory_order_acquire);
    }
    return sample;
  }

 private:
  /** 音频流激活期间的预缓冲、Q16 重采样、包络与热限幅，留在 Flash 执行。 */
#if defined(__arm__)
  [[gnu::noinline]]
#endif
  float StepActive() {
    // 先读 eof_received_ 再读 write_idx_，与生产者先写索引再置 EOF 配对。
    const bool eof = eof_received_.load(std::memory_order_acquire);
    const std::uint32_t w = write_idx_.load(std::memory_order_acquire);
    const std::uint32_t r = read_idx_.load(std::memory_order_relaxed);
    const std::uint32_t avail = w - r;
    auto current_state =
        static_cast<State>(state_.load(std::memory_order_relaxed));

    if (current_state == State::kPriming) {
      if (eof && avail == 0U) {
        active_.store(false, std::memory_order_release);
        state_.store(static_cast<std::uint8_t>(State::kIdle),
                     std::memory_order_relaxed);
        return 0.0f;
      }
      if (avail < kPrimeSamples && !eof) {
        return 0.0f;
      }
      current_state = State::kPlaying;
      state_.store(static_cast<std::uint8_t>(current_state),
                   std::memory_order_relaxed);
    }

    float norm = 0.0f;
    if (avail > 0U) {
      in_underrun_ = false;
      const std::int16_t s0_raw = samples_[r & kMask];
      const float s0 = static_cast<float>(s0_raw);
      float interp = s0;
      if (phase_q16_ != 0U && avail >= 2U) {
        const float s1 = static_cast<float>(samples_[(r + 1U) & kMask]);
        const float frac =
            static_cast<float>(phase_q16_ & 0xffffU) * (1.0f / 65536.0f);
        interp += (s1 - s0) * frac;
      }
      norm = interp * (1.0f / 32768.0f);
      last_sample_ = s0_raw;

      const std::uint32_t next_phase = phase_q16_ + step_q16_;
      const std::uint32_t advance = next_phase >> 16U;
      phase_q16_ = next_phase & 0xffffU;
      if (advance > 0U) {
        const std::uint32_t consumed = advance < avail ? advance : avail;
        read_idx_.store(r + consumed, std::memory_order_release);
      }
      if (current_state == State::kPlaying) {
        envelope_ = std::min(1.0f, envelope_ + envelope_step_);
      }
    } else if (eof && current_state == State::kPlaying) {
      // 已收到末帧且样本播空时平滑淡出停播，不计入欠载。
      current_state = State::kReleasing;
      state_.store(static_cast<std::uint8_t>(current_state),
                   std::memory_order_relaxed);
      norm = static_cast<float>(last_sample_) * (1.0f / 32768.0f);
    } else {
      if (current_state == State::kPlaying && !in_underrun_) {
        in_underrun_ = true;
        underruns_.store(static_cast<std::uint16_t>(
                             underruns_.load(std::memory_order_relaxed) + 1U),
                         std::memory_order_relaxed);
      }
      norm = static_cast<float>(last_sample_) * (1.0f / 32768.0f);
      envelope_ = std::max(0.0f, envelope_ - envelope_step_);
    }

    if (current_state == State::kReleasing) {
      envelope_ = std::max(0.0f, envelope_ - envelope_step_);
      if (envelope_ <= 0.0f) {
        envelope_ = 0.0f;
        active_.store(false, std::memory_order_release);
        state_.store(static_cast<std::uint8_t>(State::kIdle),
                     std::memory_order_relaxed);
        return 0.0f;
      }
    }

    const float instant = norm * thermal_scale_ * envelope_;
    rms2_ += rms_alpha_ * (instant * instant - rms2_);
    if (rms2_ > target_rms2_) {
      thermal_scale_ =
          std::max(min_thermal_scale_, thermal_scale_ - thermal_step_);
    } else {
      thermal_scale_ = std::min(1.0f, thermal_scale_ + thermal_step_);
    }
    return instant * amplitude_v_;
  }

  std::int16_t samples_[kCapacity]{};
  std::atomic<std::uint32_t> write_idx_{0};
  std::atomic<std::uint32_t> read_idx_{0};
  std::atomic<std::uint16_t> underruns_{0};
  std::atomic<std::uint8_t> state_{0};
  std::atomic<bool> active_{false};
  std::atomic<bool> eof_received_{false};
  std::uint32_t phase_q16_ = 0;
  std::uint32_t step_q16_ = 32768;
  float amplitude_v_ = 0.0f;
  float envelope_ = 0.0f;
  float envelope_step_ = 0.025f;
  float rms2_ = 0.0f;
  float rms_alpha_ = 0.00005f;
  float target_rms2_ = 1.0f;
  float min_thermal_scale_ = 0.25f;
  float thermal_scale_ = 1.0f;
  float thermal_step_ = 0.0001f;
  std::int16_t last_sample_ = 0;
  bool d_axis_ = false;
  bool in_underrun_ = false;
  std::uint16_t drops_ = 0;
  std::uint16_t rx_packets_ = 0;
  std::uint16_t last_seq_ = 0;
};

}  // namespace phasechord
