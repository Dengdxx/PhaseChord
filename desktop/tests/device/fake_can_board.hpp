/** @file fake_can_board.hpp
 *  @brief 桌面 CAN 测试共用的内存环回板卡，模拟实时帧、ISO-TP 管理通道与
 * ConfigTransfer。
 */

#pragma once

#include <QByteArray>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QMetaObject>
#include <QQueue>
#include <QString>
#include <QStringList>
#include <QtEndian>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>

#include "../common/test_support.hpp"
#include "communication/can_protocol.h"
#include "communication/isotp.h"
#include "config/config.hpp"
#include "config/config_transfer.hpp"
#include "device/can_transport.hpp"

namespace test_device {

// 模拟 STM32 固件侧的 CAN FD / CAN 2.0 双通道行为：
// - 0x200+node / 0x280+node 处理实时 8 字节命令与周期状态帧；
// - 0x300+node / 0x380+node 经真实 64B/8B ISO-TP 状态机与 ConfigTransfer
// 处理管理命令。
class LoopbackCanBoard final : public device::CanTransport {
 public:
  explicit LoopbackCanBoard(int boardNode = 1, bool fdMode = true)
      : board_node_(boardNode),
        fd_mode_(fdMode),
        rt_rx_id_(static_cast<std::uint32_t>(0x200 + boardNode)),
        rt_tx_id_(static_cast<std::uint32_t>(0x280 + boardNode)),
        mgmt_rx_id_(static_cast<std::uint32_t>(0x300 + boardNode)),
        mgmt_tx_id_(static_cast<std::uint32_t>(0x380 + boardNode)) {
    const IsoTpConfig cfg{
        rx_buf_.data(),
        rx_buf_.size(),
        2,
        0,
        250,
        250,
        static_cast<std::uint8_t>(fd_mode_ ? ISOTP_MAX_FRAME_SIZE
                                           : ISOTP_CLASSIC_FRAME_SIZE)};
    IsoTp_Init(&tp_, &cfg);
  }

  phasechord::AxisConfig config;
  phasechord::ConfigTransfer transfer;
  bool drop_mgmt_replies = false;
  bool inject_write_error = false;
  bool emit_async_signals = false;
  bool estop_seen = false;
  bool reject_estop = false;
  bool periodic_telemetry = false;
  int fw_version = 6;
  bool tone_active = false;
  bool status_state_idle = false;
  int status_pad_len = 0;
  QString git_tag = QStringLiteral("isotp-test");
  std::atomic_bool* management_started = nullptr;
  QList<int> realtime_opcodes;
  int mgmt_commands_handled = 0;

  void setBoardIq(float iq) { board_iq_ = iq; }

  void injectRealtimeStatus(float iq, std::uint8_t state = 0,
                            std::uint8_t fault = 0) {
    enqueueRealtimeAck(state, fault, CAN_STATUS, 1, iq);
  }

  void injectFrame(const device::CanFrame& frame) { pushRxFrame(frame); }

  void triggerTransportError(const QString& message) {
    open_ = false;
    error_ = message;
    emit errorOccurred(message);
  }

  bool isOpen() const override { return open_; }

  bool isFd() const override { return fd_mode_; }

  void close() override { open_ = false; }

  bool writeFrame(const device::CanFrame& frame) override {
    if (!open_) {
      error_ = QStringLiteral("transport closed");
      return false;
    }
    if (inject_write_error) {
      error_ = QStringLiteral("simulated write failure");
      return false;
    }
    const int frameMax =
        fd_mode_ ? ISOTP_MAX_FRAME_SIZE : ISOTP_CLASSIC_FRAME_SIZE;
    if (!frame.isStandardData(fd_mode_) || (fd_mode_ && !frame.brs) ||
        frame.payload.size() > frameMax) {
      error_ = QStringLiteral("unexpected CAN frame format");
      return false;
    }

    if (frame.id == rt_rx_id_ && frame.payload.size() == 8) {
      const auto* bytes =
          reinterpret_cast<const std::uint8_t*>(frame.payload.constData());
      const std::uint8_t opcode = bytes[0];
      const std::uint32_t rawBits = qFromLittleEndian<quint32>(bytes + 4);
      float param = 0.0f;
      std::memcpy(&param, &rawBits, sizeof(param));
      if (bytes[1] == 0 && bytes[2] == 0 && bytes[3] == 0 &&
          std::isfinite(param)) {
        realtime_opcodes.append(opcode);
        if (opcode == CAN_ESTOP) {
          if (reject_estop) return false;
          estop_seen = true;
          enqueueRealtimeAck(4, 9, opcode, 1, 0.0f);
        } else if (opcode == CAN_IQ) {
          board_iq_ = param;
          enqueueRealtimeAck(2, 0, opcode, 1, board_iq_);
        } else {
          enqueueRealtimeAck(0, 0, opcode, 1, board_iq_);
        }
      }
      return true;
    }

    if (frame.id == mgmt_rx_id_) {
      if (management_started) management_started->store(true);
      if (drop_mgmt_replies) {
        return true;
      }
      now_ms_ += 2;
      const auto* bytes =
          reinterpret_cast<const std::uint8_t*>(frame.payload.constData());
      const auto events = IsoTp_OnFrame(
          &tp_, bytes, static_cast<std::uint8_t>(frame.payload.size()),
          now_ms_);
      if ((events & ISOTP_EVENT_RX_COMPLETE) != 0 && IsoTp_RxReady(&tp_)) {
        std::size_t len = 0;
        const std::uint8_t* req = IsoTp_RxData(&tp_, &len);
        const std::string line(reinterpret_cast<const char*>(req), len);
        IsoTp_ConsumeRx(&tp_);
        handleCommand(line);
      }
      pumpBoardTx();
      return true;
    }

    // 发往其他节点的帧由真实节点过滤忽略。
    return true;
  }

  bool waitForFramesWritten(int) override { return open_; }

  qint64 framesAvailable() const override { return rx_queue_.size(); }

  bool readFrame(device::CanFrame& frame) override {
    if (rx_queue_.isEmpty()) {
      return false;
    }
    frame = rx_queue_.dequeue();
    return true;
  }

  bool waitForFramesReceived(int timeoutMs) override {
    if (!open_) {
      return false;
    }
    if (!rx_queue_.isEmpty()) {
      return true;
    }
    QElapsedTimer timer;
    timer.start();
    while (rx_queue_.isEmpty() && timer.elapsed() < timeoutMs) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
    return !rx_queue_.isEmpty();
  }

  QString errorString() const override { return error_; }

 private:
  void pushRxFrame(const device::CanFrame& frame) {
    rx_queue_.enqueue(frame);
    if (emit_async_signals && !async_notify_pending_) {
      async_notify_pending_ = true;
      QMetaObject::invokeMethod(
          this,
          [this] {
            async_notify_pending_ = false;
            if (open_ && !rx_queue_.isEmpty()) {
              emit framesReceived();
            }
          },
          Qt::QueuedConnection);
    }
  }

  void enqueueRealtimeAck(std::uint8_t state, std::uint8_t fault,
                          std::uint8_t opcode, std::uint8_t accepted,
                          float iq) {
    QByteArray payload(8, '\0');
    payload[0] = static_cast<char>(state);
    payload[1] = static_cast<char>(fault);
    payload[2] = static_cast<char>(opcode);
    payload[3] = static_cast<char>(accepted);
    std::uint32_t bits = 0;
    std::memcpy(&bits, &iq, sizeof(bits));
    qToLittleEndian(bits, payload.data() + 4);
    pushRxFrame(
        fd_mode_
            ? device::CanFrame::makeFd(rt_tx_id_, std::move(payload))
            : device::CanFrame::makeClassic(rt_tx_id_, std::move(payload)));
  }

  void pumpBoardTx() {
    std::uint8_t out[ISOTP_MAX_FRAME_SIZE]{};
    std::uint8_t outLen = 0;
    while (IsoTp_NextTxFrame(&tp_, now_ms_, out, &outLen)) {
      const QByteArray body(reinterpret_cast<const char*>(out), outLen);
      pushRxFrame(fd_mode_ ? device::CanFrame::makeFd(mgmt_tx_id_, body)
                           : device::CanFrame::makeClassic(mgmt_tx_id_, body));
      now_ms_ += 1;
    }
  }

  void handleCommand(const std::string& line) {
    ++mgmt_commands_handled;
    const QString qline = QString::fromStdString(line).trimmed();
    QByteArray replyBytes;
    if (qline == QStringLiteral("info")) {
      const QJsonObject obj{
          {QStringLiteral("ok"), true},
          {QStringLiteral("fw"), fw_version},
          {QStringLiteral("device_id"), 0x10000468},
          {QStringLiteral("board_uid"),
           QStringLiteral("00112233445566778899aabb")},
          {QStringLiteral("git"), git_tag},
          {QStringLiteral("profile"), QStringLiteral("sim")},
      };
      replyBytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    } else if (qline == QStringLiteral("status")) {
      QJsonObject obj{
          {QStringLiteral("ok"), true},
          {QStringLiteral("state"),
           tone_active ? QStringLiteral("tone")
                       : (status_state_idle ? QStringLiteral("idle")
                                            : QStringLiteral("IDLE"))},
          {QStringLiteral("tone"), int(tone_active)},
          {QStringLiteral("cycle"), 64231},
          {QStringLiteral("fault"), 0},
          {QStringLiteral("faults"), QStringLiteral("none")},
          {QStringLiteral("board_fault"), 0},
          {QStringLiteral("pwm"), 0},
          {QStringLiteral("armed"), 0},
          {QStringLiteral("zero_active"), 0},
          {QStringLiteral("fresh"), 1},
          {QStringLiteral("raw_valid"), 7},
          {QStringLiteral("current_valid"), 7},
          {QStringLiteral("encoder_valid"), true},
          {QStringLiteral("can_telemetry"), periodic_telemetry ? 1 : 0},
          {QStringLiteral("tick"), 12345},
      };
      if (status_pad_len > 0) {
        obj.insert(QStringLiteral("pad"),
                   QString(status_pad_len, QLatin1Char('s')));
      }
      replyBytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    } else if (qline.startsWith(QStringLiteral("ready "))) {
      const QString action = qline.mid(6).trimmed();
      const QJsonObject obj{
          {QStringLiteral("ok"), true},
          {QStringLiteral("action"), action},
          {QStringLiteral("ready"), true},
          {QStringLiteral("reason"), QStringLiteral("ready")},
      };
      replyBytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    } else if (qline == QStringLiteral("tone 0 1000 0.125 777")) {
      tone_active = true;
      replyBytes = QByteArrayLiteral(
          "{\"ok\":true,\"tone\":{\"channel\":0,\"hz\":1000,\"v\":0.125,"
          "\"ms\":777,\"ripple_a\":0.02}}");
    } else if (qline == QStringLiteral("tone stop")) {
      tone_active = false;
      replyBytes = QByteArrayLiteral("{\"ok\":true}");
    } else if (qline.startsWith(QStringLiteral("tone "))) {
      replyBytes =
          QByteArrayLiteral("{\"ok\":false,\"error\":\"tone_voltage\"}");
    } else if (qline == QStringLiteral("ping") ||
               qline == QStringLiteral("estop")) {
      replyBytes = QByteArrayLiteral("{\"ok\":true}");
    } else if (qline == QStringLiteral("telemetry status") ||
               qline == QStringLiteral("telemetry on") ||
               qline == QStringLiteral("telemetry off")) {
      if (qline == QStringLiteral("telemetry on")) {
        periodic_telemetry = true;
      } else if (qline == QStringLiteral("telemetry off")) {
        periodic_telemetry = false;
      }
      const QJsonObject obj{
          {QStringLiteral("ok"), true},
          {QStringLiteral("can_periodic"), periodic_telemetry},
          {QStringLiteral("period_ms"), 100},
      };
      replyBytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    } else if (qline.startsWith(QStringLiteral("set "))) {
      const QStringList parts =
          qline.split(QLatin1Char(' '), Qt::SkipEmptyParts);
      bool okNum = false;
      const double v = parts.size() == 3 ? parts[2].toDouble(&okNum) : 0.0;
      const bool okSet =
          parts.size() == 3 && okNum &&
          phasechord::ConfigSet(config, parts[1].toUtf8().constData(),
                                static_cast<float>(v));
      const QJsonObject obj =
          okSet ? QJsonObject{{QStringLiteral("ok"), true},
                              {QStringLiteral("key"), parts[1]},
                              {QStringLiteral("value"), v}}
                : QJsonObject{
                      {QStringLiteral("ok"), false},
                      {QStringLiteral("error"), QStringLiteral("invalid set")}};
      replyBytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    } else if (qline.startsWith(QStringLiteral("get "))) {
      const QString key = qline.mid(4).trimmed();
      float val = 0.0f;
      const bool okGet =
          phasechord::ConfigGet(config, key.toUtf8().constData(), val);
      const QJsonObject obj =
          okGet
              ? QJsonObject{{QStringLiteral("ok"), true},
                            {QStringLiteral("key"), key},
                            {QStringLiteral("value"), static_cast<double>(val)}}
              : QJsonObject{
                    {QStringLiteral("ok"), false},
                    {QStringLiteral("error"), QStringLiteral("unknown key")}};
      replyBytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    } else {
      std::array<char, 1536> buf{};
      if (transfer.Handle(
              line.c_str(), buf.data(), buf.size(), config, [] { return true; },
              [] { return true; })) {
        replyBytes = QByteArray(buf.data());
      } else {
        replyBytes =
            QByteArrayLiteral("{\"ok\":false,\"error\":\"unknown command\"}");
      }
    }
    tx_storage_ = replyBytes.toStdString();
    IsoTp_ResetTx(&tp_);
    test_support::RequireOrThrow(
        IsoTp_Send(&tp_,
                   reinterpret_cast<const std::uint8_t*>(tx_storage_.data()),
                   tx_storage_.size()),
        QStringLiteral("board failed to enqueue ISO-TP reply"));
  }

  int board_node_ = 1;
  bool fd_mode_ = true;
  std::uint32_t rt_rx_id_ = 0;
  std::uint32_t rt_tx_id_ = 0;
  std::uint32_t mgmt_rx_id_ = 0;
  std::uint32_t mgmt_tx_id_ = 0;
  std::array<std::uint8_t, 4096> rx_buf_{};
  IsoTp tp_{};
  std::string tx_storage_;
  QQueue<device::CanFrame> rx_queue_;
  bool open_ = true;
  bool async_notify_pending_ = false;
  QString error_ = QStringLiteral("closed");
  std::uint32_t now_ms_ = 100;
  float board_iq_ = 0.0f;
};

}  // namespace test_device
