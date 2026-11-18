#include "serial_session.hpp"

#include <QJsonArray>
#include <QJsonDocument>

#include <cmath>

using namespace Qt::StringLiterals;

namespace {
constexpr qsizetype kMaxReplyBytes = 4096;
constexpr int kWireTimeoutMs = 750;

bool Matches(const QString& action, const QJsonObject& object) {
  if (action == u"info"_s) {
    return object.value(u"device_id"_s).isDouble() && object.value(u"fw"_s).isDouble();
  }
  if (action == u"status"_s) {
    return object.value(u"state"_s).isString() && object.value(u"cycle"_s).isDouble();
  }
  if (action.startsWith(u"trace get "_s)) {
    return object.value(u"tick"_s).isDouble() && object.value(u"cycle"_s).isDouble()
        && object.value(u"state"_s).isDouble();
  }
  const auto ready = object.value(u"ready"_s);
  const auto ok = object.value(u"ok"_s);
  if (ok.isBool() && !ok.toBool()) { return true; }  // Legacy firmware rejects ready.
  if (!ready.isBool()) { return false; }
  const auto echoed = object.value(u"action"_s);
  return echoed.isUndefined() || echoed.toString() == action;
}
}  // namespace

SerialSession::SerialSession(QObject* parent) : QObject(parent) {
  timeout_.setSingleShot(true);
  connect(&timeout_, &QTimer::timeout, this, [this] {
    fail(u"查询 %1 超时。请检查串口与固件后重新连接。"_s.arg(awaiting_));
  });
  connect(&port_, &QSerialPort::readyRead, this, [this] { receive(port_.readAll()); });
  connect(&port_, &QSerialPort::errorOccurred, this, [this](QSerialPort::SerialPortError error) {
    if (error == QSerialPort::NoError || !port_.isOpen()) { return; }
    const auto generation = generation_;
    const auto message = port_.errorString();
    QTimer::singleShot(0, this, [this, generation, message] {
      if (generation == generation_ && port_.isOpen()) {
        fail(u"串口已断开：%1"_s.arg(message));
      }
    });
  });
}

void SerialSession::select(Source source) {
  close();
  source_ = source;
}

bool SerialSession::open(const QString& port) {
  if (source_ != Source::Serial) { return false; }
  close();
  port_.setPortName(port);
  port_.setBaudRate(QSerialPort::Baud115200);
  port_.setDataBits(QSerialPort::Data8);
  port_.setParity(QSerialPort::NoParity);
  port_.setStopBits(QSerialPort::OneStop);
  port_.setFlowControl(QSerialPort::NoFlowControl);
  if (!port_.open(QIODevice::ReadWrite)) {
    emit disconnected(u"无法打开 %1：%2"_s.arg(port, port_.errorString()));
    return false;
  }
  port_.clear();
  return true;
}

void SerialSession::close() {
  ++generation_;
  timeout_.stop();
  pending_.clear();
  awaiting_.clear();
  buffer_.clear();
  port_.close();
  if (busy_) {
    busy_ = false;
    emit busyChanged(false);
  }
  abortTrace(u"录波读取已取消，连接已关闭。"_s);
}

bool SerialSession::connected() const {
  return source_ != Source::Serial || port_.isOpen();
}

void SerialSession::refresh() {
  if (!connected() || busy_) { return; }
  pending_ = {u"info"_s, u"status"_s, u"current"_s, u"position"_s,
              u"r"_s, u"l"_s, u"commutation"_s, u"encoder"_s, u"cogging"_s};
  busy_ = true;
  emit busyChanged(true);
  sendNext();
}

void SerialSession::downloadTrace() {
  if (source_ != Source::Serial || !port_.isOpen() || busy_) {
    emit traceDownloadFailed(source_ != Source::Serial ? u"请选择真实串口以读取板上录波。"_s
        : busy_ ? u"当前查询尚未完成，请稍后读取录波。"_s : u"请先连接板卡串口。"_s);
    return;
  }
  downloading_trace_ = true;
  trace_tick_hz_ = 0;
  trace_rows_ = {};
  pending_ = {u"info"_s, u"status"_s};
  busy_ = true;
  emit busyChanged(true);
  sendNext();
}

void SerialSession::abortTrace(const QString& message) {
  if (!downloading_trace_) { return; }
  downloading_trace_ = false;
  trace_rows_ = {};
  pending_.clear();
  awaiting_.clear();
  timeout_.stop();
  if (busy_) {
    busy_ = false;
    emit busyChanged(false);
  }
  emit traceDownloadFailed(message);
}

void SerialSession::traceReply(const QString& action, const QJsonObject& object) {
  if (object.value(u"ok"_s).isBool() && !object.value(u"ok"_s).toBool()) {
    abortTrace(u"板卡拒绝 %1 · %2"_s.arg(action, object.value(u"error"_s).toString()));
    return;
  }
  if (action == u"info"_s) {
    trace_tick_hz_ = object.value(u"tick_hz"_s).toDouble();
    if (!std::isfinite(trace_tick_hz_) || trace_tick_hz_ <= 0) {
      abortTrace(u"板卡未返回有效 tick_hz，无法确定录波时间轴。"_s);
    }
  } else if (action == u"status"_s) {
    const auto ready = object.value(u"trace_ready"_s);
    if (!(ready.toBool() || ready.toInt() == 1) || object.value(u"trace_count"_s).toDouble() != 64) {
      abortTrace(u"板上录波尚未完成，需要 trace_ready=1 且 trace_count=64。"_s);
      return;
    }
    for (int i = 0; i < 64; ++i) { pending_.append(u"trace get %1"_s.arg(i)); }
  } else {
    for (const auto* key : {"tick", "cycle", "ia", "ib", "id", "iq", "iq_ref", "da", "db", "dc",
                            "position", "velocity", "state", "fault", "voltage_limited", "current_limited"}) {
      const auto value = object.value(QString::fromLatin1(key));
      if (!value.isDouble() || !std::isfinite(value.toDouble())) {
        abortTrace(u"%1 返回的 %2 无效，整轮录波未导入。"_s.arg(action, QString::fromLatin1(key)));
        return;
      }
    }
    auto row = object;
    row.remove(u"ok"_s);
    row.insert(u"sample"_s, trace_rows_.size());
    trace_rows_.append(row);
  }
}

void SerialSession::sendNext() {
  if (pending_.isEmpty()) {
    if (downloading_trace_) {
      downloading_trace_ = false;
      const auto rows = trace_rows_;
      trace_rows_ = {};
      busy_ = false;
      emit busyChanged(false);
      emit traceDownloaded(trace_tick_hz_, rows);
      return;
    }
    busy_ = false;
    emit busyChanged(false);
    return;
  }
  awaiting_ = pending_.takeFirst();
  const QString command = awaiting_ == u"info"_s || awaiting_ == u"status"_s ||
      awaiting_.startsWith(u"trace get "_s) ?
      awaiting_ : u"ready "_s + awaiting_;
  buffer_.clear();
  timeout_.start(kWireTimeoutMs);
  if (source_ == Source::Serial) {
    port_.readAll();
    const QByteArray frame = command.toUtf8() + '\n';
    if (port_.write(frame) != frame.size()) { fail(u"串口写入失败。"_s); }
    return;
  }
  const auto generation = generation_;
  const auto frame = QJsonDocument(fixture(awaiting_)).toJson(QJsonDocument::Compact) + "\r\n";
  const auto middle = frame.size() / 2;
  QTimer::singleShot(6, this, [this, generation, piece = frame.left(middle)] {
    if (generation == generation_) { receive(piece); }
  });
  QTimer::singleShot(12, this, [this, generation, piece = frame.mid(middle)] {
    if (generation == generation_) { receive(piece); }
  });
}

void SerialSession::receive(const QByteArray& bytes) {
  if (awaiting_.isEmpty()) { return; }
  buffer_ += bytes;
  qsizetype end = buffer_.indexOf('\n');
  while (end >= 0) {
    if (end > kMaxReplyBytes) { fail(u"串口返回超过协议长度。"_s); return; }
    const auto line = buffer_.left(end).trimmed();
    buffer_.remove(0, end + 1);
    const auto document = QJsonDocument::fromJson(line);
    const bool rejected = downloading_trace_ && document.isObject()
        && document.object().value(u"ok"_s).isBool() && !document.object().value(u"ok"_s).toBool();
    if (document.isObject() && (Matches(awaiting_, document.object()) || rejected)) {
      timeout_.stop();
      const auto action = awaiting_;
      awaiting_.clear();
      buffer_.clear();  // Never attribute leftover frames to the next request.
      if (downloading_trace_) { traceReply(action, document.object()); }
      else { emit reply(action, document.object()); }
      const auto generation = generation_;
      QTimer::singleShot(0, this, [this, generation] {
        if (generation == generation_ && busy_ && awaiting_.isEmpty()) { sendNext(); }
      });
      return;
    }
    end = buffer_.indexOf('\n');
  }
  if (buffer_.size() > kMaxReplyBytes) { fail(u"串口返回没有有效的行结束符。"_s); }
}

void SerialSession::fail(const QString& message) {
  abortTrace(message);
  close();  // Replies have no request ID. Reopen before sending after a timeout.
  emit disconnected(message);
}

QJsonObject SerialSession::fixture(const QString& action) const {
  const bool calibrated = source_ == Source::Calibrated;
  if (action == u"info"_s) {
    return {{u"ok"_s, true}, {u"fw"_s, 3}, {u"device_id"_s, 0x10000468},
            {u"board_uid"_s, u"002900343147501832373433"_s}, {u"tick_hz"_s, 170000000}};
  }
  if (action == u"status"_s) {
    return {{u"ok"_s, true}, {u"state"_s, u"idle"_s}, {u"cycle"_s, 64231},
            {u"pwm"_s, 0}, {u"armed"_s, 0}, {u"fresh"_s, 1},
            {u"encoder_valid"_s, 1}, {u"position_valid"_s, 1},
            {u"raw_valid"_s, QJsonArray{1, 1, 1}}, {u"current_valid"_s, QJsonArray{1, 1, 1}},
            {u"pwm_hz"_s, 20000}, {u"fault"_s, 0}, {u"board_fault"_s, 0}};
  }
  const bool ready = calibrated || action == u"r"_s || action == u"commutation"_s || action == u"encoder"_s;
  return {{u"ok"_s, true}, {u"action"_s, action}, {u"ready"_s, ready},
          {u"reason"_s, ready ? u"ready"_s : u"phase_resistance"_s}};
}
