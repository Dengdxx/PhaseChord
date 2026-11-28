/** @file tone_sequence.hpp
 *  @brief 前台按时间推进的提示音序列，纯逻辑，不访问硬件，不占快环。
 */

#pragma once

#include <cstdint>
#include <cstring>

namespace phasechord {

struct ToneNote {
  float hz;
  std::uint16_t ms;
};
struct ToneMelody {
  const char* name;
  const ToneNote* notes;
  unsigned count;
};

// 按名称查找内置序列；未知名称返回 nullptr。音符频率均在 100 Hz 至 5 kHz 之间。
inline const ToneMelody* FindToneMelody(const char* name) {
  static const ToneNote startup[] = {
      {1047.0f, 90}, {1319.0f, 90}, {1568.0f, 140}};
  static const ToneNote done[] = {{784.0f, 100}, {1047.0f, 180}};
  static const ToneNote alert[] = {
      {880.0f, 150}, {660.0f, 150}, {880.0f, 150}, {660.0f, 150}};
  static const ToneMelody melodies[] = {
      {"startup", startup, 3}, {"done", done, 2}, {"alert", alert, 4}};
  for (const auto& melody : melodies) {
    if (!std::strcmp(melody.name, name)) {
      return &melody;
    }
  }
  return nullptr;
}

/** 把一个序列拆成逐条单音请求。调用方在前台周期调用 Poll，
 * 并把返回的音符作为 kTone 请求提交到 kChannel；提交被拒时须调用 Cancel。
 *
 * 除末音外，每个音的时长多给 kOverlapMs，下一个音到点后改写同一通道，
 * 相位和包络连续，音符之间不关桥。轮询间隔须明显短于 kOverlapMs。*/
class ToneSequencer {
 public:
  static constexpr unsigned kChannel = 0;
  static constexpr std::uint32_t kOverlapMs = 20;
  struct Request {
    float hz, volts;
    std::uint32_t duration_ms;
  };

  // 从头播放 melody，volts 为每个音的 q 轴电压幅值（V）。
  // 首个音在下一次 Poll 给出。
  void Start(const ToneMelody& melody, float volts) {
    melody_ = &melody;
    volts_ = volts;
    index_ = 0;
  }
  void Cancel() { melody_ = nullptr; }
  bool playing() const { return melody_ != nullptr; }

  /** 到点时返回 true 并在 request 中给出须立即提交的音符。
   * now_tick 为回绕的无符号计数，tick_hz 须为 1000 的整数倍；
   * tone_active 为轴状态里的发声标志。上一个音在到点前已停（stop、故障、
   * tone stop 或被别的命令改写后到期）时取消序列，不再续播。*/
  bool Poll(std::uint32_t now_tick, std::uint32_t tick_hz, bool tone_active,
            Request& request) {
    if (!melody_) {
      return false;
    }
    if (index_ != 0) {
      if (!tone_active) {
        Cancel();
        return false;
      }
      if (now_tick - note_start_tick_ < note_ticks_) {
        return false;
      }
    }
    const ToneNote& note = melody_->notes[index_];
    const bool last = ++index_ == melody_->count;
    request = {note.hz, volts_, note.ms + (last ? 0U : kOverlapMs)};
    note_start_tick_ = now_tick;
    note_ticks_ = note.ms * (tick_hz / 1000U);
    if (last) {
      Cancel();
    }
    return true;
  }

 private:
  const ToneMelody* melody_ = nullptr;
  float volts_ = 0.0f;
  unsigned index_ = 0;
  std::uint32_t note_start_tick_ = 0, note_ticks_ = 0;
};

}  // namespace phasechord
