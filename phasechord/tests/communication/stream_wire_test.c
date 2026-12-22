/** @file stream_wire_test.c
 *  @brief 精简推流帧的 Base64 编解码、CRC-16 及异常帧拒收测试。
 */

#include "communication/stream_wire.h"

#include <assert.h>
#include <math.h>
#include <string.h>

static uint16_t ReferenceCrc(const uint8_t* data, size_t size) {
  uint16_t crc = 0xffffU;
  for (size_t i = 0; i < size; ++i) {
    crc ^= (uint16_t)((uint16_t)data[i] << 8U);
    for (unsigned bit = 0; bit < 8; ++bit) {
      crc = (uint16_t)((crc << 1U) ^ ((crc & 0x8000U) ? 0x1021U : 0U));
    }
  }
  return crc;
}

static void CheckCrcCompatibility(void) {
  uint8_t bytes[257];
  for (unsigned seed = 0; seed < 256; ++seed) {
    for (size_t i = 0; i < sizeof(bytes); ++i) {
      bytes[i] = (uint8_t)(seed + i * 73);
    }
    for (size_t length = 0; length <= sizeof(bytes); ++length) {
      assert(StreamWire_Crc16(bytes, length) == ReferenceCrc(bytes, length));
    }
  }
  assert(StreamWire_Crc16((const uint8_t*)"123456789", 9) == 0x29b1U);
}

static StreamSample DecodeOrDie(const char* line) {
  StreamSample out;
  memset(&out, 0, sizeof(out));
  assert(StreamWire_Decode(line, strlen(line), &out));
  return out;
}

static void CheckRejectsModifiedPayload(void) {
  const StreamSample input = {
      0x12345678U,
      3U,
      0U,
      0U,
      STREAM_FLAG_PWM | STREAM_FLAG_FRESH | STREAM_FLAG_ENCODER_VALID |
          STREAM_FLAG_OUTER_CASCADE | STREAM_FLAG_REFERENCE_VALID |
          STREAM_FLAG_POSITION_VALID,
      -42,
      0.875f,
      -6.25f,
      6.5f,
      -0.015625f,
      1.125f,
      1.25f,
      -0.0625f,
      4.5f,
      513U,
      0U,
      0.0f,
  };
  char line[STREAM_LINE_SIZE + 1];
  const size_t n = StreamWire_Encode(&input, line);
  assert(n == STREAM_LINE_SIZE);
  assert(line[0] == '$');
  assert(line[STREAM_LINE_SIZE - 1] == '\n');
  assert(line[STREAM_LINE_SIZE] == '\0');
  assert(strchr(line, '=') == NULL);

  const StreamSample roundtrip = DecodeOrDie(line);
  assert(roundtrip.tick == input.tick);
  assert(roundtrip.state == input.state);
  assert(roundtrip.fault == input.fault);
  assert(roundtrip.board_fault == input.board_fault);
  assert(roundtrip.flags == input.flags);
  assert(roundtrip.position_whole == input.position_whole);
  assert(roundtrip.position_turn == input.position_turn);
  assert(roundtrip.velocity == input.velocity);
  assert(roundtrip.reference_velocity == input.reference_velocity);
  assert(roundtrip.position_error == input.position_error);
  assert(roundtrip.iq == input.iq);
  assert(roundtrip.iq_ref == input.iq_ref);
  assert(roundtrip.id == input.id);
  assert(roundtrip.vq == input.vq);
  assert(roundtrip.seq == input.seq);

  /* 允许 CRLF 结尾以及不含换行的裁剪文本。 */
  char crlf[STREAM_LINE_SIZE + 2];
  memcpy(crlf, line, STREAM_LINE_SIZE - 1);
  crlf[STREAM_LINE_SIZE - 1] = '\r';
  crlf[STREAM_LINE_SIZE] = '\n';
  crlf[STREAM_LINE_SIZE + 1] = '\0';
  StreamSample alt;
  assert(StreamWire_Decode(crlf, strlen(crlf), &alt));
  assert(StreamWire_Decode(line, STREAM_LINE_SIZE - 1, &alt));

  /* 单字符篡改导致 CRC 失败或非法 Base64，须拒收。 */
  for (size_t i = 1; i < STREAM_LINE_SIZE - 1; ++i) {
    char mutated[STREAM_LINE_SIZE + 1];
    memcpy(mutated, line, sizeof(mutated));
    mutated[i] = (mutated[i] == 'A') ? 'B' : 'A';
    StreamSample unused;
    assert(!StreamWire_Decode(mutated, STREAM_LINE_SIZE, &unused));
  }

  /* 前缀、长度及非法 Base64 字符拒收。 */
  StreamSample unused;
  char bad_prefix[STREAM_LINE_SIZE + 1];
  memcpy(bad_prefix, line, sizeof(bad_prefix));
  bad_prefix[0] = '@';
  assert(!StreamWire_Decode(bad_prefix, STREAM_LINE_SIZE, &unused));

  bad_prefix[0] = '$';
  bad_prefix[10] = '=';
  assert(!StreamWire_Decode(bad_prefix, STREAM_LINE_SIZE, &unused));
  bad_prefix[10] = ' ';
  assert(!StreamWire_Decode(bad_prefix, STREAM_LINE_SIZE, &unused));
  assert(!StreamWire_Decode(line, STREAM_LINE_SIZE - 2, &unused));
  assert(!StreamWire_Decode(NULL, STREAM_LINE_SIZE, &unused));
  assert(!StreamWire_Decode(line, STREAM_LINE_SIZE, NULL));
  assert(StreamWire_Encode(NULL, line) == 0U);
  assert(StreamWire_Encode(&input, NULL) == 0U);
}

/* 扩展帧附带力矩前馈；基本帧的字段解码后须与扩展帧一致。 */
static void CheckTorqueFrame(void) {
  StreamSample input;
  memset(&input, 0, sizeof(input));
  input.tick = 7U;
  input.position_whole = -3;
  input.vq = 2.5f;
  input.seq = 9U;
  input.has_torque_ff = 1U;
  input.torque_ff = -0.0125f;
  char line[STREAM_TORQUE_LINE_SIZE + 1];
  assert(StreamWire_Encode(&input, line) == STREAM_TORQUE_LINE_SIZE);
  assert(line[STREAM_TORQUE_LINE_SIZE - 1] == '\n');
  assert(line[STREAM_TORQUE_LINE_SIZE] == '\0');
  const StreamSample out = DecodeOrDie(line);
  assert(out.has_torque_ff && out.torque_ff == input.torque_ff);
  assert(out.tick == input.tick && out.seq == input.seq);
  assert(out.position_whole == input.position_whole && out.vq == input.vq);

  StreamSample unused;
  for (size_t i = 1; i < STREAM_TORQUE_LINE_SIZE - 1; ++i) {
    char mutated[STREAM_TORQUE_LINE_SIZE + 1];
    memcpy(mutated, line, sizeof(mutated));
    mutated[i] = (mutated[i] == 'A') ? 'B' : 'A';
    assert(!StreamWire_Decode(mutated, STREAM_TORQUE_LINE_SIZE, &unused));
  }
  /* 截断到基本帧长度后不得当作基本帧接受。 */
  assert(!StreamWire_Decode(line, STREAM_LINE_SIZE - 1, &unused));

  input.torque_ff = NAN;
  assert(StreamWire_Encode(&input, line) == STREAM_TORQUE_LINE_SIZE);
  assert(!StreamWire_Decode(line, STREAM_TORQUE_LINE_SIZE, &unused));

  /* 未请求前馈时仍是基本帧，解码后前馈为零。 */
  input.has_torque_ff = 0U;
  assert(StreamWire_Encode(&input, line) == STREAM_LINE_SIZE);
  const StreamSample basic = DecodeOrDie(line);
  assert(!basic.has_torque_ff && basic.torque_ff == 0.0f);
}

static void CheckStatesFlagsAndBounds(void) {
  const char* const expected_states[] = {
      "idle",     "pwm_test", "current",   "position",  "calibration",
      "stopping", "fault",    "open_loop", "impedance", "tone",
  };
  for (uint8_t s = 0; s < 10; ++s) {
    assert(strcmp(StreamWire_StateName(s), expected_states[s]) == 0);
  }
  assert(strcmp(StreamWire_StateName(10), "unknown") == 0);
  assert(strcmp(StreamWire_StateName(255), "unknown") == 0);

  for (unsigned bit = 0; bit < 8U; ++bit) {
    StreamSample s;
    memset(&s, 0, sizeof(s));
    s.tick = 0xffffffffU;
    s.state = (uint8_t)bit;
    s.fault = (uint8_t)(bit + 1U);
    s.board_fault = (uint8_t)(bit + 2U);
    s.flags = (uint8_t)(1U << bit);
    s.position_whole = (bit & 1U) ? INT32_MIN : INT32_MAX;
    s.seq = (bit & 1U) ? 65535U : 0U;

    char line[STREAM_LINE_SIZE + 1];
    assert(StreamWire_Encode(&s, line) == STREAM_LINE_SIZE);
    const StreamSample out = DecodeOrDie(line);
    assert(out.flags == s.flags);
    assert(out.position_whole == s.position_whole);
    assert(out.seq == s.seq);
    assert(out.tick == s.tick);
  }
}

static void CheckRejectsNonFiniteFloats(void) {
  const float bad_values[] = {NAN, INFINITY, -INFINITY};
  for (size_t v = 0; v < sizeof(bad_values) / sizeof(bad_values[0]); ++v) {
    for (unsigned field = 0; field < 8U; ++field) {
      StreamSample s;
      memset(&s, 0, sizeof(s));
      switch (field) {
        case 0:
          s.position_turn = bad_values[v];
          break;
        case 1:
          s.velocity = bad_values[v];
          break;
        case 2:
          s.reference_velocity = bad_values[v];
          break;
        case 3:
          s.position_error = bad_values[v];
          break;
        case 4:
          s.iq = bad_values[v];
          break;
        case 5:
          s.iq_ref = bad_values[v];
          break;
        case 6:
          s.id = bad_values[v];
          break;
        case 7:
          s.vq = bad_values[v];
          break;
      }
      char line[STREAM_LINE_SIZE + 1];
      assert(StreamWire_Encode(&s, line) == STREAM_LINE_SIZE);
      StreamSample out;
      assert(!StreamWire_Decode(line, STREAM_LINE_SIZE, &out));
    }
  }
}

int main(void) {
  CheckCrcCompatibility();
  CheckRejectsModifiedPayload();
  CheckTorqueFrame();
  CheckStatesFlagsAndBounds();
  CheckRejectsNonFiniteFloats();
  return 0;
}
