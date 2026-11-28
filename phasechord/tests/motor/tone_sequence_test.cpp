/** @file tone_sequence_test.cpp
 *  @brief 提示音序列测试：覆盖查表、逐音到点、末音时长、
 * 提前静音取消和计数回绕。
 */

#include "motor/tone_sequence.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

namespace {

using phasechord::FindToneMelody;
using phasechord::ToneSequencer;

constexpr std::uint32_t kTickHz = 170000000;
constexpr std::uint32_t kMs = kTickHz / 1000;

void Check(bool condition, const char* description) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", description);
    std::exit(EXIT_FAILURE);
  }
}

}  // namespace

int main() {
  Check(!FindToneMelody("missing") && !FindToneMelody(""),
        "unknown melodies are not found");
  for (const char* name : {"startup", "done", "alert"}) {
    const auto* melody = FindToneMelody(name);
    Check(melody && !std::strcmp(melody->name, name) && melody->count > 0,
          "built-in melodies are found by name");
    for (unsigned i = 0; i < melody->count; ++i) {
      // 20 kHz 下受理范围是 100 Hz 至 5 kHz。
      Check(melody->notes[i].hz >= 100.0f && melody->notes[i].hz <= 5000.0f &&
                melody->notes[i].ms > 0,
            "built-in notes stay inside the accepted range");
    }
  }

  const auto& startup = *FindToneMelody("startup");
  ToneSequencer sequencer;
  ToneSequencer::Request note{};
  Check(!sequencer.playing() && !sequencer.Poll(0, kTickHz, false, note),
        "an idle sequencer emits nothing");
  // 起点放在计数回绕前，后续音符跨过回绕。
  std::uint32_t now = 0U - 100U * kMs;
  sequencer.Start(startup, 0.4f);
  Check(sequencer.Poll(now, kTickHz, false, note) && note.hz == 1047.0f &&
            note.volts == 0.4f &&
            note.duration_ms == 90 + ToneSequencer::kOverlapMs,
        "the first note is due at once and overlaps the next");
  Check(!sequencer.Poll(now + 89 * kMs, kTickHz, true, note),
        "the next note waits for the current one");
  now += 90 * kMs;
  Check(sequencer.Poll(now, kTickHz, true, note) && note.hz == 1319.0f,
        "the second note follows on time");
  now += 90 * kMs;
  Check(sequencer.Poll(now, kTickHz, true, note) && note.hz == 1568.0f &&
            note.duration_ms == 140,
        "the last note crosses the tick wrap and keeps its exact duration");
  Check(!sequencer.playing() &&
            !sequencer.Poll(now + 1000 * kMs, kTickHz, true, note),
        "the sequence ends after its last note");

  // 上一个音被 stop、故障或 tone stop 提前静音：不再续播。
  sequencer.Start(startup, 0.4f);
  Check(sequencer.Poll(now, kTickHz, false, note), "restart the melody");
  Check(!sequencer.Poll(now + 10 * kMs, kTickHz, false, note) &&
            !sequencer.playing(),
        "a silenced note cancels the rest of the melody");
  sequencer.Start(startup, 0.4f);
  sequencer.Cancel();
  Check(!sequencer.Poll(now, kTickHz, true, note),
        "cancel drops a pending melody");
}
