/** @file audio_processor.cpp
 *  @brief 上位机音频解码、电机声学 DSP 预处理与 IMA-ADPCM/PCM8/PCM16 分包实现。
 */

#include "audio/audio_processor.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <objbase.h>
#include <windows.h>
#endif

#ifdef PHASECHORD_HAVE_LIBAV
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/samplefmt.h>
#include <libavutil/version.h>
}
#endif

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
    float* ptr = samples.data();
    const std::size_t count = samples.size();
    for (std::size_t i = 0U; i < count; ++i) {
      ptr[i] = static_cast<float>(step(static_cast<double>(ptr[i])));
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

// 一阶有界低架补偿：H(s) = (s + wz) / (s + wp)，归一化使奈奎斯特增益为 1，
// 限制极点下限使 DC 提升严格不超过 +6 dB（2 倍），按实测带宽自动减弱低频抵消。
Biquad MakeCurrentLoopShelf(double zeroHz, double poleHz, double sampleRateHz) {
  const double wz =
      2.0 * sampleRateHz *
      std::tan(kPi * std::clamp(zeroHz, 20.0, 0.40 * sampleRateHz) /
               sampleRateHz);
  double wp = 2.0 * sampleRateHz *
              std::tan(kPi * std::clamp(poleHz, 20.0, 0.40 * sampleRateHz) /
                       sampleRateHz);
  wp = std::max(wp, 0.5 * wz);
  const double c = 2.0 * sampleRateHz;
  const double invDenominator = 1.0 / (c + wp);
  Biquad bq;
  bq.b0 = (c + wz) * invDenominator;
  bq.b1 = (wz - c) * invDenominator;
  bq.b2 = 0.0;
  bq.a1 = (wp - c) * invDenominator;
  bq.a2 = 0.0;
  return bq;
}

double BesselI0(double x) {
  double sum = 1.0;
  double term = 1.0;
  const double quarterSq = 0.25 * x * x;
  for (int k = 1; k <= 32; ++k) {
    term *= quarterSq / (static_cast<double>(k) * static_cast<double>(k));
    sum += term;
    if (term <= 1e-16 * sum) {
      break;
    }
  }
  return sum;
}

float DotProduct(const float* src, const float* kernel, int count) {
  double sum0 = 0.0;
  double sum1 = 0.0;
  double sum2 = 0.0;
  double sum3 = 0.0;
  int tap = 0;
  for (; tap + 3 < count; tap += 4) {
    sum0 += static_cast<double>(src[tap]) * kernel[tap];
    sum1 += static_cast<double>(src[tap + 1]) * kernel[tap + 1];
    sum2 += static_cast<double>(src[tap + 2]) * kernel[tap + 2];
    sum3 += static_cast<double>(src[tap + 3]) * kernel[tap + 3];
  }
  double total = (sum0 + sum1) + (sum2 + sum3);
  for (; tap < count; ++tap) {
    total += static_cast<double>(src[tap]) * kernel[tap];
  }
  return static_cast<float>(total);
}

float DotProductBlend(const float* src, const float* kernel, const float* next,
                      int count, float blend) {
  const double w = static_cast<double>(blend);
  double sum0 = 0.0;
  double sum1 = 0.0;
  double sum2 = 0.0;
  double sum3 = 0.0;
  int tap = 0;
  for (; tap + 3 < count; tap += 4) {
    const double k0 = kernel[tap] + (next[tap] - kernel[tap]) * w;
    const double k1 = kernel[tap + 1] + (next[tap + 1] - kernel[tap + 1]) * w;
    const double k2 = kernel[tap + 2] + (next[tap + 2] - kernel[tap + 2]) * w;
    const double k3 = kernel[tap + 3] + (next[tap + 3] - kernel[tap + 3]) * w;
    sum0 += static_cast<double>(src[tap]) * k0;
    sum1 += static_cast<double>(src[tap + 1]) * k1;
    sum2 += static_cast<double>(src[tap + 2]) * k2;
    sum3 += static_cast<double>(src[tap + 3]) * k3;
  }
  double total = (sum0 + sum1) + (sum2 + sum3);
  for (; tap < count; ++tap) {
    const double k = kernel[tap] + (next[tap] - kernel[tap]) * w;
    total += static_cast<double>(src[tap]) * k;
  }
  return static_cast<float>(total);
}

bool IsCanceled(const std::atomic<bool>* cancel) {
  return cancel != nullptr && cancel->load(std::memory_order_relaxed);
}

std::vector<float> ResampleBandLimited(const std::vector<float>& input,
                                       int inRateHz, int outRateHz,
                                       const std::atomic<bool>* cancel) {
  if (input.empty() || inRateHz <= 0 || outRateHz <= 0 || IsCanceled(cancel)) {
    return {};
  }
  if (inRateHz == outRateHz) {
    return input;
  }

  const double ratio =
      static_cast<double>(inRateHz) / static_cast<double>(outRateHz);
  const auto outCount = static_cast<std::size_t>(std::max<double>(
      1.0, std::floor(static_cast<double>(input.size()) / ratio)));
  const double scale = std::min(1.0, 1.0 / ratio);
  const double cutoff = 0.46 * scale;
  // Kaiser(beta=9.0, 基准半宽 40) 在较低采样率 0.42..0.50 倍频段提供 >92 dB
  // 阻带抑制，抽头数减半以降低主机预处理耗时。
  constexpr double kKaiserBeta = 9.0;
  const double invI0Beta = 1.0 / BesselI0(kKaiserBeta);
  const double radiusReal = std::ceil(40.0 / scale);
  if (!(radiusReal >= 1.0) || radiusReal > 4000000.0) {
    return {};
  }
  const int radius = static_cast<int>(radiusReal);
  const int taps = 2 * radius + 1;
  const int common = std::gcd(inRateHz, outRateHz);
  const int stepNum = inRateHz / common;
  const int stepDen = outRateHz / common;
  const bool exactPhases = stepDen <= 512;
  const int phases = exactPhases ? stepDen : 512;
  const int phaseRows = exactPhases ? phases : phases + 1;
  const auto kernelSize =
      static_cast<std::size_t>(phaseRows) * static_cast<std::size_t>(taps);
  // WAV 采样率来自文件元数据，异常倍率不能触发数十 GB 的滤波表分配。
  constexpr std::size_t kMaxKernelBytes = 64U * 1024U * 1024U;
  if (kernelSize > kMaxKernelBytes / sizeof(float)) {
    return {};
  }
  std::vector<float> kernels(kernelSize);
  for (int phase = 0; phase < phaseRows; ++phase) {
    if (IsCanceled(cancel)) {
      return {};
    }
    const double fraction = static_cast<double>(phase) / phases;
    double sum = 0.0;
    float* kernel = kernels.data() + static_cast<std::size_t>(phase) * taps;
    for (int tap = 0; tap < taps; ++tap) {
      const double x = tap - radius - fraction;
      const double norm = x / radius;
      const double window =
          std::abs(norm) <= 1.0
              ? BesselI0(kKaiserBeta *
                         std::sqrt(std::max(0.0, 1.0 - norm * norm))) *
                    invI0Beta
              : 0.0;
      const double sinc = x == 0.0
                              ? 2.0 * cutoff
                              : std::sin(2.0 * kPi * cutoff * x) / (kPi * x);
      kernel[tap] = static_cast<float>(sinc * window);
      sum += kernel[tap];
    }
    for (int tap = 0; tap < taps; ++tap) {
      kernel[tap] = static_cast<float>(kernel[tap] / sum);
    }
  }

  // 预先在首尾做端点延拓，消除内层卷积循环中的逐抽头边界夹紧判断。
  std::vector<float> padded(input.size() +
                            static_cast<std::size_t>(2 * radius));
  std::fill_n(padded.data(), radius, input.front());
  std::copy(input.begin(), input.end(), padded.data() + radius);
  std::fill_n(padded.data() + radius + input.size(), radius, input.back());

  std::vector<float> out(outCount);
  const float* paddedData = padded.data();
  const float* kernelData = kernels.data();
  float* outData = out.data();
  const std::size_t maxIdx = input.size() - 1U;
  if (exactPhases) {
    const auto num = static_cast<std::uint64_t>(stepNum);
    const auto den = static_cast<std::uint64_t>(stepDen);
    for (std::size_t i = 0U; i < outCount; ++i) {
      if ((i & 4095U) == 0U && IsCanceled(cancel)) {
        return {};
      }
      const std::uint64_t pos = static_cast<std::uint64_t>(i) * num;
      const std::size_t idx =
          std::min(static_cast<std::size_t>(pos / den), maxIdx);
      const std::size_t phase = static_cast<std::size_t>(pos % den);
      outData[i] =
          DotProduct(paddedData + idx, kernelData + phase * taps, taps);
    }
  } else {
    for (std::size_t i = 0U; i < outCount; ++i) {
      if ((i & 4095U) == 0U && IsCanceled(cancel)) {
        return {};
      }
      const double srcPos = static_cast<double>(i) * ratio;
      const std::size_t idx =
          std::min(static_cast<std::size_t>(std::floor(srcPos)), maxIdx);
      const double phasePos = (srcPos - static_cast<double>(idx)) * phases;
      const int phase = std::clamp(static_cast<int>(phasePos), 0, phases - 1);
      const float blend =
          std::clamp(static_cast<float>(phasePos - phase), 0.0f, 1.0f);
      const float* kernel = kernelData + static_cast<std::size_t>(phase) * taps;
      outData[i] =
          DotProductBlend(paddedData + idx, kernel, kernel + taps, taps, blend);
    }
  }
  return out;
}

void AppendInterleavedSamples(const uchar* raw, std::size_t byteCount,
                              std::uint16_t channels,
                              std::uint16_t bitsPerSample, bool isFloat,
                              std::vector<float>& mono) {
  if (raw == nullptr || channels == 0U || (bitsPerSample % 8U) != 0U) {
    return;
  }
  const std::size_t bytesPerSample = bitsPerSample / 8U;
  const std::size_t frameBytes = bytesPerSample * channels;
  const std::size_t frames = frameBytes > 0U ? (byteCount / frameBytes) : 0U;
  if (frames == 0U) {
    return;
  }
  const double invChannels = 1.0 / static_cast<double>(channels);
  const std::size_t base = mono.size();
  mono.resize(base + frames);
  float* dst = mono.data() + base;
  for (std::size_t f = 0U; f < frames; ++f) {
    double sum = 0.0;
    for (std::uint16_t ch = 0U; ch < channels; ++ch) {
      const uchar* sp = raw + (f * channels + ch) * bytesPerSample;
      double val = 0.0;
      if (isFloat && bitsPerSample == 32U) {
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
      } else if (bitsPerSample == 32U) {
        const auto s32 = static_cast<std::int32_t>(ReadU32Le(sp));
        val = static_cast<double>(s32) / 2147483648.0;
      }
      sum += val;
    }
    dst[f] = static_cast<float>(std::clamp(sum * invChannels, -1.0, 1.0));
  }
}

#ifdef _WIN32
template <typename T>
struct MfPtr {
  T* ptr = nullptr;
  MfPtr() = default;
  MfPtr(const MfPtr&) = delete;
  MfPtr& operator=(const MfPtr&) = delete;
  ~MfPtr() { reset(); }
  void reset(T* next = nullptr) {
    if (ptr != nullptr) {
      ptr->Release();
    }
    ptr = next;
  }
  T** put() {
    reset();
    return &ptr;
  }
  T* operator->() const { return ptr; }
  explicit operator bool() const { return ptr != nullptr; }
};

DecodeResult DecodeWithMediaFoundation(const QString& path,
                                       const std::atomic<bool>* cancel) {
  DecodeResult res;
  const HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(coHr) && coHr != RPC_E_CHANGED_MODE) {
    res.error = u"初始化 Windows COM 音频环境失败。"_s;
    return res;
  }
  struct ComGuard {
    bool active = false;
    ~ComGuard() {
      if (active) CoUninitialize();
    }
  } comGuard{coHr == S_OK || coHr == S_FALSE};

  const HRESULT mfHr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
  if (FAILED(mfHr)) {
    res.error = u"初始化 Windows Media Foundation 解码器失败。"_s;
    return res;
  }
  struct MfGuard {
    ~MfGuard() { MFShutdown(); }
  } mfGuard;

  MfPtr<IMFSourceReader> reader;
  const std::wstring widePath =
      QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath())
          .toStdWString();
  if (FAILED(MFCreateSourceReaderFromURL(widePath.c_str(), nullptr,
                                         reader.put()))) {
    res.error = u"Windows 音频解码器无法打开或识别该文件。"_s;
    return res;
  }
  const DWORD streamIdx =
      static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
  (void)reader->SetStreamSelection(
      static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
  if (FAILED(reader->SetStreamSelection(streamIdx, TRUE))) {
    res.error = u"未在文件中找到可解码的音频流。"_s;
    return res;
  }

  auto configureOutput = [&](const GUID& subtype, UINT32 bits) -> HRESULT {
    MfPtr<IMFMediaType> partial;
    HRESULT hr = MFCreateMediaType(partial.put());
    if (FAILED(hr)) return hr;
    hr = partial->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    if (SUCCEEDED(hr)) hr = partial->SetGUID(MF_MT_SUBTYPE, subtype);
    if (SUCCEEDED(hr) && bits > 0U) {
      hr = partial->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, bits);
    }
    if (SUCCEEDED(hr)) {
      hr = reader->SetCurrentMediaType(streamIdx, nullptr, partial.ptr);
    }
    return hr;
  };
  if (FAILED(configureOutput(MFAudioFormat_Float, 32U)) &&
      FAILED(configureOutput(MFAudioFormat_PCM, 16U))) {
    res.error = u"Windows Media Foundation 不支持解码该音频编码。"_s;
    return res;
  }

  UINT32 sampleRate = 0U;
  UINT32 channels = 0U;
  UINT32 bits = 0U;
  bool isFloat = false;
  auto readFormat = [&]() -> bool {
    MfPtr<IMFMediaType> actual;
    if (FAILED(reader->GetCurrentMediaType(streamIdx, actual.put()))) {
      return false;
    }
    GUID subtype{};
    if (FAILED(actual->GetGUID(MF_MT_SUBTYPE, &subtype))) {
      return false;
    }
    isFloat = IsEqualGUID(subtype, MFAudioFormat_Float) != 0;
    const bool validSubtype =
        isFloat || IsEqualGUID(subtype, MFAudioFormat_PCM) != 0;
    if (!validSubtype ||
        FAILED(
            actual->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sampleRate)) ||
        FAILED(actual->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels)) ||
        FAILED(actual->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits))) {
      return false;
    }
    return sampleRate > 0U && channels > 0U &&
           (isFloat
                ? bits == 32U
                : (bits == 8U || bits == 16U || bits == 24U || bits == 32U));
  };
  if (!readFormat()) {
    res.error = u"无法读取解码输出 PCM 参数。"_s;
    return res;
  }

  res.buffer.sampleRateHz = static_cast<int>(sampleRate);
  for (;;) {
    if (IsCanceled(cancel)) {
      res.error = u"已取消音频解码。"_s;
      res.buffer.mono.clear();
      return res;
    }
    DWORD flags = 0U;
    MfPtr<IMFSample> sample;
    const HRESULT readHr = reader->ReadSample(streamIdx, 0U, nullptr, &flags,
                                              nullptr, sample.put());
    if (FAILED(readHr) || (flags & MF_SOURCE_READERF_ERROR) != 0U) {
      res.error = u"Windows Media Foundation 解码过程中读取失败。"_s;
      res.buffer.mono.clear();
      return res;
    }
    if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0U &&
        !readFormat()) {
      res.error = u"音频流输出格式变更且不受支持。"_s;
      res.buffer.mono.clear();
      return res;
    }
    if (sample) {
      MfPtr<IMFMediaBuffer> buf;
      if (SUCCEEDED(sample->ConvertToContiguousBuffer(buf.put()))) {
        BYTE* raw = nullptr;
        DWORD len = 0U;
        if (SUCCEEDED(buf->Lock(&raw, nullptr, &len)) && len > 0U) {
          AppendInterleavedSamples(reinterpret_cast<const uchar*>(raw), len,
                                   static_cast<std::uint16_t>(channels),
                                   static_cast<std::uint16_t>(bits), isFloat,
                                   res.buffer.mono);
          buf->Unlock();
        }
      }
    }
    if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0U) {
      break;
    }
  }

  if (res.buffer.mono.empty()) {
    res.error = u"音频文件不包含有效采样帧。"_s;
    return res;
  }
  res.ok = true;
  return res;
}
#endif

#ifdef PHASECHORD_HAVE_LIBAV
bool AppendAvFrame(const AVFrame* frame, std::vector<float>& mono) {
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(57, 28, 100)
  const int channels = frame->ch_layout.nb_channels;
#else
  const int channels = frame->channels;
#endif
  if (channels <= 0 || frame->nb_samples <= 0) {
    return channels > 0;
  }
  const auto fmt = static_cast<AVSampleFormat>(frame->format);
  const AVSampleFormat packedFmt = av_get_packed_sample_fmt(fmt);
  if (packedFmt != AV_SAMPLE_FMT_U8 && packedFmt != AV_SAMPLE_FMT_S16 &&
      packedFmt != AV_SAMPLE_FMT_S32 && packedFmt != AV_SAMPLE_FMT_FLT &&
      packedFmt != AV_SAMPLE_FMT_DBL) {
    return false;
  }
  const bool planar = av_sample_fmt_is_planar(fmt) != 0;
  const int sampleBytes = av_get_bytes_per_sample(packedFmt);
  if (sampleBytes <= 0 || (!planar && frame->data[0] == nullptr)) {
    return false;
  }
  if (planar) {
    for (int ch = 0; ch < channels; ++ch) {
      if (frame->extended_data == nullptr ||
          frame->extended_data[ch] == nullptr) {
        return false;
      }
    }
  }

  const auto nSamples = static_cast<std::size_t>(frame->nb_samples);
  const double invChannels = 1.0 / static_cast<double>(channels);
  const std::size_t base = mono.size();
  mono.resize(base + nSamples);
  for (std::size_t s = 0U; s < nSamples; ++s) {
    double sum = 0.0;
    for (int ch = 0; ch < channels; ++ch) {
      const std::size_t idx = planar ? s
                                     : s * static_cast<std::size_t>(channels) +
                                           static_cast<std::size_t>(ch);
      const std::uint8_t* ptr =
          (planar ? frame->extended_data[ch] : frame->data[0]) +
          idx * static_cast<std::size_t>(sampleBytes);
      double v = 0.0;
      switch (packedFmt) {
        case AV_SAMPLE_FMT_U8:
          v = (static_cast<double>(ptr[0]) - 128.0) / 128.0;
          break;
        case AV_SAMPLE_FMT_S16: {
          std::int16_t sv = 0;
          std::memcpy(&sv, ptr, sizeof(sv));
          v = static_cast<double>(sv) / 32768.0;
          break;
        }
        case AV_SAMPLE_FMT_S32: {
          std::int32_t sv = 0;
          std::memcpy(&sv, ptr, sizeof(sv));
          v = static_cast<double>(sv) / 2147483648.0;
          break;
        }
        case AV_SAMPLE_FMT_FLT: {
          float fv = 0.0f;
          std::memcpy(&fv, ptr, sizeof(fv));
          v = std::isfinite(fv) ? std::clamp(static_cast<double>(fv), -1.0, 1.0)
                                : 0.0;
          break;
        }
        case AV_SAMPLE_FMT_DBL: {
          double dv = 0.0;
          std::memcpy(&dv, ptr, sizeof(dv));
          v = std::isfinite(dv) ? std::clamp(dv, -1.0, 1.0) : 0.0;
          break;
        }
        default:
          break;
      }
      sum += v;
    }
    mono[base + s] =
        static_cast<float>(std::clamp(sum * invChannels, -1.0, 1.0));
  }
  return true;
}

DecodeResult DecodeWithLibav(const QString& path,
                             const std::atomic<bool>* cancel) {
  DecodeResult res;
  struct FmtGuard {
    AVFormatContext* ptr = nullptr;
    ~FmtGuard() {
      if (ptr != nullptr) avformat_close_input(&ptr);
    }
  } fmt;
  const QByteArray encodedPath = QFile::encodeName(path);
  if (avformat_open_input(&fmt.ptr, encodedPath.constData(), nullptr, nullptr) <
      0) {
    res.error = u"libav 无法打开音频文件或容器无效。"_s;
    return res;
  }
  if (avformat_find_stream_info(fmt.ptr, nullptr) < 0) {
    res.error = u"无法探测音频流格式信息。"_s;
    return res;
  }
  const int streamIdx =
      av_find_best_stream(fmt.ptr, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
  if (streamIdx < 0) {
    res.error = u"未在文件中找到可解码的音频流。"_s;
    return res;
  }
  AVStream* stream = fmt.ptr->streams[streamIdx];
  const AVCodec* decoder = avcodec_find_decoder(stream->codecpar->codec_id);
  if (decoder == nullptr) {
    res.error = u"找不到对应音频编码的解码器。"_s;
    return res;
  }

  struct CodecGuard {
    AVCodecContext* ptr = nullptr;
    ~CodecGuard() {
      if (ptr != nullptr) avcodec_free_context(&ptr);
    }
  } codec{avcodec_alloc_context3(decoder)};
  if (codec.ptr == nullptr ||
      avcodec_parameters_to_context(codec.ptr, stream->codecpar) < 0 ||
      avcodec_open2(codec.ptr, decoder, nullptr) < 0) {
    res.error = u"无法初始化音频解码器上下文。"_s;
    return res;
  }
  if (codec.ptr->sample_rate <= 0) {
    res.error = u"音频流采样率无效。"_s;
    return res;
  }
  res.buffer.sampleRateHz = codec.ptr->sample_rate;

  struct PacketGuard {
    AVPacket* ptr = av_packet_alloc();
    ~PacketGuard() {
      if (ptr != nullptr) av_packet_free(&ptr);
    }
  } pkt;
  struct FrameGuard {
    AVFrame* ptr = av_frame_alloc();
    ~FrameGuard() {
      if (ptr != nullptr) av_frame_free(&ptr);
    }
  } frame;
  if (pkt.ptr == nullptr || frame.ptr == nullptr) {
    res.error = u"分配音频解码帧内存失败。"_s;
    return res;
  }

  bool decodeFailed = false;
  auto drainFrames = [&]() -> bool {
    for (;;) {
      const int recv = avcodec_receive_frame(codec.ptr, frame.ptr);
      if (recv == AVERROR(EAGAIN) || recv == AVERROR_EOF) {
        return true;
      }
      if (recv < 0) {
        return false;
      }
      const bool appended = AppendAvFrame(frame.ptr, res.buffer.mono);
      av_frame_unref(frame.ptr);
      if (!appended) {
        return false;
      }
    }
  };

  while (av_read_frame(fmt.ptr, pkt.ptr) >= 0) {
    if (IsCanceled(cancel)) {
      decodeFailed = true;
      av_packet_unref(pkt.ptr);
      break;
    }
    if (pkt.ptr->stream_index == streamIdx) {
      const int sent = avcodec_send_packet(codec.ptr, pkt.ptr);
      if ((sent < 0 && sent != AVERROR(EAGAIN) && sent != AVERROR_EOF) ||
          !drainFrames()) {
        decodeFailed = true;
        av_packet_unref(pkt.ptr);
        break;
      }
    }
    av_packet_unref(pkt.ptr);
  }
  if (!decodeFailed) {
    (void)avcodec_send_packet(codec.ptr, nullptr);
    if (!drainFrames()) {
      decodeFailed = true;
    }
  }
  if (IsCanceled(cancel)) {
    res.buffer.mono.clear();
    res.error = u"已取消音频解码。"_s;
    return res;
  }
  if (decodeFailed || res.buffer.mono.empty()) {
    res.buffer.mono.clear();
    res.error = u"音频解码失败或文件不含有效采样帧。"_s;
    return res;
  }
  res.ok = true;
  return res;
}
#endif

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
    const std::size_t remaining = total - body;
    if (std::memcmp(raw + pos, "data", 4) == 0 && !haveData) {
      dataOffset = static_cast<std::uint32_t>(body);
      if (chunkSize == 0xffffffffU || chunkSize > remaining) {
        dataSize = static_cast<std::uint32_t>(remaining);
        haveData = true;
        break;
      }
      dataSize = chunkSize;
      haveData = true;
    } else {
      if (chunkSize > remaining) {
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
      }
    }
    pos = body + chunkSize;
    if ((chunkSize & 1U) != 0U && remaining > chunkSize) {
      ++pos;
    }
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

  res.buffer.sampleRateHz = static_cast<int>(sampleRate);
  AppendInterleavedSamples(raw + dataOffset, dataSize, channels, bitsPerSample,
                           formatTag == 3U, res.buffer.mono);
  if (res.buffer.mono.empty()) {
    res.error = u"WAV 数据区不包含有效采样帧。"_s;
    return res;
  }

  res.ok = true;
  return res;
}

DecodeResult LoadAudioFile(const QString& path,
                           const std::atomic<bool>* cancel) {
  DecodeResult res;
  if (IsCanceled(cancel)) {
    res.error = u"已取消音频解码。"_s;
    return res;
  }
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
  const QByteArray header = file.read(12);
  if (header.size() == 12 && std::memcmp(header.constData(), "RIFF", 4) == 0 &&
      std::memcmp(header.constData() + 8, "WAVE", 4) == 0) {
    if (file.seek(0)) {
      auto wav = ParseWavBytes(file.readAll());
      if (wav.ok) {
        return wav;
      }
    }
  }
  file.close();

  QString nativeError;
#ifdef _WIN32
  {
    auto mf = DecodeWithMediaFoundation(path, cancel);
    if (mf.ok || IsCanceled(cancel)) {
      return mf;
    }
    nativeError = mf.error;
  }
#elif defined(PHASECHORD_HAVE_LIBAV)
  {
    auto av = DecodeWithLibav(path, cancel);
    if (av.ok || IsCanceled(cancel)) {
      return av;
    }
    nativeError = av.error;
  }
#endif

  if (IsCanceled(cancel)) {
    res.error = u"已取消音频解码。"_s;
    return res;
  }

  const QString ffmpeg = QStandardPaths::findExecutable(u"ffmpeg"_s);
  if (ffmpeg.isEmpty()) {
    res.error =
        nativeError.isEmpty()
            ? u"未找到可用解码器，无法解码 %1（请使用标准 PCM WAV 或安装 ffmpeg）。"_s
                  .arg(info.fileName())
            : nativeError;
    return res;
  }

  QProcess proc;
  proc.start(ffmpeg,
             {u"-v"_s, u"error"_s, u"-i"_s, path, u"-vn"_s, u"-ac"_s, u"1"_s,
              u"-c:a"_s, u"pcm_s16le"_s, u"-f"_s, u"wav"_s, u"pipe:1"_s});
  if (!proc.waitForStarted(2000)) {
    proc.kill();
    res.error = u"ffmpeg 解码超时或启动失败。"_s;
    return res;
  }
  QElapsedTimer waitTimer;
  waitTimer.start();
  while (!proc.waitForFinished(50)) {
    if (IsCanceled(cancel)) {
      proc.kill();
      proc.waitForFinished(500);
      res.error = u"已取消音频解码。"_s;
      return res;
    }
    if (waitTimer.elapsed() >= 20000) {
      proc.kill();
      proc.waitForFinished(500);
      res.error = u"ffmpeg 解码超时或启动失败。"_s;
      return res;
    }
  }
  if (IsCanceled(cancel)) {
    res.error = u"已取消音频解码。"_s;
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
                            const AudioDspOptions& options,
                            const std::atomic<bool>* cancel) {
  ProcessedAudio out;
  if (input.empty() || IsCanceled(cancel)) {
    return out;
  }
  const int targetHz =
      std::clamp(options.targetSampleHz, 4000,
                 std::max(4000, static_cast<int>(std::floor(options.pwmHz))));
  out.sampleRateHz = targetHz;
  out.inputDurationS = input.durationS();

  std::vector<float> work =
      ResampleBandLimited(input.mono, input.sampleRateHz, targetHz, cancel);
  if (work.empty() || IsCanceled(cancel)) {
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

  // 2.5 电流环低频抵消补偿：闭环随 f/sqrt(f^2+fc^2) 压低低频，
  // 用 <= +6 dB 的一阶低架按板卡 current_bandwidth_hz 自动适配不同电机。
  if (options.rlPreEmphasis && options.currentBandwidthHz > 0.0) {
    const double fZero = std::min(options.currentBandwidthHz, 0.35 * targetHz);
    const double fPole = std::max(0.5 * hpCutoff, 0.5 * fZero);
    if (fZero > fPole * 1.05) {
      auto loopShelf = MakeCurrentLoopShelf(fZero, fPole, targetHz);
      loopShelf.process(work);
    }
  }

  // 3. 开关前抗混叠低通：截止在 min(0.42 * fs, 0.25 * pwmHz)。
  const double lpCutoff = std::min(0.42 * static_cast<double>(targetHz),
                                   0.25 * std::max(8000.0, options.pwmHz));
  auto lpf = MakeButterworthLpf(lpCutoff, targetHz);
  lpf.process(work);

  // 4. 全曲统一增益保留动态；仅对超出归一化采样上限的峰值做预视限幅。
  if (IsCanceled(cancel)) {
    return out;
  }
  const std::size_t sampleCount = work.size();
  const float* workPtr = work.data();
  double maxAbs = 0.0;
  double rawSumSq = 0.0;
  for (std::size_t i = 0U; i < sampleCount; ++i) {
    const double absSample = std::abs(static_cast<double>(workPtr[i]));
    maxAbs = std::max(maxAbs, absSample);
    rawSumSq += absSample * absSample;
  }
  const double inputRms =
      sampleCount == 0U
          ? 0.0
          : std::sqrt(rawSumSq / static_cast<double>(sampleCount));
  double normGain = 1.0;
  if (options.normalizePeak && maxAbs > 1e-4) {
    const double peakNormGain = 0.90 / maxAbs;
    const double rmsTargetGain = inputRms > 1e-4
                                     ? std::min(0.42 / inputRms, 3.5 / maxAbs)
                                     : peakNormGain;
    normGain = std::min(16.0, std::max(peakNormGain, rmsTargetGain));
  }
  const double drive = std::clamp(options.limiterDrive, 0.25, 4.0);
  const double attackDecay = std::exp(-1.0 / (0.002 * targetHz));
  const double releaseDecay = std::exp(-1.0 / (0.060 * targetHz));
  std::vector<float> peaks(sampleCount);
  float* peaksPtr = peaks.data();
  double futurePeak = 0.0;
  // 素材已完整解码，可反向预视峰值，避免因检测延迟而削掉瞬态。
  for (std::size_t i = sampleCount; i-- > 0U;) {
    futurePeak =
        std::max(std::abs(static_cast<double>(workPtr[i]) * normGain * drive),
                 futurePeak * attackDecay);
    peaksPtr[i] = static_cast<float>(futurePeak);
  }
  double env = 0.0;
  double peakOut = 0.0;
  double sumSq = 0.0;
  out.pcm16.resize(sampleCount);
  std::int16_t* pcmPtr = out.pcm16.data();

  for (std::size_t i = 0U; i < sampleCount; ++i) {
    const double driven = static_cast<double>(workPtr[i]) * normGain * drive;
    env = std::max(static_cast<double>(peaksPtr[i]), env * releaseDecay);
    constexpr double kLimit = 0.98;
    const double gain = env > kLimit ? kLimit / env : 1.0;
    const double limited = std::clamp(driven * gain, -kLimit, kLimit);
    peakOut = std::max(peakOut, std::abs(limited));
    sumSq += limited * limited;
    pcmPtr[i] = static_cast<std::int16_t>(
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
  const std::size_t blockMax =
      codec_ == AUDIO_CODEC_PCM16
          ? AUDIO_PCM16_MAX_SAMPLES
          : (codec_ == AUDIO_CODEC_PCM8 ? AUDIO_PCM8_MAX_SAMPLES
                                        : AUDIO_ADPCM_MAX_SAMPLES);
  int stepIndex = 0;
  std::uint16_t seq = 1U;
  std::size_t offset = 0U;
  std::uint32_t rng = 0x5a3c9615U;
  double pcm8Err = 0.0;
  auto nextUniform = [&rng]() -> double {
    rng ^= rng << 13U;
    rng ^= rng >> 17U;
    rng ^= rng << 5U;
    return static_cast<double>(rng) * (1.0 / 4294967296.0);
  };

  while (offset < samples.size()) {
    const std::size_t count = std::min(blockMax, samples.size() - offset);
    AudioStreamFrame frame{};
    if (codec_ == AUDIO_CODEC_PCM16) {
      frame.seq = seq;
      frame.codec = AUDIO_CODEC_PCM16;
      frame.count = static_cast<std::uint8_t>(count);
      for (std::size_t i = 0U; i < count; ++i) {
        StreamWire_PutU16(frame.payload + i * 2U,
                          static_cast<std::uint16_t>(samples[offset + i]));
      }
    } else if (codec_ == AUDIO_CODEC_PCM8) {
      frame.seq = seq;
      frame.codec = AUDIO_CODEC_PCM8;
      frame.count = static_cast<std::uint8_t>(count);
      constexpr double kNoiseShape = 0.85;
      for (std::size_t i = 0U; i < count; ++i) {
        const std::int16_t sample = samples[offset + i];
        // 纯静音在残余误差归零后停止注入抖动，避免空闲帧底噪。
        if (sample == 0 && std::abs(pcm8Err) < 1e-6) {
          pcm8Err = 0.0;
          frame.payload[i] = 0U;
          continue;
        }
        const double target = static_cast<double>(sample) / 256.0;
        const double shaped = target + kNoiseShape * pcm8Err;
        const double dither = nextUniform() - nextUniform();
        const int scaled = std::clamp(
            static_cast<int>(std::llround(shaped + dither)), -128, 127);
        pcm8Err = std::clamp(shaped - static_cast<double>(scaled), -1.0, 1.0);
        frame.payload[i] =
            static_cast<std::uint8_t>(static_cast<std::int8_t>(scaled));
      }
    } else {
      (void)AudioIma_EncodeFrame(samples.data() + offset, count, seq,
                                 &stepIndex, &frame);
    }
    offset += count;
    if (offset >= samples.size()) {
      frame.flags |= AUDIO_FRAME_FLAG_EOF;
    }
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
