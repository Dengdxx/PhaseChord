/** @file can_protocol.c
 *  @brief 校验并解码 CAN FD 实时命令帧及其单精度参数。
 */

#include "communication/can_protocol.h"
#include <math.h>
#include <string.h>
bool Can_Decode(const uint8_t data[CAN_COMMAND_SIZE], uint8_t* opcode,
                float* value) {
  if (data[0] > CAN_START_IMPEDANCE ||
      (data[0] != CAN_TONE && (data[1] || data[2] || data[3]))) {
    return false;
  }
  if (data[0] == CAN_TONE && data[2] == 0) {
    *opcode = CAN_TONE;
    *value = 0.0f;
    return true;
  }
  /* 按线上小端显式拼接，再 memcpy 到 float，避免依赖缓冲区对齐和主机端序。 */
  const uint32_t bits = (uint32_t)data[4] | (uint32_t)data[5] << 8 |
    (uint32_t)data[6] << 16 | (uint32_t)data[7] << 24;
  memcpy(value, &bits, sizeof(*value));
  if (!isfinite(*value)) { return false; }
  *opcode = data[0];
  return true;
}
