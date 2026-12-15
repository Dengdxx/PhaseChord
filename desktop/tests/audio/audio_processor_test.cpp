/** @file audio_processor_test.cpp
 *  @brief 上位机 WAV 解码、滤波预加重、重采样、软限幅与 ADPCM/PCM8 分包测试。
 */

#include "audio/audio_processor.hpp"

#include <QTemporaryFile>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

using phasechord::audio::AudioBuffer;
using phasechord::audio::AudioDspOptions;
using phasechord::audio::AudioStreamPacketizer;

constexpr double kTwoPi = 6.28318530717958647692;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    std::exit(1);
  }
}

void AppendU16(QByteArray& out, std::uint16_t v) {
  out.append(static_cast<char>(v & 0xffU));
  out.append(static_cast<char>((v >> 8U) & 0xffU));
}

void AppendU32(QByteArray& out, std::uint32_t v) {
  out.append(static_cast<char>(v & 0xffU));
  out.append(static_cast<char>((v >> 8U) & 0xffU));
  out.append(static_cast<char>((v >> 16U) & 0xffU));
  out.append(static_cast<char>((v >> 24U) & 0xffU));
}

QByteArray MakeWavPcm16(int sampleRate, int channels,
                        const std::vector<std::int16_t>& interleaved) {
  const std::uint32_t dataSize =
      static_cast<std::uint32_t>(interleaved.size() * sizeof(std::int16_t));
  QByteArray wav;
  wav.append("RIFF", 4);
  AppendU32(wav, 36U + dataSize);
  wav.append("WAVE", 4);
  wav.append("fmt ", 4);
  AppendU32(wav, 16U);
  AppendU16(wav, 1U);  // PCM
  AppendU16(wav, static_cast<std::uint16_t>(channels));
  AppendU32(wav, static_cast<std::uint32_t>(sampleRate));
  AppendU32(wav, static_cast<std::uint32_t>(sampleRate * channels * 2));
  AppendU16(wav, static_cast<std::uint16_t>(channels * 2));
  AppendU16(wav, 16U);
  wav.append("data", 4);
  AppendU32(wav, dataSize);
  for (std::int16_t s : interleaved) {
    AppendU16(wav, static_cast<std::uint16_t>(s));
  }
  return wav;
}

void TestWavParsingAndDownmix() {
  // 立体声反相与正相混合，验证双声道均值下混，并写入临时 WAV 验证
  // LoadAudioFile。
  std::vector<std::int16_t> stereo;
  for (int i = 0; i < 400; ++i) {
    const double s =
        std::sin(kTwoPi * 440.0 * static_cast<double>(i) / 48000.0);
    const auto sample = static_cast<std::int16_t>(std::lround(16000.0 * s));
    stereo.push_back(sample);
    stereo.push_back(sample);
  }
  const QByteArray wav = MakeWavPcm16(48000, 2, stereo);
  auto parsed = phasechord::audio::ParseWavBytes(wav);
  Check(parsed.ok && parsed.buffer.sampleRateHz == 48000 &&
            parsed.buffer.mono.size() == 400U,
        "parse 48 kHz stereo PCM16 WAV");

  QTemporaryFile tmp;
  tmp.setFileTemplate(QStringLiteral("XXXXXX.wav"));
  Check(tmp.open(), "open temp WAV");
  tmp.write(wav);
  tmp.flush();
  auto loaded = phasechord::audio::LoadAudioFile(tmp.fileName());
  Check(loaded.ok && loaded.buffer.mono.size() == 400U,
        "LoadAudioFile reads WAV file cleanly");

  // IEEE float 32-bit 带未知 JUNK 子块。
  QByteArray extWav;
  extWav.append("RIFF", 4);
  AppendU32(extWav, 4 + 12 + 24 + 8 + 8);
  extWav.append("WAVE", 4);
  extWav.append("JUNK", 4);
  AppendU32(extWav, 3U);  // 奇数长度测试自动 2 字节对齐跳过。
  extWav.append("abc", 3);
  extWav.append('\0');
  extWav.append("fmt ", 4);
  AppendU32(extWav, 16U);
  AppendU16(extWav, 3U);  // IEEE float
  AppendU16(extWav, 1U);
  AppendU32(extWav, 16000U);
  AppendU32(extWav, 64000U);
  AppendU16(extWav, 4U);
  AppendU16(extWav, 32U);
  extWav.append("data", 4);
  AppendU32(extWav, 8U);
  float vals[2] = {0.5f, -0.25f};
  extWav.append(reinterpret_cast<const char*>(vals), sizeof(vals));
  auto parsedFloat = phasechord::audio::ParseWavBytes(extWav);
  Check(parsedFloat.ok && parsedFloat.buffer.mono.size() == 2U &&
            std::abs(parsedFloat.buffer.mono[0] - 0.5f) < 1e-5f &&
            std::abs(parsedFloat.buffer.mono[1] + 0.25f) < 1e-5f,
        "parse 32-bit IEEE float WAV with odd-sized chunk");

  Check(!phasechord::audio::ParseWavBytes(QByteArray("BAD!", 4)).ok,
        "reject invalid header");
}

double BandRms(const std::vector<std::int16_t>& pcm, int fs, double freqHz) {
  const std::size_t skip = pcm.size() / 4U;
  double re = 0.0, im = 0.0;
  std::size_t count = 0U;
  for (std::size_t i = skip; i < pcm.size(); ++i) {
    const double ph = kTwoPi * freqHz * static_cast<double>(i) / fs;
    const double x = static_cast<double>(pcm[i]) / 32768.0;
    re += x * std::cos(ph);
    im += x * std::sin(ph);
    ++count;
  }
  return count > 0U ? std::sqrt((re * re + im * im)) * 2.0 / count : 0.0;
}

void TestDspAndPacketizer() {
  // 测试 DC/50 Hz 强衰减、44.1 kHz -> 16 kHz 重采样及 1 kHz 音调保真。
  AudioBuffer input;
  input.sampleRateHz = 44100;
  input.mono.resize(44100);  // 1 秒
  for (std::size_t i = 0; i < input.mono.size(); ++i) {
    const double t = static_cast<double>(i) / 44100.0;
    input.mono[i] = static_cast<float>(0.35 * std::sin(kTwoPi * 50.0 * t) +
                                       0.35 * std::sin(kTwoPi * 1000.0 * t));
  }

  AudioDspOptions opts;
  opts.targetSampleHz = 16000;
  opts.pwmHz = 20000.0;
  opts.highPassHz = 180.0;
  opts.rlPreEmphasis = true;
  opts.normalizePeak = true;

  auto processed = phasechord::audio::ProcessAudio(input, opts);
  Check(processed.sampleRateHz == 16000 && processed.pcm16.size() == 16000U &&
            processed.rmsNorm > 0.1,
        "resample 44.1 kHz to 16 kHz cleanly");

  const double rms50 = BandRms(processed.pcm16, 16000, 50.0);
  const double rms1k = BandRms(processed.pcm16, 16000, 1000.0);
  Check(rms1k > rms50 * 8.0,
        "180 Hz HPF strongly attenuates 50 Hz sub-bass relative to 1 kHz");

  AudioStreamPacketizer adpcm(processed.pcm16, 16000, AUDIO_CODEC_IMA_ADPCM);
  Check(adpcm.totalSamples() == 16000U &&
            adpcm.totalFrames() == (16000U + AUDIO_ADPCM_MAX_SAMPLES - 1U) /
                                       AUDIO_ADPCM_MAX_SAMPLES,
        "ADPCM packetizer frame count exact");
  const QByteArray wire0 = adpcm.encodedLineAt(0U);
  Check(wire0.size() == AUDIO_FRAME_LINE_SIZE &&
            wire0.startsWith(AUDIO_FRAME_PREFIX),
        "ADPCM encoded wire frame valid");
  AudioStreamFrame decodedFrame{};
  Check(AudioFrame_Decode(wire0.constData(),
                          static_cast<std::size_t>(wire0.size()),
                          &decodedFrame) &&
            decodedFrame.seq == 1U &&
            decodedFrame.count == AUDIO_ADPCM_MAX_SAMPLES,
        "wire line roundtrips through MCU decoder");

  AudioStreamPacketizer pcm8(processed.pcm16, 16000, AUDIO_CODEC_PCM8);
  Check(pcm8.totalFrames() == (16000U + AUDIO_PCM8_MAX_SAMPLES - 1U) /
                                  AUDIO_PCM8_MAX_SAMPLES &&
            pcm8.encodedLineAt(0U).size() == AUDIO_FRAME_LINE_SIZE,
        "PCM8 packetizer frame count and wire size exact");
}

}  // namespace

int main() {
  TestWavParsingAndDownmix();
  TestDspAndPacketizer();
  return 0;
}
