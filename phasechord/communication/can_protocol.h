#ifndef PHASECHORD_CAN_PROTOCOL_H
#define PHASECHORD_CAN_PROTOCOL_H
#include <stdbool.h>
#include <stdint.h>
enum {
  CAN_STATUS, CAN_STOP, CAN_ESTOP, CAN_IQ, CAN_MOVE, CAN_START_CURRENT,
  CAN_START_POSITION, CAN_CLEAR, CAN_HEARTBEAT, CAN_VELOCITY, CAN_REFERENCE, CAN_TORQUE_FF
};
/* [opcode,0,0,0,float32 little endian]. NaN and malformed commands are rejected. */
bool Can_Decode(const uint8_t data[8], uint8_t *opcode, float *value);
#endif
