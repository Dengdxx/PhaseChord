/** @file can_impedance.c
 *  @brief 编解码独立于硬件和主机字节序的 CAN 阻抗控制帧。
 */
#include "communication/can_impedance.h"

#include <math.h>

static uint64_t ReadFrame(const uint8_t data[8]) {
  uint64_t bits = 0;
  for (unsigned i = 0; i < 8; ++i) bits = (bits << 8) | data[i];
  return bits;
}

static void WriteFrame(uint64_t bits, uint8_t data[8]) {
  for (unsigned i = 0; i < 8; ++i) data[i] = (uint8_t)(bits >> (56u - i * 8u));
}

static int32_t SignedCode(uint32_t code, unsigned width) {
  return (code & (1u << (width - 1u))) ? (int32_t)code - (int32_t)(1u << width)
                                       : (int32_t)code;
}

static bool InRange(float value, float min, float max) {
  return isfinite(value) && value >= min && value <= max;
}

static uint32_t Quantize(float value, float scale, unsigned width) {
  return (uint32_t)(int32_t)roundf(value * scale) & ((1u << width) - 1u);
}

void CanImpedance_DecodeCommand(const uint8_t data[8],
                                CanImpedanceCommand* out) {
  const uint64_t bits = ReadFrame(data);
  *out = (CanImpedanceCommand){
      .position_rad = SignedCode((uint32_t)(bits >> 48), 16) /
                      CAN_IMPEDANCE_COMMAND_POSITION_SCALE,
      .velocity_rad_s = SignedCode((uint32_t)(bits >> 36) & 0xfffu, 12) /
                        CAN_IMPEDANCE_COMMAND_VELOCITY_SCALE,
      .stiffness_nm_per_rad = ((uint32_t)(bits >> 24) & 0xfffu) /
                              CAN_IMPEDANCE_COMMAND_STIFFNESS_SCALE,
      .damping_nm_s_per_rad = ((uint32_t)(bits >> 12) & 0xfffu) /
                              CAN_IMPEDANCE_COMMAND_DAMPING_SCALE,
      .feedforward_torque_nm = SignedCode((uint32_t)bits & 0xfffu, 12) /
                               CAN_IMPEDANCE_COMMAND_FEEDFORWARD_SCALE};
}

bool CanImpedance_EncodeCommand(const CanImpedanceCommand* command,
                                uint8_t data[8]) {
  if (!InRange(command->position_rad, CAN_IMPEDANCE_COMMAND_POSITION_MIN,
               CAN_IMPEDANCE_COMMAND_POSITION_MAX) ||
      !InRange(command->velocity_rad_s, CAN_IMPEDANCE_COMMAND_VELOCITY_MIN,
               CAN_IMPEDANCE_COMMAND_VELOCITY_MAX) ||
      !InRange(command->stiffness_nm_per_rad,
               CAN_IMPEDANCE_COMMAND_STIFFNESS_MIN,
               CAN_IMPEDANCE_COMMAND_STIFFNESS_MAX) ||
      !InRange(command->damping_nm_s_per_rad, CAN_IMPEDANCE_COMMAND_DAMPING_MIN,
               CAN_IMPEDANCE_COMMAND_DAMPING_MAX) ||
      !InRange(command->feedforward_torque_nm,
               CAN_IMPEDANCE_COMMAND_FEEDFORWARD_MIN,
               CAN_IMPEDANCE_COMMAND_FEEDFORWARD_MAX))
    return false;
  const uint64_t bits =
      (uint64_t)Quantize(command->position_rad,
                         CAN_IMPEDANCE_COMMAND_POSITION_SCALE, 16)
          << 48 |
      (uint64_t)Quantize(command->velocity_rad_s,
                         CAN_IMPEDANCE_COMMAND_VELOCITY_SCALE, 12)
          << 36 |
      (uint64_t)Quantize(command->stiffness_nm_per_rad,
                         CAN_IMPEDANCE_COMMAND_STIFFNESS_SCALE, 12)
          << 24 |
      (uint64_t)Quantize(command->damping_nm_s_per_rad,
                         CAN_IMPEDANCE_COMMAND_DAMPING_SCALE, 12)
          << 12 |
      Quantize(command->feedforward_torque_nm,
               CAN_IMPEDANCE_COMMAND_FEEDFORWARD_SCALE, 12);
  WriteFrame(bits, data);
  return true;
}

static uint16_t Measurement(float value, bool valid, float scale,
                            bool* encoded_valid, bool* clipped) {
  *encoded_valid = valid && isfinite(value);
  *clipped = false;
  if (!*encoded_valid) return 0;
  if (value < -32768.0f / scale) {
    *clipped = true;
    return 0x8000u;
  }
  if (value > 32767.0f / scale) {
    *clipped = true;
    return 0x7fffu;
  }
  return (uint16_t)Quantize(value, scale, 16);
}

void CanImpedance_EncodeFeedback(const CanImpedanceFeedback* feedback,
                                 uint8_t data[8]) {
  bool q_valid, w_valid, iq_valid, q_clipped, w_clipped, iq_clipped;
  const uint16_t q =
      Measurement(feedback->position_rad, feedback->position_valid,
                  CAN_IMPEDANCE_FEEDBACK_POSITION_SCALE, &q_valid, &q_clipped);
  const uint16_t w =
      Measurement(feedback->velocity_rad_s, feedback->velocity_valid,
                  CAN_IMPEDANCE_FEEDBACK_VELOCITY_SCALE, &w_valid, &w_clipped);
  const uint16_t iq =
      Measurement(feedback->iq_a, feedback->iq_valid,
                  CAN_IMPEDANCE_FEEDBACK_IQ_SCALE, &iq_valid, &iq_clipped);
  const uint8_t flags = (feedback->state & 0x0fu) | (q_valid ? 0x10u : 0u) |
                        (w_valid ? 0x20u : 0u) | (iq_valid ? 0x40u : 0u);
  const uint8_t status = (feedback->fault & 0x0fu) |
                         (feedback->accepted ? 0x10u : 0u) |
                         (q_clipped ? 0x20u : 0u) | (w_clipped ? 0x40u : 0u) |
                         (iq_clipped ? 0x80u : 0u);
  WriteFrame((uint64_t)flags << 56 | (uint64_t)status << 48 |
                 (uint64_t)q << 32 | (uint64_t)w << 16 | iq,
             data);
}

bool CanImpedance_DecodeFeedback(const uint8_t data[8],
                                 CanImpedanceFeedback* out) {
  if (data[0] & 0x80u) return false;
  const uint64_t bits = ReadFrame(data);
  *out = (CanImpedanceFeedback){
      .state = data[0] & 0x0fu,
      .fault = data[1] & 0x0fu,
      .accepted = (data[1] & 0x10u) != 0,
      .position_rad = SignedCode((uint32_t)(bits >> 32) & 0xffffu, 16) /
                      CAN_IMPEDANCE_FEEDBACK_POSITION_SCALE,
      .velocity_rad_s = SignedCode((uint32_t)(bits >> 16) & 0xffffu, 16) /
                        CAN_IMPEDANCE_FEEDBACK_VELOCITY_SCALE,
      .iq_a = SignedCode((uint32_t)bits & 0xffffu, 16) /
              CAN_IMPEDANCE_FEEDBACK_IQ_SCALE,
      .position_valid = (data[0] & 0x10u) != 0,
      .velocity_valid = (data[0] & 0x20u) != 0,
      .iq_valid = (data[0] & 0x40u) != 0,
      .position_clipped = (data[1] & 0x20u) != 0,
      .velocity_clipped = (data[1] & 0x40u) != 0,
      .iq_clipped = (data[1] & 0x80u) != 0};
  return true;
}