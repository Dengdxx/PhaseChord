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

#include "communication/can_protocol.h"

namespace device {
namespace {

constexpr qsizetype kMaxRealtimeQueue = 256;
constexpr qsizetype kMaxMgmtQueue = 1024;

class QtCanBusTransport final : public CanTransport {
 public:
  QtCanBusTransport(std::unique_ptr<QCanBusDevice> device, bool fdMode)
      : device_(std::move(device)), fd_mode_(fdMode) {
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

  bool isFd() const override { return fd_mode_; }

  void close() override {
    if (device_ && device_->state() != QCanBusDevice::UnconnectedState) {
      device_->disconnectDevice();
    }
  }

  bool writeFrame(const CanFrame& frame) override {
    if (!isOpen() || frame.fd != fd_mode_ || frame.remote ||
        (!fd_mode_ && frame.payload.size() > 8)) {
      return false;
    }
    QCanBusFrame raw(frame.id, frame.payload);
    raw.setExtendedFrameFormat(frame.extended);
    raw.setFlexibleDataRateFormat(fd_mode_);
    raw.setBitrateSwitch(fd_mode_ && frame.brs);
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
    frame.brs = raw.hasBitrateSwitch();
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
  bool fd_mode_ = true;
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
  return wrapCanBusDevice(std::move(device), endpoint.bitrate,
                          endpoint.data_bitrate, error, endpoint.fd);
}

std::shared_ptr<CanTransport> wrapCanBusDevice(
    std::unique_ptr<QCanBusDevice> device, int bitrate, int dataBitrate,
    QString* error, bool fdMode) {
  if (!device) {
    if (error) {
      *error = QStringLiteral("CAN: null device");
    }
    return {};
  }
  if (bitrate <= 0 || (fdMode && dataBitrate < bitrate)) {
    if (error) {
      *error = QStringLiteral("CAN: invalid arbitration/data bitrate");
    }
    return {};
  }
  if (device->state() != QCanBusDevice::ConnectedState) {
    device->setConfigurationParameter(QCanBusDevice::CanFdKey, fdMode);
    device->setConfigurationParameter(QCanBusDevice::BitRateKey, bitrate);
    if (fdMode) {
      device->setConfigurationParameter(QCanBusDevice::DataBitRateKey,
                                        dataBitrate);
    }
    if (!device->connectDevice()) {
      if (error) {
        *error = QStringLiteral("CAN: ") + device->errorString();
      }
      return {};
    }
  }
  return std::make_shared<QtCanBusTransport>(std::move(device), fdMode);
}

CanMux::CanMux(std::shared_ptr<CanTransport> transport, int node,
               bool bufferMgmt)
    : transport_(std::move(transport)), node_(node), buffer_mgmt_(bufferMgmt) {}

void CanMux::retainRealtime() { ++realtime_consumers_; }

void CanMux::releaseRealtime() {
  if (realtime_consumers_ > 0) {
    --realtime_consumers_;
  }
  if (realtime_consumers_ == 0) {
    realtime_rx_.clear();
  }
}

bool CanMux::writeFrame(const CanFrame& frame) {
  return transport_ && transport_->writeFrame(frame) &&
         transport_->waitForFramesWritten(50);
}

void CanMux::drainTransport(bool acceptRealtime, bool acceptMgmt) {
  if (!transport_) {
    return;
  }
  const bool filterNode = node_ >= 1 && node_ <= 127;
  const std::uint32_t expectedMgmtId =
      static_cast<std::uint32_t>(CAN_MGMT_REPLY_ID_BASE + node_);
  const std::uint32_t expectedRtId =
      static_cast<std::uint32_t>(CAN_REPLY_ID_BASE + node_);
  const bool fdMode = transport_->isFd();
  CanFrame frame;
  while (transport_->framesAvailable() > 0 && transport_->readFrame(frame)) {
    const bool mgmtIdMatch = filterNode
                                 ? (frame.id == expectedMgmtId)
                                 : (frame.id > CAN_MGMT_REPLY_ID_BASE &&
                                    frame.id <= CAN_MGMT_REPLY_ID_BASE + 127u);
    if (mgmtIdMatch && frame.isStandardData(fdMode)) {
      if (acceptMgmt) {
        if (mgmt_rx_.size() >= kMaxMgmtQueue) {
          mgmt_rx_.removeFirst();
        }
        mgmt_rx_.append(frame);
      }
      continue;
    }
    const bool rtIdMatch = filterNode ? (frame.id == expectedRtId)
                                      : (frame.id > CAN_REPLY_ID_BASE &&
                                         frame.id <= CAN_REPLY_ID_BASE + 127u);
    if (rtIdMatch && frame.isStandardData(fdMode)) {
      if (acceptRealtime) {
        if (realtime_rx_.size() >= kMaxRealtimeQueue) {
          realtime_rx_.removeFirst();
        }
        realtime_rx_.append(frame);
      }
    }
  }
}

bool CanMux::readFromQueue(QList<CanFrame>& queue, bool acceptRealtime,
                           bool acceptMgmt, CanFrame& frame, int timeoutMs,
                           const std::function<void()>& checkInterrupt) {
  drainTransport(acceptRealtime, acceptMgmt);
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
    drainTransport(acceptRealtime, acceptMgmt);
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
  return readFromQueue(realtime_rx_, true, buffer_mgmt_, frame, timeoutMs,
                       checkInterrupt);
}

bool CanMux::readMgmtFrame(CanFrame& frame, int timeoutMs,
                           const std::function<void()>& checkInterrupt) {
  return readFromQueue(mgmt_rx_, realtime_consumers_ > 0, true, frame,
                       timeoutMs, checkInterrupt);
}

}  // namespace device
