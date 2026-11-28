/** @file axis_observation.hpp
 *  @brief 定义前台就绪、构建身份和标定诊断回复的拼装接口。
 */

#pragma once

#include <cstddef>
#include <cstdint>

namespace phasechord {
struct ResistanceDiagnostics;
struct CalibrationMotionDiagnostics;
struct AxisInfo {
  std::uint32_t device_id = 0, sysclk_hz = 0, tick_hz = 0;
  std::uint32_t board_uid[3] = {};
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
}  // namespace phasechord
