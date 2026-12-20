/** @file can_isotp_test.cpp
 *  @brief 验证 CAN ISO-TP 管理通道、CanMux 复用、CLI 与异步 SerialSession
 * 的集成行为。
 */

#include "device/can_isotp.hpp"

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QQueue>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QtEndian>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "cli/cli.hpp"
#include "cli/experiment.hpp"
#include "communication/can_protocol.h"
#include "communication/isotp.h"
#include "config/config.hpp"
#include "config/config_transfer.hpp"
#include "device/can_transport.hpp"
#include "device/serial_session.hpp"

namespace {

void Require(bool condition, const QString& message) {
  if (!condition) {
    throw std::runtime_error(message.toStdString());
  }
}

// 模拟 STM32 固件侧的 CAN FD / CAN 2.0 双通道行为：
// - 0x200+node / 0x280+node 处理实时 8 字节命令与周期状态帧；
// - 0x300+node / 0x380+node 经真实 64B/8B ISO-TP 状态机与 ConfigTransfer
// 处理管理命令。
class LoopbackCanTransport final : public device::CanTransport {
 public:
  explicit LoopbackCanTransport(int boardNode = 1, bool fdMode = true)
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
        fd_mode_ ? ISOTP_MAX_FRAME_SIZE : ISOTP_CLASSIC_FRAME_SIZE};
    IsoTp_Init(&tp_, &cfg);
  }

  phasechord::AxisConfig config;
  phasechord::ConfigTransfer transfer;
  bool drop_mgmt_replies = false;
  bool inject_write_error = false;
  bool emit_async_signals = false;
  bool estop_seen = false;
  bool periodic_telemetry = false;
  int fw_version = 6;
  bool tone_active = false;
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
          {QStringLiteral("git"), QStringLiteral("isotp-test")},
          {QStringLiteral("profile"), QStringLiteral("sim")},
      };
      replyBytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    } else if (qline == QStringLiteral("status")) {
      const QJsonObject obj{
          {QStringLiteral("ok"), true},
          {QStringLiteral("state"),
           tone_active ? QStringLiteral("tone") : QStringLiteral("IDLE")},
          {QStringLiteral("tone"), int(tone_active)},
          {QStringLiteral("cycle"), 64231},
          {QStringLiteral("fault"), 0},
          {QStringLiteral("faults"), QStringLiteral("none")},
          {QStringLiteral("board_fault"), 0},
          {QStringLiteral("pwm"), 0},
          {QStringLiteral("armed"), 0},
          {QStringLiteral("raw_valid"), 7},
          {QStringLiteral("current_valid"), 7},
          {QStringLiteral("encoder_valid"), true},
          {QStringLiteral("can_telemetry"), periodic_telemetry ? 1 : 0},
          {QStringLiteral("tick"), 12345},
          // 超过 1000 字节以覆盖连续帧序号 0..15 回绕与多轮 BS=2 流控握手。
          {QStringLiteral("pad"), QString(950, QLatin1Char('s'))},
      };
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
    Require(IsoTp_Send(
                &tp_, reinterpret_cast<const std::uint8_t*>(tx_storage_.data()),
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
  QString error_;
  std::uint32_t now_ms_ = 100;
  float board_iq_ = 0.0f;
};

// 将 Console::openCan 接入内存环回传输层，以真实生产解析器执行 runCli。
class LoopbackConsole final : public bench::Console {
 public:
  explicit LoopbackConsole(std::shared_ptr<LoopbackCanTransport> transport)
      : transport_(std::move(transport)) {}

  void openCan(const device::CanEndpoint& endpoint) override {
    ++open_can_calls;
    last_endpoint = endpoint;
    openCanTransport(transport_, endpoint.node, endpoint);
  }

  int open_can_calls = 0;
  device::CanEndpoint last_endpoint;

 private:
  std::shared_ptr<LoopbackCanTransport> transport_;
};

void TestConsoleAndCanMux() {
  auto board = std::make_shared<LoopbackCanTransport>(1);
  bench::Console console;
  console.openCanTransport(
      board, 1,
      {QStringLiteral("virtual"), QStringLiteral("can0"), 1,
       device::kDefaultCanArbitrationBitrate, device::kDefaultCanDataBitrate});
  Require(console.isCan(), QStringLiteral("console should report CAN mode"));

  // 短单帧往返。
  const auto info = console.exchange(QStringLiteral("info"), 500);
  Require(info.value(QStringLiteral("ok")).toBool() &&
              info.value(QStringLiteral("fw")).toInt() == 6,
          QStringLiteral("ISO-TP info reply mismatch"));

  // 超过 1000 字节的长应答，覆盖 64B CAN FD 多帧流控与连续帧序号回绕。
  const auto status = console.exchange(QStringLiteral("status"), 1000);
  Require(status.value(QStringLiteral("ok")).toBool() &&
              status.value(QStringLiteral("pad")).toString().size() == 950,
          QStringLiteral("long ISO-TP status reply truncated"));

  // FD 扩展单帧主机请求（8..62 字节）与读回验证。
  const auto setReply =
      console.exchange(QStringLiteral("set cogging_scale_a 0.375"), 500);
  Require(setReply.value(QStringLiteral("ok")).toBool(),
          QStringLiteral("FD extended single-frame set command failed"));
  const auto getReply =
      console.exchange(QStringLiteral("get cogging_scale_a"), 500);
  Require(getReply.value(QStringLiteral("ok")).toBool() &&
              std::abs(getReply.value(QStringLiteral("value")).toDouble() -
                       0.375) < 1e-4,
          QStringLiteral("config readback after ISO-TP set mismatch"));

  // 多帧主机请求（>62 字节）往返。
  const QString longUnknown =
      QStringLiteral("get ") + QString(70, QLatin1Char('k'));
  const auto longGetReply = console.exchange(longUnknown, 500);
  Require(longGetReply.value(QStringLiteral("ok")).toBool() == false &&
              longGetReply.value(QStringLiteral("error")).toString() ==
                  QStringLiteral("unknown key"),
          QStringLiteral("multi-frame (>62B) host command roundtrip failed"));

  // 验证 CanMux 允许在同一物理通道并发复用实时控制帧与管理通道。
  auto canLink = console.borrowCanLink(1);
  Require(canLink != nullptr, QStringLiteral("borrowCanLink returned null"));
  board->injectRealtimeStatus(1.25f);
  const auto infoDuringStatus = console.exchange(QStringLiteral("info"), 500);
  Require(infoDuringStatus.value(QStringLiteral("ok")).toBool(),
          QStringLiteral("ISO-TP info interrupted by realtime frame"));
  const auto rtStatus = canLink->exchange(CAN_STATUS, 0.0f, 0.2);
  Require(
      std::abs(rtStatus.value(QStringLiteral("iq")).toDouble() - 1.25) < 1e-4,
      QStringLiteral("CanMux failed to buffer realtime status frame"));
  const auto rtIq = canLink->exchange(CAN_IQ, 0.5f, 0.2);
  Require(
      rtIq.value(QStringLiteral("opcode")).toInt() == CAN_IQ &&
          std::abs(rtIq.value(QStringLiteral("iq")).toDouble() - 0.5) < 1e-4,
      QStringLiteral("realtime CanLink exchange over shared CanMux failed"));

  // 急停应走 CAN FD 实时帧 0x200+node [CAN_ESTOP]。
  Require(console.emergencyStop() && board->estop_seen,
          QStringLiteral("Console::emergencyStop must emit CAN_ESTOP frame"));

  // 节点不匹配时应超时抛错。
  bench::Console wrongNodeConsole;
  wrongNodeConsole.openCanTransport(
      board, 2,
      {QStringLiteral("virtual"), QStringLiteral("can0"), 2,
       device::kDefaultCanArbitrationBitrate, device::kDefaultCanDataBitrate});
  bool threwMismatch = false;
  try {
    wrongNodeConsole.exchange(QStringLiteral("info"), 80);
  } catch (const std::exception&) {
    threwMismatch = true;
  }
  Require(threwMismatch, QStringLiteral("mismatched node ID did not fail"));

  // 应答丢弃时应按超时中止。
  board->drop_mgmt_replies = true;
  bool threwTimeout = false;
  try {
    console.exchange(QStringLiteral("info"), 80);
  } catch (const std::exception&) {
    threwTimeout = true;
  }
  Require(threwTimeout,
          QStringLiteral("dropped reply did not trigger timeout"));
}

void TestCliOverCan() {
  auto board = std::make_shared<LoopbackCanTransport>(1);
  LoopbackConsole cliConsole(board);

  // 默认 --can-node 应为 1。
  Require(bench::runCli(
              {QStringLiteral("doctor"), QStringLiteral("--can-interface"),
               QStringLiteral("virtual"), QStringLiteral("--can-channel"),
               QStringLiteral("can0"), QStringLiteral("--json")},
              cliConsole) == 0,
          QStringLiteral("CLI doctor over CAN failed"));
  Require(cliConsole.last_endpoint.node == 1,
          QStringLiteral("CLI default --can-node should be 1"));

  Require(bench::runCli(
              {QStringLiteral("command"), QStringLiteral("--can-interface"),
               QStringLiteral("virtual"), QStringLiteral("--can-channel"),
               QStringLiteral("can0"), QStringLiteral("set iq_slew_a_s 12.5")},
              cliConsole) == 0,
          QStringLiteral("CLI command over CAN failed"));
  Require(std::abs(board->config.iq_slew_a_s - 12.5f) < 1e-4f,
          QStringLiteral("CLI command did not update board RAM config"));

  // 验证 telemetry status|on|off 默认关闭且可经 CLI 切换。
  Require(!board->periodic_telemetry,
          QStringLiteral("loopback board telemetry should default to false"));
  Require(bench::runCli(
              {QStringLiteral("command"), QStringLiteral("--can-interface"),
               QStringLiteral("virtual"), QStringLiteral("--can-channel"),
               QStringLiteral("can0"), QStringLiteral("telemetry status")},
              cliConsole) == 0 &&
              !board->periodic_telemetry,
          QStringLiteral("CLI telemetry status failed"));
  Require(bench::runCli(
              {QStringLiteral("command"), QStringLiteral("--can-interface"),
               QStringLiteral("virtual"), QStringLiteral("--can-channel"),
               QStringLiteral("can0"), QStringLiteral("telemetry on")},
              cliConsole) == 0 &&
              board->periodic_telemetry,
          QStringLiteral("CLI telemetry on failed"));
  Require(bench::runCli(
              {QStringLiteral("command"), QStringLiteral("--can-interface"),
               QStringLiteral("virtual"), QStringLiteral("--can-channel"),
               QStringLiteral("can0"), QStringLiteral("telemetry off")},
              cliConsole) == 0 &&
              !board->periodic_telemetry,
          QStringLiteral("CLI telemetry off failed"));

  // 完整 v6 配置跨 CAN 管理通道读取。
  QTemporaryDir tmpDir;
  Require(tmpDir.isValid(), QStringLiteral("temporary dir unavailable"));
  const QString backupPath =
      QDir(tmpDir.path()).filePath(QStringLiteral("can-backup.json"));
  Require(
      bench::runCli({QStringLiteral("config"), QStringLiteral("backup"),
                     QStringLiteral("--can-interface"),
                     QStringLiteral("virtual"), QStringLiteral("--can-channel"),
                     QStringLiteral("can0"), QStringLiteral("--assembly"),
                     QStringLiteral("bench-can"), backupPath},
                    cliConsole) == 0,
      QStringLiteral("CLI config backup over CAN failed"));
  const auto backupJson = bench::loadJson(backupPath);
  const auto backupAssembly = backupJson["parameters"]["assembly"].toObject();
  Require(backupJson.value(QStringLiteral("config_version")).toInt() ==
                  static_cast<int>(phasechord::kConfigVersion) &&
              backupJson["parameters"]["board"]["can_fd"] == 1 &&
              backupAssembly[QStringLiteral("outer_loop_mode")] == 1 &&
              backupAssembly.contains(QStringLiteral("position_filter_hz")) &&
              backupAssembly.contains(
                  QStringLiteral("trajectory_decel_turns_s2")) &&
              backupJson.value(QStringLiteral("assembly")).toString() ==
                  QStringLiteral("bench-can"),
          QStringLiteral("CAN config backup JSON incomplete"));

  // 验证 --can-mode classic CLI 解析与经典 CAN 2.0 通信。
  auto classicBoard = std::make_shared<LoopbackCanTransport>(1, false);
  LoopbackConsole classicConsole(classicBoard);
  Require(bench::runCli(
              {QStringLiteral("doctor"), QStringLiteral("--can-interface"),
               QStringLiteral("virtual"), QStringLiteral("--can-channel"),
               QStringLiteral("can0"), QStringLiteral("--can-mode"),
               QStringLiteral("classic"), QStringLiteral("--json")},
              classicConsole) == 0,
          QStringLiteral("CLI doctor over classic CAN failed"));
  Require(!classicConsole.last_endpoint.fd &&
              classicConsole.last_endpoint.bitrate ==
                  device::kDefaultCanClassicBitrate &&
              classicConsole.last_endpoint.data_bitrate == 0,
          QStringLiteral("CLI --can-mode classic endpoint mismatch"));

  // 参数校验与互斥检查，均应返回 UsageError 退出码 2。
  bench::Console unusedConsole;
  const std::vector<QStringList> invalidArgSets = {
      {QStringLiteral("doctor"), QStringLiteral("--port"),
       QStringLiteral("COM1"), QStringLiteral("--can-interface"),
       QStringLiteral("virtual"), QStringLiteral("--can-channel"),
       QStringLiteral("can0")},
      {QStringLiteral("doctor"), QStringLiteral("--can-interface"),
       QStringLiteral("virtual")},
      {QStringLiteral("doctor"), QStringLiteral("--can-channel"),
       QStringLiteral("can0")},
      {QStringLiteral("doctor"), QStringLiteral("--can-interface"),
       QStringLiteral("virtual"), QStringLiteral("--can-channel"),
       QStringLiteral("can0"), QStringLiteral("--can-node"),
       QStringLiteral("0")},
      {QStringLiteral("doctor"), QStringLiteral("--can-interface"),
       QStringLiteral("virtual"), QStringLiteral("--can-channel"),
       QStringLiteral("can0"), QStringLiteral("--can-node"),
       QStringLiteral("128")},
      {QStringLiteral("doctor"), QStringLiteral("--can-node"),
       QStringLiteral("2")},
      {QStringLiteral("doctor"), QStringLiteral("--can-mode"),
       QStringLiteral("classic")},
      {QStringLiteral("doctor"), QStringLiteral("--can-interface"),
       QStringLiteral("virtual"), QStringLiteral("--can-channel"),
       QStringLiteral("can0"), QStringLiteral("--can-mode"),
       QStringLiteral("invalid")},
  };
  for (const auto& args : invalidArgSets) {
    Require(bench::runCli(args, unusedConsole) == 2,
            QStringLiteral(
                "expected UsageError (exit 2) for invalid CAN CLI args: ") +
                args.join(QLatin1Char(' ')));
  }

  // can-channels 无硬件环境也应安全执行完毕。
  Require(bench::runCli({QStringLiteral("can-channels")}, unusedConsole) == 0,
          QStringLiteral("CLI can-channels failed"));
}

void TestSerialSessionAsyncCan() {
  auto board = std::make_shared<LoopbackCanTransport>(1);
  board->emit_async_signals = true;

  SerialSession session;
  session.select(SerialSession::Source::Can);

  QStringList actions;
  bool lastPeriodic = false;
  QString disconnectMessage;
  bool busySeen = false;
  QObject::connect(&session, &SerialSession::reply, &session,
                   [&](const QString& action, const QJsonObject& obj) {
                     if (obj.value(QStringLiteral("ok")).toBool()) {
                       actions.append(action);
                       if (action.startsWith(QStringLiteral("telemetry "))) {
                         lastPeriodic =
                             obj.value(QStringLiteral("can_periodic")).toBool();
                       }
                     }
                   });
  QObject::connect(&session, &SerialSession::busyChanged, &session,
                   [&](bool busy) {
                     if (busy) {
                       busySeen = true;
                     }
                   });
  QObject::connect(
      &session, &SerialSession::disconnected, &session,
      [&](const QString& message) { disconnectMessage = message; });

  Require(session.openCanTransport(
              board, 1,
              {QStringLiteral("virtual"), QStringLiteral("can0"), 1,
               device::kDefaultCanArbitrationBitrate,
               device::kDefaultCanDataBitrate}),
          QStringLiteral("SerialSession::openCanTransport failed"));
  Require(session.connected(),
          QStringLiteral("SerialSession should be connected"));

  session.refresh();
  QElapsedTimer timer;
  timer.start();
  while (session.busy() && timer.elapsed() < 3000) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
  }
  Require(
      !session.busy() && busySeen,
      QStringLiteral("SerialSession refresh did not finish asynchronously"));
  const QStringList expectedActions = {
      QStringLiteral("info"),        QStringLiteral("status"),
      QStringLiteral("current"),     QStringLiteral("position"),
      QStringLiteral("r"),           QStringLiteral("l"),
      QStringLiteral("commutation"), QStringLiteral("encoder"),
      QStringLiteral("cogging"),     QStringLiteral("tone"),
      QStringLiteral("impedance"),   QStringLiteral("encoder_refine")};
  Require(actions == expectedActions,
          QStringLiteral("SerialSession refresh action sequence mismatch"));

  // 验证异步 SerialSession::setCanTelemetry 开关控制。
  session.setCanTelemetry(true);
  timer.restart();
  while (session.busy() && timer.elapsed() < 1000) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
  }
  Require(!session.busy() && board->periodic_telemetry && lastPeriodic,
          QStringLiteral("SerialSession::setCanTelemetry(true) failed"));
  session.setCanTelemetry(false);
  timer.restart();
  while (session.busy() && timer.elapsed() < 1000) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
  }
  Require(!session.busy() && !board->periodic_telemetry && !lastPeriodic,
          QStringLiteral("SerialSession::setCanTelemetry(false) failed"));

  // 注入传输错误应触发 disconnected 并关闭会话。
  board->triggerTransportError(QStringLiteral("simulated bus off"));
  timer.restart();
  while ((session.connected() || disconnectMessage.isEmpty()) &&
         timer.elapsed() < 1000) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
  }
  Require(!session.connected() && !disconnectMessage.isEmpty(),
          QStringLiteral("transport error did not disconnect SerialSession"));
  // 4. fw >= 5 时 refresh() 自动追加 impedance 就绪查询，fw < 5 时不追加。
  {
    auto impBoard = std::make_shared<LoopbackCanTransport>(1);
    impBoard->emit_async_signals = true;
    impBoard->fw_version = 4;
    SerialSession impSession;
    QStringList impActions;
    QObject::connect(&impSession, &SerialSession::reply,
                     [&](const QString& act, const QJsonObject&) {
                       impActions.append(act);
                     });
    impSession.select(SerialSession::Source::Can);
    Require(impSession.openCanTransport(impBoard, 1),
            QStringLiteral("openCanTransport failed for impedance refresh"));
    impSession.refresh();
    timer.restart();
    while (impSession.busy() && timer.elapsed() < 3000) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    Require(
        !impSession.busy() && !impActions.contains(QStringLiteral("impedance")),
        QStringLiteral("fw<5 refresh unexpectedly appended ready impedance"));
  }
}

void TestToneSession() {
  using namespace Qt::StringLiterals;
  SerialSession session;
  const auto wait = [&] {
    QElapsedTimer timer;
    timer.start();
    while (session.busy() && timer.elapsed() < 3000) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    Require(!session.busy(), u"tone session still busy"_s);
  };
  QJsonObject status;
  QJsonObject ready;
  QJsonObject parameters;
  QJsonObject command_reply;
  bool command_ok = false;
  QObject::connect(&session, &SerialSession::reply, &session,
                   [&](const QString& action, const QJsonObject& reply) {
                     if (action == u"status"_s) status = reply;
                     if (action == u"tone"_s) ready = reply;
                   });
  QObject::connect(&session, &SerialSession::toneParametersRead, &session,
                   [&](const QJsonObject& values) { parameters = values; });
  QObject::connect(&session, &SerialSession::toneCommandFinished, &session,
                   [&](bool ok, const QJsonObject& reply, const QString&) {
                     command_ok = ok;
                     command_reply = reply;
                   });
  auto board = std::make_shared<LoopbackCanTransport>(1);
  board->emit_async_signals = true;
  board->fw_version = 6;
  session.select(SerialSession::Source::Can);
  Require(session.openCanTransport(board, 1),
          u"tone loopback failed to open"_s);
  Require(!session.supportsTone() &&
              !session.sendToneCommand(u"tone 0 1000 0.125 777"_s),
          u"tone command accepted before CAN capability detection"_s);
  Require(session.refreshToneStatus(true), u"tone capability query refused"_s);
  wait();
  Require(session.supportsTone() && ready[u"ready"_s] == true &&
              parameters.contains(u"phase_inductance_h"_s),
          u"CAN tone readiness or parameter readback missing"_s);
  Require(!session.sendRawCommand(u"  tone stop"_s) &&
              session.sendToneCommand(u"tone 0 1000 0.125 777"_s),
          u"tone command routing failed"_s);
  wait();
  const auto tone = command_reply[u"tone"_s].toObject();
  Require(command_ok && command_reply[u"ok"_s] == true &&
              tone[u"v"_s].toDouble() == 0.125 && tone[u"ms"_s].toInt() == 777,
          u"CAN tone ACK lost precision or response fields"_s);
  Require(session.refreshToneStatus(), u"CAN tone status request refused"_s);
  wait();
  Require(status[u"state"_s] == u"tone"_s && status[u"tone"_s].toInt() == 1,
          u"CAN tone status does not match actual loopback state"_s);
  Require(session.sendToneCommand(u"tone 0 1000 100 777"_s),
          u"CAN tone rejection test did not reach firmware"_s);
  wait();
  Require(command_ok && command_reply[u"ok"_s] == false &&
              command_reply[u"error"_s] == u"tone_voltage"_s,
          u"CAN tone rejection lost firmware error"_s);
  session.close();
  Require(!session.supportsTone(), u"CAN tone capability survived closing"_s);

  session.select(SerialSession::Source::Calibrated);
  Require(session.sendToneCommand(u"tone play startup 0.125"_s),
          u"simulation tone sequence refused"_s);
  wait();
  Require(command_ok && command_reply[u"ok"_s] == true &&
              session.simulatedReply(u"status"_s)[u"tone"_s].toInt() == 1,
          u"simulation did not expose tone state"_s);
  Require(session.sendToneCommand(u"tone 0 1000 0.125 777"_s) &&
              session.sendEmergencyStop(),
          u"simulation could not interrupt tone via emergency stop"_s);
  wait();
  status = session.simulatedReply(u"status"_s);
  Require(!command_ok && status[u"state"_s] == u"fault"_s &&
              status[u"tone"_s].toInt() == 0 && status[u"pwm"_s].toInt() == 0,
          u"simulation emergency stop did not interrupt tone"_s);
}

void TestCanMuxQueueBoundsAndFiltering() {
  auto board = std::make_shared<LoopbackCanTransport>(1);

  // 1. 纯管理会话（无
  // CanLink）应忽略杂散帧、经典 CAN 2.0
  // 帧及本节点实时帧，不堆积实时或管理缓冲。
  auto mgmtOnlyMux = std::make_shared<device::CanMux>(board, 1, true);
  board->injectFrame(device::CanFrame::makeFd(0x123u, QByteArray(8, '\x01')));
  device::CanFrame extMgmt =
      device::CanFrame::makeFd(0x381u, QByteArray(8, '\x02'));
  extMgmt.extended = true;
  board->injectFrame(extMgmt);
  // 注入经典 CAN 2.0（fd=false）管理帧与实时帧，必须被严格丢弃。
  board->injectFrame(device::CanFrame{0x381u, QByteArray(8, '\x08')});
  board->injectFrame(device::CanFrame{0x281u, QByteArray(8, '\x09')});
  board->injectFrame(device::CanFrame::makeFd(0x282u, QByteArray(8, '\x03')));
  board->injectFrame(device::CanFrame::makeFd(0x382u, QByteArray(8, '\x04')));
  board->injectRealtimeStatus(3.5f);
  const auto infoReply =
      device::exchangeCanIsoTp(*mgmtOnlyMux, 1, QStringLiteral("info"), 500);
  Require(infoReply.value(QStringLiteral("ok")).toBool(),
          QStringLiteral("mgmtOnlyMux info failed"));
  Require(mgmtOnlyMux->bufferedRealtimeFrames() == 0,
          QStringLiteral("management-only mux buffered realtime frames"));
  Require(
      mgmtOnlyMux->bufferedMgmtFrames() == 0,
      QStringLiteral("management-only mux retained stray management frames"));

  // 2. 存在实时消费者时，实时队列设 256 上限并丢弃最旧帧；析构 CanLink
  // 后立即清空。
  {
    bench::CanLink borrowed(mgmtOnlyMux, 1);
    for (int i = 0; i < 300; ++i) {
      board->injectRealtimeStatus(static_cast<float>(i));
    }
    const auto infoWithLink =
        device::exchangeCanIsoTp(*mgmtOnlyMux, 1, QStringLiteral("info"), 500);
    Require(infoWithLink.value(QStringLiteral("ok")).toBool(),
            QStringLiteral("borrowed CanLink info failed"));
    Require(mgmtOnlyMux->bufferedRealtimeFrames() == 256,
            QStringLiteral("realtime queue did not cap at 256 frames"));
    device::CanFrame oldestFrame;
    Require(mgmtOnlyMux->readRealtimeFrame(oldestFrame, 0) &&
                oldestFrame.payload.size() == 8,
            QStringLiteral("failed to read buffered realtime frame"));
    const auto bits =
        qFromLittleEndian<quint32>(oldestFrame.payload.constData() + 4);
    float oldestIq = 0.0f;
    std::memcpy(&oldestIq, &bits, sizeof(oldestIq));
    Require(std::abs(oldestIq - 44.0f) < 1e-4f,
            QStringLiteral("realtime queue did not drop oldest frames first"));
  }
  Require(mgmtOnlyMux->bufferedRealtimeFrames() == 0,
          QStringLiteral("releasing CanLink did not clear realtime queue"));

  // 3. 独立 CanLink（bufferMgmt=false）不缓存管理帧。
  auto rtOnlyMux = std::make_shared<device::CanMux>(board, 1, false);
  bench::CanLink standalone(rtOnlyMux, 1);
  board->injectFrame(device::CanFrame::makeFd(0x381u, QByteArray(8, '\x05')));
  board->injectFrame(device::CanFrame::makeFd(0x382u, QByteArray(8, '\x06')));
  board->injectFrame(device::CanFrame::makeFd(0x555u, QByteArray(8, '\x07')));
  const auto rtReply = standalone.exchange(CAN_STATUS, 0.0f, 0.2);
  Require(rtReply.value(QStringLiteral("opcode")).toInt() == CAN_STATUS,
          QStringLiteral("standalone CanLink exchange failed"));
  Require(rtOnlyMux->bufferedMgmtFrames() == 0,
          QStringLiteral("standalone CanLink buffered management frames"));
}

}  // namespace

void TestClassicCan2Integration() {
  auto board = std::make_shared<LoopbackCanTransport>(1, false);
  bench::Console console;
  console.openCanTransport(board, 1,
                           {QStringLiteral("virtual"), QStringLiteral("can0"),
                            1, device::kDefaultCanClassicBitrate, 0, false});

  // 经典 CAN 2.0 8B ISO-TP 长应答（> 1000B）与实时控制往返。
  const auto status = console.exchange(QStringLiteral("status"), 1500);
  Require(status.value(QStringLiteral("ok")).toBool() &&
              status.value(QStringLiteral("pad")).toString().size() == 950,
          QStringLiteral("classic CAN 2.0 long ISO-TP status reply failed"));

  auto link = console.borrowCanLink(1);
  Require(link != nullptr,
          QStringLiteral("classic borrowCanLink returned null"));
  const auto rt = link->exchange(CAN_IQ, 0.75f, 0.3);
  Require(rt.value(QStringLiteral("accepted")).toBool() &&
              std::abs(rt.value(QStringLiteral("iq")).toDouble() - 0.75) < 1e-4,
          QStringLiteral("classic CAN 2.0 CanLink exchange failed"));
  Require(console.emergencyStop() && board->estop_seen,
          QStringLiteral("classic Console::emergencyStop failed"));

  // 经典模式 CanMux 必须严格丢弃混入的 CAN FD 帧。
  auto classicMux = std::make_shared<device::CanMux>(board, 1, true);
  board->injectFrame(device::CanFrame::makeFd(0x381u, QByteArray(12, '\x01')));
  board->injectFrame(device::CanFrame::makeFd(0x281u, QByteArray(8, '\x02')));
  const auto info =
      device::exchangeCanIsoTp(*classicMux, 1, QStringLiteral("info"), 500);
  Require(info.value(QStringLiteral("ok")).toBool() &&
              classicMux->bufferedMgmtFrames() == 0 &&
              classicMux->bufferedRealtimeFrames() == 0,
          QStringLiteral("classic CanMux accepted unexpected CAN FD frames"));
}

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  try {
    TestConsoleAndCanMux();
    TestCliOverCan();
    TestSerialSessionAsyncCan();
    TestToneSession();
    TestCanMuxQueueBoundsAndFiltering();
    TestClassicCan2Integration();
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
