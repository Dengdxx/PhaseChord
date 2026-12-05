/** @file packed_pcb_image.hpp
 *  @brief 读取由板图打包工具生成的 ARGB32 像素段。
 */

#pragma once

#include <QByteArray>
#include <QImage>
#include <QtEndian>
#include <algorithm>
#include <cstring>

inline constexpr qsizetype kPackedPcbHeaderSize = 2 * sizeof(qint32);

/**
 * 还原板图的原生 ARGB32 像素。
 *
 * packed 由同一平台的打包工具生成。宽高和段计数均为小端，
 * 像素沿用平台的 ARGB32 字节序。
 * 尺寸不符、像素段不完整或无法分配图像时返回空图像。
 */
inline QImage DecodePackedPcbImage(const QByteArray& packed, QSize size) {
  const auto* data = packed.constData();
  if (packed.size() <= kPackedPcbHeaderSize || size.isEmpty() ||
      qFromLittleEndian<qint32>(data) != size.width() ||
      qFromLittleEndian<qint32>(data + sizeof(qint32)) != size.height()) {
    return {};
  }

  QImage image(size, QImage::Format_ARGB32);
  if (image.isNull()) return {};
  auto* output = reinterpret_cast<QRgb*>(image.bits());
  const auto* output_end = output + image.sizeInBytes() / sizeof(QRgb);
  const auto* input = data + kPackedPcbHeaderSize;
  const auto* input_end = data + packed.size();
  while (input_end - input >= qsizetype(sizeof(qint32))) {
    const qsizetype count = qFromLittleEndian<qint32>(input);
    input += sizeof(qint32);
    // 负数表示重复同一像素，正数表示逐个保存的像素。
    const qsizetype length = count < 0 ? -count : count;
    const qsizetype bytes = (count < 0 ? 1 : length) * sizeof(QRgb);
    if (!length || length > output_end - output || bytes > input_end - input)
      return {};
    if (count < 0) {
      QRgb color;
      std::memcpy(&color, input, sizeof(color));
      std::fill_n(output, length, color);
    } else {
      std::memcpy(output, input, bytes);
    }
    input += bytes;
    output += length;
  }
  if (input != input_end || output != output_end) return {};
  return image;
}
