/** @file can_transport.hpp
 *  @brief CAN FD / CAN 2.0 驱动 HAL 接口、QtSerialBus 默认实现与同通道帧复用。
 */

#pragma once

#include <QByteArray>
#include <QCanBusDevice>
#include <QList>
#include <QObject>
#include <QPair>
#include <QString>
#include <QStringList>
#include <cstdint>
#include <functional>
#include <memory>

namespace device {

constexpr int kDefaultCanArbitrationBitrate = 1000000;
constexpr int kDefaultCanDataBitrate = 5000000;
constexpr int kDefaultCanClassicBitrate = 1000000;

// 标准或扩展 CAN FD / CAN 2.0 帧的传输无关表示。
struct CanFrame {
  std::uint32_t id = 0;
  QByteArray payload;
  bool extended = false;
  bool fd = false;
  bool brs = false;
  bool remote = false;
  bool error = false;

  static CanFrame makeFd(std::uint32_t id, QByteArray payload) {
    CanFrame frame;
    frame.id = id;
    frame.payload = std::move(payload);
    frame.fd = true;
    frame.brs = true;
    return frame;
  }

  static CanFrame makeClassic(std::uint32_t id, QByteArray payload) {
    CanFrame frame;
    frame.id = id;
    frame.payload = std::move(payload);
    return frame;
  }

  bool isStandardFdData() const { return !extended && fd && !remote && !error; }

  bool isStandardClassicData() const {
    return !extended && !fd && !remote && !error;
  }

  bool isStandardData(bool fdMode) const {
    return fdMode ? isStandardFdData() : isStandardClassicData();
  }
};

// 已发现的 CAN 适配器通道描述。
struct CanChannelInfo {
  QString backend;
  QString channel;
  QString description;
};

// CAN 连接目标，默认节点号 1、CAN FD 模式（仲裁 1 Mbit/s、数据 5 Mbit/s）。
struct CanEndpoint {
  QString backend;
  QString channel;
  int node = 1;
  int bitrate = kDefaultCanArbitrationBitrate;
  int data_bitrate = kDefaultCanDataBitrate;
  bool fd = true;

  bool valid() const {
    return !backend.trimmed().isEmpty() && !channel.trimmed().isEmpty() &&
           node >= 1 && node <= 127 && bitrate > 0 &&
           (!fd || data_bitrate >= bitrate);
  }

  QString displayName() const {
    return QStringLiteral("%1/%2#%3").arg(backend, channel).arg(node);
  }
};

// 极薄 CAN 驱动 HAL：隔离具体 USB-CAN 适配器实现，支持异步信号与同步等待。
class CanTransport : public QObject {
  Q_OBJECT

 public:
  explicit CanTransport(QObject* parent = nullptr) : QObject(parent) {}
  ~CanTransport() override = default;

  virtual bool isOpen() const = 0;
  virtual bool isFd() const { return true; }
  virtual void close() = 0;
  virtual bool writeFrame(const CanFrame& frame) = 0;
  virtual bool waitForFramesWritten(int timeoutMs) = 0;
  virtual qint64 framesAvailable() const = 0;
  virtual bool readFrame(CanFrame& frame) = 0;
  virtual bool waitForFramesReceived(int timeoutMs) = 0;
  virtual QString errorString() const = 0;

 signals:
  void framesReceived();
  void errorOccurred(const QString& message);
};

// 规范化 QtSerialBus 后端与通道名（如 pcan/PCAN_USBBUS1 -> peakcan/usb0）。
QPair<QString, QString> normalizeCanTarget(const QString& backend,
                                           const QString& channel);

// 列举 QtSerialBus 可用的 CAN 插件后端名。
QStringList availableCanBackends();

// 列举指定后端下已检测到的通道；失败时写入 error 并返回空列表。
QList<CanChannelInfo> availableCanChannels(const QString& backend,
                                           QString* error = nullptr);

// 通过 QtSerialBus 创建并连接 CAN FD 或经典 CAN 2.0 通道。
// 参数无效、创建或连接失败时写入 error 并返回空指针。
std::shared_ptr<CanTransport> openCanTransport(const CanEndpoint& endpoint,
                                               QString* error = nullptr);

// 包装已创建的 QCanBusDevice；若尚未连接则按 fdMode/bitrate/dataBitrate 连接。
// device 为空或连接失败时写入 error 并返回空指针。
std::shared_ptr<CanTransport> wrapCanBusDevice(
    std::unique_ptr<QCanBusDevice> device,
    int bitrate = kDefaultCanArbitrationBitrate,
    int dataBitrate = kDefaultCanDataBitrate, QString* error = nullptr,
    bool fdMode = true);

// 同通道帧多路复用器：按标准 ID 把实时反馈（0x281..0x2FF）与管理应答
// （0x381..0x3FF）分流，允许同一物理适配器同时跑实时控制与 ISO-TP 命令。
// 指定 node（1..127）时只保留目标节点帧，未注册实时消费者时不缓存实时帧，
// 且两路队列均设上限。非线程安全，须在同一线程串行调用。
class CanMux {
 public:
  explicit CanMux(std::shared_ptr<CanTransport> transport, int node = 0,
                  bool bufferMgmt = true);
  CanMux(const CanMux&) = delete;
  CanMux& operator=(const CanMux&) = delete;

  CanTransport& transport() const { return *transport_; }
  std::shared_ptr<CanTransport> sharedTransport() const { return transport_; }

  void retainRealtime();
  void releaseRealtime();
  qsizetype bufferedRealtimeFrames() const { return realtime_rx_.size(); }
  qsizetype bufferedMgmtFrames() const { return mgmt_rx_.size(); }

  bool writeFrame(const CanFrame& frame);
  bool readRealtimeFrame(CanFrame& frame, int timeoutMs,
                         const std::function<void()>& checkInterrupt = {});
  bool readMgmtFrame(CanFrame& frame, int timeoutMs,
                     const std::function<void()>& checkInterrupt = {});

 private:
  void drainTransport(bool acceptRealtime, bool acceptMgmt);
  bool readFromQueue(QList<CanFrame>& queue, bool acceptRealtime,
                     bool acceptMgmt, CanFrame& frame, int timeoutMs,
                     const std::function<void()>& checkInterrupt);

  std::shared_ptr<CanTransport> transport_;
  int node_ = 0;
  bool buffer_mgmt_ = true;
  int realtime_consumers_ = 0;
  QList<CanFrame> realtime_rx_;
  QList<CanFrame> mgmt_rx_;
};

}  // namespace device
