/** @file task_execution.hpp
 *  @brief 无界面的单项台架执行请求、安全边界与结果。
 */

#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <atomic>
#include <functional>

namespace bench {
class Console;
}

namespace guide {

// GUI 允许写入向导与「电机试转」开放的白名单 RAM 参数；底层时序及硬件标定表仅限
// CLI。
enum class ExecutionOrigin { Gui, Cli };

struct ExecutionRequest {
  QString task;
  QString trial;
  // 使用 bench profile 的下划线键；cal 的 kind、fault 的 fault 和
  // parameters/recover 的 values 也在此处。
  QJsonObject options;
  QJsonObject profile;
  QString board_uid;
  // 预检捕获的构建身份；实板副作用前须与本连接 info 的提交/构建类型一致。
  QString firmware;
  QString assembly;
  // 本次外部供电实测和人工机械工况；不能用 RAM 配置冒充实物数据。
  QJsonObject supply;
  QJsonObject mechanical;
  // 操作者核对的 RAM 读回；批量写入时作历史参照。
  QJsonObject parameters;
  QString source = QStringLiteral("device");
  ExecutionOrigin origin = ExecutionOrigin::Gui;
  // 本次操作前的人工明确确认（--power 或界面确认）；
  // 真实运行边界与安全拦截由固件 ready 检查、硬件保护和急停承担。
  bool confirmed = false;
  // 调用前须指定不存在的 attempt 目录；开始与副作用计划先写入 execution.json。
  QString directory;
  double max_duration_s = 30;
};

struct ExecutionResult {
  // 执行结束不等于实板通过；result.json 可能仍为
  // pending，目录/会话须核验测量与依赖。
  bool success = false;
  bool cancelled = false;
  bool stop_confirmed = false;
  bool output_unknown = false;
  QString source;
  QString board_uid;
  QString message;
  QStringList artifacts;
  QJsonObject parameters;
  QJsonObject execution;
  QJsonObject saved_configuration;  // save 前的完整 RAM
                                    // 快照，仅在执行成功且确认关桥后展示。
};

/** 查询单项是否允许由 GUI 请求执行；不代替准备、参数白名单或实板准入。
 * 未知单项及仅 CLI 的算法使能/PWM 频率动作返回 false。 */
bool guiSupportsTrial(const QString& trial);

/** 返回 GUI 允许在停机态写入 RAM 的参数键名白名单。 */
const QStringList& guiWritableKeys();

/** 判断指定参数键名是否位于 GUI RAM 写入白名单内。 */
bool guiAllowsParameter(const QString& key);

/** 按固件跨字段依赖对批量 RAM
 * 写入排序：先提高保护上限，最后降低上限与切换外环模式。 */
QStringList orderParameterWrites(
    const QJsonObject& values,
    const std::function<double(const QString&)>& readBefore);

/** 独占已打开的串口执行一个叶动作，不打开串口、不自动开始下一项。
 *  调用方须在传输所属后台线程执行，保持 cancel 有效，并确认当次人工操作条件。
 *  progress
 * 同步报告状态；拒绝、取消、超时与失步通过结果返回。失步后不把迟到应答当停机证据。
 *  此严格入口不采用旧 P0–P6/cal/iq-step CLI
 * 的旧固件适配；旧记录不得自动升级为新实板结论。
 */
ExecutionResult run(
    const ExecutionRequest& request, bench::Console& console,
    const std::atomic_bool& cancel,
    const std::function<void(const QJsonObject&)>& progress = {});

/** 演练一次结构化请求；不访问实板、不生成配置备份或实板通过。
 *  cancel 须覆盖调用过程；失败通过结果返回，所有产物明确标记 simulation。
 */
ExecutionResult simulate(
    const ExecutionRequest& request, const std::atomic_bool& cancel,
    const std::function<void(const QJsonObject&)>& progress = {});

}  // namespace guide
