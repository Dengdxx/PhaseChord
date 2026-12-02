/** @file can_impedance.h
 *  @brief 定义电机轴 SI 单位的八字节 CAN 阻抗命令与测量反馈格式。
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
  CAN_IMPEDANCE_PAYLOAD_SIZE = 8u
};

/* 刻度为每 SI 单位的整数码数；MAX 是可表示最大值，均比右开端点少一 LSB。 */
#define CAN_IMPEDANCE_COMMAND_POSITION_SCALE 8192.0f
#define CAN_IMPEDANCE_COMMAND_POSITION_MIN (-4.0f)
#define CAN_IMPEDANCE_COMMAND_POSITION_MAX (32767.0f / 8192.0f)
#define CAN_IMPEDANCE_COMMAND_VELOCITY_SCALE 64.0f
#define CAN_IMPEDANCE_COMMAND_VELOCITY_MIN (-32.0f)
#define CAN_IMPEDANCE_COMMAND_VELOCITY_MAX (2047.0f / 64.0f)
#define CAN_IMPEDANCE_COMMAND_STIFFNESS_SCALE 4096.0f
#define CAN_IMPEDANCE_COMMAND_STIFFNESS_MIN 0.0f
#define CAN_IMPEDANCE_COMMAND_STIFFNESS_MAX (4095.0f / 4096.0f)
#define CAN_IMPEDANCE_COMMAND_DAMPING_SCALE 131072.0f
#define CAN_IMPEDANCE_COMMAND_DAMPING_MIN 0.0f
#define CAN_IMPEDANCE_COMMAND_DAMPING_MAX (4095.0f / 131072.0f)
#define CAN_IMPEDANCE_COMMAND_FEEDFORWARD_SCALE 32768.0f
#define CAN_IMPEDANCE_COMMAND_FEEDFORWARD_MIN (-0.0625f)
#define CAN_IMPEDANCE_COMMAND_FEEDFORWARD_MAX (2047.0f / 32768.0f)

#define CAN_IMPEDANCE_FEEDBACK_POSITION_SCALE 8192.0f
#define CAN_IMPEDANCE_FEEDBACK_POSITION_MIN (-4.0f)
#define CAN_IMPEDANCE_FEEDBACK_POSITION_MAX (32767.0f / 8192.0f)
#define CAN_IMPEDANCE_FEEDBACK_VELOCITY_SCALE 256.0f
#define CAN_IMPEDANCE_FEEDBACK_VELOCITY_MIN (-128.0f)
#define CAN_IMPEDANCE_FEEDBACK_VELOCITY_MAX (32767.0f / 256.0f)
#define CAN_IMPEDANCE_FEEDBACK_IQ_SCALE 4096.0f
#define CAN_IMPEDANCE_FEEDBACK_IQ_MIN (-8.0f)
#define CAN_IMPEDANCE_FEEDBACK_IQ_MAX (32767.0f / 4096.0f)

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
 *  valid 为 false 的测量不可用于控制判断；clipped 表示对应测量超出报文量程。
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
  bool position_clipped;
  bool velocity_clipped;
  bool iq_clipped;
} CanImpedanceFeedback;

/** 解码 q16/w12/Kp12/Kd12/ff12，高位字节先发，q/w/ff 使用二补码。
 *  调用方须提供非空指针及完整 8B；每种位组合均可解成量程内有限值。
 */
void CanImpedance_DecodeCommand(const uint8_t data[8],
                                CanImpedanceCommand* out);

/** 按最近整数编码命令，半 LSB 离零舍入，零精确编码为零。
 *  调用方须提供非空指针；五字段须为上述闭区间内有限值。
 *  非有限或越界返回 false，保持 data 的全部八字节不变，不钳位命令。
 */
bool CanImpedance_EncodeCommand(const CanImpedanceCommand* command,
                                uint8_t data[8]);

/** 编码状态与三个独立测量；有效有限值按最近整数、半 LSB 离零舍入。
 *  调用方须提供非空指针，state/fault 须为 0..15；输入 clipped 标记不参与编码。
 *  越界测量饱和并置对应 clipped；invalid/非有限置 valid=false、clipped=false、
 *  测量码精确为零；保留位始终编码为零。
 */
void CanImpedance_EncodeFeedback(const CanImpedanceFeedback* feedback,
                                 uint8_t data[8]);

/** 解码状态、有效性、裁剪标记及测量码；调用方仅使用 valid=true 的测量。
 *  调用方须提供非空指针及完整 8B；未知的四位 state/fault 原样保留。
 *  byte0 的保留 bit7 非零时返回 false，保持整个 out 不变。
 */
bool CanImpedance_DecodeFeedback(const uint8_t data[8],
                                 CanImpedanceFeedback* out);

#ifdef __cplusplus
}
#endif
#endif
