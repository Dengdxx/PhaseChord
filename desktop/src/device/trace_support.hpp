/** @file trace_support.hpp
 *  @brief 根据 info 应答识别串口录波能力。
 */

#pragma once

#include <QJsonObject>

namespace device {
enum class TraceMode { Cached, Stream, None };

// 旧固件可能没有能力字段，沿用原先的板上缓存读法。v4 起显式返回 0
// 表示不提供录波。
inline TraceMode traceMode(const QJsonObject& info) {
  if (info.value("trace_stream") == 1) return TraceMode::Stream;
  if (info.value("fw").toInt() >= 4 && info.value("trace_stream") == 0)
    return TraceMode::None;
  return TraceMode::Cached;
}
}  // namespace device
