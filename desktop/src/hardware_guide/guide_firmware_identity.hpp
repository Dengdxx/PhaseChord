/** @file guide_firmware_identity.hpp
 *  @brief 统一预检、执行与证据使用的固件构建身份。
 */
#pragma once

#include <QJsonObject>
#include <QString>

namespace guide {
/** 从 info 取得构建身份；协议 fw 不参与身份计算。
 * 缺构建提交或其值为 unknown 时返回空串，不能据此授权实板副作用。
 */
inline QString firmwareIdentity(const QJsonObject& info) {
  const auto revision = info["build_revision"].toString().trimmed();
  if (revision.isEmpty() || revision == "unknown") return {};
  const auto type = info["build_type"].toString().trimmed();
  return revision + (type.isEmpty() ? QString() : "/" + type);
}
}  // namespace guide
