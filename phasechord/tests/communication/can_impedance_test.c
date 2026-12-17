/** @file can_impedance_test.c
 *  @brief 验证 CAN FD 阻抗帧（20B 命令 / 16B 反馈）的小端 float32
 * 编解码与边界检查。
 */
#include "communication/can_impedance.h"

#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

static void TestCommandVectorsAndNormalization(void) {
  uint8_t bytes[CAN_IMPEDANCE_COMMAND_SIZE];
  const CanImpedanceCommand zero_cmd = {0.0f, -0.0f, 0.0f, -0.0f, -0.0f};
  assert(CanImpedance_EncodeCommand(&zero_cmd, bytes));
  static const uint8_t zero_bytes[CAN_IMPEDANCE_COMMAND_SIZE] = {0};
  assert(memcmp(bytes, zero_bytes, CAN_IMPEDANCE_COMMAND_SIZE) == 0);

  /* 超出原 8B 定点量程的大动态范围 SI 参数须无损往返。 */
  const CanImpedanceCommand wide_cmd = {12.5f, -35.25f, 4.75f, 0.125f, -1.25f};
  static const uint8_t expected[CAN_IMPEDANCE_COMMAND_SIZE] = {
      0x00, 0x00, 0x48, 0x41, /* 12.5f */
      0x00, 0x00, 0x0d, 0xc2, /* -35.25f */
      0x00, 0x00, 0x98, 0x40, /* 4.75f */
      0x00, 0x00, 0x00, 0x3e, /* 0.125f */
      0x00, 0x00, 0xa0, 0xbf  /* -1.25f */
  };
  assert(CanImpedance_EncodeCommand(&wide_cmd, bytes));
  assert(memcmp(bytes, expected, CAN_IMPEDANCE_COMMAND_SIZE) == 0);

  CanImpedanceCommand decoded = {0};
  assert(CanImpedance_DecodeCommand(expected, &decoded));
  assert(decoded.position_rad == wide_cmd.position_rad);
  assert(decoded.velocity_rad_s == wide_cmd.velocity_rad_s);
  assert(decoded.stiffness_nm_per_rad == wide_cmd.stiffness_nm_per_rad);
  assert(decoded.damping_nm_s_per_rad == wide_cmd.damping_nm_s_per_rad);
  assert(decoded.feedforward_torque_nm == wide_cmd.feedforward_torque_nm);
}

static void TestCommandValidation(void) {
  uint8_t bytes[CAN_IMPEDANCE_COMMAND_SIZE];
  uint8_t unchanged[CAN_IMPEDANCE_COMMAND_SIZE];
  memset(unchanged, 0xa5, sizeof(unchanged));

  assert(!CanImpedance_EncodeCommand(NULL, bytes));
  assert(!CanImpedance_EncodeCommand(&(CanImpedanceCommand){0}, NULL));
  assert(!CanImpedance_DecodeCommand(NULL, &(CanImpedanceCommand){0}));
  assert(!CanImpedance_DecodeCommand(unchanged, NULL));

  const CanImpedanceCommand invalid_cmds[] = {
      {NAN, 0, 0, 0, 0},     {0, INFINITY, 0, 0, 0}, {0, 0, -INFINITY, 0, 0},
      {0, 0, 0, NAN, 0},     {0, 0, 0, 0, INFINITY}, {0, 0, -0.001f, 0, 0},
      {0, 0, 0, -0.001f, 0},
  };
  for (size_t i = 0; i < sizeof(invalid_cmds) / sizeof(invalid_cmds[0]); ++i) {
    memcpy(bytes, unchanged, sizeof(bytes));
    assert(!CanImpedance_EncodeCommand(&invalid_cmds[i], bytes));
    assert(memcmp(bytes, unchanged, sizeof(bytes)) == 0);
  }

  /* 解码遇到任意 IEEE 754 NaN/Inf 字段时拒绝并保持 out 不变。 */
  const CanImpedanceCommand sentinel = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
  for (size_t field = 0; field < 5; ++field) {
    uint8_t bad_frame[CAN_IMPEDANCE_COMMAND_SIZE] = {0};
    /* 写入 0x7fc00000 (qNaN) 与 0x7f800000 (+Inf)。 */
    bad_frame[field * 4u + 2u] = 0xc0u;
    bad_frame[field * 4u + 3u] = 0x7fu;
    CanImpedanceCommand out = sentinel;
    assert(!CanImpedance_DecodeCommand(bad_frame, &out));
    assert(memcmp(&out, &sentinel, sizeof(out)) == 0);

    bad_frame[field * 4u + 2u] = 0x80u;
    assert(!CanImpedance_DecodeCommand(bad_frame, &out));
    assert(memcmp(&out, &sentinel, sizeof(out)) == 0);
  }
}

static void TestFeedbackVectorsAndValidation(void) {
  const CanImpedanceFeedback fb = {
      .state = 8u,
      .fault = 5u,
      .accepted = true,
      .position_rad = 12.5f,
      .velocity_rad_s = 100.0f,
      .iq_a = -9.75f,
      .position_valid = true,
      .velocity_valid = true,
      .iq_valid = true,
  };
  static const uint8_t expected[CAN_IMPEDANCE_FEEDBACK_SIZE] = {
      8u,   5u,   0x0fu, 0u,   /* header */
      0x00, 0x00, 0x48,  0x41, /* 12.5f */
      0x00, 0x00, 0xc8,  0x42, /* 100.0f */
      0x00, 0x00, 0x1c,  0xc1  /* -9.75f */
  };
  uint8_t bytes[CAN_IMPEDANCE_FEEDBACK_SIZE];
  CanImpedance_EncodeFeedback(&fb, bytes);
  assert(memcmp(bytes, expected, sizeof(bytes)) == 0);

  CanImpedanceFeedback decoded = {0};
  assert(CanImpedance_DecodeFeedback(expected, &decoded));
  assert(decoded.state == 8u && decoded.fault == 5u && decoded.accepted);
  assert(decoded.position_valid && decoded.velocity_valid && decoded.iq_valid);
  assert(decoded.position_rad == 12.5f && decoded.velocity_rad_s == 100.0f &&
         decoded.iq_a == -9.75f);

  /* 无效与非有限测量清零有效位并精确写入 0.0f。 */
  CanImpedanceFeedback masked = fb;
  masked.position_valid = false;
  masked.velocity_rad_s = NAN;
  masked.iq_a = -INFINITY;
  masked.accepted = false;
  CanImpedance_EncodeFeedback(&masked, bytes);
  assert(bytes[2] == 0u && bytes[3] == 0u);
  assert(CanImpedance_DecodeFeedback(bytes, &decoded));
  assert(!decoded.accepted && !decoded.position_valid &&
         !decoded.velocity_valid && !decoded.iq_valid);
  assert(decoded.position_rad == 0.0f && decoded.velocity_rad_s == 0.0f &&
         decoded.iq_a == 0.0f);

  /* 保留位非零或载荷出现 NaN/Inf 时拒收并保持 out 不变。 */
  const CanImpedanceFeedback sentinel = fb;
  uint8_t bad[CAN_IMPEDANCE_FEEDBACK_SIZE];
  memcpy(bad, expected, sizeof(bad));
  bad[2] |= 0x10u;
  decoded = sentinel;
  assert(!CanImpedance_DecodeFeedback(bad, &decoded));
  assert(memcmp(&decoded, &sentinel, sizeof(decoded)) == 0);

  memcpy(bad, expected, sizeof(bad));
  bad[3] = 1u;
  assert(!CanImpedance_DecodeFeedback(bad, &decoded));
  assert(memcmp(&decoded, &sentinel, sizeof(decoded)) == 0);

  for (size_t i = 0; i < 3; ++i) {
    memcpy(bad, expected, sizeof(bad));
    bad[4u + i * 4u + 2u] = 0xc0u;
    bad[4u + i * 4u + 3u] = 0x7fu;
    assert(!CanImpedance_DecodeFeedback(bad, &decoded));
    assert(memcmp(&decoded, &sentinel, sizeof(decoded)) == 0);
  }
}

int main(void) {
  TestCommandVectorsAndNormalization();
  TestCommandValidation();
  TestFeedbackVectorsAndValidation();
  return 0;
}
