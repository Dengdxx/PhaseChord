/** @file audio_stream_test.cpp
 *  @brief 音频流帧编解码、IMA-ADPCM/PCM8/PCM16 往返、重采样与热限幅测试。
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

  // PCM16 帧编解码与逐样本无损往返测试。
  const int16_t pcm16_src[AUDIO_PCM16_MAX_SAMPLES] = {
      0,      1,     -1,     1234,  -1234,  16384, -16384, 32767,
      -32768, 20000, -20000, 42,    -42,    9999,  -9999,  512,
      -512,   777,   -777,   31000, -31000, 8192,  -8192,  4096,
      -4096,  2048,  -2048,  1024,  -1024,  256,   -256};
  AudioStreamFrame pcm16{};
  pcm16.seq = 88;
  pcm16.codec = AUDIO_CODEC_PCM16;
  pcm16.count = AUDIO_PCM16_MAX_SAMPLES;
  for (size_t i = 0; i < AUDIO_PCM16_MAX_SAMPLES; ++i) {
    StreamWire_PutU16(pcm16.payload + i * 2U,
                      static_cast<uint16_t>(pcm16_src[i]));
  }
  char pcm16_line[AUDIO_FRAME_LINE_SIZE + 1]{};
  Check(AudioFrame_Encode(&pcm16, pcm16_line) == AUDIO_FRAME_LINE_SIZE,
        "encode PCM16 wire line");
  AudioStreamFrame pcm16_parsed{};
  Check(AudioFrame_Decode(pcm16_line, AUDIO_FRAME_LINE_SIZE, &pcm16_parsed) &&
            pcm16_parsed.seq == 88 && pcm16_parsed.codec == AUDIO_CODEC_PCM16 &&
            pcm16_parsed.count == AUDIO_PCM16_MAX_SAMPLES,
        "decode PCM16 wire frame metadata");
  int16_t pcm16_out[AUDIO_PCM16_MAX_SAMPLES]{};
  Check(AudioFrame_DecodeSamples(&pcm16_parsed, pcm16_out,
                                 AUDIO_PCM16_MAX_SAMPLES) ==
                AUDIO_PCM16_MAX_SAMPLES &&
            std::memcmp(pcm16_out, pcm16_src, sizeof(pcm16_src)) == 0,
        "PCM16 roundtrips every int16 sample bit-exactly");

  AudioStreamFrame bad_pcm16 = pcm16;
  bad_pcm16.count = AUDIO_PCM16_MAX_SAMPLES + 1U;
  char bad_pcm16_line[AUDIO_FRAME_LINE_SIZE + 1]{};
  Check(
      AudioFrame_Encode(&bad_pcm16, bad_pcm16_line) == AUDIO_FRAME_LINE_SIZE &&
          !AudioFrame_Decode(bad_pcm16_line, AUDIO_FRAME_LINE_SIZE,
                             &pcm16_parsed),
      "reject PCM16 frame exceeding 31 samples");
  bad_pcm16.count = 0;
  Check(
      AudioFrame_Encode(&bad_pcm16, bad_pcm16_line) == AUDIO_FRAME_LINE_SIZE &&
          !AudioFrame_Decode(bad_pcm16_line, AUDIO_FRAME_LINE_SIZE,
                             &pcm16_parsed),
      "reject zero-sample PCM16 frame");
  pcm16_line[10] = (pcm16_line[10] == 'A') ? 'B' : 'A';
  Check(!AudioFrame_Decode(pcm16_line, AUDIO_FRAME_LINE_SIZE, &pcm16_parsed),
        "reject corrupted PCM16 CRC");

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
  Check(phasechord::AudioStreamPlayer::kCapacity == 1024U &&
            phasechord::AudioStreamPlayer::kPrimeSamples == 256U,
        "stream ring provides 1024-sample capacity and 256-sample prime");
  phasechord::AudioStreamPlayer player;
  player.Start(10000.0f, 1.0f, 20000.0f, false, 1.0f, 0.25f);
  Check(player.active() &&
            player.state() == phasechord::AudioStreamPlayer::State::kPriming,
        "player starts in priming state");

  // 未达预缓冲阈值 kPrimeSamples(256) 前保持静音且不消费样本。
  int16_t half_prime[200];
  std::fill(std::begin(half_prime), std::end(half_prime), int16_t{16384});
  Check(player.PushSamples(half_prime, 200, 1), "push partial prime block");
  Near(player.Step(), 0.0f, 0.0f,
       "priming outputs zero before prime threshold");
  Check(player.buffered_samples() == 200U && player.underruns() == 0U,
        "priming preserves samples without counting underrun");

  // 补齐并超容溢出。
  int16_t rest[100];
  std::fill(std::begin(rest), std::end(rest), int16_t{16384});
  Check(player.PushSamples(rest, 100, 2) && player.buffered_samples() == 300U,
        "reaching threshold retains queued samples");

  int16_t huge[800]{};
  Check(!player.PushSamples(huge, 800, 3) && player.drops() == 1U,
        "overflow drops whole packet cleanly");

  // 开始播放：经 2 ms (40 拍 @ 20 kHz) 平滑起音到目标幅值 0.5 V。
  for (int i = 0; i < 45; ++i) {
    (void)player.Step();
  }
  Check(player.state() == phasechord::AudioStreamPlayer::State::kPlaying,
        "player transitions to playing");
  Near(player.Step(), 0.5f, 0.01f, "attack finishes at full 0.5 V amplitude");

  // 停喂直到耗尽，检查欠载计数与包络淡出。
  for (int i = 0; i < 650; ++i) {
    (void)player.Step();
  }
  Check(player.underruns() == 1U, "empty ring triggers single underrun count");
  Near(player.Step(), 0.0f, 1e-5f, "underrun fades smoothly to silence");

  // 重新喂入 16k 线性渐变测试重采样：2 个 PWM 拍推进 1 个源样本 (10k -> 20k)。
  player.Start(10000.0f, 1.0f, 20000.0f, true, 1.0f, 0.25f);
  int16_t ramp[300];
  for (size_t i = 0; i < 300; ++i) {
    ramp[i] = static_cast<int16_t>(i * 100);
  }
  Check(player.PushSamples(ramp, 300, 1) && player.d_axis(), "push ramp");
  for (int i = 0; i < 40; ++i) {
    (void)player.Step();  // 越过 2 ms 包络起音。
  }
  const float a = player.Step();
  const float b = player.Step();
  const float c = player.Step();
  Check(a < b && b < c, "linear resampler monotonically interpolates ramp");

  // 20 kHz 对齐 PWM 直出（1:1）：越过 2 ms 起音包络后应逐样本零误差输出。
  player.Start(20000.0f, 1.0f, 20000.0f, false, 1.0f, 0.25f);
  int16_t direct[360];
  for (size_t i = 0; i < 360; ++i) {
    direct[i] = static_cast<int16_t>(
        std::lround(20000.0 * std::sin(2.0 * 3.14159265358979323846 * 4000.0 *
                                       static_cast<double>(i) / 20000.0)));
  }
  Check(player.PushSamples(direct, 360, 1), "push 20 kHz direct samples");
  for (int i = 0; i < 40; ++i) {
    (void)player.Step();
  }
  for (size_t i = 40; i < 320; ++i) {
    Near(player.Step(), static_cast<float>(direct[i]) * (1.0f / 32768.0f),
         1e-5f, "20->20 kHz direct playback bypasses interpolation cleanly");
  }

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
    if (player.buffered_samples() <= 768U) {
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
    if (player.buffered_samples() <= 768U) {
      player.PushSamples(quiet, 128, static_cast<uint16_t>(tick));
    }
    (void)player.Step();
  }
  Check(player.thermal_scale() > lowered,
        "thermal scale recovers once signal power drops");
}

void TestSustainedWindowsJitterRefill() {
  phasechord::AudioStreamPlayer player;
  player.Start(16000.0f, 0.25f, 20000.0f, false, 1.0f, 0.25f);
  int16_t frame[AUDIO_ADPCM_MAX_SAMPLES];
  for (size_t i = 0; i < AUDIO_ADPCM_MAX_SAMPLES; ++i) {
    frame[i] = static_cast<int16_t>(12000 * (i & 1U ? 1 : -1));
  }
  uint16_t seq = 1;
  int next_refill_tick = 0;
  for (int tick = 0; tick < 20000; ++tick) {
    if (tick == next_refill_tick) {
      int pushed = 0;
      while (pushed < 4 &&
             player.buffered_samples() + AUDIO_ADPCM_MAX_SAMPLES <= 768U) {
        Check(player.PushSamples(frame, AUDIO_ADPCM_MAX_SAMPLES, seq++),
              "jittered refill pushes within 1024-sample ring");
        ++pushed;
      }
      // 模拟 Windows 16 ms 常规抖动，并在中段插入一次 24 ms 偶发卡顿。
      next_refill_tick = tick + (tick == 9920 ? 480 : 320);
    }
    (void)player.Step();
  }
  Check(player.underruns() == 0U && player.drops() == 0U,
        "1024-sample ring absorbs Windows refill jitter with zero underruns");

  // 20 kHz PCM16（每帧 31 样本）在 3..5 ms 喂帧及中段 12 ms 抖动下保持零欠载。
  player.Start(20000.0f, 0.25f, 20000.0f, false, 1.0f, 0.25f);
  int16_t pcm16_frame[AUDIO_PCM16_MAX_SAMPLES];
  for (size_t i = 0; i < AUDIO_PCM16_MAX_SAMPLES; ++i) {
    pcm16_frame[i] = static_cast<int16_t>(10000 * (i & 1U ? 1 : -1));
  }
  seq = 1;
  next_refill_tick = 0;
  for (int tick = 0; tick < 20000; ++tick) {
    if (tick == next_refill_tick) {
      int pushed = 0;
      while (pushed < 4 &&
             player.buffered_samples() + AUDIO_PCM16_MAX_SAMPLES <= 768U) {
        Check(player.PushSamples(pcm16_frame, AUDIO_PCM16_MAX_SAMPLES, seq++),
              "20 kHz PCM16 refill pushes within 1024-sample ring");
        ++pushed;
      }
      next_refill_tick = tick + (tick == 10000 ? 240 : 60);
    }
    (void)player.Step();
  }
  Check(player.underruns() == 0U && player.drops() == 0U,
        "20 kHz PCM16 stream sustains 3 ms pacing without underruns");
}

void TestEofFlagAndCleanDrain() {
  // 1. AUDIO_FRAME_FLAG_EOF 经线协议编解码往返保持不变。
  AudioStreamFrame eof_frame{};
  eof_frame.seq = 99;
  eof_frame.codec = AUDIO_CODEC_PCM8;
  eof_frame.count = 4;
  eof_frame.flags = AUDIO_FRAME_FLAG_EOF;
  char line[AUDIO_FRAME_LINE_SIZE + 1]{};
  Check(AudioFrame_Encode(&eof_frame, line) == AUDIO_FRAME_LINE_SIZE,
        "encode EOF audio frame");
  AudioStreamFrame decoded{};
  Check(AudioFrame_Decode(line, AUDIO_FRAME_LINE_SIZE, &decoded) &&
            (decoded.flags & AUDIO_FRAME_FLAG_EOF) != 0U,
        "decode preserves AUDIO_FRAME_FLAG_EOF");

  // 2. 正常长度流在末帧置 EOF 后自然淡出回 kIdle，不计欠载并拒绝续写。
  phasechord::AudioStreamPlayer player;
  player.Start(20000.0f, 1.0f, 20000.0f, false, 1.0f, 0.25f);
  int16_t block[300];
  std::fill(std::begin(block), std::end(block), int16_t{12000});
  Check(player.PushSamples(block, 300, 1, true), "push normal block with EOF");
  Check(!player.PushSamples(block, 16, 2, false),
        "reject samples pushed after EOF");
  for (int i = 0; i < 400 && player.active(); ++i) {
    (void)player.Step();
  }
  Check(!player.active() &&
            player.state() == phasechord::AudioStreamPlayer::State::kIdle &&
            player.underruns() == 0U,
        "EOF drains cleanly to idle with zero underruns");

  // 3. 不足 kPrimeSamples 的极短流带 EOF 应立即起播并平滑停播，零欠载。
  player.Start(20000.0f, 1.0f, 20000.0f, false, 1.0f, 0.25f);
  int16_t short_block[64];
  std::fill(std::begin(short_block), std::end(short_block), int16_t{8000});
  Check(player.PushSamples(short_block, 64, 1, true),
        "push short block below prime threshold with EOF");
  bool saw_nonzero = false;
  for (int i = 0; i < 200 && player.active(); ++i) {
    if (std::abs(player.Step()) > 1e-4f) {
      saw_nonzero = true;
    }
  }
  Check(saw_nonzero && !player.active() &&
            player.state() == phasechord::AudioStreamPlayer::State::kIdle &&
            player.underruns() == 0U,
        "short EOF stream plays immediately and finishes with zero underruns");
}

}  // namespace

int main() {
  TestWireFramesAndCodecs();
  TestStreamPlayerLifecycleAndResampling();
  TestContinuousThermalLimiter();
  TestSustainedWindowsJitterRefill();
  TestEofFlagAndCleanDrain();
  return 0;
}
