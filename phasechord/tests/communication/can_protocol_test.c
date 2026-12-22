/** @file can_protocol_test.c
 *  @brief CAN 协议测试：覆盖命令帧解码的操作码、保留字节和有限浮点值检查。
 */

#include "communication/can_protocol.h"
#include <assert.h>
#include <math.h>
int main(void) {
  uint8_t bytes[8] = {CAN_IQ,0,0,0,0,0,0x80,0xbf};
  uint8_t opcode;
  float value;
  assert(Can_Decode(bytes,&opcode,&value) && opcode==CAN_IQ && value == -1.0f);
  bytes[1]=1; assert(!Can_Decode(bytes,&opcode,&value)); bytes[1]=0;
  /* 0x7f800000 为 +inf，0x7fc00000 为 NaN，二者都必须拒绝。 */
  bytes[7]=0x7f; bytes[6]=0x80; assert(!Can_Decode(bytes,&opcode,&value));
  bytes[6]=0xc0; assert(!Can_Decode(bytes,&opcode,&value));
  /* 未分配操作码（大于 CAN_START_IMPEDANCE）必须拒绝；12 为 CAN_TONE，13
   * 为显式启动阻抗模式。 */
  bytes[7] = bytes[6] = 0;
  bytes[0] = CAN_START_IMPEDANCE + 1;
  assert(!Can_Decode(bytes, &opcode, &value));
  bytes[0] = 100;
  assert(!Can_Decode(bytes, &opcode, &value));
  for (unsigned op = CAN_STATUS; op <= CAN_START_IMPEDANCE; ++op) {
    bytes[0] = (uint8_t)op;
    assert(Can_Decode(bytes, &opcode, &value) && opcode == op);
  }
  bytes[0] = CAN_START_IMPEDANCE;
  assert(Can_Decode(bytes, &opcode, &value) && opcode == 13 && value == 0.0f);
  /* 只有 CAN_TONE 可以在字节 1..3 携带通道、幅值和时长；CAN_START_IMPEDANCE
   * 保留字节非零须拒绝。 */
  bytes[1] = 1;
  assert(!Can_Decode(bytes, &opcode, &value));
  bytes[0] = CAN_TONE;
  bytes[1] = 3;
  bytes[2] = 50;
  bytes[3] = 20;
  bytes[6] = 0x7a;
  bytes[7] = 0x44;
  assert(Can_Decode(bytes, &opcode, &value) && opcode == CAN_TONE &&
         value == 1000.0f);
  bytes[0] = CAN_TORQUE_FF;
  assert(!Can_Decode(bytes, &opcode, &value));
  /* 停止音频的帧忽略其余字段，包括频率中的 NaN/Inf。 */
  bytes[0] = CAN_TONE;
  bytes[1] = bytes[3] = 255;
  bytes[2] = 0;
  bytes[6] = 0xc0;
  bytes[7] = 0x7f;
  assert(Can_Decode(bytes, &opcode, &value) && opcode == CAN_TONE &&
         value == 0);
  bytes[6] = 0x80;
  assert(Can_Decode(bytes, &opcode, &value) && value == 0);
  bytes[2] = 1;
  assert(!Can_Decode(bytes, &opcode, &value));
  /* 编码覆盖整个缓冲区，参数按小端排列。 */
  const uint8_t expected[CAN_COMMAND_SIZE] = {CAN_IQ, 0, 0,    0,
                                              0,      0, 0xa0, 0xbf};
  memset(bytes, 0xff, sizeof(bytes));
  Can_Encode(CAN_IQ, -1.25f, bytes);
  assert(memcmp(bytes, expected, sizeof(bytes)) == 0);
  assert(Can_Decode(bytes, &opcode, &value) && opcode == CAN_IQ &&
         value == -1.25f);
  return 0;
}
