/** @file gui_proxy_test.cpp
 *  @brief 验证 GUI 本机 IPC 代理、CLI --via-gui
 * 复用、并发互斥、急停优先与超时处理。
 */

#include "device/gui_proxy.hpp"

#include <QByteArray>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QQueue>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QtEndian>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <exception>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "cli/cli.hpp"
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

template <typename Fn>
int RunWhilePumpingEvents(Fn&& fn, int timeoutMs = 8000) {
  int result = -1;
  std::exception_ptr error;
  QThread* worker = QThread::create([&] {
    try {
      result = fn();
    } catch (...) {
      error = std::current_exception();
    }
  });
  QElapsedTimer timer;
  timer.start();
  worker->start();
  while (!worker->isFinished() && timer.elapsed() < timeoutMs) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
  }
  const bool done = worker->wait(100);
  worker->deleteLater();
  Require(done,
          QStringLiteral("worker thread timed out waiting for GUI proxy"));
  if (error) {
    std::rethrow_exception(error);
  }
  return result;
}

// 内存 CAN 环回板卡：模拟固件 ISO-TP 管理通道、ConfigTransfer 与急停实时帧。
class LoopbackCanBoard final : public device::CanTransport {
 public:
  explicit LoopbackCanBoard(int boardNode = 1)
      : rt_rx_id_(static_cast<std::uint32_t>(0x200 + boardNode)),
        mgmt_rx_id_(static_cast<std::uint32_t>(0x300 + boardNode)),
        mgmt_tx_id_(static_cast<std::uint32_t>(0x380 + boardNode)) {
    const IsoTpConfig cfg{rx_buf_.data(), rx_buf_.size(), 2, 0, 250, 250};
    IsoTp_Init(&tp_, &cfg);
  }

  phasechord::AxisConfig config;
  phasechord::ConfigTransfer transfer;
  bool drop_mgmt_replies = false;
  bool estop_seen = false;
  bool reject_estop = false;
  std::atomic_bool* management_started = nullptr;

  bool isOpen() const override { return open_; }
  void close() override { open_ = false; }

  bool writeFrame(const device::CanFrame& frame) override {
    if (!open_ || !frame.isStandardFdData() || !frame.brs) {
      return false;
    }
    if (frame.id == rt_rx_id_ && frame.payload.size() == 8) {
      const auto opcode = static_cast<std::uint8_t>(frame.payload.at(0));
      if (opcode == CAN_ESTOP) {
        if (reject_estop) return false;
        estop_seen = true;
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
    }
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

  QString errorString() const override { return QStringLiteral("closed"); }

 private:
  void pushRxFrame(const device::CanFrame& frame) {
    rx_queue_.enqueue(frame);
    if (!async_notify_pending_) {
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

  void pumpBoardTx() {
    std::uint8_t out[ISOTP_MAX_FRAME_SIZE]{};
    std::uint8_t outLen = 0;
    while (IsoTp_NextTxFrame(&tp_, now_ms_, out, &outLen)) {
      pushRxFrame(device::CanFrame::makeFd(
          mgmt_tx_id_, QByteArray(reinterpret_cast<const char*>(out), outLen)));
      now_ms_ += 1;
    }
  }

  void handleCommand(const std::string& line) {
    const QString qline = QString::fromStdString(line).trimmed();
    QByteArray replyBytes;
    if (qline == QStringLiteral("info")) {
      const QJsonObject obj{
          {QStringLiteral("ok"), true},
          {QStringLiteral("fw"), 6},
          {QStringLiteral("device_id"), 0x10000468},
          {QStringLiteral("board_uid"),
           QStringLiteral("00112233445566778899aabb")},
          {QStringLiteral("git"), QStringLiteral("gui-proxy-test")},
          {QStringLiteral("profile"), QStringLiteral("sim")},
      };
      replyBytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    } else if (qline == QStringLiteral("status")) {
      const QJsonObject obj{
          {QStringLiteral("ok"), true},
          {QStringLiteral("state"), QStringLiteral("idle")},
          {QStringLiteral("cycle"), 100},
          {QStringLiteral("fault"), 0},
          {QStringLiteral("board_fault"), 0},
          {QStringLiteral("pwm"), 0},
          {QStringLiteral("armed"), 0},
          {QStringLiteral("zero_active"), 0},
          {QStringLiteral("fresh"), 1},
          {QStringLiteral("raw_valid"), 7},
          {QStringLiteral("current_valid"), 7},
          {QStringLiteral("encoder_valid"), true},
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
    } else if (qline == QStringLiteral("ping") ||
               qline == QStringLiteral("estop")) {
      replyBytes = QByteArrayLiteral("{\"ok\":true}");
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

  std::uint32_t rt_rx_id_ = 0;
  std::uint32_t mgmt_rx_id_ = 0;
  std::uint32_t mgmt_tx_id_ = 0;
  std::array<std::uint8_t, 4096> rx_buf_{};
  IsoTp tp_{};
  std::string tx_storage_;
  QQueue<device::CanFrame> rx_queue_;
  bool open_ = true;
  bool async_notify_pending_ = false;
  std::uint32_t now_ms_ = 100;
};

void TestCliArgumentValidation(const QString& missingSocket) {
  qputenv("PHASECHORD_GUI_SOCKET", missingSocket.toUtf8());
  bench::Console unused;
  const std::vector<QStringList> invalidArgs{
      {QStringLiteral("command"), QStringLiteral("--via-gui"),
       QStringLiteral("--port"), QStringLiteral("COM1"),
       QStringLiteral("info")},
      {QStringLiteral("doctor"), QStringLiteral("--via-gui"),
       QStringLiteral("--can-interface"), QStringLiteral("virtual"),
       QStringLiteral("--can-channel"), QStringLiteral("can0")},
      {QStringLiteral("run"), QStringLiteral("P0"),
       QStringLiteral("--via-gui")},
      {QStringLiteral("trial"), QStringLiteral("cal"), QStringLiteral("r"),
       QStringLiteral("--via-gui")},
      {QStringLiteral("task"), QStringLiteral("plan"),
       QStringLiteral("link.identify"), QStringLiteral("--via-gui")},
  };
  for (const auto& args : invalidArgs) {
    Require(bench::runCli(args, unused) == 2,
            QStringLiteral("expected UsageError (2) for ") +
                args.join(QLatin1Char(' ')));
  }

  // 无 GUI 监听时应明确以运行时错误（1）失败。
  Require(bench::runCli({QStringLiteral("command"), QStringLiteral("--via-gui"),
                         QStringLiteral("info")},
                        unused) == 1,
          QStringLiteral("expected failure when no GUI proxy is listening"));
}

void TestSerialSessionEndToEnd(const QString& socketName) {
  qputenv("PHASECHORD_GUI_SOCKET", socketName.toUtf8());

  auto board = std::make_shared<LoopbackCanBoard>(1);
  SerialSession session;
  session.select(SerialSession::Source::Can);
  Require(session.openCanTransport(
              board, 1,
              {QStringLiteral("virtual"), QStringLiteral("can0"), 1,
               device::kDefaultCanArbitrationBitrate,
               device::kDefaultCanDataBitrate}),
          QStringLiteral("openCanTransport failed"));

  std::function<void(bool, const QJsonObject&, const QString&)> pendingDone;
  QObject::connect(
      &session, &SerialSession::rawCommandFinished, &session,
      [&](bool ok, const QJsonObject& reply, const QString& error) {
        if (pendingDone) {
          auto fn = std::exchange(pendingDone, {});
          fn(ok, reply, error);
        }
      });

  device::GuiProxyBackend backend;
  backend.status = [&] {
    device::GuiProxyStatus st;
    st.connected = session.connected();
    st.is_can = session.source() == SerialSession::Source::Can;
    st.transport = st.is_can ? QStringLiteral("can") : QStringLiteral("serial");
    st.target = session.targetDisplayName();
    st.can_node = session.canNode();
    st.busy = session.busy();
    if (!st.connected) {
      st.busy_reason = QStringLiteral("GUI 当前未连接实板。");
    } else if (st.busy) {
      st.busy_reason = QStringLiteral("GUI 当前正忙。");
    }
    return st;
  };
  backend.exchange = [&](const QString& command, int timeoutMs,
                         device::GuiProxyReplyCallback done) {
    pendingDone = std::move(done);
    if (!session.sendRawCommand(command, timeoutMs)) {
      auto fn = std::exchange(pendingDone, {});
      if (fn) {
        fn(false, {}, QStringLiteral("sendRawCommand rejected"));
      }
    }
  };
  backend.emergencyStop = [&](QString* error) {
    const bool ok = session.sendEmergencyStop();
    if (!ok && error) {
      *error = QStringLiteral("emergencyStop failed");
    }
    return ok;
  };

  device::GuiProxyServer server(std::move(backend));
  Require(server.start(socketName),
          QStringLiteral("GuiProxyServer start failed"));

  // 已存在活跃监听时，第二个实例不得覆盖或破坏第一个服务。
  device::GuiProxyServer duplicate({});
  Require(!duplicate.start(socketName),
          QStringLiteral("second GuiProxyServer should fail on active socket"));

  auto runViaCli = [&](const QStringList& args) {
    return RunWhilePumpingEvents([&] {
      bench::Console cli;
      return bench::runCli(args, cli);
    });
  };

  Require(runViaCli({QStringLiteral("command"), QStringLiteral("--via-gui"),
                     QStringLiteral("get pwm_hz")}) == 0,
          QStringLiteral("command get pwm_hz --via-gui failed"));
  Require(runViaCli({QStringLiteral("command"), QStringLiteral("--via-gui"),
                     QStringLiteral("set current_limit_a 1.5")}) == 0,
          QStringLiteral("command set current_limit_a --via-gui failed"));
  Require(std::abs(board->config.current_limit_a - 1.5f) < 1e-4f,
          QStringLiteral("set command did not mutate board RAM"));
  Require(session.connected(),
          QStringLiteral("GUI session dropped after proxied set/get"));

  // 固件返回 ok=false 时 CLI 退出码 1，但不能弄断 GUI 连接。
  Require(runViaCli({QStringLiteral("command"), QStringLiteral("--via-gui"),
                     QStringLiteral("get nonexistent_key")}) == 1,
          QStringLiteral("expected exit 1 on firmware rejection"));
  Require(session.connected(),
          QStringLiteral("firmware ok=false disconnected GUI session"));

  Require(runViaCli({QStringLiteral("doctor"), QStringLiteral("--via-gui"),
                     QStringLiteral("--json")}) == 0,
          QStringLiteral("doctor --via-gui --json failed"));
  Require(session.connected(),
          QStringLiteral("GUI session dropped after doctor"));

  // CAN 下修改 can_node_id / can_fd 和 stream on 必须被显式拒绝。
  Require(runViaCli({QStringLiteral("command"), QStringLiteral("--via-gui"),
                     QStringLiteral("set can_node_id 2")}) == 1,
          QStringLiteral("set can_node_id should be rejected over CAN proxy"));
  Require(board->config.can_node_id == 1,
          QStringLiteral("rejected set can_node_id unexpectedly modified RAM"));
  Require(runViaCli({QStringLiteral("command"), QStringLiteral("--via-gui"),
                     QStringLiteral("set can_fd 0")}) == 1,
          QStringLiteral("set can_fd should be rejected over CAN proxy"));
  Require(board->config.can_fd == 1,
          QStringLiteral("rejected set can_fd unexpectedly modified RAM"));
  Require(runViaCli({QStringLiteral("command"), QStringLiteral("--via-gui"),
                     QStringLiteral("stream on 200")}) == 1,
          QStringLiteral("stream on should be rejected over GUI proxy"));

  // config backup + restore --apply 全程不断开 GUI 会话。
  QTemporaryDir tempDir;
  Require(tempDir.isValid(), QStringLiteral("temp dir creation failed"));
  const QString backupFile = tempDir.filePath(QStringLiteral("snap.json"));
  Require(runViaCli({QStringLiteral("config"), QStringLiteral("backup"),
                     backupFile, QStringLiteral("--via-gui")}) == 0,
          QStringLiteral("config backup --via-gui failed"));
  Require(QFile::exists(backupFile), QStringLiteral("backup file missing"));
  Require(runViaCli({QStringLiteral("command"), QStringLiteral("--via-gui"),
                     QStringLiteral("set current_limit_a 2.5")}) == 0,
          QStringLiteral("set current_limit_a 2.5 failed"));
  Require(runViaCli({QStringLiteral("config"), QStringLiteral("restore"),
                     backupFile, QStringLiteral("--via-gui"),
                     QStringLiteral("--apply")}) == 0,
          QStringLiteral("config restore --via-gui --apply failed"));
  Require(std::abs(board->config.current_limit_a - 1.5f) < 1e-4f,
          QStringLiteral("config restore did not restore current_limit_a"));
  Require(session.connected(),
          QStringLiteral("GUI session dropped after config backup/restore"));

  // 空闲 CAN 态 Console::emergencyStop 应经 GUI 发出 0x200+node 急停帧。
  const int estopOk = RunWhilePumpingEvents([&] {
    bench::Console cli;
    cli.openGuiProxy(socketName);
    return cli.emergencyStop() ? 0 : 1;
  });
  Require(estopOk == 0 && board->estop_seen,
          QStringLiteral("emergencyStop via GUI did not emit CAN_ESTOP frame"));

  // 丢弃应答时，exchange 应在超时后 cleanly 失败而不卡死。
  board->drop_mgmt_replies = true;
  const int timeoutResult = RunWhilePumpingEvents([&] {
    try {
      device::GuiProxyClient client;
      client.connectToGui(socketName);
      client.exchange(QStringLiteral("info"), 150);
      return 0;
    } catch (const std::exception&) {
      return 1;
    }
  });
  Require(timeoutResult == 1,
          QStringLiteral("dropped reply did not trigger timeout error"));
}

void TestBusyAndDisconnectedSemantics(const QString& socketName) {
  qputenv("PHASECHORD_GUI_SOCKET", socketName.toUtf8());

  bool connected = false;
  bool busy = false;
  int estopCalls = 0;

  device::GuiProxyBackend backend;
  backend.status = [&] {
    device::GuiProxyStatus st;
    st.connected = connected;
    st.transport =
        connected ? QStringLiteral("serial") : QStringLiteral("none");
    st.target = connected ? QStringLiteral("COM9") : QString();
    st.busy = busy;
    if (!connected) {
      st.busy_reason = QStringLiteral("GUI 未连接或处于模拟模式。");
    } else if (busy) {
      st.busy_reason = QStringLiteral("GUI 正在执行电机试转。");
    }
    return st;
  };
  backend.exchange = [&](const QString& command, int,
                         device::GuiProxyReplyCallback done) {
    done(true,
         QJsonObject{{QStringLiteral("ok"), true},
                     {QStringLiteral("cmd"), command}},
         {});
  };
  backend.emergencyStop = [&](QString*) {
    ++estopCalls;
    return true;
  };

  device::GuiProxyServer server(std::move(backend));
  Require(server.start(socketName),
          QStringLiteral("busy-semantics server failed to start"));

  // 未连接/模拟态拒绝连接。
  const int disconnectedRejected = RunWhilePumpingEvents([&] {
    try {
      device::GuiProxyClient client;
      client.connectToGui(socketName);
      return 0;
    } catch (const std::exception&) {
      return 1;
    }
  });
  Require(disconnectedRejected == 1,
          QStringLiteral("disconnected/simulated GUI should be rejected"));

  // 忙碌态普通 command 拒绝，但 estop 与 emergencyStop 必须立即放行。
  connected = true;
  busy = true;
  const int busyNormalExit = RunWhilePumpingEvents([&] {
    bench::Console cli;
    return bench::runCli({QStringLiteral("command"),
                          QStringLiteral("--via-gui"), QStringLiteral("info")},
                         cli);
  });
  Require(busyNormalExit == 1,
          QStringLiteral("normal command should be rejected when GUI is busy"));

  const int busyEstopExit = RunWhilePumpingEvents([&] {
    bench::Console cli;
    return bench::runCli({QStringLiteral("command"),
                          QStringLiteral("--via-gui"), QStringLiteral("estop")},
                         cli);
  });
  Require(busyEstopExit == 0 && estopCalls == 1,
          QStringLiteral("command estop --via-gui must bypass busy lock"));

  const int directEstop = RunWhilePumpingEvents([&] {
    bench::Console cli;
    cli.openGuiProxy(socketName);
    return cli.emergencyStop() ? 0 : 1;
  });
  Require(directEstop == 0 && estopCalls == 2,
          QStringLiteral("Console::emergencyStop must bypass busy lock"));
}

void TestInterruptedRequestStream(const QString& socketName, bool timeout,
                                  bool emergency) {
  std::atomic_bool started{false};
  int estopCalls = 0;
  device::GuiProxyBackend backend;
  backend.status = [] {
    device::GuiProxyStatus status;
    status.connected = true;
    status.transport = QStringLiteral("serial");
    return status;
  };
  backend.exchange = [&](const QString& command, int,
                         device::GuiProxyReplyCallback done) {
    if (command == QStringLiteral("slow")) {
      started.store(true);
      QTimer::singleShot(timeout ? 2400 : 100, QCoreApplication::instance(),
                         [done = std::move(done), command] {
                           done(true, {{QStringLiteral("cmd"), command}}, {});
                         });
    } else {
      done(true, {{QStringLiteral("cmd"), command}}, {});
    }
  };
  backend.emergencyStop = [&](QString*) {
    ++estopCalls;
    return true;
  };
  device::GuiProxyServer server(std::move(backend));
  Require(server.start(socketName), QStringLiteral("stream server start"));
  RunWhilePumpingEvents([&] {
    device::GuiProxyClient client;
    client.connectToGui(socketName);
    bool interrupted = false;
    try {
      client.exchange(QStringLiteral("slow"), 100, [&] {
        if (!timeout && started.load()) {
          throw std::runtime_error("interrupted after dispatch");
        }
      });
    } catch (const std::runtime_error&) {
      interrupted = true;
    }
    Require(interrupted, QStringLiteral("slow request must be interrupted"));
    if (emergency) {
      Require(client.emergencyStop(),
              QStringLiteral("interrupted stream lost emergency-stop reply"));
    } else {
      const auto reply = client.exchange(QStringLiteral("cfg abort"));
      Require(
          reply[QStringLiteral("cmd")] == QStringLiteral("cfg abort"),
          QStringLiteral("cfg abort consumed the interrupted request reply"));
    }
    return 0;
  });
  Require(estopCalls == (emergency ? 1 : 0),
          QStringLiteral("emergency stop must reach the backend exactly once"));
}

void TestWorkerCanEmergencyStop(bool reject) {
  const auto request = std::make_shared<bench::EmergencyStopRequest>();
  std::atomic_bool started{false};
  bool estopSeen = false;
  bool interrupted = false;
  auto* worker = QThread::create([&] {
    auto board = std::make_shared<LoopbackCanBoard>();
    board->drop_mgmt_replies = true;
    board->reject_estop = reject;
    board->management_started = &started;
    bench::Console console(request);
    console.openCanTransport(board, 1);
    try {
      console.exchange(QStringLiteral("status"), 5000);
    } catch (const std::runtime_error& error) {
      interrupted =
          QString::fromUtf8(error.what()).contains(QStringLiteral("急停"));
    }
    estopSeen = board->estop_seen;
  });
  worker->start();
  QElapsedTimer timer;
  timer.start();
  while (!started.load() && timer.elapsed() < 2000) {
    QCoreApplication::processEvents();
  }
  Require(started.load(), QStringLiteral("worker CAN exchange must start"));
  const bool sent = request->request();
  Require(worker->wait(1000),
          QStringLiteral("worker CAN request must be interrupted"));
  delete worker;
  Require(sent == !reject && estopSeen == !reject && interrupted,
          QStringLiteral(
              "worker CAN emergency-stop result must match actual write"));
}

void TestProxyLockAndStatusIdentity(const QString& serverName) {
  device::GuiProxyBackend backend;
  backend.status = [] {
    device::GuiProxyStatus st;
    st.connected = true;
    st.transport = QStringLiteral("serial");
    st.target = QStringLiteral("fake-port");
    st.board_uid = QStringLiteral("UID-TEST-1234");
    return st;
  };
  device::GuiProxyServer first(backend);
  Require(first.start(serverName), QStringLiteral("first server must start"));
  device::GuiProxyServer second(backend);
  Require(!second.start(serverName),
          QStringLiteral("second server on same name must fail"));
  // 通过后台线程发请求，让主线程 GuiProxyServer 正常泵事件循环应答。
  const int rc = RunWhilePumpingEvents([&] {
    device::GuiProxyClient client;
    client.connectToGui(serverName);
    QLocalSocket raw;
    raw.connectToServer(serverName, QIODevice::ReadWrite);
    Require(raw.waitForConnected(1000), QStringLiteral("raw status connect"));
    raw.write("{\"v\":1,\"op\":\"status\"}\n");
    raw.flush();
    Require(raw.waitForReadyRead(1000), QStringLiteral("raw status reply"));
    const auto doc = QJsonDocument::fromJson(raw.readLine().trimmed());
    const auto obj = doc.object();
    Require(obj.value(QStringLiteral("ok")).toBool(),
            QStringLiteral("status reply ok"));
    Require(obj.value(QStringLiteral("board_uid")).toString() ==
                QStringLiteral("UID-TEST-1234"),
            QStringLiteral("status reply carries board_uid"));
    Require(obj.value(QStringLiteral("pid")).toInteger() ==
                QCoreApplication::applicationPid(),
            QStringLiteral("status reply carries pid"));
    return 0;
  });
  Require(rc == 0, QStringLiteral("proxy status identity check failed"));
  first.stop();
  // 释放锁后新实例可重新监听同名端点。
  Require(second.start(serverName),
          QStringLiteral("server can start after previous stops"));
  second.stop();
}

void TestSerialSessionRawCommandInterruptedByEstop() {
  auto board = std::make_shared<LoopbackCanBoard>(1);
  SerialSession session;
  session.select(SerialSession::Source::Can);
  Require(session.openCanTransport(board, 1),
          QStringLiteral("open loopback CAN session"));
  bool finished = false;
  bool gotOk = true;
  QString gotError;
  QObject::connect(&session, &SerialSession::rawCommandFinished, &session,
                   [&](bool ok, const QJsonObject&, const QString& err) {
                     finished = true;
                     gotOk = ok;
                     gotError = err;
                   });
  Require(session.sendRawCommand(QStringLiteral("status"), 1000),
          QStringLiteral("sendRawCommand accepted"));
  Require(session.sendEmergencyStop(),
          QStringLiteral("sendEmergencyStop succeeds on loopback CAN"));
  QElapsedTimer timer;
  timer.start();
  while (!finished && timer.elapsed() < 1500) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
  }
  Require(finished && !gotOk && gotError.contains(QStringLiteral("急停")),
          QStringLiteral(
              "in-flight Raw command must fail as interrupted after estop"));
}

void TestRequestIdEchoAndMismatch(const QString& serverName) {
  // 1) 真实服务端回显请求 id，且无 id 请求保持兼容不强制附加 id。
  device::GuiProxyBackend backend;
  backend.status = [] {
    device::GuiProxyStatus st;
    st.connected = true;
    st.transport = QStringLiteral("serial");
    st.target = QStringLiteral("fake-port");
    return st;
  };
  device::GuiProxyServer server(backend);
  Require(server.start(serverName), QStringLiteral("id server start failed"));
  RunWhilePumpingEvents([&] {
    QLocalSocket raw;
    raw.connectToServer(serverName, QIODevice::ReadWrite);
    Require(raw.waitForConnected(1000), QStringLiteral("raw id connect"));
    raw.write("{\"v\":1,\"op\":\"status\",\"id\":42}\n");
    raw.flush();
    Require(raw.waitForReadyRead(1000), QStringLiteral("raw id reply"));
    const auto withId =
        QJsonDocument::fromJson(raw.readLine().trimmed()).object();
    Require(withId.value(QStringLiteral("ok")).toBool() &&
                withId.value(QStringLiteral("id")).toInteger() == 42,
            QStringLiteral("server must echo request id"));

    raw.write("{\"v\":1,\"op\":\"status\"}\n");
    raw.flush();
    Require(raw.waitForReadyRead(1000), QStringLiteral("raw no-id reply"));
    const auto noId =
        QJsonDocument::fromJson(raw.readLine().trimmed()).object();
    Require(noId.value(QStringLiteral("ok")).toBool() &&
                noId.value(QStringLiteral("id")).isUndefined(),
            QStringLiteral("legacy request without id must stay compatible"));
    return 0;
  });
  server.stop();

  // 2) 客户端收到与发送 id 失配的应答时必须抛错并关闭连接。
  const QString badName = serverName + QStringLiteral("-mismatch");
  QLocalServer fakeServer;
  QLocalServer::removeServer(badName);
  Require(fakeServer.listen(badName), QStringLiteral("fake server listen"));
  QObject::connect(&fakeServer, &QLocalServer::newConnection, &fakeServer, [&] {
    QLocalSocket* client = fakeServer.nextPendingConnection();
    QObject::connect(client, &QLocalSocket::readyRead, client, [client] {
      while (client->canReadLine()) {
        client->readLine();
        client->write("{\"ok\":true,\"connected\":true,\"id\":999}\n");
        client->flush();
      }
    });
  });
  RunWhilePumpingEvents([&] {
    device::GuiProxyClient client;
    bool rejected = false;
    try {
      client.connectToGui(badName);
    } catch (const std::runtime_error& error) {
      rejected = QString::fromUtf8(error.what())
                     .contains(QStringLiteral("id mismatch"));
    }
    Require(rejected, QStringLiteral("client must reject mismatched reply id"));
    return 0;
  });
}

}  // namespace

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  const QString pid = QString::number(QCoreApplication::applicationPid());
  try {
    TestWorkerCanEmergencyStop(false);
    TestWorkerCanEmergencyStop(true);
    TestProxyLockAndStatusIdentity(QStringLiteral("phasechord-lock-") + pid);
    TestRequestIdEchoAndMismatch(QStringLiteral("phasechord-id-") + pid);
    TestSerialSessionRawCommandInterruptedByEstop();
    TestInterruptedRequestStream(QStringLiteral("phasechord-interrupt-") + pid,
                                 false, false);
    TestInterruptedRequestStream(QStringLiteral("phasechord-timeout-") + pid,
                                 true, false);
    TestInterruptedRequestStream(QStringLiteral("phasechord-estop-") + pid,
                                 false, true);
    if (app.arguments().contains(QStringLiteral("--request-stream"))) return 0;
    TestCliArgumentValidation(QStringLiteral("phasechord-missing-") + pid);
    TestSerialSessionEndToEnd(QStringLiteral("phasechord-e2e-") + pid);
    TestBusyAndDisconnectedSemantics(QStringLiteral("phasechord-busy-") + pid);
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
