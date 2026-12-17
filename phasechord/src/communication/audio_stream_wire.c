/** @file audio_stream_wire.c
 *  @brief 音频流帧编解码与半字节表 CRC-16（避免跨翻译单元内联膨胀）。
 */

#include "communication/audio_stream_wire.h"

#if defined(__clang__) && defined(__arm__)
#define AUDIO_CODEC_OPT __attribute__((noinline, minsize))
#else
#define AUDIO_CODEC_OPT
#endif

static const int8_t kAudioImaIndexTable[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8,
};
static const int16_t kAudioImaStepTable[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,
    19,    21,    23,    25,    28,    31,    34,    37,    41,    45,
    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
    130,   143,   157,   173,   190,   209,   230,   253,   279,   307,
    337,   371,   408,   449,   494,   544,   598,   658,   724,   796,
    876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
    2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,
    5894,  6484,  7132,  7845,  8630,  9493,  10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};

AUDIO_CODEC_OPT static uint16_t AudioStream_Crc16(const uint8_t* data,
                                                  size_t size) {
  static const uint16_t kNibbleTable[16] = {
      0x0000U, 0x1021U, 0x2042U, 0x3063U, 0x4084U, 0x50a5U, 0x60c6U, 0x70e7U,
      0x8108U, 0x9129U, 0xa14aU, 0xb16bU, 0xc18cU, 0xd1adU, 0xe1ceU, 0xf1efU,
  };
  uint16_t crc = 0xffffU;
  for (size_t i = 0U; i < size; ++i) {
    const uint8_t byte = data[i];
    crc = (uint16_t)((crc << 4U) ^
                     kNibbleTable[((crc >> 12U) ^ (byte >> 4U)) & 0x0fU]);
    crc = (uint16_t)((crc << 4U) ^
                     kNibbleTable[((crc >> 12U) ^ (byte & 0x0fU)) & 0x0fU]);
  }
  return crc;
}

static int16_t AudioIma_DecodeNibble(uint8_t nibble, int32_t* predictor,
                                     int* step_index) {
  const int32_t step = kAudioImaStepTable[*step_index];
  int32_t diff = step >> 3;
  if (nibble & 1U) diff += step >> 2;
  if (nibble & 2U) diff += step >> 1;
  if (nibble & 4U) diff += step;
  if (nibble & 8U) diff = -diff;
  *predictor = AudioIma_ClampSample(*predictor + diff);
  *step_index =
      AudioIma_ClampIndex(*step_index + kAudioImaIndexTable[nibble & 0x0fU]);
  return (int16_t)(*predictor);
}

bool AudioIma_EncodeFrame(const int16_t* samples, size_t count, uint16_t seq,
                          int* step_index, AudioStreamFrame* out) {
  if (!samples || !step_index || !out || count == 0U ||
      count > AUDIO_ADPCM_MAX_SAMPLES) {
    return false;
  }
  int idx = AudioIma_ClampIndex(*step_index);
  int32_t predictor = samples[0];

  memset(out, 0, sizeof(*out));
  out->seq = seq;
  out->codec = AUDIO_CODEC_IMA_ADPCM;
  out->count = (uint8_t)count;
  out->init_predictor = (int16_t)predictor;
  out->init_step_index = (uint8_t)idx;

  for (size_t i = 1U; i < count; ++i) {
    int32_t diff = (int32_t)samples[i] - predictor;
    uint8_t nibble = 0U;
    if (diff < 0) {
      nibble = 8U;
      diff = -diff;
    }
    const int32_t step = kAudioImaStepTable[idx];
    int32_t delta = step >> 3;
    if (diff >= step) {
      nibble |= 4U;
      diff -= step;
      delta += step;
    }
    if (diff >= (step >> 1)) {
      nibble |= 2U;
      diff -= (step >> 1);
      delta += (step >> 1);
    }
    if (diff >= (step >> 2)) {
      nibble |= 1U;
      delta += (step >> 2);
    }
    predictor = AudioIma_ClampSample((nibble & 8U) ? (predictor - delta)
                                                   : (predictor + delta));
    idx = AudioIma_ClampIndex(idx + kAudioImaIndexTable[nibble & 0x0fU]);

    const size_t nibble_pos = i - 1U;
    if ((nibble_pos & 1U) == 0U) {
      out->payload[nibble_pos >> 1U] = nibble;
    } else {
      out->payload[nibble_pos >> 1U] |= (uint8_t)(nibble << 4U);
    }
  }
  *step_index = idx;
  return true;
}

AUDIO_CODEC_OPT size_t AudioFrame_DecodeSamples(const AudioStreamFrame* frame,
                                                int16_t* out_samples,
                                                size_t capacity) {
  if (!frame || !out_samples || frame->count == 0U) {
    return 0;
  }
  if (frame->codec == AUDIO_CODEC_IMA_ADPCM) {
    if (frame->count > AUDIO_ADPCM_MAX_SAMPLES ||
        frame->init_step_index > 88U || capacity < frame->count) {
      return 0;
    }
    int32_t predictor = frame->init_predictor;
    int step_index = (int)frame->init_step_index;
    out_samples[0] = (int16_t)predictor;
    for (size_t i = 1U; i < frame->count; ++i) {
      const size_t nibble_pos = i - 1U;
      const uint8_t packed = frame->payload[nibble_pos >> 1U];
      const uint8_t nibble =
          (nibble_pos & 1U) == 0U ? (packed & 0x0fU) : ((packed >> 4U) & 0x0fU);
      out_samples[i] = AudioIma_DecodeNibble(nibble, &predictor, &step_index);
    }
    return frame->count;
  }
  if (frame->codec == AUDIO_CODEC_PCM8) {
    if (frame->count > AUDIO_PCM8_MAX_SAMPLES || capacity < frame->count) {
      return 0;
    }
    for (size_t i = 0U; i < frame->count; ++i) {
      const int8_t s = (int8_t)frame->payload[i];
      out_samples[i] = (int16_t)((int16_t)s * 256);
    }
    return frame->count;
  }
  if (frame->codec == AUDIO_CODEC_PCM16) {
    if (frame->count > AUDIO_PCM16_MAX_SAMPLES || capacity < frame->count) {
      return 0;
    }
    for (size_t i = 0U; i < frame->count; ++i) {
      out_samples[i] = (int16_t)StreamWire_GetU16(frame->payload + i * 2U);
    }
    return frame->count;
  }
  return 0;
}

size_t AudioFrame_Encode(const AudioStreamFrame* frame,
                         char out[AUDIO_FRAME_LINE_SIZE + 1]) {
  if (!frame || !out) {
    return 0;
  }
  uint8_t bin[AUDIO_FRAME_BINARY_SIZE];
  StreamWire_PutU16(bin + 0, frame->seq);
  bin[2] = frame->codec;
  bin[3] = frame->count;
  StreamWire_PutU16(bin + 4, (uint16_t)frame->init_predictor);
  bin[6] = frame->init_step_index;
  bin[7] = frame->flags;
  memcpy(bin + AUDIO_FRAME_HEADER_SIZE, frame->payload,
         AUDIO_FRAME_PAYLOAD_SIZE);
  StreamWire_PutU16(bin + AUDIO_FRAME_CRC_OFFSET,
                    AudioStream_Crc16(bin, AUDIO_FRAME_CRC_OFFSET));

  out[0] = (char)AUDIO_FRAME_PREFIX;
  (void)StreamWire_EncodeBase64(bin, AUDIO_FRAME_BINARY_SIZE, out + 1);
  out[1U + AUDIO_FRAME_ENCODED_SIZE] = '\n';
  out[AUDIO_FRAME_LINE_SIZE] = '\0';
  return AUDIO_FRAME_LINE_SIZE;
}

AUDIO_CODEC_OPT bool AudioFrame_Decode(const char* line, size_t length,
                                       AudioStreamFrame* out) {
  if (!line || !out) {
    return false;
  }
  while (length > 0U &&
         (line[length - 1U] == '\n' || line[length - 1U] == '\r')) {
    --length;
  }
  if (length != (size_t)(1U + AUDIO_FRAME_ENCODED_SIZE) ||
      line[0] != (char)AUDIO_FRAME_PREFIX) {
    return false;
  }
  uint8_t bin[AUDIO_FRAME_BINARY_SIZE];
  if (!StreamWire_DecodeBase64(line + 1, AUDIO_FRAME_ENCODED_SIZE, bin,
                               AUDIO_FRAME_BINARY_SIZE)) {
    return false;
  }
  if (StreamWire_GetU16(bin + AUDIO_FRAME_CRC_OFFSET) !=
      AudioStream_Crc16(bin, AUDIO_FRAME_CRC_OFFSET)) {
    return false;
  }
  AudioStreamFrame decoded;
  decoded.seq = StreamWire_GetU16(bin + 0);
  decoded.codec = bin[2];
  decoded.count = bin[3];
  decoded.init_predictor = (int16_t)StreamWire_GetU16(bin + 4);
  decoded.init_step_index = bin[6];
  decoded.flags = bin[7];
  if (decoded.count == 0U) {
    return false;
  }
  if (decoded.codec == AUDIO_CODEC_IMA_ADPCM) {
    if (decoded.count > AUDIO_ADPCM_MAX_SAMPLES ||
        decoded.init_step_index > 88U) {
      return false;
    }
  } else if (decoded.codec == AUDIO_CODEC_PCM8) {
    if (decoded.count > AUDIO_PCM8_MAX_SAMPLES) {
      return false;
    }
  } else if (decoded.codec == AUDIO_CODEC_PCM16) {
    if (decoded.count > AUDIO_PCM16_MAX_SAMPLES) {
      return false;
    }
  } else {
    return false;
  }
  memcpy(decoded.payload, bin + AUDIO_FRAME_HEADER_SIZE,
         AUDIO_FRAME_PAYLOAD_SIZE);
  *out = decoded;
  return true;
}

AUDIO_CODEC_OPT size_t AudioFeedback_Encode(
    const AudioFeedback* fb, char out[AUDIO_FEEDBACK_LINE_SIZE + 1]) {
  if (!fb || !out) {
    return 0;
  }
  uint8_t bin[AUDIO_FEEDBACK_BINARY_SIZE];
  StreamWire_PutU16(bin + 0, fb->buffered_samples);
  StreamWire_PutU16(bin + 2, fb->capacity_samples);
  StreamWire_PutU16(bin + 4, fb->last_seq);
  StreamWire_PutU16(bin + 6, fb->rx_packets);
  StreamWire_PutU16(bin + 8, fb->underruns);
  StreamWire_PutU16(bin + 10, fb->drops);
  bin[12] = fb->state;
  bin[13] = fb->flags;
  StreamWire_PutU16(bin + 14, fb->rms_gain_q12);
  StreamWire_PutU16(bin + AUDIO_FEEDBACK_PAYLOAD_SIZE,
                    AudioStream_Crc16(bin, AUDIO_FEEDBACK_PAYLOAD_SIZE));

  out[0] = (char)AUDIO_FEEDBACK_PREFIX;
  (void)StreamWire_EncodeBase64(bin, AUDIO_FEEDBACK_BINARY_SIZE, out + 1);
  out[1U + AUDIO_FEEDBACK_ENCODED_SIZE] = '\n';
  out[AUDIO_FEEDBACK_LINE_SIZE] = '\0';
  return AUDIO_FEEDBACK_LINE_SIZE;
}

bool AudioFeedback_Decode(const char* line, size_t length, AudioFeedback* out) {
  if (!line || !out) {
    return false;
  }
  while (length > 0U &&
         (line[length - 1U] == '\n' || line[length - 1U] == '\r')) {
    --length;
  }
  if (length != (size_t)(1U + AUDIO_FEEDBACK_ENCODED_SIZE) ||
      line[0] != (char)AUDIO_FEEDBACK_PREFIX) {
    return false;
  }
  uint8_t bin[AUDIO_FEEDBACK_BINARY_SIZE];
  if (!StreamWire_DecodeBase64(line + 1, AUDIO_FEEDBACK_ENCODED_SIZE, bin,
                               AUDIO_FEEDBACK_BINARY_SIZE)) {
    return false;
  }
  if (StreamWire_GetU16(bin + AUDIO_FEEDBACK_PAYLOAD_SIZE) !=
      AudioStream_Crc16(bin, AUDIO_FEEDBACK_PAYLOAD_SIZE)) {
    return false;
  }
  out->buffered_samples = StreamWire_GetU16(bin + 0);
  out->capacity_samples = StreamWire_GetU16(bin + 2);
  out->last_seq = StreamWire_GetU16(bin + 4);
  out->rx_packets = StreamWire_GetU16(bin + 6);
  out->underruns = StreamWire_GetU16(bin + 8);
  out->drops = StreamWire_GetU16(bin + 10);
  out->state = bin[12];
  out->flags = bin[13];
  out->rms_gain_q12 = StreamWire_GetU16(bin + 14);
  return true;
}
