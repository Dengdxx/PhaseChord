/** @file guide_execution_limits.hpp
 *  @brief 核对实板单项的带单位批准边界与当前工况。
 */
#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace guide {
struct Context;
struct Task;
struct ExecutionRequest;

/** 收集任务所需的有效批准；不从人工准备生成批准。
 * 返回对象保留来源、版本及证据引用，并追加稳定 id。
 */
QJsonArray executionApprovals(const Task& task, const Context& context);

/** 判断请求是否会改变 RAM/Flash 或使能输出；识别与手转采集仍需测量批准。 */
bool executionNeedsApproval(const ExecutionRequest& request);

/** 核对当前参数、外部供电记录、机械工况及实际命令的执行边界。
 * parameters 须为本连接读回；供电和机械数据须由调用方本次独立核对。
 * command 非空时检查将要发送的真实参数；不代替实物测量或急停。
 * 缺带单位范围、条件不适用或越限时返回原因；空串仅表示数据边界满足。
 */
QString executionApprovalError(const ExecutionRequest& request,
                               const QJsonObject& parameters,
                               const QString& command = {});
}  // namespace guide
