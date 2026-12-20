/** @file audio_stream_wire.h
 *  @brief 音频流帧协议（! 数据帧与 @ 水位帧）及 IMA-ADPCM/PCM8/PCM16
 * 编解码接口。
 */

#ifndef PHASECHORD_AUDIO_STREAM_WIRE_H
#define PHASECHORD_AUDIO_STREAM_WIRE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "communication/stream_wire.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 上位机 -> 固件音频数据帧：! + 96 字符无填充 Base64 + \n，共 98 字节。
 * 解码后的 72 字节按小端布局，前 70 字节为头+载荷，末 2 字节为 CRC-16。
 * 固件 -> 上位机水位反馈帧：@ + 24 字符无填充 Base64 + \n，共 26 字节。 */
enum {
  AUDIO_FRAME_PREFIX = '!',
  AUDIO_FRAME_HEADER_SIZE = 8,
  AUDIO_FRAME_PAYLOAD_SIZE = 62,
  AUDIO_FRAME_CRC_OFFSET = 70,
  AUDIO_FRAME_BINARY_SIZE = 72,
  AUDIO_FRAME_ENCODED_SIZE = 96,
  AUDIO_FRAME_LINE_SIZE = 98,
  AUDIO_ADPCM_MAX_SAMPLES = 125,
  AUDIO_PCM8_MAX_SAMPLES = 62,
  AUDIO_PCM16_MAX_SAMPLES = 31,

  AUDIO_FEEDBACK_PREFIX = '@',
  AUDIO_FEEDBACK_PAYLOAD_SIZE = 16,
  AUDIO_FEEDBACK_BINARY_SIZE = 18,
  AUDIO_FEEDBACK_ENCODED_SIZE = 24,
  AUDIO_FEEDBACK_LINE_SIZE = 26,
};

typedef enum {
  AUDIO_CODEC_IMA_ADPCM = 0,
  AUDIO_CODEC_PCM8 = 1,
  AUDIO_CODEC_PCM16 = 2,
} AudioCodec;

typedef enum {
  AUDIO_STREAM_IDLE = 0,
  AUDIO_STREAM_PRIMING = 1,
  AUDIO_STREAM_PLAYING = 2,
  AUDIO_STREAM_RELEASING = 3,
} AudioStreamState;

enum {
  AUDIO_FRAME_FLAG_EOF = (1U << 0),
};

enum {
  AUDIO_FB_FLAG_ACTIVE = (1U << 0),
  AUDIO_FB_FLAG_D_AXIS = (1U << 1),
  AUDIO_FB_FLAG_THERMAL_LIMITED = (1U << 2),
  AUDIO_FB_FLAG_VOLTAGE_LIMITED = (1U << 3),
};

typedef struct {
  uint16_t seq;
  uint8_t codec;
  uint8_t count;
  int16_t init_predictor;
  uint8_t init_step_index;
  uint8_t flags;
  uint8_t payload[AUDIO_FRAME_PAYLOAD_SIZE];
} AudioStreamFrame;

typedef struct {
  uint16_t buffered_samples;
  uint16_t capacity_samples;
  uint16_t last_seq;
  uint16_t rx_packets;
  uint16_t underruns;
  uint16_t drops;
  uint8_t state;
  uint8_t flags;
  uint16_t rms_gain_q12;
} AudioFeedback;

static inline int32_t AudioIma_ClampSample(int32_t value) {
  if (value > 32767) return 32767;
  if (value < -32768) return -32768;
  return value;
}

static inline int AudioIma_ClampIndex(int index) {
  if (index < 0) return 0;
  if (index > 88) return 88;
  return index;
}

/** 将 1..125 个 16-bit PCM 样本编码为独立可解的 IMA-ADPCM 帧。 */
bool AudioIma_EncodeFrame(const int16_t* samples, size_t count, uint16_t seq,
                          int* step_index, AudioStreamFrame* out);
/** 将已校验的 AudioStreamFrame 解码为 16-bit PCM 样本写入 out_samples。 */
size_t AudioFrame_DecodeSamples(const AudioStreamFrame* frame,
                                int16_t* out_samples, size_t capacity);
size_t AudioFrame_Encode(const AudioStreamFrame* frame,
                         char out[AUDIO_FRAME_LINE_SIZE + 1]);
bool AudioFrame_Decode(const char* line, size_t length, AudioStreamFrame* out);
size_t AudioFeedback_Encode(const AudioFeedback* fb,
                            char out[AUDIO_FEEDBACK_LINE_SIZE + 1]);
bool AudioFeedback_Decode(const char* line, size_t length, AudioFeedback* out);

#ifdef __cplusplus
}
#endif

#endif
