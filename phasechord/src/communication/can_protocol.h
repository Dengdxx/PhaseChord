/** @file can_protocol.h
 *  @brief 定义 CAN 帧地址、实时命令操作码与数据帧编解码接口。固件、工作台与 SDK
 *  共用。阻抗帧的地址和格式见 can_impedance.h。
 */

#ifndef PHASECHORD_CAN_PROTOCOL_H
#define PHASECHORD_CAN_PROTOCOL_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 标准帧 ID 为基址加节点号（1..127）。 */
enum {
  CAN_COMMAND_ID_BASE = 0x200u,      /* 主机到板卡：实时命令。 */
  CAN_REPLY_ID_BASE = 0x280u,        /* 板卡到主机：实时回执与状态。 */
  CAN_MGMT_COMMAND_ID_BASE = 0x300u, /* 主机到板卡：ISO-TP 管理通道。 */
  CAN_MGMT_REPLY_ID_BASE = 0x380u,   /* 板卡到主机：ISO-TP 管理通道。 */
  CAN_COMMAND_SIZE = 8u
};

/* CAN 命令操作码，数值属于线上协议，必须保持顺序。 */
enum {
  CAN_STATUS,
  CAN_STOP,
  CAN_ESTOP,
  CAN_IQ,
  CAN_MOVE,
  CAN_START_CURRENT,
  CAN_START_POSITION,
  CAN_CLEAR,
  CAN_HEARTBEAT,
  CAN_VELOCITY,
  CAN_REFERENCE,
  CAN_TORQUE_FF,
  CAN_TONE,
  CAN_START_IMPEDANCE
};
/* 把 8 字节 CAN FD 或经典 CAN 2.0 实时命令帧解成操作码和 float32 参数。
 * 调用方须先确认标准 ID、对应链路帧格式和 8 字节长度，并提供可写的
 * opcode、value。 data[0] 为操作码，data[4..7] 为小端 float32。data[1..3] 只有
 * CAN_TONE 使用， 依次为通道、幅值（10 mV 一格，0 表示停止全部通道）和时长（10
 * ms 一格）， 由调用方直接从帧里读取；其余操作码须为 0。
 * 停止音频时忽略其余字段并将 *value 置零。
 * 未知操作码、非 CAN_TONE 的保留字节非零或其余命令参数为 NaN/Inf 时返回 false，
 * 保留 *opcode，此时勿使用 *value。*/
bool Can_Decode(const uint8_t data[CAN_COMMAND_SIZE], uint8_t* opcode,
                float* value);

/* 编码一个实时命令帧：data[0] 为操作码，data[1..3] 填零，data[4..7] 为小端
 * float32。不检查参数，调用方须保证 value 有限。CAN_TONE 的字节 1..3 由调用方
 * 另行填写。 */
static inline void Can_Encode(uint8_t opcode, float value,
                              uint8_t data[CAN_COMMAND_SIZE]) {
  uint32_t bits;
  memcpy(&bits, &value, sizeof(bits));
  data[0] = opcode;
  data[1] = data[2] = data[3] = 0u;
  data[4] = (uint8_t)bits;
  data[5] = (uint8_t)(bits >> 8);
  data[6] = (uint8_t)(bits >> 16);
  data[7] = (uint8_t)(bits >> 24);
}

#ifdef __cplusplus
}
#endif
#endif
