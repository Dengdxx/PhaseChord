/** @file guide_saved_configuration.cpp
 *  @brief 全量保存边界复验，忽略备份时间等非配置元数据。
 */
#include "guide_saved_configuration.hpp"

#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <cmath>

namespace guide {
bool completeConfigurationSnapshot(const QJsonObject& snapshot) {
  const int version = snapshot["config_version"].toInt();
  if (version < 2 || version > 5 ||
      !QRegularExpression("^[0-9a-f]{24}$")
           .match(snapshot["board_uid"].toString())
           .hasMatch())
    return false;
  const auto parameters = snapshot["parameters"].toObject();
  if (parameters.size() != 3) return false;
  if (version >= 3) {
    const auto assembly = parameters["assembly"].toObject();
    for (const auto* key : {"outer_loop_mode", "cascade_position_kp",
                            "velocity_kp", "velocity_ki"})
      if (!assembly.contains(key)) return false;
    if (version >= 4 && !assembly.contains("velocity_integral_limit_nm"))
      return false;
    if (version >= 5 && !parameters["board"].toObject().contains("can_fd"))
      return false;
  }
  int count = 0;
  for (const auto* group : {"board", "motor", "assembly"}) {
    if (!parameters[group].isObject()) return false;
    for (const auto& value : parameters[group].toObject()) {
      if (!value.isDouble() || !std::isfinite(value.toDouble())) return false;
      ++count;
    }
  }
  const int expectedCount = version == 5   ? 70
                            : version == 4 ? 69
                            : version == 3 ? 68
                                           : 64;
  if (count != expectedCount) return false;
  const auto tables = snapshot["tables"].toObject();
  if (tables.size() != 2) return false;
  for (const auto* key : {"encoder_correction", "cogging"}) {
    const auto array = tables[key].toArray();
    if (array.size() != 256) return false;
    const int minimum = QString(key) == "cogging" ? -32768 : -128;
    const int maximum = QString(key) == "cogging" ? 32767 : 127;
    for (const auto& value : array)
      if (!value.isDouble() || !std::isfinite(value.toDouble()) ||
          value.toDouble() != std::floor(value.toDouble()) ||
          value.toDouble() < minimum || value.toDouble() > maximum)
        return false;
  }
  return true;
}
QJsonObject configurationParameters(const QJsonObject& snapshot) {
  QJsonObject result;
  for (const auto* group : {"board", "motor", "assembly"}) {
    const auto scalars = snapshot["parameters"].toObject()[group].toObject();
    for (auto it = scalars.begin(); it != scalars.end(); ++it)
      result[it.key()] = it.value();
  }
  return result;
}
QStringList configurationDifferences(const QJsonObject& before,
                                     const QJsonObject& after) {
  QStringList differences;
  for (const auto* group : {"board", "motor", "assembly"}) {
    const auto left = before["parameters"].toObject()[group].toObject();
    const auto right = after["parameters"].toObject()[group].toObject();
    QSet<QString> keys;
    for (const auto& key : left.keys()) keys.insert(key);
    for (const auto& key : right.keys()) keys.insert(key);
    for (const auto& key : keys)
      if (!left.contains(key) || !right.contains(key) ||
          left[key] != right[key])
        differences << QString("parameters.%1.%2").arg(group, key);
  }
  for (const auto* table : {"encoder_correction", "cogging"}) {
    const auto left = before["tables"].toObject()[table].toArray();
    const auto right = after["tables"].toObject()[table].toArray();
    for (int i = 0; i < std::max(left.size(), right.size()); ++i)
      if (i >= left.size() || i >= right.size() || left[i] != right[i])
        differences << QString("tables.%1[%2]").arg(table).arg(i);
  }
  differences.sort();
  return differences;
}
}  // namespace guide
