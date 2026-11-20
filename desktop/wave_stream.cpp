/** @file wave_stream.cpp
 *  @brief 串口实时录波帧解码。
 */

#include "wave_stream.hpp"

#include <QtEndian>
#include <cmath>
#include <cstring>
#include <limits>

#include "communication/trace_stream_wire.h"
#include "wave_data.hpp"

namespace wave {
std::optional<QJsonObject> decodeTraceStream(const QByteArray& line) {
  const auto frame = line.trimmed();
  if (!frame.startsWith('@') || frame.size() != 1 + TRACE_STREAM_ENCODED_SIZE) {
    return std::nullopt;
  }
  const auto decoded = QByteArray::fromBase64Encoding(
      frame.sliced(1), QByteArray::AbortOnBase64DecodingErrors);
  if (!decoded || decoded.decoded.size() != TRACE_STREAM_PAYLOAD_SIZE + 2) {
    return std::nullopt;
  }
  const auto* bytes =
      reinterpret_cast<const uint8_t*>(decoded.decoded.constData());
  if (qFromLittleEndian<quint16>(bytes + TRACE_STREAM_PAYLOAD_SIZE) !=
      TraceStream_Crc16(bytes, TRACE_STREAM_PAYLOAD_SIZE)) {
    return std::nullopt;
  }

  constexpr int float_count = 13;
  constexpr int flag_count = 4;
  static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
  static_assert(8 + float_count * 4 + flag_count == TRACE_STREAM_PAYLOAD_SIZE);
  QJsonObject row{{QStringLiteral("tick"),
                   static_cast<qint64>(qFromLittleEndian<quint32>(bytes))},
                  {QStringLiteral("cycle"),
                   static_cast<qint64>(qFromLittleEndian<quint32>(bytes + 4))}};
  // 实时协议使用既有的 17 个信号列及其顺序，后续新增列不改变 v1 帧的大小。
  const auto& channels = signalsInfo();
  for (int index = 0; index < float_count; ++index) {
    const auto bits = qFromLittleEndian<quint32>(bytes + 8 + index * 4);
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    row.insert(channels[index].name,
               std::isfinite(value) ? QJsonValue(static_cast<double>(value))
                                    : QJsonValue());
  }
  for (int index = 0; index < flag_count; ++index) {
    row.insert(channels[float_count + index].name,
               bytes[8 + float_count * 4 + index]);
  }
  return row;
}
}  // namespace wave
