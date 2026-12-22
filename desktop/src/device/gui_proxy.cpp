/** @file gui_proxy.cpp
 *  @brief 实现本机 IPC 代理服务端调度与 CLI 同步透传客户端。
 */

#include "device/gui_proxy.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QStringList>
#include <QTimer>
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace device {
namespace {

constexpr qsizetype kMaxIpcLineBytes = 16384;
constexpr int kMinExchangeTimeoutMs = 100;
constexpr int kMaxExchangeTimeoutMs = 10000;

QString ResolveName(const QString& serverName) {
  const QString trimmed = serverName.trimmed();
  return trimmed.isEmpty() ? defaultGuiProxyName() : trimmed;
}

bool IsValidAsciiCommand(const QString& command) {
  if (command.isEmpty() || command.trimmed().isEmpty() ||
      command.size() > 127) {
    return false;
  }
  return std::all_of(command.cbegin(), command.cend(), [](QChar ch) {
    return ch.unicode() >= 0x20 && ch.unicode() <= 0x7E;
  });
}

QStringList CommandWords(const QString& command) {
  return command.simplified().split(QChar(' '), Qt::SkipEmptyParts);
}

bool IsEmergencyStopCommand(const QString& command) {
  const auto words = CommandWords(command);
  return words.size() == 1 && words.first().compare(QStringLiteral("estop"),
                                                    Qt::CaseInsensitive) == 0;
}

bool IsLiveStreamCommand(const QString& command) {
  const auto words = CommandWords(command);
  if (words.size() < 2) {
    return false;
  }
  return words.first().toLower() == QStringLiteral("stream") &&
         words[1].toLower() == QStringLiteral("on");
}

bool IsCanTransportChangeCommand(const QString& command) {
  const auto words = CommandWords(command);
  if (words.size() < 2 ||
      words.first().compare(QStringLiteral("set"), Qt::CaseInsensitive) != 0) {
    return false;
  }
  return words[1].compare(QStringLiteral("can_node_id"), Qt::CaseInsensitive) ==
             0 ||
         words[1].compare(QStringLiteral("can_fd"), Qt::CaseInsensitive) == 0;
}

QString FormatErrorReply(const GuiProxyStatus& status,
                         const QString& fallback) {
  return status.busy_reason.isEmpty() ? fallback : status.busy_reason;
}

QJsonObject AttachId(QJsonObject reply, const QJsonValue& id) {
  if (!id.isUndefined() && !id.isNull()) {
    reply.insert(QStringLiteral("id"), id);
  }
  return reply;
}

}  // namespace

QString defaultGuiProxyName() {
  const QString configured =
      qEnvironmentVariable("PHASECHORD_GUI_SOCKET").trimmed();
  return configured.isEmpty() ? QStringLiteral("phasechord-workbench-v1")
                              : configured;
}

GuiProxyServer::GuiProxyServer(GuiProxyBackend backend, QObject* parent)
    : QObject(parent), backend_(std::move(backend)) {
  connect(&server_, &QLocalServer::newConnection, this,
          &GuiProxyServer::onNewConnection);
}

GuiProxyServer::~GuiProxyServer() { stop(); }

bool GuiProxyServer::start(const QString& serverName) {
  stop();
  const QString name = ResolveName(serverName);

  // 通过 OS 级文件锁独占端点名，消除探活超时误删活跃实例 socket 的 TOCTOU
  // 竞争。
  const QString digest = QString::fromLatin1(
      QCryptographicHash::hash(name.toUtf8(), QCryptographicHash::Sha256)
          .toHex());
  const QString lockPath = QDir::temp().filePath(
      QStringLiteral("phasechord-gui-proxy-%1.lock").arg(digest));
  auto lock = std::make_unique<QLockFile>(lockPath);
  lock->setStaleLockTime(0);
  if (!lock->tryLock(0)) {
    return false;
  }

  QLocalServer::removeServer(name);
  server_.setSocketOptions(QLocalServer::UserAccessOption);
  if (!server_.listen(name)) {
    lock->unlock();
    return false;
  }
  lock_file_ = std::move(lock);
  server_name_ = name;
  return true;
}

void GuiProxyServer::stop() {
  ++request_seq_;
  in_flight_ = false;
  server_name_.clear();
  if (server_.isListening()) {
    server_.close();
  }
  if (lock_file_) {
    lock_file_->unlock();
    lock_file_.reset();
  }
  while (!queue_.isEmpty()) {
    const auto item = queue_.dequeue();
    if (item.socket) {
      sendJson(item.socket, AttachId({{QStringLiteral("ok"), false},
                                      {QStringLiteral("error"),
                                       QStringLiteral("GUI 代理服务已停止。")}},
                                     item.request_id));
    }
  }
  const auto clients = rx_buffers_.keys();
  rx_buffers_.clear();
  for (QLocalSocket* client : clients) {
    if (!client) {
      continue;
    }
    disconnect(client, nullptr, this, nullptr);
    client->abort();
    client->deleteLater();
  }
}

void GuiProxyServer::onNewConnection() {
  while (QLocalSocket* client = server_.nextPendingConnection()) {
    rx_buffers_.insert(client, {});
    connect(client, &QLocalSocket::readyRead, this,
            [this, client] { onClientReadyRead(client); });
    connect(client, &QLocalSocket::disconnected, this,
            [this, client] { onClientDisconnected(client); });
  }
}

void GuiProxyServer::onClientReadyRead(QLocalSocket* client) {
  if (!client || !rx_buffers_.contains(client)) {
    return;
  }
  auto& buffer = rx_buffers_[client];
  buffer.append(client->readAll());
  QPointer<QLocalSocket> guard(client);
  for (;;) {
    if (!guard || !rx_buffers_.contains(client)) {
      return;
    }
    auto& current = rx_buffers_[client];
    const qsizetype newline = current.indexOf('\n');
    if (newline < 0) {
      if (current.size() > kMaxIpcLineBytes) {
        sendJson(client, {{QStringLiteral("ok"), false},
                          {QStringLiteral("error"),
                           QStringLiteral("IPC 请求行超过长度限制。")}});
        client->disconnectFromServer();
      }
      return;
    }
    if (newline > kMaxIpcLineBytes) {
      sendJson(client, {{QStringLiteral("ok"), false},
                        {QStringLiteral("error"),
                         QStringLiteral("IPC 请求行超过长度限制。")}});
      client->disconnectFromServer();
      return;
    }
    const QByteArray line = current.left(newline).trimmed();
    current.remove(0, newline + 1);
    if (!line.isEmpty()) {
      handleLine(client, line);
    }
  }
}

void GuiProxyServer::onClientDisconnected(QLocalSocket* client) {
  if (!client) {
    return;
  }
  rx_buffers_.remove(client);
  client->deleteLater();
}

void GuiProxyServer::handleLine(QLocalSocket* client, const QByteArray& line) {
  const QJsonDocument doc = QJsonDocument::fromJson(line);
  if (!doc.isObject()) {
    sendJson(client,
             {{QStringLiteral("ok"), false},
              {QStringLiteral("error"), QStringLiteral("IPC 请求格式无效。")}});
    return;
  }
  const QJsonObject obj = doc.object();
  const QJsonValue reqId = obj.value(QStringLiteral("id"));
  if (obj.value(QStringLiteral("v")).toInt() != 1) {
    sendJson(client, AttachId({{QStringLiteral("ok"), false},
                               {QStringLiteral("error"),
                                QStringLiteral("不支持的 IPC 协议版本。")}},
                              reqId));
    return;
  }
  const QString op = obj.value(QStringLiteral("op")).toString();
  if (op == QStringLiteral("status")) {
    const GuiProxyStatus st =
        backend_.status ? backend_.status() : GuiProxyStatus{};
    const QString transport = !st.transport.isEmpty() ? st.transport
                              : !st.connected         ? QStringLiteral("none")
                              : st.is_can ? QStringLiteral("can")
                                          : QStringLiteral("serial");
    sendJson(
        client,
        AttachId({{QStringLiteral("ok"), true},
                  {QStringLiteral("connected"), st.connected},
                  {QStringLiteral("transport"), transport},
                  {QStringLiteral("target"), st.target},
                  {QStringLiteral("can_node"), st.can_node},
                  {QStringLiteral("board_uid"), st.board_uid},
                  {QStringLiteral("pid"), QCoreApplication::applicationPid()},
                  {QStringLiteral("busy"), st.busy},
                  {QStringLiteral("busy_reason"), st.busy_reason}},
                 reqId));
    return;
  }

  if (op == QStringLiteral("estop")) {
    auto finish = [this, guard = QPointer<QLocalSocket>(client), reqId](
                      bool sent, const QString& err) {
      if (!guard) return;
      if (sent) {
        sendJson(guard, AttachId({{QStringLiteral("ok"), true},
                                  {QStringLiteral("sent"), true}},
                                 reqId));
      } else {
        sendJson(
            guard,
            AttachId(
                {{QStringLiteral("ok"), false},
                 {QStringLiteral("error"),
                  err.isEmpty()
                      ? QStringLiteral("GUI 当前无法发送急停，请检查物理开关。")
                      : err}},
                reqId));
      }
    };
    if (backend_.emergencyStopAsync) {
      backend_.emergencyStopAsync(std::move(finish));
      return;
    }
    QString err;
    const bool sent = backend_.emergencyStop && backend_.emergencyStop(&err);
    finish(sent, err);
    return;
  }

  if (op == QStringLiteral("export_scope")) {
    const QString path = obj.value(QStringLiteral("path")).toString().trimmed();
    if (path.isEmpty()) {
      sendJson(client, AttachId({{QStringLiteral("ok"), false},
                                 {QStringLiteral("error"),
                                  QStringLiteral("导出文件路径不能为空。")}},
                                reqId));
      return;
    }
    if (!backend_.exportScope) {
      sendJson(
          client,
          AttachId({{QStringLiteral("ok"), false},
                    {QStringLiteral("error"),
                     QStringLiteral("GUI 代理后端未提供试转遥测导出接口。")}},
                   reqId));
      return;
    }
    QJsonObject result = backend_.exportScope(path);
    if (!result.contains(QStringLiteral("ok"))) {
      result.insert(QStringLiteral("ok"), false);
    }
    sendJson(client, AttachId(std::move(result), reqId));
    return;
  }

  if (op != QStringLiteral("exchange")) {
    sendJson(client, AttachId({{QStringLiteral("ok"), false},
                               {QStringLiteral("error"),
                                QStringLiteral("未知的 IPC 操作：%1").arg(op)}},
                              reqId));
    return;
  }

  const QString command = obj.value(QStringLiteral("command")).toString();
  if (!IsValidAsciiCommand(command)) {
    sendJson(
        client,
        AttachId({{QStringLiteral("ok"), false},
                  {QStringLiteral("error"),
                   QStringLiteral("命令须为 1..127 字节无换行可打印 ASCII。")}},
                 reqId));
    return;
  }
  if (IsLiveStreamCommand(command)) {
    sendJson(
        client,
        AttachId(
            {{QStringLiteral("ok"), false},
             {QStringLiteral("error"),
              QStringLiteral("GUI 代理不支持流式 stream on "
                             "命令，请使用工作台界面或断开后使用 --port。")}},
            reqId));
    return;
  }

  const GuiProxyStatus st =
      backend_.status ? backend_.status() : GuiProxyStatus{};
  if (IsEmergencyStopCommand(command)) {
    if (!st.connected) {
      sendJson(
          client,
          AttachId(
              {{QStringLiteral("ok"), false},
               {QStringLiteral("error"),
                FormatErrorReply(
                    st, QStringLiteral("GUI 当前未连接实板，无法发送急停。"))}},
              reqId));
      return;
    }
    // 忙碌或已有并发命令在途时立即走急停直通，不排在普通队列后面。
    if (st.busy || in_flight_) {
      auto finish = [this, guard = QPointer<QLocalSocket>(client), reqId](
                        bool sent, const QString& err) {
        if (!guard) return;
        if (sent) {
          sendJson(guard,
                   AttachId({{QStringLiteral("ok"), true},
                             {QStringLiteral("reply"),
                              QJsonObject{{QStringLiteral("ok"), true},
                                          {QStringLiteral("estop"), true},
                                          {QStringLiteral("routed"),
                                           QStringLiteral("gui")}}}},
                            reqId));
        } else {
          sendJson(guard,
                   AttachId({{QStringLiteral("ok"), false},
                             {QStringLiteral("error"),
                              err.isEmpty() ? QStringLiteral("急停转发失败。")
                                            : err}},
                            reqId));
        }
      };
      if (backend_.emergencyStopAsync) {
        backend_.emergencyStopAsync(std::move(finish));
        return;
      }
      QString err;
      const bool sent = backend_.emergencyStop && backend_.emergencyStop(&err);
      finish(sent, err);
      return;
    }
  }

  if (st.is_can && IsCanTransportChangeCommand(command)) {
    sendJson(client,
             AttachId({{QStringLiteral("ok"), false},
                       {QStringLiteral("error"),
                        QStringLiteral("CAN 代理连接下禁止修改 can_node_id 或 "
                                       "can_fd，以免当前链路失联。")}},
                      reqId));
    return;
  }

  const int timeoutMs =
      std::clamp(obj.value(QStringLiteral("timeout_ms")).toInt(750),
                 kMinExchangeTimeoutMs, kMaxExchangeTimeoutMs);
  queue_.enqueue({QPointer<QLocalSocket>(client), command, timeoutMs, reqId});
  drainQueue();
}

void GuiProxyServer::sendJson(QLocalSocket* client, const QJsonObject& object) {
  if (!client || client->state() != QLocalSocket::ConnectedState) {
    return;
  }
  const QByteArray payload =
      QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
  client->write(payload);
  client->flush();
}

void GuiProxyServer::drainQueue() {
  if (in_flight_) {
    return;
  }
  while (!queue_.isEmpty()) {
    const PendingExchange next = queue_.dequeue();
    if (!next.socket || next.socket->state() != QLocalSocket::ConnectedState) {
      continue;
    }
    const GuiProxyStatus st =
        backend_.status ? backend_.status() : GuiProxyStatus{};
    if (!st.connected) {
      sendJson(
          next.socket,
          AttachId(
              {{QStringLiteral("ok"), false},
               {QStringLiteral("error"),
                FormatErrorReply(st, QStringLiteral("GUI 当前未连接实板。"))}},
              next.request_id));
      continue;
    }
    if (st.busy) {
      sendJson(next.socket,
               AttachId({{QStringLiteral("ok"), false},
                         {QStringLiteral("error"),
                          FormatErrorReply(
                              st, QStringLiteral("GUI 当前正在占用链路。"))}},
                        next.request_id));
      continue;
    }
    if (st.is_can && IsCanTransportChangeCommand(next.command)) {
      sendJson(
          next.socket,
          AttachId({{QStringLiteral("ok"), false},
                    {QStringLiteral("error"),
                     QStringLiteral("CAN 代理连接下禁止修改 can_node_id 或 "
                                    "can_fd，以免当前链路失联。")}},
                   next.request_id));
      continue;
    }
    if (!backend_.exchange) {
      sendJson(next.socket,
               AttachId({{QStringLiteral("ok"), false},
                         {QStringLiteral("error"),
                          QStringLiteral("GUI 代理后端未提供命令转发接口。")}},
                        next.request_id));
      continue;
    }

    in_flight_ = true;
    const std::uint64_t seq = ++request_seq_;
    QPointer<GuiProxyServer> self(this);
    QPointer<QLocalSocket> sock = next.socket;
    const QJsonValue reqId = next.request_id;
    backend_.exchange(
        next.command, next.timeout_ms,
        [self, seq, sock, reqId](bool ok, const QJsonObject& reply,
                                 const QString& error) {
          if (!self || seq != self->request_seq_) {
            return;
          }
          self->in_flight_ = false;
          if (sock && sock->state() == QLocalSocket::ConnectedState) {
            if (ok) {
              self->sendJson(sock, AttachId({{QStringLiteral("ok"), true},
                                             {QStringLiteral("reply"), reply}},
                                            reqId));
            } else {
              self->sendJson(
                  sock,
                  AttachId({{QStringLiteral("ok"), false},
                            {QStringLiteral("error"),
                             error.isEmpty() ? QStringLiteral("命令转发失败。")
                                             : error}},
                           reqId));
            }
          }
          QTimer::singleShot(0, self, &GuiProxyServer::drainQueue);
        });
    return;
  }
}

GuiProxyClient::~GuiProxyClient() {
  if (socket_.state() != QLocalSocket::UnconnectedState) {
    socket_.abort();
  }
}

void GuiProxyClient::connectSocket(const QString& serverName,
                                   int connectTimeoutMs) {
  if (socket_.state() != QLocalSocket::UnconnectedState) {
    socket_.abort();
  }
  rx_buffer_.clear();
  is_can_ = false;
  can_node_ = 0;
  target_display_.clear();

  const QString name = ResolveName(serverName);
  server_name_ = name;
  const int timeout = std::max(100, connectTimeoutMs);
  socket_.connectToServer(name, QIODevice::ReadWrite);
  if (!socket_.waitForConnected(timeout)) {
    throw std::runtime_error(
        QStringLiteral("未检测到运行中的 PhaseChord GUI 代理（%1）：%2")
            .arg(name, socket_.errorString())
            .toStdString());
  }
}

void GuiProxyClient::connectToGui(const QString& serverName,
                                  int connectTimeoutMs) {
  const int timeout = std::max(100, connectTimeoutMs);
  connectSocket(serverName, timeout);

  const QJsonObject st = request(QStringLiteral("status"), {}, timeout, {});
  if (!st.value(QStringLiteral("ok")).toBool()) {
    socket_.abort();
    throw std::runtime_error(
        st.value(QStringLiteral("error"))
            .toString(QStringLiteral("无法读取 GUI 代理状态。"))
            .toStdString());
  }
  if (!st.value(QStringLiteral("connected")).toBool()) {
    socket_.abort();
    const QString reason = st.value(QStringLiteral("busy_reason")).toString();
    throw std::runtime_error(
        (reason.isEmpty()
             ? QStringLiteral("GUI 当前未连接实板设备，无法复用连接。")
             : reason)
            .toStdString());
  }
  is_can_ =
      st.value(QStringLiteral("transport")).toString() == QStringLiteral("can");
  can_node_ = st.value(QStringLiteral("can_node")).toInt();
  target_display_ = st.value(QStringLiteral("target")).toString();
}

QJsonObject GuiProxyClient::exchange(
    const QString& command, int timeoutMs,
    const std::function<void()>& checkInterrupt) {
  const int clamped =
      std::clamp(timeoutMs, kMinExchangeTimeoutMs, kMaxExchangeTimeoutMs);
  const int localTimeout = std::max(clamped, 750) + 1500;
  const QJsonObject resp = request(QStringLiteral("exchange"),
                                   {{QStringLiteral("command"), command},
                                    {QStringLiteral("timeout_ms"), clamped}},
                                   localTimeout, checkInterrupt);
  if (!resp.value(QStringLiteral("ok")).toBool()) {
    throw std::runtime_error(
        resp.value(QStringLiteral("error"))
            .toString(QStringLiteral("GUI 代理拒绝了请求。"))
            .toStdString());
  }
  const QJsonValue reply = resp.value(QStringLiteral("reply"));
  if (!reply.isObject()) {
    throw std::runtime_error("GUI proxy reply is missing JSON object");
  }
  return reply.toObject();
}

bool GuiProxyClient::emergencyStop() {
  try {
    const QJsonObject resp = request(QStringLiteral("estop"), {}, 1500, {});
    return resp.value(QStringLiteral("ok")).toBool() &&
           resp.value(QStringLiteral("sent")).toBool();
  } catch (...) {
    return false;
  }
}

QJsonObject GuiProxyClient::exportScope(const QString& path,
                                        const QString& serverName,
                                        int timeoutMs) {
  const QString trimmed = path.trimmed();
  if (trimmed.isEmpty()) {
    throw std::runtime_error("Export CSV path must not be empty");
  }
  const QString abs_path = QFileInfo(trimmed).absoluteFilePath();
  const int clamped = std::clamp(timeoutMs, kMinExchangeTimeoutMs, 60000);
  if (socket_.state() != QLocalSocket::ConnectedState ||
      (!serverName.trimmed().isEmpty() &&
       ResolveName(serverName) != server_name_)) {
    connectSocket(serverName, std::min(clamped, 1000));
  }
  QJsonObject resp = request(QStringLiteral("export_scope"),
                             {{QStringLiteral("path"), abs_path}}, clamped, {});
  resp.remove(QStringLiteral("id"));
  if (!resp.value(QStringLiteral("ok")).toBool()) {
    throw std::runtime_error(
        resp.value(QStringLiteral("error"))
            .toString(QStringLiteral("GUI 代理导出试转遥测失败。"))
            .toStdString());
  }
  return resp;
}

QJsonObject GuiProxyClient::request(
    const QString& op, const QJsonObject& payload, int timeoutMs,
    const std::function<void()>& checkInterrupt) {
  if (socket_.state() != QLocalSocket::ConnectedState) {
    if (server_name_.isEmpty()) {
      throw std::runtime_error("GUI proxy socket is not connected");
    }
    connectToGui(server_name_);
  }
  try {
    const std::uint64_t sentId = ++next_request_id_;
    bool written = false;
    QJsonObject wire = payload;
    wire.insert(QStringLiteral("v"), 1);
    wire.insert(QStringLiteral("op"), op);
    wire.insert(QStringLiteral("id"), static_cast<qint64>(sentId));
    const QByteArray bytes =
        QJsonDocument(wire).toJson(QJsonDocument::Compact) + '\n';
    if (socket_.write(bytes) != bytes.size()) {
      throw std::runtime_error(
          ("GUI proxy write failed: " + socket_.errorString()).toStdString());
    }

    QElapsedTimer timer;
    timer.start();
    auto checkDeadline = [&] {
      if (checkInterrupt) {
        checkInterrupt();
      }
      if (timer.elapsed() >= timeoutMs) {
        throw std::runtime_error(
            written
                ? "GUI proxy request committed but reply timed out (hardware "
                  "state unknown)"
                : "GUI proxy request timed out");
      }
    };

    while (socket_.bytesToWrite() > 0) {
      checkDeadline();
      const int step = std::min<int>(
          50, std::max<int>(1, timeoutMs - static_cast<int>(timer.elapsed())));
      socket_.waitForBytesWritten(step);
      if (socket_.bytesToWrite() > 0 &&
          socket_.state() != QLocalSocket::ConnectedState) {
        throw std::runtime_error(
            ("GUI proxy write failed: " + socket_.errorString()).toStdString());
      }
    }
    written = true;

    for (;;) {
      const qsizetype newline = rx_buffer_.indexOf('\n');
      if (newline >= 0) {
        if (newline > kMaxIpcLineBytes) {
          throw std::runtime_error(
              "GUI proxy reply exceeded protocol line limit");
        }
        const QByteArray line = rx_buffer_.left(newline).trimmed();
        rx_buffer_.remove(0, newline + 1);
        const QJsonDocument doc = QJsonDocument::fromJson(line);
        if (!doc.isObject()) {
          throw std::runtime_error("GUI proxy returned invalid JSON");
        }
        const QJsonObject reply = doc.object();
        // 向后兼容未回显 id 的旧版代理；若存在 id 则必须与本请求一致。
        const QJsonValue replyId = reply.value(QStringLiteral("id"));
        if (!replyId.isUndefined() && !replyId.isNull() &&
            (!replyId.isDouble() ||
             static_cast<std::uint64_t>(replyId.toInteger()) != sentId)) {
          throw std::runtime_error(
              "GUI proxy reply id mismatch (connection desynchronized)");
        }
        return reply;
      }
      if (rx_buffer_.size() > kMaxIpcLineBytes) {
        throw std::runtime_error(
            "GUI proxy reply exceeded protocol line limit");
      }
      checkDeadline();
      if (socket_.bytesAvailable() == 0) {
        const int step = std::min<int>(
            50,
            std::max<int>(1, timeoutMs - static_cast<int>(timer.elapsed())));
        socket_.waitForReadyRead(step);
      }
      const QByteArray chunk = socket_.readAll();
      if (!chunk.isEmpty()) {
        rx_buffer_.append(chunk);
        continue;
      }
      if (socket_.state() != QLocalSocket::ConnectedState) {
        throw std::runtime_error(
            written ? "GUI proxy disconnected after request was committed "
                      "(hardware state unknown)"
                    : "GUI proxy disconnected before replying");
      }
    }
  } catch (...) {
    // 异常或失步后丢弃连接并清空缓冲，下次请求重新建立会话。
    socket_.abort();
    rx_buffer_.clear();
    throw;
  }
}

}  // namespace device
