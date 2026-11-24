/** @file can_link.cpp
 *  @brief 通过 Qt CAN 总线发送轴命令并读取回执和状态。
 */

#include <QCanBus>
#include <QRegularExpression>
#include <QtEndian>
#include <cmath>
#include <cstring>

#include "communication/can_protocol.h"
#include "experiment.hpp"

namespace bench {
std::unique_ptr<CanLink> CanLink::open(const QString& backend, const QString& channel, int node) {
  QString plugin = backend, name = channel;
  if (backend == "pcan" || backend == "peakcan") {
    // PCAN_USBBUS1..16 对应 Qt PeakCAN 的 usb0..15；其他通道名原样交给插件。
    plugin = "peakcan";
    static const QRegularExpression usb("^PCAN_USBBUS([1-9]|1[0-6])$");
    auto match = usb.match(channel.toUpper());
    if (match.hasMatch()) {
      name = "usb" + QString::number(match.captured(1).toInt() - 1);
    }
  }
  QString error;
  std::unique_ptr<QCanBusDevice> device(QCanBus::instance()->createDevice(plugin, name, &error));
  if (!device) {
    fail("CAN " + plugin + "/" + name + ": " + error);
  }
  return std::make_unique<CanLink>(std::move(device), node);
}
CanLink::CanLink(std::unique_ptr<QCanBusDevice> device, int node) : device_(std::move(device)), node_(node) {
  if (node < 1 || node > 127) {
    fail("CAN node ID must be 1..127");
  }
  device_->setConfigurationParameter(QCanBusDevice::BitRateKey, 500000);
  if (!device_->connectDevice()) {
    fail("CAN: " + device_->errorString());
  }
}
// 命令为标准 ID 0x200+node，8 字节 [opcode,0,0,0,float32 小端]；板端要求保留字节为零。
void CanLink::send(int opcode, float n) {
  QByteArray data(8, '\0');
  data[0] = char(opcode);
  quint32 bits;
  std::memcpy(&bits, &n, 4);
  qToLittleEndian(bits, data.data() + 4);
  if (!device_->writeFrame(QCanBusFrame(0x200 + node_, data)) ||
      (device_->framesToWrite() && !device_->waitForFramesWritten(50))) {
    fail("CAN write: " + device_->errorString());
  }
}
// 反馈使用标准 ID 0x280+node，并在偏移 2 回显 opcode。
Row CanLink::exchange(int opcode, float n, double timeout) {
  QElapsedTimer timer;
  timer.start();
  send(opcode, n);
  while (timer.elapsed() < timeout * 1000) {
    checkInterrupted();
    if (!device_->framesAvailable() &&
        !device_->waitForFramesReceived(std::max(1, int(timeout * 1000 - timer.elapsed())))) {
      break;
    }
    const auto frame = device_->readFrame();
    if (frame.frameId() != quint32(0x280 + node_) || frame.frameType() != QCanBusFrame::DataFrame ||
        frame.hasExtendedFrameFormat() || frame.hasFlexibleDataRateFormat()) {
      continue;
    }
    auto data = frame.payload();
    if (data.size() != 8) {
      fail("Expected 8-byte CAN feedback");
    }
    if (quint8(data[2]) != opcode) {
      continue;
    }
    if (data[3] != 1) {
      fail("CAN command rejected");
    }
    // data[4..7] 为固件反馈的 Iq（A），以 float32 小端编码。
    auto bits = qFromLittleEndian<quint32>(data.constData() + 4);
    float iq;
    std::memcpy(&iq, &bits, 4);
    if (!std::isfinite(iq)) {
      fail("Invalid CAN current feedback");
    }
    return {{"state", quint8(data[0])},
            {"fault", quint8(data[1])},
            {"opcode", opcode},
            {"accepted", true},
            {"iq", iq}};
  }
  fail("CAN feedback timed out");
}
}  // namespace bench
