/** @file guide_saved_configuration.hpp
 *  @brief 检查保存复验的配置快照形状并计算逐项差异。
 */
#pragma once

#include <QJsonObject>
#include <QStringList>

namespace guide {
/** 检查 v2 或 v3 解码快照的标量字段、两张各 256 点表和板卡 UID。 */
bool completeConfigurationSnapshot(const QJsonObject& snapshot);
/** 将已检查完整性的三个标量组展平，供本连接 get 读回交叉核对。 */
QJsonObject configurationParameters(const QJsonObject& snapshot);
/** 两份快照须先检查完整性；逐标量/逐表索引比较，空列表表示配置相同。 */
QStringList configurationDifferences(const QJsonObject& before,
                                     const QJsonObject& after);
}  // namespace guide
