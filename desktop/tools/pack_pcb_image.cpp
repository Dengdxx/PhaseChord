/** @file pack_pcb_image.cpp
 *  @brief 将板图 PNG 无损编码为 ARGB32 像素段，供 Qt 资源打包。
 */

#include <QCoreApplication>
#include <QDataStream>
#include <QImage>
#include <QSaveFile>
#include <QtEndian>

namespace {
// 三个相同像素合为一个重复段，其余像素并入逐个保存的段。
QByteArray PackPixels(const QImage& image) {
  const auto* pixels = reinterpret_cast<const QRgb*>(image.constBits());
  const qsizetype count = image.sizeInBytes() / sizeof(QRgb);
  QByteArray packed;
  const auto append = [&](qint32 length, const QRgb* data, qsizetype size) {
    const auto token = qToLittleEndian(length);
    packed.append(reinterpret_cast<const char*>(&token), sizeof(token));
    packed.append(reinterpret_cast<const char*>(data), size * sizeof(QRgb));
  };
  qsizetype literal = 0;
  for (qsizetype start = 0; start < count;) {
    qsizetype end = start + 1;
    while (end < count && pixels[start] == pixels[end]) ++end;
    if (end - start >= 3) {
      if (literal < start)
        append(qint32(start - literal), pixels + literal, start - literal);
      append(qint32(start - end), pixels + start, 1);
      literal = end;
    }
    start = end;
  }
  if (literal < count)
    append(qint32(count - literal), pixels + literal, count - literal);
  return packed;
}
}  // namespace

int main(int argc, char* argv[]) {
  QCoreApplication app(argc, argv);
  const auto paths = app.arguments();
  if (paths.size() != 3) return 1;

  const auto image = QImage(paths[1]).convertToFormat(QImage::Format_ARGB32);
  if (image.isNull()) {
    qCritical("无法读取板图：%s", qPrintable(paths[1]));
    return 1;
  }

  QSaveFile file(paths[2]);
  if (!file.open(QIODevice::WriteOnly)) {
    qCritical("无法写入板图资源：%s", qPrintable(file.errorString()));
    return 1;
  }
  // 像素保留当前构建平台的字节序。该文件随同平台的工作台一起编译。
  QDataStream header(&file);
  header.setByteOrder(QDataStream::LittleEndian);
  header << qint32(image.width()) << qint32(image.height());
  const auto packed = PackPixels(image);
  if (header.status() != QDataStream::Ok ||
      file.write(packed) != packed.size() || !file.commit()) {
    qCritical("无法写入板图资源：%s", qPrintable(file.errorString()));
    return 1;
  }
}
