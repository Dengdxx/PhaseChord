/** @file can_impedance.c
 *  @brief 编解码独立于硬件和主机字节序的 CAN FD 阻抗控制帧。
 */
#include "communication/can_impedance.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

static float ReadFloatLe(const uint8_t* p) {
  const uint32_t bits = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                        ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
  float value = 0.0f;
  memcpy(&value, &bits, sizeof(value));
  return value;
}

static void WriteFloatLe(uint8_t* p, float value) {
  if (value == 0.0f) {
    value = 0.0f;
  }
  uint32_t bits = 0;
  memcpy(&bits, &value, sizeof(bits));
  p[0] = (uint8_t)(bits & 0xffu);
  p[1] = (uint8_t)((bits >> 8) & 0xffu);
  p[2] = (uint8_t)((bits >> 16) & 0xffu);
  p[3] = (uint8_t)((bits >> 24) & 0xffu);
}

bool CanImpedance_DecodeCommand(const uint8_t data[CAN_IMPEDANCE_COMMAND_SIZE],
                                CanImpedanceCommand* out) {
  if (!data || !out) {
    return false;
  }
  const CanImpedanceCommand decoded = {
      .position_rad = ReadFloatLe(&data[0]),
      .velocity_rad_s = ReadFloatLe(&data[4]),
      .stiffness_nm_per_rad = ReadFloatLe(&data[8]),
      .damping_nm_s_per_rad = ReadFloatLe(&data[12]),
      .feedforward_torque_nm = ReadFloatLe(&data[16]),
  };
  if (!isfinite(decoded.position_rad) || !isfinite(decoded.velocity_rad_s) ||
      !isfinite(decoded.stiffness_nm_per_rad) ||
      !isfinite(decoded.damping_nm_s_per_rad) ||
      !isfinite(decoded.feedforward_torque_nm)) {
    return false;
  }
  *out = decoded;
  return true;
}

bool CanImpedance_EncodeCommand(const CanImpedanceCommand* command,
                                uint8_t data[CAN_IMPEDANCE_COMMAND_SIZE]) {
  if (!command || !data) {
    return false;
  }
  if (!isfinite(command->position_rad) || !isfinite(command->velocity_rad_s) ||
      !isfinite(command->stiffness_nm_per_rad) ||
      command->stiffness_nm_per_rad < 0.0f ||
      !isfinite(command->damping_nm_s_per_rad) ||
      command->damping_nm_s_per_rad < 0.0f ||
      !isfinite(command->feedforward_torque_nm)) {
    return false;
  }
  WriteFloatLe(&data[0], command->position_rad);
  WriteFloatLe(&data[4], command->velocity_rad_s);
  WriteFloatLe(&data[8], command->stiffness_nm_per_rad);
  WriteFloatLe(&data[12], command->damping_nm_s_per_rad);
  WriteFloatLe(&data[16], command->feedforward_torque_nm);
  return true;
}

void CanImpedance_EncodeFeedback(const CanImpedanceFeedback* feedback,
                                 uint8_t data[CAN_IMPEDANCE_FEEDBACK_SIZE]) {
  if (!feedback || !data) {
    return;
  }
  const bool q_valid =
      feedback->position_valid && isfinite(feedback->position_rad);
  const bool w_valid =
      feedback->velocity_valid && isfinite(feedback->velocity_rad_s);
  const bool iq_valid = feedback->iq_valid && isfinite(feedback->iq_a);
  data[0] = feedback->state;
  data[1] = feedback->fault;
  data[2] = (uint8_t)((feedback->accepted ? CAN_IMPEDANCE_FLAG_ACCEPTED : 0u) |
                      (q_valid ? CAN_IMPEDANCE_FLAG_POSITION_VALID : 0u) |
                      (w_valid ? CAN_IMPEDANCE_FLAG_VELOCITY_VALID : 0u) |
                      (iq_valid ? CAN_IMPEDANCE_FLAG_IQ_VALID : 0u));
  data[3] = 0u;
  WriteFloatLe(&data[4], q_valid ? feedback->position_rad : 0.0f);
  WriteFloatLe(&data[8], w_valid ? feedback->velocity_rad_s : 0.0f);
  WriteFloatLe(&data[12], iq_valid ? feedback->iq_a : 0.0f);
}

bool CanImpedance_DecodeFeedback(
    const uint8_t data[CAN_IMPEDANCE_FEEDBACK_SIZE],
    CanImpedanceFeedback* out) {
  if (!data || !out) {
    return false;
  }
  if ((data[2] & ~CAN_IMPEDANCE_FLAGS_MASK) != 0u || data[3] != 0u) {
    return false;
  }
  const float q = ReadFloatLe(&data[4]);
  const float w = ReadFloatLe(&data[8]);
  const float iq = ReadFloatLe(&data[12]);
  if (!isfinite(q) || !isfinite(w) || !isfinite(iq)) {
    return false;
  }
  *out = (CanImpedanceFeedback){
      .state = data[0],
      .fault = data[1],
      .accepted = (data[2] & CAN_IMPEDANCE_FLAG_ACCEPTED) != 0u,
      .position_rad = q,
      .velocity_rad_s = w,
      .iq_a = iq,
      .position_valid = (data[2] & CAN_IMPEDANCE_FLAG_POSITION_VALID) != 0u,
      .velocity_valid = (data[2] & CAN_IMPEDANCE_FLAG_VELOCITY_VALID) != 0u,
      .iq_valid = (data[2] & CAN_IMPEDANCE_FLAG_IQ_VALID) != 0u,
  };
  return true;
}
