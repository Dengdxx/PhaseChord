/** @file guide_saved_configuration.cpp
 *  @brief 全量保存边界复验，忽略备份时间等非配置元数据。
 */
#include "guide_saved_configuration.hpp"

#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <cmath>

#include "cli/config_schema_generated.hpp"

namespace guide {
bool completeConfigurationSnapshot(const QJsonObject& snapshot) {
  const int version = snapshot["config_version"].toInt();
  const int expectedCount =
      version >= 2 ? bench::config_schema::VersionFieldCount(quint32(version))
                   : 0;
  if (expectedCount == 0 || !QRegularExpression("^[0-9a-f]{24}$")
                                 .match(snapshot["board_uid"].toString())
                                 .hasMatch())
    return false;
  const auto parameters = snapshot["parameters"].toObject();
  if (parameters.size() != 3) return false;
  const int v2Count = bench::config_schema::VersionFieldCount(2);
  for (int i = v2Count; i < expectedCount; ++i) {
    const auto& field = bench::config_schema::kFields[i];
    if (!parameters[field.group].toObject().contains(field.key)) return false;
  }
  int count = 0;
  for (const auto* group : {"board", "motor", "assembly"}) {
    if (!parameters[group].isObject()) return false;
    for (const auto& value : parameters[group].toObject()) {
      if (!value.isDouble() || !std::isfinite(value.toDouble())) return false;
      ++count;
    }
  }
  if (count != expectedCount) return false;
  const auto tables = snapshot["tables"].toObject();
  if (tables.size() != 2) return false;
  for (const auto* key : {"encoder_correction", "cogging"}) {
    const auto array = tables[key].toArray();
    if (array.size() != 256) return false;
    const bool int16_table = QString(key) == "cogging" || version >= 8;
    const int minimum = int16_table ? -32768 : -128;
    const int maximum = int16_table ? 32767 : 127;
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
