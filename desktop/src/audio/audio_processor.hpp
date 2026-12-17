/** @file audio_processor.hpp
 *  @brief 上位机音频解码（WAV 与可选 ffmpeg 回退）、电机声学 DSP
 * 预处理与协议分包。
 */

#pragma once

#include <QByteArray>
#include <QString>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "communication/audio_stream_wire.h"

namespace phasechord::audio {

/** 归一化到 [-1, 1] 的单声道浮点音频缓冲。 */
struct AudioBuffer {
  int sampleRateHz = 0;
  std::vector<float> mono;

  bool empty() const { return mono.empty() || sampleRateHz <= 0; }
  double durationS() const {
    return sampleRateHz > 0 ? static_cast<double>(mono.size()) /
                                  static_cast<double>(sampleRateHz)
                            : 0.0;
  }
};

/** 音频文件解码结果；失败时 error 说明原因（中文）。 */
struct DecodeResult {
  bool ok = false;
  AudioBuffer buffer;
  QString error;
};

/** 针对电机绕组扬声器的 DSP 预处理参数。 */
struct AudioDspOptions {
  int targetSampleHz = 16000;
  double pwmHz = 20000.0;
  double highPassHz = 180.0;
  bool rlPreEmphasis = true;
  double phaseResistanceOhm = 2.55;
  double phaseInductanceH = 0.00086;
  double currentBandwidthHz = 0.0;
  double limiterDrive = 1.0;
  bool normalizePeak = true;
};

/** 完成重采样与限幅的 16-bit PCM 输出及电平统计。 */
struct ProcessedAudio {
  int sampleRateHz = 0;
  std::vector<std::int16_t> pcm16;
  double inputDurationS = 0.0;
  double outputDurationS = 0.0;
  double peakNorm = 0.0;
  double rmsNorm = 0.0;
};

/** 解析内存中的标准 WAV（8/16/24-bit PCM 及 32-bit IEEE
 * float，自动混缩单声道）。 */
DecodeResult ParseWavBytes(const QByteArray& bytes);

/** 加载音频文件；原生支持 WAV，其余格式尝试调用系统中的 ffmpeg 转为单声道 PCM。
 *  传入 cancel 且置位时会尽快中断解码并返回失败。
 */
DecodeResult LoadAudioFile(const QString& path,
                           const std::atomic<bool>* cancel = nullptr);

/** 执行带限重采样、高通、RL 与电流环低频补偿、低通及采样峰值限幅。
 * 调用方须使 highPassHz 与固件的最低频率纹波预算一致。
 * 当 rlPreEmphasis 为真且 currentBandwidthHz > 0 时按电流环带宽做有界低架补偿。
 * 空输入、重采样滤波表超过 64 MiB 或 cancel 置位时返回空
 * PCM；不保证重建波形的真峰值。
 */
ProcessedAudio ProcessAudio(const AudioBuffer& input,
                            const AudioDspOptions& options,
                            const std::atomic<bool>* cancel = nullptr);

/** 将 16-bit PCM 样本打包为带序号的 ! 数据帧（IMA-ADPCM、加抖动整形的 PCM8 或
 * 无损 PCM16）。 */
class AudioStreamPacketizer {
 public:
  AudioStreamPacketizer() = default;
  AudioStreamPacketizer(std::vector<std::int16_t> samples, int sampleRateHz,
                        AudioCodec codec = AUDIO_CODEC_IMA_ADPCM);

  bool empty() const { return frames_.empty(); }
  AudioCodec codec() const { return codec_; }
  int sampleRateHz() const { return sample_rate_hz_; }
  std::size_t totalFrames() const { return frames_.size(); }
  std::size_t totalSamples() const { return total_samples_; }
  double durationS() const {
    return sample_rate_hz_ > 0 ? static_cast<double>(total_samples_) /
                                     static_cast<double>(sample_rate_hz_)
                               : 0.0;
  }
  const AudioStreamFrame& frameAt(std::size_t index) const {
    return frames_.at(index);
  }
  QByteArray encodedLineAt(std::size_t index) const;
  std::size_t sampleOffsetAtFrame(std::size_t frameIndex) const;

 private:
  AudioCodec codec_ = AUDIO_CODEC_IMA_ADPCM;
  int sample_rate_hz_ = 0;
  std::size_t total_samples_ = 0;
  std::vector<AudioStreamFrame> frames_;
  std::vector<std::size_t> cumulative_samples_;
};

}  // namespace phasechord::audio
