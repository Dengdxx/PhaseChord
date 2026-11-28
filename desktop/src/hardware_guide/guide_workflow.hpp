/** @file guide_workflow.hpp
 *  @brief 将任务目录、会话证据与现有单项执行器连接起来，不另建控制器。
 */
#pragma once

#include "guide_session.hpp"
#include "task_execution.hpp"

namespace guide {
/** 返回该单项需要向固件查询的 ready 动作名；无对应动作时返回空串。 */
QString readyAction(const Task& task);

struct Preparation {
  bool success = false;
  Context context;
  QJsonObject readback;
  QStringList device_conditions;
  QString message;
};

/** 只读核对本次任务的身份、相关参数、健康、关桥和动作就绪。
 *  调用方须独占已打开且未失步的 Console；现场供电、装配和批准仍由 context
 * 提供。 observe_changes 仅用于人工恢复/保存复验：允许观察固件差异及 fault/off
 * 关桥， 不代表动作就绪。失败通过 success/message
 * 返回，不写参数、不清故障、不发送输出或保存命令。
 */
Preparation inspectTask(const Task& task, const Context& context,
                        bench::Console& console, bool observe_changes = false);

/** 为一次目录任务构造现有执行器请求，不开始执行。
 *  directory 须是该 attempt 下尚不存在的 run/ 目录；options
 * 使用原试验下划线键。 调用方须先取得 Session
 * 的当前动作许可和本次人工确认；实机准入未通过不能调用执行器。
 * current.step 须指定 positive/negative 测项及相应符号的非零 amps。
 */
ExecutionRequest makeExecutionRequest(const Task& task, const Context& context,
                                      const QString& directory,
                                      const QJsonObject& options,
                                      ExecutionOrigin origin,
                                      const QString& measurement_id = {});

/** 追加真实执行终态和自动证据；不把 success 或缺少检查的旧结果升级为实板通过。
 *  task 须由同一 Catalog 取得，attempt_id 须由同一 Session 创建，
 *  result 文件须来自该 attempt/run/。
 *  文件、检查或证据不完整保持待补；写入失败返回 false 并填充 error。
 */
bool attachExecution(Session& session, const Task& task,
                     const QString& attempt_id, const ExecutionResult& result,
                     QString* error = nullptr);

struct SaveVerificationRequest {
  QString attempt_id;
  Context context;
  QJsonObject before_snapshot;
  bool confirm_reboot = false;
};
struct SaveVerificationResult {
  SaveVerificationRequest request;
  bool success = false;
  bool matched = false;
  QJsonObject after_snapshot;
  QJsonObject readback;
  QStringList differences;
  QString message;
};
/** UI/调用线程从真实保存 attempt 构造请求；须人工确认已经重启，不能预先勾选。
 *  不改 Session；缺保存前完整快照、身份或终态时返回空并说明原因。
 */
std::optional<SaveVerificationRequest> makeSaveVerificationRequest(
    const Session& session, const QString& attempt_id, bool confirm_reboot,
    QString* error = nullptr);
/** 后台独占新连接 Console，只读全量配置并核对 UID/固件/关桥。
 *  不访问 Session，不保存/重启/运动；失败保留结构化原因供 UI 线程处理。
 */
SaveVerificationResult verifySavedConfiguration(
    const SaveVerificationRequest& request, bench::Console& console);
/** UI/调用线程追加复验证据；检查 Session 仍与请求上下文一致。
 *  成功匹配才通过，完整读回差异为 fail；读回不完整保持待补，不改旧原始结果。
 */
bool attachSaveVerification(Session& session,
                            const SaveVerificationResult& result,
                            QString* error = nullptr);

/** 序列化会话上下文，保留人工条件与批准来源，不生成任何默认硬件阈值。 */
QJsonObject contextJson(const Context& context);
/** 读取结构化上下文；字段类型或身份无效时抛异常，不凭缺省值放行实机。 */
Context parseContext(const QJsonObject& object);
}  // namespace guide
