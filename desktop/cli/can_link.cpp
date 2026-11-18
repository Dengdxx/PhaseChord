#include <QCanBus>
#include <QRegularExpression>
#include <QtEndian>
#include <cmath>
#include <cstring>

#include "../../communication/can_protocol.h"
#include "experiment.hpp"

namespace bench {
std::unique_ptr<CanLink> CanLink::open(const QString& backend, const QString& channel, int node) {
  QString plugin = backend, name = channel;
  if (backend == "pcan" || backend == "peakcan") {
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
