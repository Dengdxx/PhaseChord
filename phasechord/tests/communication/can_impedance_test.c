/** @file can_impedance_test.c
 *  @brief 验证 CAN 阻抗帧的独立编码向量、量化边界和测量有效性。
 */
#include "communication/can_impedance.h"

#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

typedef struct {
  size_t offset;
  float scale;
  float min;
  float max;
} Field;

static float* Value(void* object, const Field* field) {
  return (float*)((unsigned char*)object + field->offset);
}

static const Field command_fields[] = {
    {offsetof(CanImpedanceCommand, position_rad), 8192.0f, -4.0f,
     32767.0f / 8192.0f},
    {offsetof(CanImpedanceCommand, velocity_rad_s), 64.0f, -32.0f,
     2047.0f / 64.0f},
    {offsetof(CanImpedanceCommand, stiffness_nm_per_rad), 4096.0f, 0.0f,
     4095.0f / 4096.0f},
    {offsetof(CanImpedanceCommand, damping_nm_s_per_rad), 131072.0f, 0.0f,
     4095.0f / 131072.0f},
    {offsetof(CanImpedanceCommand, feedforward_torque_nm), 32768.0f, -0.0625f,
     2047.0f / 32768.0f}};

static void CommandVector(CanImpedanceCommand command,
                          const uint8_t expected[8]) {
  uint8_t bytes[8];
  assert(CanImpedance_EncodeCommand(&command, bytes));
  assert(memcmp(bytes, expected, 8) == 0);
  CanImpedanceCommand decoded;
  CanImpedance_DecodeCommand(expected, &decoded);
  for (unsigned i = 0; i < 5; ++i)
    assert(*Value(&decoded, &command_fields[i]) ==
           *Value(&command, &command_fields[i]));
}

static void TestCommandVectors(void) {
  CommandVector((CanImpedanceCommand){0}, (uint8_t[8]){0});
  /* 独立按线上位序给出，不使用 codec 的位拼接函数生成期望值。 */
  CommandVector((CanImpedanceCommand){-12345.0f / 8192.0f, 789.0f / 64.0f,
                                      2651.0f / 4096.0f, 291.0f / 131072.0f,
                                      -1110.0f / 32768.0f},
                (uint8_t[8]){0xcf, 0xc7, 0x31, 0x5a, 0x5b, 0x12, 0x3b, 0xaa});
  CommandVector(
      (CanImpedanceCommand){12345.0f / 8192.0f, -789.0f / 64.0f, 1.0f / 4096.0f,
                            4095.0f / 131072.0f, 1110.0f / 32768.0f},
      (uint8_t[8]){0x30, 0x39, 0xce, 0xb0, 0x01, 0xff, 0xf4, 0x56});
  CommandVector((CanImpedanceCommand){-4.0f, -32.0f, 0, 0, -0.0625f},
                (uint8_t[8]){0x80, 0x00, 0x80, 0x00, 0, 0, 0x08, 0x00});
  CommandVector((CanImpedanceCommand){32767.0f / 8192.0f, 2047.0f / 64.0f,
                                      4095.0f / 4096.0f, 4095.0f / 131072.0f,
                                      2047.0f / 32768.0f},
                (uint8_t[8]){0x7f, 0xff, 0x7f, 0xff, 0xff, 0xff, 0xf7, 0xff});
  static const uint8_t adjacent[][8] = {
      {0, 1, 0, 0, 0, 0, 0, 0},    {0, 0, 0x80, 0, 0, 0, 0, 0},
      {0, 0, 0, 0x10, 0, 0, 0, 0}, {0, 0, 0, 0x08, 0, 0, 0, 0},
      {0, 0, 0, 0, 1, 0, 0, 0},    {0, 0, 0, 0, 0, 0x80, 0, 0},
      {0, 0, 0, 0, 0, 0, 0x10, 0}, {0, 0, 0, 0, 0, 0, 0x08, 0}};
  const CanImpedanceCommand commands[] = {
      {1.0f / 8192.0f, 0, 0, 0, 0},   {0, -32.0f, 0, 0, 0},
      {0, 1.0f / 64.0f, 0, 0, 0},     {0, 0, 0.5f, 0, 0},
      {0, 0, 1.0f / 4096.0f, 0, 0},   {0, 0, 0, 1.0f / 64.0f, 0},
      {0, 0, 0, 1.0f / 131072.0f, 0}, {0, 0, 0, 0, -0.0625f}};
  for (unsigned i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i)
    CommandVector(commands[i], adjacent[i]);
}

static void TestCommandRangesAndRounding(void) {
  for (unsigned i = 0; i < 5; ++i) {
    const Field* field = &command_fields[i];
    CanImpedanceCommand command = {0}, decoded;
    uint8_t bytes[8], unchanged[8];
    memset(unchanged, 0xa5, sizeof(unchanged));
    const float invalid[] = {nextafterf(field->min, -INFINITY),
                             nextafterf(field->max, INFINITY), NAN, INFINITY,
                             -INFINITY};
    for (unsigned j = 0; j < sizeof(invalid) / sizeof(invalid[0]); ++j) {
      *Value(&command, field) = invalid[j];
      memcpy(bytes, unchanged, 8);
      assert(!CanImpedance_EncodeCommand(&command, bytes));
      assert(memcmp(bytes, unchanged, 8) == 0);
    }
    const float half = 0.5f / field->scale;
    const float inputs[] = {0.0f,
                            -0.0f,
                            field->min,
                            field->max,
                            field->max * 0.37f,
                            half,
                            nextafterf(half, 0.0f),
                            nextafterf(half, INFINITY)};
    for (unsigned j = 0; j < sizeof(inputs) / sizeof(inputs[0]); ++j) {
      *Value(&command, field) = inputs[j];
      assert(CanImpedance_EncodeCommand(&command, bytes));
      CanImpedance_DecodeCommand(bytes, &decoded);
      const float actual = *Value(&decoded, field);
      assert(fabsf(actual - inputs[j]) <= half);
      if (j < 2) assert(memcmp(bytes, (uint8_t[8]){0}, 8) == 0);
      if (j == 5 || j == 7) assert(actual == 1.0f / field->scale);
      if (j == 6) assert(actual == 0.0f);
      for (unsigned other = 0; other < 5; ++other)
        if (other != i)
          assert(*Value(&decoded, &command_fields[other]) == 0.0f);
    }
    if (field->min < 0) {
      const float negatives[] = {-half, nextafterf(-half, -INFINITY),
                                 nextafterf(-half, 0.0f)};
      for (unsigned j = 0; j < 3; ++j) {
        *Value(&command, field) = negatives[j];
        assert(CanImpedance_EncodeCommand(&command, bytes));
        CanImpedance_DecodeCommand(bytes, &decoded);
        assert(*Value(&decoded, field) ==
               (j == 2 ? 0.0f : -1.0f / field->scale));
      }
    }
  }
}

static void TestAllCommandFieldCodes(void) {
  const unsigned widths[] = {16, 12, 12, 12, 12};
  const unsigned shifts[] = {48, 36, 24, 12, 0};
  for (unsigned i = 0; i < 5; ++i) {
    for (uint32_t code = 0; code < (1u << widths[i]); ++code) {
      uint64_t bits = (uint64_t)code << shifts[i];
      uint8_t bytes[8], encoded[8];
      for (unsigned b = 0; b < 8; ++b)
        bytes[b] = (uint8_t)(bits >> (56 - b * 8));
      CanImpedanceCommand command;
      CanImpedance_DecodeCommand(bytes, &command);
      assert(CanImpedance_EncodeCommand(&command, encoded));
      assert(memcmp(bytes, encoded, 8) == 0);
    }
  }
}

static CanImpedanceFeedback Feedback(void) {
  return (CanImpedanceFeedback){.state = 8,
                                .fault = 5,
                                .accepted = true,
                                .position_valid = true,
                                .velocity_valid = true,
                                .iq_valid = true};
}

static void TestFeedbackVectors(void) {
  CanImpedanceFeedback feedback = Feedback(), decoded;
  feedback.fault = 0;
  feedback.position_rad = -12345.0f / 8192.0f;
  feedback.velocity_rad_s = 789.0f / 256.0f;
  feedback.iq_a = -1110.0f / 4096.0f;
  uint8_t bytes[8];
  const uint8_t expected[] = {0x78, 0x10, 0xcf, 0xc7, 0x03, 0x15, 0xfb, 0xaa};
  CanImpedance_EncodeFeedback(&feedback, bytes);
  assert(memcmp(bytes, expected, 8) == 0);
  assert(CanImpedance_DecodeFeedback(expected, &decoded));
  assert(decoded.position_rad == feedback.position_rad &&
         decoded.velocity_rad_s == feedback.velocity_rad_s &&
         decoded.iq_a == feedback.iq_a);
  feedback.fault = 5;
  feedback.position_rad = -5;
  feedback.velocity_rad_s = 128;
  feedback.iq_a = -9;
  CanImpedance_EncodeFeedback(&feedback, bytes);
  assert(memcmp(bytes, (uint8_t[8]){0x78, 0xf5, 0x80, 0, 0x7f, 0xff, 0x80, 0},
                8) == 0);
}

static const Field feedback_fields[] = {
    {offsetof(CanImpedanceFeedback, position_rad), 8192.0f, -4.0f,
     32767.0f / 8192.0f},
    {offsetof(CanImpedanceFeedback, velocity_rad_s), 256.0f, -128.0f,
     32767.0f / 256.0f},
    {offsetof(CanImpedanceFeedback, iq_a), 4096.0f, -8.0f, 32767.0f / 4096.0f}};
static const size_t valid_offsets[] = {
    offsetof(CanImpedanceFeedback, position_valid),
    offsetof(CanImpedanceFeedback, velocity_valid),
    offsetof(CanImpedanceFeedback, iq_valid)};
static const size_t clipped_offsets[] = {
    offsetof(CanImpedanceFeedback, position_clipped),
    offsetof(CanImpedanceFeedback, velocity_clipped),
    offsetof(CanImpedanceFeedback, iq_clipped)};
static bool* Flag(CanImpedanceFeedback* feedback, size_t offset) {
  return (bool*)((unsigned char*)feedback + offset);
}

static void TestFeedbackMeasurements(void) {
  for (unsigned i = 0; i < 3; ++i) {
    const Field* field = &feedback_fields[i];
    const float half = 0.5f / field->scale;
    const float values[] = {0,
                            -0.0f,
                            field->min,
                            field->max,
                            half,
                            -half,
                            nextafterf(half, 0),
                            nextafterf(half, INFINITY),
                            field->max * 0.37f,
                            field->min * 0.37f,
                            field->min - half * 0.5f,
                            field->max + half * 0.5f,
                            NAN,
                            INFINITY,
                            -INFINITY};
    for (unsigned j = 0; j < sizeof(values) / sizeof(values[0]); ++j) {
      CanImpedanceFeedback feedback = Feedback(), decoded;
      *Value(&feedback, field) = values[j];
      *Flag(&feedback, clipped_offsets[i]) = true;
      uint8_t bytes[8];
      CanImpedance_EncodeFeedback(&feedback, bytes);
      assert((bytes[0] & 0x80u) == 0);
      assert(CanImpedance_DecodeFeedback(bytes, &decoded));
      const bool valid = isfinite(values[j]);
      const bool clipped =
          valid && (values[j] < field->min || values[j] > field->max);
      assert(*Flag(&decoded, valid_offsets[i]) == valid);
      assert(*Flag(&decoded, clipped_offsets[i]) == clipped);
      const float actual = *Value(&decoded, field);
      if (!valid)
        assert(actual == 0);
      else if (values[j] < field->min)
        assert(actual == field->min);
      else if (values[j] > field->max)
        assert(actual == field->max);
      else
        assert(fabsf(actual - values[j]) <= half);
      if (j == 4 || j == 7) assert(actual == 1.0f / field->scale);
      if (j == 5) assert(actual == -1.0f / field->scale);
      if (j == 6) assert(actual == 0);
      for (unsigned other = 0; other < 3; ++other) {
        if (other == i) continue;
        assert(*Flag(&decoded, valid_offsets[other]));
        assert(!*Flag(&decoded, clipped_offsets[other]));
        assert(*Value(&decoded, &feedback_fields[other]) == 0);
      }
      *Flag(&feedback, valid_offsets[i]) = false;
      CanImpedance_EncodeFeedback(&feedback, bytes);
      assert(CanImpedance_DecodeFeedback(bytes, &decoded));
      assert(!*Flag(&decoded, valid_offsets[i]) &&
             !*Flag(&decoded, clipped_offsets[i]));
      assert(*Value(&decoded, field) == 0);
    }
  }
}

static void TestFeedbackFlagsAndReserved(void) {
  for (unsigned valid = 0; valid < 8; ++valid)
    for (unsigned clipped = 0; clipped < 8; ++clipped)
      for (unsigned accepted = 0; accepted < 2; ++accepted) {
        uint8_t bytes[8] = {(uint8_t)(13u | valid << 4),
                            (uint8_t)(14u | accepted << 4 | clipped << 5),
                            0x80,
                            0,
                            0x7f,
                            0xff,
                            0x80,
                            0};
        CanImpedanceFeedback decoded;
        assert(CanImpedance_DecodeFeedback(bytes, &decoded));
        assert(decoded.state == 13 && decoded.fault == 14 &&
               decoded.accepted == (accepted != 0));
        assert(decoded.position_rad == -4 &&
               decoded.velocity_rad_s == 32767.0f / 256.0f &&
               decoded.iq_a == -8);
        for (unsigned i = 0; i < 3; ++i) {
          assert(*Flag(&decoded, valid_offsets[i]) ==
                 ((valid & (1u << i)) != 0));
          assert(*Flag(&decoded, clipped_offsets[i]) ==
                 ((clipped & (1u << i)) != 0));
        }
      }
  for (unsigned state = 0; state < 16; ++state)
    for (unsigned fault = 0; fault < 16; ++fault) {
      CanImpedanceFeedback feedback = Feedback(), decoded;
      feedback.state = (uint8_t)state;
      feedback.fault = (uint8_t)fault;
      uint8_t bytes[8];
      CanImpedance_EncodeFeedback(&feedback, bytes);
      assert(CanImpedance_DecodeFeedback(bytes, &decoded));
      assert(decoded.state == state && decoded.fault == fault);
    }
  CanImpedanceFeedback decoded = Feedback();
  unsigned char unchanged[sizeof(decoded)];
  memcpy(unchanged, &decoded, sizeof(decoded));
  assert(!CanImpedance_DecodeFeedback((uint8_t[8]){0x80}, &decoded));
  assert(memcmp(&decoded, unchanged, sizeof(decoded)) == 0);
}

int main(void) {
  TestCommandVectors();
  TestCommandRangesAndRounding();
  TestAllCommandFieldCodes();
  TestFeedbackVectors();
  TestFeedbackMeasurements();
  TestFeedbackFlagsAndReserved();
  return 0;
}
