/** @file can_transport.cpp
 *  @brief 基于 QtSerialBus 的 CAN 驱动 HAL 实现与同通道分流器。
 */

#include "device/can_transport.hpp"

#include <QCanBus>
#include <QCanBusFrame>
#include <QElapsedTimer>
#include <QRegularExpression>
#include <algorithm>
#include <utility>

namespace device {
namespace {

class QtCanBusTransport final : public CanTransport {
 public:
  explicit QtCanBusTransport(std::unique_ptr<QCanBusDevice> device)
      : device_(std::move(device)) {
    connect(device_.get(), &QCanBusDevice::framesReceived, this,
            &CanTransport::framesReceived);
    connect(device_.get(), &QCanBusDevice::errorOccurred, this,
            [this](QCanBusDevice::CanBusError error) {
              if (error != QCanBusDevice::NoError) {
                emit errorOccurred(device_->errorString());
              }
            });
  }

  ~QtCanBusTransport() override { close(); }

  bool isOpen() const override {
    return device_ && device_->state() == QCanBusDevice::ConnectedState;
  }

  void close() override {
    if (device_ && device_->state() != QCanBusDevice::UnconnectedState) {
      device_->disconnectDevice();
    }
  }

  bool writeFrame(const CanFrame& frame) override {
    if (!isOpen()) {
      return false;
    }
    QCanBusFrame raw(frame.id, frame.payload);
    raw.setExtendedFrameFormat(frame.extended);
    raw.setFlexibleDataRateFormat(frame.fd);
    if (frame.remote) {
      raw.setFrameType(QCanBusFrame::RemoteRequestFrame);
    }
    return device_->writeFrame(raw);
  }

  bool waitForFramesWritten(int timeoutMs) override {
    if (!isOpen()) {
      return false;
    }
    if (device_->framesToWrite() == 0) {
      return true;
    }
    return device_->waitForFramesWritten(timeoutMs);
  }

  qint64 framesAvailable() const override {
    return device_ ? device_->framesAvailable() : 0;
  }

  bool readFrame(CanFrame& frame) override {
    if (!device_ || !device_->framesAvailable()) {
      return false;
    }
    const QCanBusFrame raw = device_->readFrame();
    if (!raw.isValid()) {
      return false;
    }
    frame.id = raw.frameId();
    frame.payload = raw.payload();
    frame.extended = raw.hasExtendedFrameFormat();
    frame.fd = raw.hasFlexibleDataRateFormat();
    frame.remote = raw.frameType() == QCanBusFrame::RemoteRequestFrame;
    frame.error = raw.frameType() == QCanBusFrame::ErrorFrame;
    return true;
  }

  bool waitForFramesReceived(int timeoutMs) override {
    if (!isOpen()) {
      return false;
    }
    if (device_->framesAvailable() > 0) {
      return true;
    }
    return device_->waitForFramesReceived(timeoutMs);
  }

  QString errorString() const override {
    return device_ ? device_->errorString()
                   : QStringLiteral("CAN device not initialized");
  }

 private:
  std::unique_ptr<QCanBusDevice> device_;
};

}  // namespace

QPair<QString, QString> normalizeCanTarget(const QString& backend,
                                           const QString& channel) {
  QString plugin = backend.trimmed();
  QString name = channel.trimmed();
  if (plugin.compare(QStringLiteral("pcan"), Qt::CaseInsensitive) == 0 ||
      plugin.compare(QStringLiteral("peakcan"), Qt::CaseInsensitive) == 0) {
    // PCAN_USBBUS1..16 对应 Qt PeakCAN 的 usb0..15；其他通道名原样交给插件。
    plugin = QStringLiteral("peakcan");
    static const QRegularExpression usb(
        QStringLiteral("^PCAN_USBBUS([1-9]|1[0-6])$"));
    const auto match = usb.match(name.toUpper());
    if (match.hasMatch()) {
      name = QStringLiteral("usb") +
             QString::number(match.captured(1).toInt() - 1);
    }
  }
  return {plugin, name};
}

QStringList availableCanBackends() { return QCanBus::instance()->plugins(); }

QList<CanChannelInfo> availableCanChannels(const QString& backend,
                                           QString* error) {
  const auto target = normalizeCanTarget(backend, {});
  QString localError;
  const auto infos =
      QCanBus::instance()->availableDevices(target.first, &localError);
  if (error) {
    *error = localError;
  }
  QList<CanChannelInfo> result;
  result.reserve(infos.size());
  for (const auto& info : infos) {
    result.append({target.first, info.name(), info.description()});
  }
  return result;
}

std::shared_ptr<CanTransport> openCanTransport(const CanEndpoint& endpoint,
                                               QString* error) {
  if (!endpoint.valid()) {
    if (error) {
      *error = QStringLiteral("Invalid CAN endpoint configuration");
    }
    return {};
  }
  const auto target = normalizeCanTarget(endpoint.backend, endpoint.channel);
  QString createError;
  std::unique_ptr<QCanBusDevice> device(QCanBus::instance()->createDevice(
      target.first, target.second, &createError));
  if (!device) {
    if (error) {
      *error = QStringLiteral("CAN %1/%2: %3")
                   .arg(target.first, target.second, createError);
    }
    return {};
  }
  return wrapCanBusDevice(std::move(device), endpoint.bitrate, error);
}

std::shared_ptr<CanTransport> wrapCanBusDevice(
    std::unique_ptr<QCanBusDevice> device, int bitrate, QString* error) {
  if (!device) {
    if (error) {
      *error = QStringLiteral("CAN: null device");
    }
    return {};
  }
  if (device->state() != QCanBusDevice::ConnectedState) {
    device->setConfigurationParameter(QCanBusDevice::BitRateKey, bitrate);
    if (!device->connectDevice()) {
      if (error) {
        *error = QStringLiteral("CAN: ") + device->errorString();
      }
      return {};
    }
  }
  return std::make_shared<QtCanBusTransport>(std::move(device));
}

CanMux::CanMux(std::shared_ptr<CanTransport> transport)
    : transport_(std::move(transport)) {}

bool CanMux::writeFrame(const CanFrame& frame) {
  return transport_ && transport_->writeFrame(frame) &&
         transport_->waitForFramesWritten(50);
}

void CanMux::drainTransport() {
  if (!transport_) {
    return;
  }
  CanFrame frame;
  while (transport_->framesAvailable() > 0 && transport_->readFrame(frame)) {
    if (frame.id >= 0x381u && frame.id <= 0x3FFu && !frame.extended) {
      mgmt_rx_.append(frame);
    } else {
      realtime_rx_.append(frame);
    }
  }
}

bool CanMux::readFromQueue(QList<CanFrame>& queue, CanFrame& frame,
                           int timeoutMs,
                           const std::function<void()>& checkInterrupt) {
  drainTransport();
  if (!queue.isEmpty()) {
    frame = queue.takeFirst();
    return true;
  }
  if (timeoutMs <= 0 || !transport_) {
    return false;
  }
  QElapsedTimer timer;
  timer.start();
  while (timer.elapsed() < timeoutMs) {
    if (checkInterrupt) {
      checkInterrupt();
    }
    const int remaining =
        std::max(1, timeoutMs - static_cast<int>(timer.elapsed()));
    const bool ready = transport_->waitForFramesReceived(remaining);
    drainTransport();
    if (!queue.isEmpty()) {
      frame = queue.takeFirst();
      return true;
    }
    if (!ready) {
      return false;
    }
  }
  return false;
}

bool CanMux::readRealtimeFrame(CanFrame& frame, int timeoutMs,
                               const std::function<void()>& checkInterrupt) {
  return readFromQueue(realtime_rx_, frame, timeoutMs, checkInterrupt);
}

bool CanMux::readMgmtFrame(CanFrame& frame, int timeoutMs,
                           const std::function<void()>& checkInterrupt) {
  return readFromQueue(mgmt_rx_, frame, timeoutMs, checkInterrupt);
}

}  // namespace device
