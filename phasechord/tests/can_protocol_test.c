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
  /* 操作码超出 CAN_TORQUE_FF 时拒绝。 */
  bytes[7]=bytes[6]=0; bytes[0]=100; assert(!Can_Decode(bytes,&opcode,&value));
  for (unsigned op=CAN_STATUS;op<=CAN_TORQUE_FF;++op) {
    bytes[0]=(uint8_t)op; assert(Can_Decode(bytes,&opcode,&value) && opcode==op);
  }
  return 0;
}
