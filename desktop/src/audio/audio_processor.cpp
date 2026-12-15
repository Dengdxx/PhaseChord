/** @file audio_processor.cpp
 *  @brief 上位机音频解码、电机声学 DSP 预处理与 IMA-ADPCM/PCM8 分包实现。
 */

#include "audio/audio_processor.hpp"

#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <algorithm>
#include <cmath>
#include <cstring>

using namespace Qt::StringLiterals;

namespace phasechord::audio {

namespace {

constexpr double kPi = 3.14159265358979323846;

std::uint16_t ReadU16Le(const uchar* p) {
  return static_cast<std::uint16_t>(p[0] |
                                    (static_cast<std::uint16_t>(p[1]) << 8U));
}

std::uint32_t ReadU32Le(const uchar* p) {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8U) |
         (static_cast<std::uint32_t>(p[2]) << 16U) |
         (static_cast<std::uint32_t>(p[3]) << 24U);
}

std::int32_t ReadS24Le(const uchar* p) {
  const std::uint32_t raw = static_cast<std::uint32_t>(p[0]) |
                            (static_cast<std::uint32_t>(p[1]) << 8U) |
                            (static_cast<std::uint32_t>(p[2]) << 16U);
  return (raw & 0x00800000U) != 0U
             ? static_cast<std::int32_t>(raw | 0xff000000U)
             : static_cast<std::int32_t>(raw);
}

struct Biquad {
  double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
  double z1 = 0.0, z2 = 0.0;

  double step(double x) {
    const double y = b0 * x + z1;
    z1 = b1 * x - a1 * y + z2;
    z2 = b2 * x - a2 * y;
    return y;
  }

  void process(std::vector<float>& samples) {
    for (float& sample : samples) {
      sample = static_cast<float>(step(static_cast<double>(sample)));
    }
  }
};

Biquad MakeButterworthLpf(double cutoffHz, double sampleRateHz) {
  const double fc = std::clamp(cutoffHz, 20.0, 0.45 * sampleRateHz);
  const double k = std::tan(kPi * fc / sampleRateHz);
  const double k2 = k * k;
  const double root2 = std::sqrt(2.0);
  const double norm = 1.0 / (1.0 + root2 * k + k2);
  Biquad bq;
  bq.b0 = k2 * norm;
  bq.b1 = 2.0 * bq.b0;
  bq.b2 = bq.b0;
  bq.a1 = 2.0 * (k2 - 1.0) * norm;
  bq.a2 = (1.0 - root2 * k + k2) * norm;
  return bq;
}

Biquad MakeButterworthHpf(double cutoffHz, double sampleRateHz) {
  const double fc = std::clamp(cutoffHz, 20.0, 0.40 * sampleRateHz);
  const double k = std::tan(kPi * fc / sampleRateHz);
  const double k2 = k * k;
  const double root2 = std::sqrt(2.0);
  const double norm = 1.0 / (1.0 + root2 * k + k2);
  Biquad bq;
  bq.b0 = norm;
  bq.b1 = -2.0 * norm;
  bq.b2 = norm;
  bq.a1 = 2.0 * (k2 - 1.0) * norm;
  bq.a2 = (1.0 - root2 * k + k2) * norm;
  return bq;
}

// 一阶无源/极点均衡近似 RL^-1 补偿：H(s) = (1 + s/wz) / (1 + s/wp)。
// 在 R/(2πL) 处补偿绕组感抗滚降，并在极点 fp 处封顶以免高频量化噪声过冲。
Biquad MakeRlShelf(double zeroHz, double poleHz, double sampleRateHz) {
  const double wz =
      2.0 * sampleRateHz *
      std::tan(kPi * std::clamp(zeroHz, 20.0, 0.40 * sampleRateHz) /
               sampleRateHz);
  const double wp =
      2.0 * sampleRateHz *
      std::tan(kPi * std::clamp(poleHz, 20.0, 0.44 * sampleRateHz) /
               sampleRateHz);
  const double c = 2.0 * sampleRateHz;
  const double invDenominator = 1.0 / (1.0 + c / wp);
  Biquad bq;
  bq.b0 = (1.0 + c / wz) * invDenominator;
  bq.b1 = (1.0 - c / wz) * invDenominator;
  bq.b2 = 0.0;
  bq.a1 = (1.0 - c / wp) * invDenominator;
  bq.a2 = 0.0;
  return bq;
}

std::vector<float> ResampleCatmullRom(const std::vector<float>& input,
                                      int inRateHz, int outRateHz) {
  if (input.empty() || inRateHz <= 0 || outRateHz <= 0) {
    return {};
  }
  if (inRateHz == outRateHz) {
    return input;
  }

  // 降采样前先滤除目标奈奎斯特以上的频谱，抑制高频折叠刺耳感。
  std::vector<float> filtered = input;
  if (outRateHz < inRateHz) {
    const double antiAliasHz = 0.42 * static_cast<double>(outRateHz);
    auto stage1 = MakeButterworthLpf(antiAliasHz, inRateHz);
    auto stage2 = MakeButterworthLpf(antiAliasHz, inRateHz);
    stage1.process(filtered);
    stage2.process(filtered);
  }

  const double ratio =
      static_cast<double>(inRateHz) / static_cast<double>(outRateHz);
  const auto outCount = static_cast<std::size_t>(std::max<double>(
      1.0, std::floor(static_cast<double>(filtered.size()) / ratio)));
  std::vector<float> out(outCount);
  const std::size_t maxIdx = filtered.size() - 1U;
  auto sampleAt = [&](std::ptrdiff_t idx) -> double {
    if (idx <= 0) return filtered[0];
    if (static_cast<std::size_t>(idx) >= maxIdx) return filtered[maxIdx];
    return filtered[static_cast<std::size_t>(idx)];
  };

  for (std::size_t i = 0U; i < outCount; ++i) {
    const double srcPos = static_cast<double>(i) * ratio;
    const auto idx = static_cast<std::ptrdiff_t>(std::floor(srcPos));
    const double t = srcPos - static_cast<double>(idx);
    const double y0 = sampleAt(idx - 1);
    const double y1 = sampleAt(idx);
    const double y2 = sampleAt(idx + 1);
    const double y3 = sampleAt(idx + 2);
    const double a0 = -0.5 * y0 + 1.5 * y1 - 1.5 * y2 + 0.5 * y3;
    const double a1 = y0 - 2.5 * y1 + 2.0 * y2 - 0.5 * y3;
    const double a2 = -0.5 * y0 + 0.5 * y2;
    const double a3 = y1;
    const double interp = ((a0 * t + a1) * t + a2) * t + a3;
    out[i] = static_cast<float>(std::clamp(interp, -1.0, 1.0));
  }
  return out;
}

}  // namespace

DecodeResult ParseWavBytes(const QByteArray& bytes) {
  DecodeResult res;
  if (bytes.size() < 44) {
    res.error = u"WAV 文件过短。"_s;
    return res;
  }
  const auto* raw = reinterpret_cast<const uchar*>(bytes.constData());
  if (std::memcmp(raw, "RIFF", 4) != 0 ||
      std::memcmp(raw + 8, "WAVE", 4) != 0) {
    res.error = u"不是有效的 RIFF/WAVE 音频文件。"_s;
    return res;
  }

  bool haveFmt = false;
  bool haveData = false;
  std::uint16_t formatTag = 0;
  std::uint16_t channels = 0;
  std::uint32_t sampleRate = 0;
  std::uint16_t bitsPerSample = 0;
  std::uint32_t dataOffset = 0;
  std::uint32_t dataSize = 0;

  std::size_t pos = 12U;
  const auto total = static_cast<std::size_t>(bytes.size());
  while (pos + 8U <= total) {
    const std::uint32_t chunkSize = ReadU32Le(raw + pos + 4U);
    const std::size_t body = pos + 8U;
    if (body + chunkSize > total) {
      break;
    }
    if (std::memcmp(raw + pos, "fmt ", 4) == 0 && chunkSize >= 16U) {
      formatTag = ReadU16Le(raw + body + 0U);
      channels = ReadU16Le(raw + body + 2U);
      sampleRate = ReadU32Le(raw + body + 4U);
      bitsPerSample = ReadU16Le(raw + body + 14U);
      if (formatTag == 0xfffeU && chunkSize >= 40U) {
        formatTag = ReadU16Le(raw + body + 24U);
      }
      haveFmt = true;
    } else if (std::memcmp(raw + pos, "data", 4) == 0 && !haveData) {
      dataOffset = static_cast<std::uint32_t>(body);
      dataSize = chunkSize;
      haveData = true;
    }
    pos = body + chunkSize + (chunkSize & 1U);
  }

  if (!haveFmt || !haveData) {
    res.error = u"WAV 缺少 fmt 或 data 区块。"_s;
    return res;
  }
  const bool validPcm =
      formatTag == 1U && (bitsPerSample == 8U || bitsPerSample == 16U ||
                          bitsPerSample == 24U || bitsPerSample == 32U);
  const bool validFloat = formatTag == 3U && bitsPerSample == 32U;
  if ((!validPcm && !validFloat) || channels == 0U || sampleRate == 0U) {
    res.error = u"仅支持 8/16/24/32-bit PCM 或 32-bit float WAV 编码。"_s;
    return res;
  }

  const std::size_t bytesPerSample = bitsPerSample / 8U;
  const std::size_t frameBytes = bytesPerSample * channels;
  const std::size_t frames = frameBytes > 0U ? (dataSize / frameBytes) : 0U;
  if (frames == 0U) {
    res.error = u"WAV 数据区不包含有效采样帧。"_s;
    return res;
  }

  res.buffer.sampleRateHz = static_cast<int>(sampleRate);
  res.buffer.mono.resize(frames);
  const double invChannels = 1.0 / static_cast<double>(channels);
  const uchar* ptr = raw + dataOffset;

  for (std::size_t f = 0U; f < frames; ++f) {
    double sum = 0.0;
    for (std::uint16_t ch = 0U; ch < channels; ++ch) {
      const uchar* sp = ptr + (f * channels + ch) * bytesPerSample;
      double val = 0.0;
      if (formatTag == 3U) {
        float fv = 0.0f;
        std::memcpy(&fv, sp, sizeof(fv));
        val = std::isfinite(fv) ? std::clamp(static_cast<double>(fv), -1.0, 1.0)
                                : 0.0;
      } else if (bitsPerSample == 8U) {
        val = (static_cast<double>(sp[0]) - 128.0) / 128.0;
      } else if (bitsPerSample == 16U) {
        const auto s16 = static_cast<std::int16_t>(ReadU16Le(sp));
        val = static_cast<double>(s16) / 32768.0;
      } else if (bitsPerSample == 24U) {
        val = static_cast<double>(ReadS24Le(sp)) / 8388608.0;
      } else {
        const auto s32 = static_cast<std::int32_t>(ReadU32Le(sp));
        val = static_cast<double>(s32) / 2147483648.0;
      }
      sum += val;
    }
    res.buffer.mono[f] =
        static_cast<float>(std::clamp(sum * invChannels, -1.0, 1.0));
  }

  res.ok = true;
  return res;
}

DecodeResult LoadAudioFile(const QString& path) {
  DecodeResult res;
  if (path.trimmed().isEmpty()) {
    res.error = u"请选择有效的音频文件路径。"_s;
    return res;
  }
  QFileInfo info(path);
  if (!info.exists() || !info.isFile()) {
    res.error = u"找不到音频文件：%1"_s.arg(path);
    return res;
  }

  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    res.error = u"无法打开音频文件：%1"_s.arg(file.errorString());
    return res;
  }
  const QByteArray bytes = file.readAll();
  if (bytes.size() >= 12 && std::memcmp(bytes.constData(), "RIFF", 4) == 0 &&
      std::memcmp(bytes.constData() + 8, "WAVE", 4) == 0) {
    auto wav = ParseWavBytes(bytes);
    if (wav.ok) {
      return wav;
    }
    // 标准 PCM WAV 解析失败时若非压缩格式，仅当存在 ffmpeg 才尝试转码。
  }

  const QString ffmpeg = QStandardPaths::findExecutable(u"ffmpeg"_s);
  if (ffmpeg.isEmpty()) {
    res.error =
        u"未找到 ffmpeg，无法解码 %1（请使用标准 PCM WAV 或安装 ffmpeg）。"_s
            .arg(info.fileName());
    return res;
  }

  QProcess proc;
  proc.start(ffmpeg,
             {u"-v"_s, u"error"_s, u"-i"_s, path, u"-vn"_s, u"-ac"_s, u"1"_s,
              u"-c:a"_s, u"pcm_s16le"_s, u"-f"_s, u"wav"_s, u"pipe:1"_s});
  if (!proc.waitForStarted(2000) || !proc.waitForFinished(20000)) {
    proc.kill();
    res.error = u"ffmpeg 解码超时或启动失败。"_s;
    return res;
  }
  if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
    const QString err =
        QString::fromUtf8(proc.readAllStandardError()).trimmed();
    res.error = err.isEmpty() ? u"ffmpeg 解码音频失败。"_s
                              : u"ffmpeg 解码失败：%1"_s.arg(err);
    return res;
  }
  return ParseWavBytes(proc.readAllStandardOutput());
}

ProcessedAudio ProcessAudio(const AudioBuffer& input,
                            const AudioDspOptions& options) {
  ProcessedAudio out;
  if (input.empty()) {
    return out;
  }
  const int targetHz =
      std::clamp(options.targetSampleHz, 4000,
                 std::max(4000, static_cast<int>(std::floor(options.pwmHz))));
  out.sampleRateHz = targetHz;
  out.inputDurationS = input.durationS();

  std::vector<float> work =
      ResampleCatmullRom(input.mono, input.sampleRateHz, targetHz);
  if (work.empty()) {
    return out;
  }

  // 1. 高通滤波：隔离低于目标通带的次低频，大幅削减热与过流纹波占用。
  const double hpCutoff = std::clamp(options.highPassHz, 80.0,
                                     0.35 * static_cast<double>(targetHz));
  auto hpf = MakeButterworthHpf(hpCutoff, targetHz);
  hpf.process(work);

  // 2. 电机 RL 阻抗逆补偿：按 fz = R / (2πL) 提亮人声与旋律临场感并上限封顶。
  if (options.rlPreEmphasis && options.phaseResistanceOhm > 0.0 &&
      options.phaseInductanceH > 0.0) {
    const double fZero =
        options.phaseResistanceOhm / (kPi * 2.0 * options.phaseInductanceH);
    const double fMaxPole =
        std::min(0.25 * std::max(8000.0, options.pwmHz), 0.42 * targetHz);
    const double fPole = std::min(fMaxPole, std::max(fZero * 1.5, 3500.0));
    if (fPole > fZero * 1.05 && fZero < 0.35 * targetHz) {
      auto shelf = MakeRlShelf(fZero, fPole, targetHz);
      shelf.process(work);
    }
  }

  // 3. 开关前抗混叠低通：截止在 min(0.42 * fs, 0.25 * pwmHz)。
  const double lpCutoff = std::min(0.42 * static_cast<double>(targetHz),
                                   0.25 * std::max(8000.0, options.pwmHz));
  auto lpf = MakeButterworthLpf(lpCutoff, targetHz);
  lpf.process(work);

  // 4. 峰值归一（上限 +18 dB）+ 软削峰动态压缩，提升清晰度且永不越界。
  double maxAbs = 0.0;
  for (float v : work) {
    maxAbs = std::max(maxAbs, static_cast<double>(std::abs(v)));
  }
  const double normGain = (options.normalizePeak && maxAbs > 1e-4)
                              ? std::min(8.0, 0.90 / maxAbs)
                              : 1.0;
  const double drive = std::clamp(options.limiterDrive, 0.25, 4.0);
  const double atkAlpha = 1.0 - std::exp(-1.0 / (0.002 * targetHz));
  const double relAlpha = 1.0 - std::exp(-1.0 / (0.060 * targetHz));
  double env = 0.0;
  double peakOut = 0.0;
  double sumSq = 0.0;
  out.pcm16.resize(work.size());

  for (std::size_t i = 0U; i < work.size(); ++i) {
    const double driven = static_cast<double>(work[i]) * normGain * drive;
    const double absVal = std::abs(driven);
    const double alpha = absVal > env ? atkAlpha : relAlpha;
    env += alpha * (absVal - env);
    constexpr double kThreshold = 0.75;
    const double gain =
        env > kThreshold
            ? (kThreshold + 0.25 * std::tanh((env - kThreshold) / 0.25)) / env
            : 1.0;
    const double limited = std::clamp(
        std::tanh(driven * gain * 1.05) / std::tanh(1.05), -0.98, 0.98);
    peakOut = std::max(peakOut, std::abs(limited));
    sumSq += limited * limited;
    out.pcm16[i] = static_cast<std::int16_t>(
        std::clamp(std::llround(limited * 32767.0), -32768LL, 32767LL));
  }

  out.outputDurationS = static_cast<double>(out.pcm16.size()) /
                        static_cast<double>(out.sampleRateHz);
  out.peakNorm = peakOut;
  out.rmsNorm = out.pcm16.empty()
                    ? 0.0
                    : std::sqrt(sumSq / static_cast<double>(out.pcm16.size()));
  return out;
}

AudioStreamPacketizer::AudioStreamPacketizer(std::vector<std::int16_t> samples,
                                             int sampleRateHz, AudioCodec codec)
    : codec_(codec),
      sample_rate_hz_(sampleRateHz),
      total_samples_(samples.size()) {
  if (samples.empty() || sampleRateHz <= 0) {
    return;
  }
  const std::size_t blockMax = codec_ == AUDIO_CODEC_PCM8
                                   ? AUDIO_PCM8_MAX_SAMPLES
                                   : AUDIO_ADPCM_MAX_SAMPLES;
  int stepIndex = 0;
  std::uint16_t seq = 1U;
  std::size_t offset = 0U;

  while (offset < samples.size()) {
    const std::size_t count = std::min(blockMax, samples.size() - offset);
    AudioStreamFrame frame{};
    if (codec_ == AUDIO_CODEC_PCM8) {
      frame.seq = seq;
      frame.codec = AUDIO_CODEC_PCM8;
      frame.count = static_cast<std::uint8_t>(count);
      for (std::size_t i = 0U; i < count; ++i) {
        const int scaled = std::clamp(
            static_cast<int>(samples[offset + i] + 128) >> 8, -128, 127);
        frame.payload[i] =
            static_cast<std::uint8_t>(static_cast<std::int8_t>(scaled));
      }
    } else {
      (void)AudioIma_EncodeFrame(samples.data() + offset, count, seq,
                                 &stepIndex, &frame);
    }
    offset += count;
    frames_.push_back(frame);
    cumulative_samples_.push_back(offset);
    seq = static_cast<std::uint16_t>(seq + 1U);
  }
}

QByteArray AudioStreamPacketizer::encodedLineAt(std::size_t index) const {
  if (index >= frames_.size()) {
    return {};
  }
  char line[AUDIO_FRAME_LINE_SIZE + 1]{};
  const std::size_t n = AudioFrame_Encode(&frames_[index], line);
  return QByteArray(line, static_cast<qsizetype>(n));
}

std::size_t AudioStreamPacketizer::sampleOffsetAtFrame(
    std::size_t frameIndex) const {
  if (frameIndex == 0U || cumulative_samples_.empty()) {
    return 0U;
  }
  return frameIndex <= cumulative_samples_.size()
             ? cumulative_samples_[frameIndex - 1U]
             : total_samples_;
}

}  // namespace phasechord::audio
