/** @file stream_wire.h
 *  @brief 串口精简遥测推流帧格式、Base64 编解码及 CRC-16 校验。
 */

#ifndef PHASECHORD_STREAM_WIRE_H
#define PHASECHORD_STREAM_WIRE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "communication/crc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 精简推流帧格式：$ + 64 字符无填充标准 Base64 + \n，共 66 字节。
 * 解码后的 48 字节按小端布局：前 46 字节为载荷，后 2 字节为
 * CRC-16/CCITT-FALSE。
 * 带力矩前馈的扩展帧在 46 字节载荷后追加 float32 和 2 个填零的保留字节，
 * 再接 CRC；保留字节使总长为 3 的倍数，Base64 无需填充。 */
enum {
  STREAM_FRAME_PREFIX = '$',
  STREAM_PAYLOAD_SIZE = 46,
  STREAM_ENCODED_SIZE = 64,
  STREAM_LINE_SIZE = 66,
  STREAM_TORQUE_PAYLOAD_SIZE = 52,
  STREAM_TORQUE_BINARY_SIZE = 54,
  STREAM_TORQUE_ENCODED_SIZE = 72,
  STREAM_TORQUE_LINE_SIZE = 74,
  STREAM_DEFAULT_HZ = 200,
  STREAM_MIN_HZ = 1,
  STREAM_MAX_HZ = 500,
  STREAM_STATE_FAULT = 6
};

enum {
  STREAM_FLAG_PWM = (1U << 0),
  STREAM_FLAG_FRESH = (1U << 1),
  STREAM_FLAG_ENCODER_VALID = (1U << 2),
  STREAM_FLAG_CURRENT_LIMITED = (1U << 3),
  STREAM_FLAG_VOLTAGE_LIMITED = (1U << 4),
  STREAM_FLAG_OUTER_CASCADE = (1U << 5),
  STREAM_FLAG_REFERENCE_VALID = (1U << 6),
  STREAM_FLAG_POSITION_VALID = (1U << 7)
};

typedef struct {
  uint32_t tick;
  uint8_t state;
  uint8_t fault;
  uint8_t board_fault;
  uint8_t flags;
  int32_t position_whole;
  float position_turn;
  float velocity;
  float reference_velocity;
  float position_error;
  float iq;
  float iq_ref;
  float id;
  float vq;
  uint16_t seq;
  uint8_t has_torque_ff; /* 非零时按扩展帧编码；解码时由帧长得出。 */
  float torque_ff;       /* 位置模式的外部力矩前馈，N·m；基本帧解码为 0。 */
} StreamSample;

/** 计算载荷的 CRC-16/CCITT-FALSE（多项式 0x1021，初值 0xffff）。 */
static inline uint16_t StreamWire_Crc16(const uint8_t* data, size_t size) {
  return PhaseChord_Crc16CcittFalse(data, size);
}

/** 将 AxisState 枚举值映射为协议状态字符串；越界时返回 "unknown"。 */
static inline const char* StreamWire_StateName(uint8_t state) {
  static const char* const kNames[] = {
      "idle",     "pwm_test", "current",   "position",  "calibration",
      "stopping", "fault",    "open_loop", "impedance", "tone",
  };
  if (state < sizeof(kNames) / sizeof(kNames[0])) {
    return kNames[state];
  }
  return "unknown";
}

static inline void StreamWire_PutU16(uint8_t* dst, uint16_t value) {
  dst[0] = (uint8_t)(value & 0xffU);
  dst[1] = (uint8_t)((value >> 8U) & 0xffU);
}

static inline void StreamWire_PutU32(uint8_t* dst, uint32_t value) {
  dst[0] = (uint8_t)(value & 0xffU);
  dst[1] = (uint8_t)((value >> 8U) & 0xffU);
  dst[2] = (uint8_t)((value >> 16U) & 0xffU);
  dst[3] = (uint8_t)((value >> 24U) & 0xffU);
}

static inline void StreamWire_PutF32(uint8_t* dst, float value) {
  uint32_t bits = 0;
  memcpy(&bits, &value, sizeof(bits));
  StreamWire_PutU32(dst, bits);
}

static inline uint16_t StreamWire_GetU16(const uint8_t* src) {
  return (uint16_t)((uint16_t)src[0] | ((uint16_t)src[1] << 8U));
}

static inline uint32_t StreamWire_GetU32(const uint8_t* src) {
  return (uint32_t)src[0] | ((uint32_t)src[1] << 8U) |
         ((uint32_t)src[2] << 16U) | ((uint32_t)src[3] << 24U);
}

static inline bool StreamWire_GetFiniteF32(const uint8_t* src, float* out) {
  const uint32_t bits = StreamWire_GetU32(src);
  if ((bits & 0x7f800000U) == 0x7f800000U) {
    return false;
  }
  memcpy(out, &bits, sizeof(*out));
  return true;
}

static inline int StreamWire_Base64Value(unsigned char ch) {
  if (ch >= 'A' && ch <= 'Z') return (int)(ch - 'A');
  if (ch >= 'a' && ch <= 'z') return (int)(ch - 'a' + 26);
  if (ch >= '0' && ch <= '9') return (int)(ch - '0' + 52);
  if (ch == '+') return 62;
  if (ch == '/') return 63;
  return -1;
}

/** 将长度是 3 的倍数的二进制块编码为无填充标准 Base64 写入 out（不含结尾
 * NUL）。 */
static inline size_t StreamWire_EncodeBase64(const uint8_t* bin, size_t bin_len,
                                             char* out) {
  static const char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  if (!bin || !out || (bin_len % 3U) != 0U) {
    return 0;
  }
  char* dst = out;
  for (size_t i = 0; i < bin_len; i += 3U) {
    const uint32_t triple = ((uint32_t)bin[i] << 16U) |
                            ((uint32_t)bin[i + 1U] << 8U) |
                            (uint32_t)bin[i + 2U];
    *dst++ = kAlphabet[(triple >> 18U) & 0x3fU];
    *dst++ = kAlphabet[(triple >> 12U) & 0x3fU];
    *dst++ = kAlphabet[(triple >> 6U) & 0x3fU];
    *dst++ = kAlphabet[triple & 0x3fU];
  }
  return (size_t)(dst - out);
}

/** 将长度是 4 的倍数的无填充标准 Base64 解码为二进制写入 bin。 */
static inline bool StreamWire_DecodeBase64(const char* src, size_t enc_len,
                                           uint8_t* bin, size_t bin_len) {
  if (!src || !bin || (enc_len % 4U) != 0U || (enc_len / 4U) * 3U != bin_len) {
    return false;
  }
  for (size_t i = 0; i < bin_len; i += 3U) {
    const int v0 = StreamWire_Base64Value((unsigned char)src[0]);
    const int v1 = StreamWire_Base64Value((unsigned char)src[1]);
    const int v2 = StreamWire_Base64Value((unsigned char)src[2]);
    const int v3 = StreamWire_Base64Value((unsigned char)src[3]);
    if (v0 < 0 || v1 < 0 || v2 < 0 || v3 < 0) {
      return false;
    }
    const uint32_t triple = ((uint32_t)v0 << 18U) | ((uint32_t)v1 << 12U) |
                            ((uint32_t)v2 << 6U) | (uint32_t)v3;
    bin[i] = (uint8_t)((triple >> 16U) & 0xffU);
    bin[i + 1U] = (uint8_t)((triple >> 8U) & 0xffU);
    bin[i + 2U] = (uint8_t)(triple & 0xffU);
    src += 4;
  }
  return true;
}

/** 将样本打包、附加 CRC-16 并编码为一行推流帧写入 out。
 * sample 和 out 均须非空。has_torque_ff 为零时 out 至少容纳
 * STREAM_LINE_SIZE + 1 字节，否则至少容纳 STREAM_TORQUE_LINE_SIZE + 1 字节。
 * 返回写入的字符数（不含结尾 NUL）；参数为空时返回 0。 */
static inline size_t StreamWire_Encode(const StreamSample* sample, char* out) {
  if (!sample || !out) {
    return 0;
  }

  uint8_t bin[STREAM_TORQUE_BINARY_SIZE];
  size_t payload = STREAM_PAYLOAD_SIZE;
  uint32_t whole_bits = 0;
  memcpy(&whole_bits, &sample->position_whole, sizeof(whole_bits));

  StreamWire_PutU32(bin + 0, sample->tick);
  bin[4] = sample->state;
  bin[5] = sample->fault;
  bin[6] = sample->board_fault;
  bin[7] = sample->flags;
  StreamWire_PutU32(bin + 8, whole_bits);
  StreamWire_PutF32(bin + 12, sample->position_turn);
  StreamWire_PutF32(bin + 16, sample->velocity);
  StreamWire_PutF32(bin + 20, sample->reference_velocity);
  StreamWire_PutF32(bin + 24, sample->position_error);
  StreamWire_PutF32(bin + 28, sample->iq);
  StreamWire_PutF32(bin + 32, sample->iq_ref);
  StreamWire_PutF32(bin + 36, sample->id);
  StreamWire_PutF32(bin + 40, sample->vq);
  StreamWire_PutU16(bin + 44, sample->seq);
  if (sample->has_torque_ff) {
    StreamWire_PutF32(bin + STREAM_PAYLOAD_SIZE, sample->torque_ff);
    StreamWire_PutU16(bin + STREAM_PAYLOAD_SIZE + 4, 0U);
    payload = STREAM_TORQUE_PAYLOAD_SIZE;
  }
  StreamWire_PutU16(bin + payload, StreamWire_Crc16(bin, payload));

  out[0] = (char)STREAM_FRAME_PREFIX;
  size_t length = 1U + StreamWire_EncodeBase64(bin, payload + 2U, out + 1);
  out[length++] = '\n';
  out[length] = '\0';
  return length;
}

/** 解码并校验一行精简推流帧，按长度区分基本帧与扩展帧；允许行尾带可选
 * CR/LF。
 * 校验前缀、长度、Base64 字符集、CRC-16 以及全部浮点字段为有限值。
 * 成功写入 out 并返回 true；失败返回 false 且不承诺 out 保持原值。 */
static inline bool StreamWire_Decode(const char* line, size_t length,
                                     StreamSample* out) {
  if (!line || !out) {
    return false;
  }
  while (length > 0U &&
         (line[length - 1U] == '\n' || line[length - 1U] == '\r')) {
    --length;
  }
  const bool extended = length == (size_t)(1U + STREAM_TORQUE_ENCODED_SIZE);
  if ((!extended && length != (size_t)(1U + STREAM_ENCODED_SIZE)) ||
      line[0] != (char)STREAM_FRAME_PREFIX) {
    return false;
  }

  const size_t payload =
      extended ? STREAM_TORQUE_PAYLOAD_SIZE : STREAM_PAYLOAD_SIZE;
  uint8_t bin[STREAM_TORQUE_BINARY_SIZE];
  if (!StreamWire_DecodeBase64(line + 1, length - 1U, bin, payload + 2U)) {
    return false;
  }

  if (StreamWire_GetU16(bin + payload) != StreamWire_Crc16(bin, payload)) {
    return false;
  }

  StreamSample decoded;
  decoded.has_torque_ff = extended;
  decoded.torque_ff = 0.0f;
  if (extended &&
      !StreamWire_GetFiniteF32(bin + STREAM_PAYLOAD_SIZE, &decoded.torque_ff)) {
    return false;
  }
  uint32_t whole_bits = StreamWire_GetU32(bin + 8);
  memcpy(&decoded.position_whole, &whole_bits, sizeof(decoded.position_whole));
  decoded.tick = StreamWire_GetU32(bin + 0);
  decoded.state = bin[4];
  decoded.fault = bin[5];
  decoded.board_fault = bin[6];
  decoded.flags = bin[7];
  if (!StreamWire_GetFiniteF32(bin + 12, &decoded.position_turn) ||
      !StreamWire_GetFiniteF32(bin + 16, &decoded.velocity) ||
      !StreamWire_GetFiniteF32(bin + 20, &decoded.reference_velocity) ||
      !StreamWire_GetFiniteF32(bin + 24, &decoded.position_error) ||
      !StreamWire_GetFiniteF32(bin + 28, &decoded.iq) ||
      !StreamWire_GetFiniteF32(bin + 32, &decoded.iq_ref) ||
      !StreamWire_GetFiniteF32(bin + 36, &decoded.id) ||
      !StreamWire_GetFiniteF32(bin + 40, &decoded.vq)) {
    return false;
  }
  decoded.seq = StreamWire_GetU16(bin + 44);
  *out = decoded;
  return true;
}

#ifdef __cplusplus
}
#endif

#endif
