/** @file audio_stream_test.cpp
 *  @brief 音频流帧编解码、IMA-ADPCM/PCM8 往返、重采样与热限幅测试。
 */

#include "motor/audio_stream.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "communication/audio_stream_wire.h"

namespace {

void Check(bool ok, const char* what) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    std::exit(1);
  }
}

void Near(float actual, float expected, float tol, const char* what) {
  if (!(std::abs(actual - expected) <= tol)) {
    std::fprintf(stderr, "FAIL: %s (got %.6f, want %.6f)\n", what,
                 (double)actual, (double)expected);
    std::exit(1);
  }
}

void TestWireFramesAndCodecs() {
  std::vector<int16_t> sine(250);
  for (size_t i = 0; i < sine.size(); ++i) {
    sine[i] = static_cast<int16_t>(
        std::lround(14000.0 * std::sin(2.0 * 3.14159265358979323846 * 440.0 *
                                       static_cast<double>(i) / 16000.0)));
  }

  int enc_idx = 0;
  std::vector<int16_t> decoded_all;
  for (uint16_t frame_seq = 0; frame_seq < 2; ++frame_seq) {
    AudioStreamFrame frame{};
    const size_t offset =
        static_cast<size_t>(frame_seq) * AUDIO_ADPCM_MAX_SAMPLES;
    Check(AudioIma_EncodeFrame(&sine[offset], AUDIO_ADPCM_MAX_SAMPLES,
                               static_cast<uint16_t>(frame_seq + 10U), &enc_idx,
                               &frame),
          "encode IMA-ADPCM frame");

    char line[AUDIO_FRAME_LINE_SIZE + 1]{};
    Check(AudioFrame_Encode(&frame, line) == AUDIO_FRAME_LINE_SIZE,
          "encode audio wire line");
    Check(line[0] == AUDIO_FRAME_PREFIX &&
              line[AUDIO_FRAME_LINE_SIZE - 1] == '\n',
          "wire frame delimiters");

    AudioStreamFrame parsed{};
    Check(AudioFrame_Decode(line, AUDIO_FRAME_LINE_SIZE, &parsed),
          "decode valid audio frame");
    Check(parsed.seq == frame_seq + 10U &&
              parsed.codec == AUDIO_CODEC_IMA_ADPCM &&
              parsed.count == AUDIO_ADPCM_MAX_SAMPLES,
          "audio frame metadata preserved");

    // 破坏任意有效载荷字符须触发 CRC 校验失败。
    char corrupted[AUDIO_FRAME_LINE_SIZE + 1];
    std::memcpy(corrupted, line, sizeof(corrupted));
    corrupted[12] = (corrupted[12] == 'A') ? 'B' : 'A';
    Check(!AudioFrame_Decode(corrupted, AUDIO_FRAME_LINE_SIZE, &parsed),
          "reject corrupted audio frame CRC");
    corrupted[0] = '$';
    Check(!AudioFrame_Decode(corrupted, AUDIO_FRAME_LINE_SIZE, &parsed),
          "reject wrong audio frame prefix");

    int16_t block[AUDIO_ADPCM_MAX_SAMPLES]{};
    Check(AudioFrame_DecodeSamples(&frame, block, AUDIO_ADPCM_MAX_SAMPLES) ==
              AUDIO_ADPCM_MAX_SAMPLES,
          "decode ADPCM samples");
    decoded_all.insert(decoded_all.end(), block,
                       block + AUDIO_ADPCM_MAX_SAMPLES);
  }

  // 第二帧起 step_index 已自适应信号斜率，测量稳定后帧信噪比。
  double signal_sq = 0.0;
  double noise_sq = 0.0;
  for (size_t i = AUDIO_ADPCM_MAX_SAMPLES; i < sine.size(); ++i) {
    const double s = sine[i];
    const double e = s - decoded_all[i];
    signal_sq += s * s;
    noise_sq += e * e;
  }
  const double snr_db = 10.0 * std::log10(signal_sq / std::max(1.0, noise_sq));
  Check(snr_db > 30.0, "IMA-ADPCM roundtrip preserves good sine SNR");

  // PCM8 解码测试。
  AudioStreamFrame pcm8{};
  pcm8.seq = 77;
  pcm8.codec = AUDIO_CODEC_PCM8;
  pcm8.count = 4;
  pcm8.payload[0] = static_cast<uint8_t>(static_cast<int8_t>(0));
  pcm8.payload[1] = static_cast<uint8_t>(static_cast<int8_t>(64));
  pcm8.payload[2] = static_cast<uint8_t>(static_cast<int8_t>(-64));
  pcm8.payload[3] = static_cast<uint8_t>(static_cast<int8_t>(127));
  int16_t pcm_out[4]{};
  Check(AudioFrame_DecodeSamples(&pcm8, pcm_out, 4) == 4 && pcm_out[0] == 0 &&
            pcm_out[1] == 16384 && pcm_out[2] == -16384 && pcm_out[3] == 32512,
        "PCM8 decode scales signed bytes cleanly");

  // @ 水位反馈帧往返。
  AudioFeedback fb{};
  fb.buffered_samples = 240;
  fb.capacity_samples = 512;
  fb.last_seq = 1234;
  fb.rx_packets = 99;
  fb.underruns = 2;
  fb.drops = 1;
  fb.state = AUDIO_STREAM_PLAYING;
  fb.flags = AUDIO_FB_FLAG_ACTIVE | AUDIO_FB_FLAG_D_AXIS |
             AUDIO_FB_FLAG_THERMAL_LIMITED;
  fb.rms_gain_q12 = 3072;
  char fb_line[AUDIO_FEEDBACK_LINE_SIZE + 1]{};
  Check(AudioFeedback_Encode(&fb, fb_line) == AUDIO_FEEDBACK_LINE_SIZE &&
            fb_line[0] == AUDIO_FEEDBACK_PREFIX,
        "encode feedback frame");
  AudioFeedback fb_out{};
  Check(AudioFeedback_Decode(fb_line, AUDIO_FEEDBACK_LINE_SIZE, &fb_out) &&
            std::memcmp(&fb, &fb_out, sizeof(fb)) == 0,
        "decode feedback frame exact match");
  fb_line[5] = (fb_line[5] == 'A') ? 'B' : 'A';
  Check(!AudioFeedback_Decode(fb_line, AUDIO_FEEDBACK_LINE_SIZE, &fb_out),
        "reject corrupted feedback CRC");
}

void TestStreamPlayerLifecycleAndResampling() {
  phasechord::AudioStreamPlayer player;
  player.Start(10000.0f, 1.0f, 20000.0f, false, 1.0f, 0.25f);
  Check(player.active() &&
            player.state() == phasechord::AudioStreamPlayer::State::kPriming,
        "player starts in priming state");

  // 未达预缓冲阈值 kPrimeSamples(128) 前保持静音且不消费样本。
  int16_t half_prime[100];
  std::fill(std::begin(half_prime), std::end(half_prime), int16_t{16384});
  Check(player.PushSamples(half_prime, 100, 1), "push partial prime block");
  Near(player.Step(), 0.0f, 0.0f,
       "priming outputs zero before prime threshold");
  Check(player.buffered_samples() == 100U && player.underruns() == 0U,
        "priming preserves samples without counting underrun");

  // 补齐并超容溢出。
  int16_t rest[64];
  std::fill(std::begin(rest), std::end(rest), int16_t{16384});
  Check(player.PushSamples(rest, 64, 2) && player.buffered_samples() == 164U,
        "reaching threshold retains queued samples");

  int16_t huge[400]{};
  Check(!player.PushSamples(huge, 400, 3) && player.drops() == 1U,
        "overflow drops whole packet cleanly");

  // 开始播放：经 2 ms (40 拍 @ 20 kHz) 平滑起音到目标幅值 0.5 V。
  for (int i = 0; i < 45; ++i) {
    (void)player.Step();
  }
  Check(player.state() == phasechord::AudioStreamPlayer::State::kPlaying,
        "player transitions to playing");
  Near(player.Step(), 0.5f, 0.01f, "attack finishes at full 0.5 V amplitude");

  // 停喂直到耗尽，检查欠载计数与包络淡出。
  for (int i = 0; i < 350; ++i) {
    (void)player.Step();
  }
  Check(player.underruns() == 1U, "empty ring triggers single underrun count");
  Near(player.Step(), 0.0f, 1e-5f, "underrun fades smoothly to silence");

  // 重新喂入 16k 线性渐变测试重采样：2 个 PWM 拍推进 1 个源样本 (10k -> 20k)。
  player.Start(10000.0f, 1.0f, 20000.0f, true, 1.0f, 0.25f);
  int16_t ramp[160];
  for (size_t i = 0; i < 160; ++i) {
    ramp[i] = static_cast<int16_t>(i * 200);
  }
  Check(player.PushSamples(ramp, 160, 1) && player.d_axis(), "push ramp");
  for (int i = 0; i < 40; ++i) {
    (void)player.Step();  // 越过 2 ms 包络起音。
  }
  const float a = player.Step();
  const float b = player.Step();
  const float c = player.Step();
  Check(a < b && b < c, "linear resampler monotonically interpolates ramp");

  // Stop 触发 2 ms 释放至失活。
  player.Stop();
  Check(player.state() == phasechord::AudioStreamPlayer::State::kReleasing,
        "stop transitions to releasing");
  for (int i = 0; i < 45; ++i) {
    (void)player.Step();
  }
  Check(!player.active() &&
            player.state() == phasechord::AudioStreamPlayer::State::kIdle,
        "release finishes back to idle");
}

void TestContinuousThermalLimiter() {
  phasechord::AudioStreamPlayer player;
  // target_rms2 = 0.09 (约 0.30 Vrms), min_thermal_scale = 0.25。
  player.Start(16000.0f, 1.0f, 20000.0f, false, 0.09f, 0.25f);
  int16_t loud[128];
  std::fill(std::begin(loud), std::end(loud), int16_t{32767});
  for (int tick = 0; tick < 20000; ++tick) {
    if (player.buffered_samples() <= 384U) {
      player.PushSamples(loud, 128, static_cast<uint16_t>(tick));
    }
    (void)player.Step();
  }
  Check(player.thermal_limited() && player.thermal_scale() < 0.5f &&
            player.thermal_scale() >= 0.25f,
        "thermal limiter derates sustained full-scale audio safely");

  // 换低幅值信号持续 1 s 后，慢热窗退饱和并逐步恢复缩放系数。
  const float lowered = player.thermal_scale();
  int16_t quiet[128]{};
  for (int tick = 0; tick < 20000; ++tick) {
    if (player.buffered_samples() <= 384U) {
      player.PushSamples(quiet, 128, static_cast<uint16_t>(tick));
    }
    (void)player.Step();
  }
  Check(player.thermal_scale() > lowered,
        "thermal scale recovers once signal power drops");
}

}  // namespace

int main() {
  TestWireFramesAndCodecs();
  TestStreamPlayerLifecycleAndResampling();
  TestContinuousThermalLimiter();
  return 0;
}
