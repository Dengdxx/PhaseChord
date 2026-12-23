/** @file command.h
 *  @brief 串口文本命令格式及其解析接口。
 */

#ifndef PHASECHORD_COMMAND_H
#define PHASECHORD_COMMAND_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  COMMAND_INVALID,
  COMMAND_HELP,
  COMMAND_STATUS,
  COMMAND_ZERO,
  COMMAND_STOP,
  COMMAND_ESTOP,
  COMMAND_CLEAR,
  COMMAND_PING,
  COMMAND_INFO,
  COMMAND_GET,
  COMMAND_SET,
  COMMAND_SAVE,
  COMMAND_LOAD,
  COMMAND_DEFAULTS,
  COMMAND_START,
  COMMAND_IQ,
  COMMAND_MOVE,
  COMMAND_VELOCITY,
  COMMAND_PWM,
  COMMAND_CALIBRATE,
  COMMAND_INJECT,
  COMMAND_REFERENCE,
  COMMAND_FEEDFORWARD,
  COMMAND_MOTION,
  COMMAND_READY,
  COMMAND_TIMING,
  COMMAND_TELEMETRY,
  COMMAND_OPEN_LOOP,
  COMMAND_STREAM,
  COMMAND_TONE,
  COMMAND_TONE_STOP,
  COMMAND_TONE_PLAY,
  COMMAND_IMPEDANCE,
  COMMAND_REF,
  COMMAND_REF_FF,
  COMMAND_REF_STOP,
  COMMAND_AUDIO_START,
  COMMAND_AUDIO_STOP,
  COMMAND_AUDIO_STATUS,
  COMMAND_CRASH,
  COMMAND_CAN_ERRORS,
  COMMAND_HISTORY
} CommandKind;

enum {
  COMMAND_REF_KIND_SINE = 1,
  COMMAND_REF_KIND_TRIANGLE = 2,
  COMMAND_REF_KIND_CHIRP = 3,
  COMMAND_REF_MODE_POS = 0,
  COMMAND_REF_MODE_VEL = 1
};

/* Command_Parse 的输出。COMMAND_INVALID 表示解析失败，其余字段均为零；
 * name 为命令的名称参数（如 get 的键、cal 的动作），无名称参数时为空串；
 * values 按命令顺序保存数值参数，单位随命令而定，未使用的项为零；
 * ref_kind/ref_mode/ref_ff 仅用于 COMMAND_REF / COMMAND_REF_FF；
 * stream_torque_ff 仅用于 COMMAND_STREAM，非零表示推流帧附带力矩前馈。 */
typedef struct {
  CommandKind kind;
  char name[40];
  float values[5];
  uint8_t ref_kind;
  uint8_t ref_mode;
  uint8_t ref_ff;
  uint8_t stream_torque_ff;
} Command;

/* 解析一行 ASCII 命令。由前台传入以 NUL 结尾的 line，返回值自带名称和参数。
 * 行内以空白分隔、大小写敏感，CR/LF 可作行尾；参数个数和数值格式必须完全匹配。
 * tone 带通道、Hz、V、毫秒四个数值，
 * tone stop 单独识别为 COMMAND_TONE_STOP；
 * tone play <序列名> <V> 识别为 COMMAND_TONE_PLAY，name 为序列名，
 * values[0] 为电压；
 * impedance <q> <omega> <kp> <kd> <tau_ff> 带五个 SI 浮点数值；
 * ref sine|tri pos|vel ... / ref chirp pos|vel ... 识别为 COMMAND_REF，
 * ref ff <0|1|ff=0|ff=1> 识别为 COMMAND_REF_FF，ref stop 识别为
 * COMMAND_REF_STOP。
 * audio start <sample_hz> <volts> [q|d] [min_hz] 识别为 COMMAND_AUDIO_START，
 * audio stop / audio status 分别识别为 COMMAND_AUDIO_STOP /
 * COMMAND_AUDIO_STATUS；crash status / crash clear 识别为 COMMAND_CRASH；
 * stream on <Hz> torque_ff 识别为 COMMAND_STREAM 并置 stream_torque_ff；
 * history status / history reset / history read <offset> [count] 识别为
 * COMMAND_HISTORY。
 * 空行、未知命令、参数不匹配、词长超过 39 个字符、超过 9
 * 个词， 或数字含无效后缀或非有限值时，返回零初始化的 COMMAND_INVALID。
 * 轴状态和参数量程由调用方检查。 */
Command Command_Parse(const char *line);

#ifdef __cplusplus
}
#endif
#endif
