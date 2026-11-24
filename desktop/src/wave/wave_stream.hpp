/** @file wave_stream.hpp
 *  @brief 串口实时录波帧解码接口。
 */

#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <optional>

namespace wave {
// 从一整行串口数据解析实时录波帧。接受行尾 CR/LF；格式或 CRC 有误时返回空。
// 扩展帧另含三相 ADC 码。不可用的浮点量、ADC 码记为 null。
std::optional<QJsonObject> decodeTraceStream(const QByteArray& line);
}  // namespace wave
