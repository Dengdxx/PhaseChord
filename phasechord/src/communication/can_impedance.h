/** @file can_impedance.h
 *  @brief 定义电机轴 SI 单位的 CAN FD 阻抗命令（20B）与测量反馈（16B）格式。
 */
#ifndef PHASECHORD_CAN_IMPEDANCE_H
#define PHASECHORD_CAN_IMPEDANCE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
  CAN_IMPEDANCE_COMMAND_ID_BASE = 0x100u,
  CAN_IMPEDANCE_FEEDBACK_ID_BASE = 0x180u,
  CAN_IMPEDANCE_COMMAND_SIZE = 20u,
  CAN_IMPEDANCE_FEEDBACK_SIZE = 16u,
  CAN_IMPEDANCE_FLAG_ACCEPTED = 1u << 0,
  CAN_IMPEDANCE_FLAG_POSITION_VALID = 1u << 1,
  CAN_IMPEDANCE_FLAG_VELOCITY_VALID = 1u << 2,
  CAN_IMPEDANCE_FLAG_IQ_VALID = 1u << 3,
  CAN_IMPEDANCE_FLAGS_MASK = 0x0fu
};

/** 五字段命令；位置 rad、速度 rad/s、刚度 N·m/rad、阻尼 N·m·s/rad、前馈 N·m。
 */
typedef struct {
  float position_rad;
  float velocity_rad_s;
  float stiffness_nm_per_rad;
  float damping_nm_s_per_rad;
  float feedforward_torque_nm;
} CanImpedanceCommand;

/** 测量反馈；位置 rad、速度 rad/s、Iq A；accepted 仅表示命令被受理。
 *  valid 为 false 的测量不可用于控制判断。
 */
typedef struct {
  uint8_t state;
  uint8_t fault;
  bool accepted;
  float position_rad;
  float velocity_rad_s;
  float iq_a;
  bool position_valid;
  bool velocity_valid;
  bool iq_valid;
} CanImpedanceFeedback;

/** 解码 20 字节小端 IEEE 754 float32（q, omega, Kp, Kd, tau_ff）。
 *  调用方须提供非空指针及完整 20B；任一字段非有限时返回 false 且不修改 out。
 */
bool CanImpedance_DecodeCommand(const uint8_t data[CAN_IMPEDANCE_COMMAND_SIZE],
                                CanImpedanceCommand* out);

/** 将五字段命令按小端 IEEE 754 float32 编码为 20 字节（-0.0f 规范化为 +0.0f）。
 *  调用方须提供非空指针；五字段须有限且刚度/阻尼非负。
 *  非法时返回 false，保持 data 的全部 20 字节不变。
 */
bool CanImpedance_EncodeCommand(const CanImpedanceCommand* command,
                                uint8_t data[CAN_IMPEDANCE_COMMAND_SIZE]);

/** 编码状态与三个小端 float32 测量为 16 字节。
 *  调用方须提供非空指针；invalid/非有限测量置 valid=false 并精确编码为 0.0f；
 *  保留位始终编码为零。
 */
void CanImpedance_EncodeFeedback(const CanImpedanceFeedback* feedback,
                                 uint8_t data[CAN_IMPEDANCE_FEEDBACK_SIZE]);

/** 解码 16 字节阻抗反馈（状态、故障、有效位与三个小端 float32 测量）。
 *  调用方须提供非空指针及完整 16B；保留位非零或任一测量非有限时返回 false，
 *  保持整个 out 不变。
 */
bool CanImpedance_DecodeFeedback(
    const uint8_t data[CAN_IMPEDANCE_FEEDBACK_SIZE], CanImpedanceFeedback* out);

#ifdef __cplusplus
}
#endif
#endif
