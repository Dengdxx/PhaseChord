/** @file can_protocol.h
 *  @brief 定义经典 CAN 命令操作码与数据帧解码接口。
 */

#ifndef PHASECHORD_CAN_PROTOCOL_H
#define PHASECHORD_CAN_PROTOCOL_H
#include <stdbool.h>
#include <stdint.h>
/* CAN 命令操作码，数值属于线上协议，必须保持顺序。 */
enum {
  CAN_STATUS, CAN_STOP, CAN_ESTOP, CAN_IQ, CAN_MOVE, CAN_START_CURRENT,
  CAN_START_POSITION, CAN_CLEAR, CAN_HEARTBEAT, CAN_VELOCITY, CAN_REFERENCE, CAN_TORQUE_FF
};
/* 把 8 字节经典 CAN 数据帧解成操作码和 float32 参数。
 * 调用方须先确认标准 ID、经典格式和 8 字节长度，并提供可写的 opcode、value。
 * data[0] 为操作码，data[1..3] 保留且须为 0，data[4..7] 为小端 float32。
 * 未知操作码、保留字节非零或参数为 NaN/Inf 时返回 false，保留 *opcode，
 * 此时勿使用 *value。 */
bool Can_Decode(const uint8_t data[8], uint8_t *opcode, float *value);
#endif
