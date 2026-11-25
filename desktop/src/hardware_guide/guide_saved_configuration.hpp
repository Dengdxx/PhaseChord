/** @file guide_saved_configuration.hpp
 *  @brief 保存复验的完整 v2 快照形状与逐项差异，不产生硬件阈值。
 */
#pragma once

#include <QJsonObject>
#include <QStringList>

namespace guide {
/** 要求实际 v2 解码快照：64 个有限标量、两张各 256 点表及板卡 UID。 */
bool completeConfigurationSnapshot(const QJsonObject& snapshot);
/** 将已检查完整性的三个标量组展平，供本连接 get 读回交叉核对。 */
QJsonObject configurationParameters(const QJsonObject& snapshot);
/** 两份快照须先检查完整性；逐标量/逐表索引比较，空列表表示配置相同。 */
QStringList configurationDifferences(const QJsonObject& before,
                                     const QJsonObject& after);
}  // namespace guide
