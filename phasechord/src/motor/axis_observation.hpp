/** @file axis_observation.hpp
 *  @brief 定义前台就绪、构建身份及诊断回复的拼装接口。
 */

#pragma once

#include <cstddef>
#include <cstdint>

#include "board/control_history.h"
#include "board/control_profile.h"
#include "board/crash_record.h"
#include "board/g431_io.h"
#include "communication/can_impedance.h"

namespace phasechord {
struct ResistanceDiagnostics;
struct CalibrationMotionDiagnostics;
struct AxisStatus;
/** 将同次受理时的状态与采样转换为 CAN 阻抗反馈数据，不访问硬件。
 * 调用方须在控制锁内提供一致快照，并已把过期采样的 running 置为 false。
 * 无效坐标/采样只清对应 valid；线上的零值与饱和由反馈编码器处理。
 */
CanImpedanceFeedback MakeCanImpedanceFeedback(const AxisStatus& status,
                                              const G431_Snapshot& sample,
                                              bool accepted);
/** 拼装串口 impedance 五字段命令的 JSON 回执，携带当拍状态与 SI 观测。
 * feedback 须来自同一次受控制锁保护的快照；blocker 为空时按拒绝兜底提示输出。
 * 无效或非有限观测将对应 valid 置 0 且数值清零。
 * reply 的前提和容量不足时的行为同 FormatAxisInfoReply。
 */
bool FormatImpedanceCommandReply(const CanImpedanceFeedback& feedback,
                                 const char* blocker, char* reply,
                                 std::size_t capacity);
struct AxisInfo {
  std::uint32_t device_id = 0, sysclk_hz = 0, tick_hz = 0;
  std::uint32_t board_uid[3] = {};
  bool pwm_latch_next_peak = false;
  std::uint32_t pwm_latch_offset_ticks = 0, pwm_cutoff_offset_ticks = 0;
  bool defer_position_outer = false, cache_modulation = false;
  bool cordic_blocking_read = false, control_profile = false;
  bool control_history = false;
  std::uint32_t cordic_precision_cycles = 6;
  bool encoder_async = false;
  bool audio = false;
};
// 原因均为调用方持有的静态字符串；按全局配置、控制器、板层开桥的优先级报告。
struct AxisReadyObservation {
  const char* config_blocker = nullptr;
  const char* controller_blocker = nullptr;
  const char* output_blocker = nullptr;
};
/** 拼装 info 的旧协议字段和当前构建身份，不访问硬件。
 * reply 在 capacity 非零时须为有效缓冲；完整回复含换行和 NUL 时返回 true。
 * 容量不足或格式化失败返回 false，非零容量下把 reply 清为空串，避免输出截断
 * JSON。 */
bool FormatAxisInfoReply(const AxisInfo& info, char* reply,
                         std::size_t capacity);
/** 拼装 ready 的旧 JSON 结构，只报告首个前置阻塞，不执行任何请求。
 * observation
 * 须来自同一次前台只读查询；原因仅支持内部静态标识，不接收任意文本。 PWM
 * 就绪不检查具体 duty/duration，也不代表台架或实板安全批准。 reply
 * 的前提和容量不足时的行为同 FormatAxisInfoReply。 */
bool FormatAxisReadyReply(const AxisReadyObservation& observation, char* reply,
                          std::size_t capacity);
/** 拼装 cal status 的电阻窗口和电气标定运动诊断，不访问硬件。
 * diagnostics 和 motion 须来自同一次受控制锁保护的快照。
 * reply 的前提和容量不足时的行为同 FormatAxisInfoReply。 */
bool FormatCalibrationStatusReply(const ResistanceDiagnostics& diagnostics,
                                  const CalibrationMotionDiagnostics& motion,
                                  char* reply, std::size_t capacity);
/** 拼装 timing status 的累计快照，stats 为空表示构建未启用分段计时。
 * stats 须来自已脱离控制锁的独立副本。reply 的前提和失败行为同
 * FormatAxisInfoReply。 */
bool FormatTimingStatusReply(const ControlProfile_Snapshot* stats, char* reply,
                             std::size_t capacity);
/** 拼装 crash status 的跨复位异常快照；ram_only 始终为 true。
 * snapshot 须来自已拷贝的快照；reply 的前提和失败行为同 FormatAxisInfoReply。
 */
bool FormatCrashStatusReply(const CrashSnapshot& snapshot, char* reply,
                            std::size_t capacity);
/** 拼装 history status 的摘要或未启用应答。
 * status 为空时输出 enabled=false；reply 的前提与失败行为同
 * FormatAxisInfoReply。
 */
bool FormatHistoryStatusReply(const ControlHistory_Status* status, char* reply,
                              std::size_t capacity);
/** 拼装 history read 的样本页 JSON 应答；非有限浮点输出 null。
 * page 须非空且 count 不超过 CONTROL_HISTORY_MAX_READ_COUNT；
 * 参数无效或 reply 容量不足时清空 reply 并返回 false。 */
bool FormatHistoryReadReply(const ControlHistory_Page* page, char* reply,
                            std::size_t capacity);
}  // namespace phasechord

extern "C" {
/** 返回当前固件的构建提交身份字符串，供板层异常记录复用。 */
const char* Axis_BuildRevision(void);
/** 返回当前固件的构建类型字符串，供板层异常记录复用。 */
const char* Axis_BuildType(void);
}
