/** @file serial_session.cpp
 *  @brief 工作台串口查询、实时示波和旧录波读取。
 */

#include "serial_session.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>
#include <cmath>
#include <utility>

#include "cli/cli.hpp"
#include "communication/can_protocol.h"
#include "device/trace_support.hpp"
#include "motor/tone_sequence.hpp"
#include "wave/wave_stream.hpp"

using namespace Qt::StringLiterals;

namespace {
// 限制单行应答长度，防止异常固件持续输出而使接收缓冲区无限增长。
constexpr qsizetype kMaxReplyBytes = 4096;
// 单条请求的等待上限，超时按断线处理并关闭会话。
constexpr int kWireTimeoutMs = 750;
const auto kLiveStart = u"trace start 400"_s;
const auto kLiveStartAdc = u"trace start_adc 400"_s;
const auto kLiveStop = u"trace stop"_s;
const QStringList kToneParameters{
    u"bus_voltage_v"_s,       u"min_duty"_s,
    u"deadtime_comp_v"_s,     u"phase_resistance_ohm"_s,
    u"phase_inductance_h"_s,  u"trip_current_a"_s,
    u"current_limit_a"_s,     u"pole_pairs"_s,
    u"current_bandwidth_hz"_s};

bool IsLiveStart(const QString& action) { return action == kLiveStart || action == kLiveStartAdc; }

bool IsValidRawCommand(const QString& command) {
  if (command.isEmpty() || command.trimmed().isEmpty() ||
      command.size() > 127) {
    return false;
  }
  return std::all_of(command.cbegin(), command.cend(), [](QChar ch) {
    return ch.unicode() >= 0x20 && ch.unicode() <= 0x7E;
  });
}

bool IsSimulated(SerialSession::Source source) {
  return source == SerialSession::Source::Calibrated;
}

// 应答没有请求 ID，用字段形态筛掉与当前请求不符的残留行。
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
  if (IsLiveStart(action) || action == kLiveStop ||
      action.startsWith(u"telemetry "_s) || action == u"stream off"_s) {
    return object.value(u"ok"_s).isBool() &&
           (!object.value(u"ok"_s).toBool() ||
            action.startsWith(u"telemetry "_s) || action == u"stream off"_s ||
            object.value(u"trace"_s).toString() == action.section(u' ', 1, 1));
  }
  if (action.startsWith(u"get "_s)) {
    return object.value(u"ok"_s) == false ||
           (object.value(u"key"_s) == action.mid(4) &&
            object.value(u"value"_s).isDouble());
  }
  const auto ready = object.value(u"ready"_s);
  const auto ok = object.value(u"ok"_s);
  if (ok.isBool() && !ok.toBool()) { return true; }  // 固件拒绝该查询时以 ok=false 应答。
  if (!ready.isBool()) { return false; }
  // ready 应答不带动作名；若带则必须与请求一致。
  const auto echoed = object.value(u"action"_s);
  return echoed.isUndefined() || echoed.toString() == action;
}
}  // namespace

SerialSession::SerialSession(QObject* parent) : QObject(parent) {
  can_clock_.start();
  can_pump_.setInterval(1);
  connect(&can_pump_, &QTimer::timeout, this, [this] { pumpCanTx(); });
  // 每条请求单独计时；应答到达即停止，超时后由 fail 关闭会话。
  timeout_.setSingleShot(true);
  connect(&timeout_, &QTimer::timeout, this, [this] {
    fail(u"查询 %1 超时。请检查连接与固件后重新连接。"_s.arg(awaiting_));
  });
  connect(&port_, &QSerialPort::readyRead, this, [this] { receive(port_.readAll()); });
  connect(&port_, &QSerialPort::errorOccurred, this, [this](QSerialPort::SerialPortError error) {
    if (error == QSerialPort::NoError || !port_.isOpen()) { return; }
    const auto generation = generation_;
    const auto message = port_.errorString();
    // 在信号栈内关闭串口可能递归触发 errorOccurred，推迟到事件循环再处理；
    // generation 保证期间已重开或关闭时不误报。
    QTimer::singleShot(0, this, [this, generation, message] {
      if (generation == generation_ && port_.isOpen()) {
        fail(u"串口已断开：%1"_s.arg(message));
      }
    });
  });
}

SerialSession::~SerialSession() { stopTraceOnClose(); }

void SerialSession::select(Source source) {
  // 先结束旧会话，避免模拟应答或残留数据落进新的来源状态。
  close();
  source_ = source;
  if (IsSimulated(source)) {
    simulated_reference_valid_ = true;
  }
  if (IsSimulated(source) && !simulated_parameters_.contains(source)) {
    auto parameters = bench::simulatedRamParameters(true);
    parameters["outer_loop_mode"] = 1;
    parameters["cascade_position_kp"] = 4.0;
    parameters["velocity_kp"] = 0.08;
    parameters["velocity_ki"] = 0.1;
    parameters["velocity_integral_limit_nm"] = 0;
    parameters["trajectory_velocity_turns_s"] = 0.25;
    simulated_parameters_.insert(source, parameters);
    QJsonArray nodes;
    for (int i = 0; i < 256; ++i) nodes.append(0);
    simulated_tables_ = {{"encoder_correction", nodes}, {"cogging", nodes}};
  }
}

bool SerialSession::open(const QString& port) {
  if (source_ != Source::Serial) { return false; }
  close();
  port_.setPortName(port);
  // 与固件 USART1 的配置一致：921600 8N1，无流控。
  port_.setBaudRate(921600);
  port_.setDataBits(QSerialPort::Data8);
  port_.setParity(QSerialPort::NoParity);
  port_.setStopBits(QSerialPort::OneStop);
  port_.setFlowControl(QSerialPort::NoFlowControl);
  if (!port_.open(QIODevice::ReadWrite)) {
    emit disconnected(u"无法打开 %1：%2"_s.arg(port, port_.errorString()));
    return false;
  }
  uart_stream_cleared_ = false;
  port_.clear();
  return true;
}

bool SerialSession::openCan(const device::CanEndpoint& endpoint) {
  if (source_ != Source::Can) {
    return false;
  }
  close();
  QString error;
  auto transport = device::openCanTransport(endpoint, &error);
  if (!transport) {
    emit disconnected(
        u"无法打开 CAN %1：%2"_s.arg(endpoint.displayName(), error));
    return false;
  }
  if (!openCanTransport(transport, endpoint.node, endpoint)) {
    transport->close();
    return false;
  }
  can_owned_ = true;
  return true;
}

bool SerialSession::openCanTransport(
    std::shared_ptr<device::CanTransport> transport, int node,
    const device::CanEndpoint& endpoint) {
  if (source_ != Source::Can) {
    return false;
  }
  close();
  if (node < 1 || node > 127 || !transport || !transport->isOpen()) {
    emit disconnected(u"无法初始化 CAN 会话：通道未打开或节点号无效。"_s);
    return false;
  }
  can_transport_ = std::move(transport);
  can_endpoint_ = endpoint;
  can_endpoint_.node = node;
  const IsoTpConfig cfg{
      can_rx_buffer_.data(),
      can_rx_buffer_.size(),
      0u,
      0u,
      static_cast<std::uint32_t>(kWireTimeoutMs),
      static_cast<std::uint32_t>(kWireTimeoutMs),
  };
  IsoTp_Init(&can_isotp_, &cfg);
  const auto generation = generation_;
  connect(
      can_transport_.get(), &device::CanTransport::framesReceived, this,
      [this, generation] {
        if (generation == generation_) {
          receiveCanFrames();
        }
      },
      Qt::QueuedConnection);
  connect(can_transport_.get(), &device::CanTransport::errorOccurred, this,
          [this, generation](const QString& message) {
            QTimer::singleShot(0, this, [this, generation, message] {
              if (generation == generation_ && source_ == Source::Can &&
                  can_transport_) {
                fail(u"CAN 已断开：%1"_s.arg(message));
              }
            });
          });
  if (can_transport_->framesAvailable() > 0) {
    QTimer::singleShot(0, this, [this, generation] {
      if (generation == generation_) {
        receiveCanFrames();
      }
    });
  }
  return true;
}

void SerialSession::close() {
  closePort(source_ == Source::Can ? u"CAN 已关闭。"_s : u"串口已关闭。"_s);
}

void SerialSession::stopTraceOnClose() {
  if ((live_trace_active_ || IsLiveStart(awaiting_)) && port_.isOpen()) {
    // 用户关闭工作台或断开端口时尽力停止发送；板卡重连后也会清理旧的流。
    port_.write("trace stop\n");
    port_.flush();
  }
}

void SerialSession::closePort(const QString& message) {
  const bool ending_live = live_trace_active_ || IsLiveStart(awaiting_);
  const auto ending_command = std::exchange(command_, Command::None);
  // 递增 generation_ 使已排入事件循环的延迟回调失效，随后清空在途状态。
  ++generation_;
  tone_supported_ = false;
  checking_tone_identity_ = false;
  reading_tone_parameters_ = false;
  tone_parameters_ = {};
  simulated_tones_ = {};
  stopTraceOnClose();
  can_pump_.stop();
  timeout_.stop();
  pending_.clear();
  awaiting_.clear();
  buffer_.clear();
  IsoTp_Reset(&can_isotp_);
  can_tx_payload_.clear();
  live_trace_active_ = false;
  uart_stream_cleared_ = false;
  cached_trace_supported_ = false;
  live_trace_supported_ = false;
  live_adc_supported_ = false;
  port_.close();
  if (can_transport_) {
    disconnect(can_transport_.get(), nullptr, this, nullptr);
    if (can_owned_) {
      can_transport_->close();
    }
    can_transport_.reset();
  }
  can_owned_ = false;
  refreshing_ = false;
  if (busy_) {
    busy_ = false;
    emit busyChanged(false);
  }
  abortTrace(u"录波读取已取消，连接已关闭。"_s);
  if (ending_live) { emit liveTraceEnded(message); }
  if (ending_command == Command::Raw) {
    emit rawCommandFinished(false, {}, message);
  } else if (ending_command == Command::Tone) {
    emit toneCommandFinished(false, {}, message);
  }
}

bool SerialSession::connected() const {
  if (source_ == Source::Serial) {
    return port_.isOpen();
  }
  if (source_ == Source::Can) {
    return can_transport_ && can_transport_->isOpen();
  }
  return true;
}

QString SerialSession::targetDisplayName() const {
  if (source_ == Source::Serial && port_.isOpen()) {
    return port_.portName();
  }
  if (source_ == Source::Can && can_transport_ && can_transport_->isOpen()) {
    return can_endpoint_.displayName();
  }
  return {};
}

bool SerialSession::sendRawCommand(const QString& command, int timeoutMs) {
  if (IsSimulated(source_) ||
      command.trimmed().section(u' ', 0, 0) == u"tone"_s) {
    return false;
  }
  return startCommand(Command::Raw, command, timeoutMs);
}

bool SerialSession::supportsTone() const {
  return connected() && (IsSimulated(source_) || tone_supported_);
}

bool SerialSession::refreshToneStatus(bool includeParameters,
                                      bool includeIdentity) {
  const bool readInfo = includeIdentity || includeParameters;
  if (!connected() || busy_ || live_trace_active_ ||
      (!readInfo && !supportsTone())) {
    return false;
  }
  checking_tone_identity_ = readInfo;
  reading_tone_parameters_ = includeParameters;
  tone_parameters_ = {};
  pending_ = readInfo ? QStringList{u"info"_s, u"status"_s}
                      : QStringList{u"status"_s, u"tone"_s};
  const auto generation = generation_;
  busy_ = true;
  emit busyChanged(true);
  if (generation == generation_) {
    sendNext();
  }
  return true;
}

bool SerialSession::sendToneCommand(const QString& command) {
  const auto parts = command.trimmed().split(u' ', Qt::SkipEmptyParts);
  if (!supportsTone() || parts.value(0) != u"tone"_s ||
      !((parts.size() == 2 && parts[1] == u"stop"_s) ||
        (parts.size() == 4 && parts[1] == u"play"_s) ||
        (parts.size() == 5 && parts[1] != u"stop"_s &&
         parts[1] != u"play"_s))) {
    return false;
  }
  return startCommand(Command::Tone, command, kWireTimeoutMs);
}

bool SerialSession::startCommand(Command kind, const QString& command,
                                 int timeoutMs) {
  if (!connected() || busy_ || live_trace_active_ ||
      !IsValidRawCommand(command)) {
    return false;
  }
  command_ = kind;
  tone_interrupted_ = false;
  command_timeout_ms_ = std::clamp(timeoutMs, 100, 10000);
  pending_ = {command};
  const auto generation = generation_;
  busy_ = true;
  emit busyChanged(true);
  if (generation == generation_) {
    sendNext();
  }
  return true;
}

void SerialSession::finishCommand(bool ok, const QJsonObject& reply,
                                  const QString& error) {
  const auto kind = std::exchange(command_, Command::None);
  const bool interrupted = std::exchange(tone_interrupted_, false);
  const auto generation = generation_;
  timeout_.stop();
  awaiting_.clear();
  buffer_.clear();
  busy_ = false;
  emit busyChanged(false);
  if (kind == Command::Tone) {
    if (interrupted || generation != generation_) {
      emit toneCommandFinished(false, {},
                               interrupted ? u"音频命令已被急停打断。"_s
                                           : u"音频设备连接已更改。"_s);
    } else {
      emit toneCommandFinished(ok, reply, error);
    }
  } else {
    if (generation != generation_) {
      emit rawCommandFinished(false, {}, u"设备连接已更改。"_s);
    } else {
      emit rawCommandFinished(ok, reply, error);
    }
  }
}

bool SerialSession::sendEmergencyStop() {
  // 急停应答可能先于正在等待的命令应答；静音请求发出后，余下的应答不能确认音频启动。
  if (command_ == Command::Tone) {
    tone_interrupted_ = true;
  }
  if (IsSimulated(source_)) {
    setSimulatedEmergencyStop(true);
    return true;
  }
  if (source_ == Source::Serial) {
    if (!port_.isOpen()) {
      return false;
    }
    const qint64 written = port_.write("\nestop\n");
    port_.flush();
    return written == 7;
  }
  if (source_ == Source::Can) {
    if (!can_transport_ || !can_transport_->isOpen() ||
        can_endpoint_.node < 1 || can_endpoint_.node > 127) {
      return false;
    }
    device::CanFrame frame;
    frame.id = static_cast<std::uint32_t>(0x200 + can_endpoint_.node);
    frame.payload = QByteArray(8, '\0');
    frame.payload[0] = static_cast<char>(CAN_ESTOP);
    return can_transport_->writeFrame(frame);
  }
  return false;
}

void SerialSession::refresh() {
  if (!connected() || busy_) { return; }
  pending_ = {u"info"_s, u"status"_s, u"current"_s, u"position"_s,
              u"r"_s, u"l"_s, u"commutation"_s, u"encoder"_s, u"cogging"_s};
  refreshing_ = true;
  busy_ = true;
  emit busyChanged(true);
  sendNext();
}

void SerialSession::setCanTelemetry(bool enabled) {
  if (source_ != Source::Can || !connected() || busy_) {
    return;
  }
  pending_ = {enabled ? u"telemetry on"_s : u"telemetry off"_s};
  busy_ = true;
  emit busyChanged(true);
  sendNext();
}

void SerialSession::downloadTrace() {
  if (source_ != Source::Serial || !port_.isOpen() || busy_) {
    emit traceDownloadFailed(source_ != Source::Serial
                                 ? u"请选择串口以读取板上录波。"_s
                             : busy_ ? u"当前查询尚未完成，请稍后读取录波。"_s
                                     : u"请先连接板卡串口。"_s);
    return;
  }
  if (live_trace_supported_) {
    emit traceDownloadFailed(u"当前固件采用实时示波，请打开波形分析开始采集。"_s);
    return;
  }
  if (!cached_trace_supported_) {
    emit traceDownloadFailed(
        u"当前固件不提供板上录波。请用外部示波器测量瞬态。"_s);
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

void SerialSession::startLiveTrace() {
  if (!live_trace_supported_ || !port_.isOpen()) {
    emit liveTraceEnded(u"请连接支持实时示波的板卡。"_s);
    return;
  }
  if (live_trace_active_ || IsLiveStart(awaiting_)) { return; }
  if (busy_) {
    emit liveTraceEnded(u"板卡查询尚未完成。"_s);
    return;
  }
  pending_.append(live_adc_supported_ ? kLiveStartAdc : kLiveStart);
  busy_ = true;
  emit busyChanged(true);
  sendNext();
}

void SerialSession::stopLiveTrace() {
  if (!live_trace_active_ || awaiting_ == kLiveStop || pending_.contains(kLiveStop)) { return; }
  pending_.prepend(kLiveStop);
  if (!busy_) {
    busy_ = true;
    emit busyChanged(true);
    sendNext();
  }
}

void SerialSession::liveTraceReply(const QString& action, const QJsonObject& object) {
  if (!object.value(u"ok"_s).toBool()) {
    if (IsLiveStart(action)) {
      emit liveTraceEnded(u"板卡拒绝开始示波：%1"_s.arg(object.value(u"error"_s).toString()));
    } else {
      fail(u"板卡未能停止实时示波。"_s);
    }
    return;
  }
  if (action == kLiveStop) {
    if (live_trace_active_) {
      live_trace_active_ = false;
      emit liveTraceEnded({});
    }
    return;
  }
  const double tick_hz = object.value(u"tick_hz"_s).toDouble();
  const int decimation = object.value(u"decimation"_s).toInt();
  // 确认时序无效时仍需停止板上的流，避免继续接收无法绘图的数据。
  live_trace_active_ = true;
  if (!std::isfinite(tick_hz) || tick_hz <= 0 || decimation <= 0 || decimation > 10000) {
    fail(u"板卡返回的示波时基无效。"_s);
    return;
  }
  emit liveTraceStarted(tick_hz, static_cast<unsigned>(decimation), action == kLiveStartAdc);
}

void SerialSession::abortTrace(const QString& message) {
  if (!downloading_trace_) { return; }
  // 失败原因只上报一次，半轮数据全部丢弃，不把中断的采集当成成功结果。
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
  // 录波应答不经过 reply 信号，而是累积到 trace_rows_；任何一条无效都整轮作废。
  if (object.value(u"ok"_s).isBool() && !object.value(u"ok"_s).toBool()) {
    abortTrace(u"板卡拒绝 %1 · %2"_s.arg(action, object.value(u"error"_s).toString()));
    return;
  }
  if (action == u"info"_s) {
    if (!cached_trace_supported_) {
      abortTrace(u"当前固件不提供缓存录波。请用外部示波器测量瞬态。"_s);
      return;
    }
    // tick_hz 是板上 TIM2 的计数频率，用于把 tick 还原成时间；缺失时无法建立时间轴。
    trace_tick_hz_ = object.value(u"tick_hz"_s).toDouble();
    if (!std::isfinite(trace_tick_hz_) || trace_tick_hz_ <= 0) {
      abortTrace(u"板卡未返回有效 tick_hz，无法确定录波时间轴。"_s);
    }
  } else if (action == u"status"_s) {
    // 只读取已完成的 64 点缓存；未完成时不等待，直接放弃本轮。
    const auto ready = object.value(u"trace_ready"_s);
    if (!(ready.toBool() || ready.toInt() == 1) || object.value(u"trace_count"_s).toDouble() != 64) {
      abortTrace(u"板上录波尚未完成，需要 trace_ready=1 且 trace_count=64。"_s);
      return;
    }
    for (int i = 0; i < 64; ++i) { pending_.append(u"trace get %1"_s.arg(i)); }
  } else {
    // 16 个数值字段缺一即视为传输或固件异常，不把半行数据写进记录。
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
    refreshing_ = false;
    checking_tone_identity_ = false;
    const auto generation = generation_;
    const bool publish_parameters =
        std::exchange(reading_tone_parameters_, false);
    const auto parameters = std::exchange(tone_parameters_, QJsonObject{});
    busy_ = false;
    emit busyChanged(false);
    if (publish_parameters && generation == generation_) {
      emit toneParametersRead(parameters);
    }
    return;
  }
  awaiting_ = pending_.takeFirst();
  // 单条原始命令及 info/status、trace、telemetry、get
  // 均按原样发送；其余动作加 ready 前缀。
  const QString command = command_ != Command::None || awaiting_ == u"info"_s ||
                                  awaiting_ == u"status"_s ||
                                  awaiting_.startsWith(u"get "_s) ||
                                  awaiting_.startsWith(u"trace "_s) ||
                                  awaiting_.startsWith(u"telemetry "_s) ||
                                  awaiting_.startsWith(u"stream "_s)
                              ? awaiting_
                              : u"ready "_s + awaiting_;
  if (!live_trace_active_) { buffer_.clear(); }
  timeout_.start(command_ != Command::None ? command_timeout_ms_
                                           : kWireTimeoutMs);
  if (source_ == Source::Serial) {
    // 普通查询丢弃旧应答。示波时应保留积压字节及未成行的样本。
    if (!live_trace_active_) { port_.readAll(); }
    const QByteArray frame = command.toUtf8() + '\n';
    if (port_.write(frame) != frame.size()) { fail(u"串口写入失败。"_s); }
    return;
  }
  if (source_ == Source::Can) {
    can_tx_payload_ = command.toUtf8();
    IsoTp_Reset(&can_isotp_);
    if (!IsoTp_Send(
            &can_isotp_,
            reinterpret_cast<const std::uint8_t*>(can_tx_payload_.constData()),
            static_cast<size_t>(can_tx_payload_.size()))) {
      fail(u"CAN ISO-TP 命令超长。"_s);
      return;
    }
    pumpCanTx();
    return;
  }
  const auto generation = generation_;
  const auto object = command_ == Command::Tone ? simulatedToneCommand(command)
                                                : fixture(awaiting_);
  const auto frame =
      QJsonDocument(object).toJson(QJsonDocument::Compact) + "\r\n";
  const auto middle = frame.size() / 2;
  // 模拟应答拆成两段延迟送达，让同一行跨越多次 receive，覆盖按行重组路径。
  QTimer::singleShot(6, this, [this, generation, piece = frame.left(middle)] {
    if (generation == generation_) { receive(piece); }
  });
  QTimer::singleShot(12, this, [this, generation, piece = frame.mid(middle)] {
    if (generation == generation_) { receive(piece); }
  });
}

void SerialSession::receive(const QByteArray& bytes) {
  if (awaiting_.isEmpty() && !live_trace_active_) { return; }
  buffer_ += bytes;
  qsizetype end = buffer_.indexOf('\n');
  while (end >= 0) {
    if (end > kMaxReplyBytes) { fail(u"串口返回超过协议长度。"_s); return; }
    const auto line = buffer_.left(end).trimmed();
    buffer_.remove(0, end + 1);
    if (line.startsWith('@')) {
      if (live_trace_active_) {
        if (const auto sample = wave::decodeTraceStream(line)) {
          const auto generation = generation_;
          emit liveTraceSample(*sample);
          if (generation != generation_) { return; }
        }
      }
      end = buffer_.indexOf('\n');
      continue;
    }
    if (line.startsWith('$')) {
      end = buffer_.indexOf('\n');
      continue;
    }
    if (awaiting_.isEmpty()) {
      end = buffer_.indexOf('\n');
      continue;
    }
    if (command_ != Command::None) {
      if (line.isEmpty()) {
        end = buffer_.indexOf('\n');
        continue;
      }
      const auto document = QJsonDocument::fromJson(line);
      const auto object = document.object();
      const bool valid =
          document.isObject() &&
          (command_ == Command::Raw || object.value(u"ok"_s).isBool());
      finishCommand(valid, valid ? object : QJsonObject{},
                    valid ? QString{} : u"固件返回了无效 JSON 应答。"_s);
      return;
    }
    const auto document = QJsonDocument::fromJson(line);
    // 拒绝录波请求的应答可能缺少 Matches 所需字段，单独接收以便报告固件给出的原因。
    const bool rejected = downloading_trace_ && document.isObject()
        && document.object().value(u"ok"_s).isBool() && !document.object().value(u"ok"_s).toBool();
    if (document.isObject() && (Matches(awaiting_, document.object()) || rejected)) {
      timeout_.stop();
      const auto action = awaiting_;
      awaiting_.clear();
      const auto generation = generation_;
      const auto object = document.object();
      if (action == u"info"_s && object.value(u"ok"_s).toBool()) {
        tone_supported_ = object.value(u"tone"_s).toInt() == 1;
        if ((refreshing_ || checking_tone_identity_) && supportsTone()) {
          pending_.append(u"tone"_s);
          if (reading_tone_parameters_) {
            for (const auto& key : kToneParameters) {
              pending_.append(u"get "_s + key);
            }
          }
        }
        if (refreshing_ &&
            (object.value(u"serial_impedance"_s).toInt() == 1 ||
             object.value(u"can_impedance"_s).toInt() == 1) &&
            !pending_.contains(u"impedance"_s)) {
          pending_.append(u"impedance"_s);
        }
        if (source_ == Source::Serial && !checking_tone_identity_) {
          const auto mode = device::traceMode(object);
          const bool was_live_supported = live_trace_supported_;
          cached_trace_supported_ = mode == device::TraceMode::Cached;
          live_trace_supported_ = mode == device::TraceMode::Stream;
          live_adc_supported_ = live_trace_supported_ &&
                                object.value(u"trace_adc"_s).toInt() == 1;
          if (live_trace_supported_ && !was_live_supported) {
            // 上次物理断线可能来不及发停止命令，首次识别流式板卡后清理旧流。
            pending_.prepend(kLiveStop);
          }
          if (object.value(u"uart_stream"_s).toInt() == 1 &&
              !uart_stream_cleared_) {
            // 若此前试转异常断连未能关流，首次识别支持推流的板卡后清理残留流。
            uart_stream_cleared_ = true;
            pending_.prepend(u"stream off"_s);
          }
        }
      }
      if (IsLiveStart(action) || action == kLiveStop) {
        liveTraceReply(action, object);
      } else if (downloading_trace_) {
        traceReply(action, object);
      } else if (reading_tone_parameters_ && action.startsWith(u"get "_s)) {
        if (object.value(u"ok"_s) == true) {
          tone_parameters_.insert(action.mid(4), object.value(u"value"_s));
        }
      } else if (action != u"stream off"_s) {
        emit reply(action, object);
      }
      if (generation != generation_) { return; }
      // 回到事件循环再发下一条，避免在 readyRead 回调里重入写串口。
      QTimer::singleShot(0, this, [this, generation] {
        if (generation == generation_ && busy_ && awaiting_.isEmpty()) { sendNext(); }
      });
    }
    end = buffer_.indexOf('\n');
  }
  if (buffer_.size() > kMaxReplyBytes) { fail(u"串口返回没有有效的行结束符。"_s); }
}

void SerialSession::pumpCanTx() {
  if (source_ != Source::Can || !can_transport_ || !can_transport_->isOpen()) {
    return;
  }
  const auto now = static_cast<std::uint32_t>(can_clock_.elapsed());
  std::uint8_t txFrame[ISOTP_FRAME_SIZE];
  while (IsoTp_NextTxFrame(&can_isotp_, now, txFrame)) {
    device::CanFrame out;
    out.id = static_cast<std::uint32_t>(0x300 + can_endpoint_.node);
    out.payload =
        QByteArray(reinterpret_cast<const char*>(txFrame), ISOTP_FRAME_SIZE);
    if (!can_transport_->writeFrame(out)) {
      fail(u"CAN 写入失败：%1"_s.arg(can_transport_->errorString()));
      return;
    }
  }
  if (IsoTp_HasPendingTx(&can_isotp_)) {
    if (!can_pump_.isActive()) {
      can_pump_.start();
    }
  } else {
    can_pump_.stop();
  }
}

void SerialSession::receiveCanFrames() {
  if (source_ != Source::Can || !can_transport_) {
    return;
  }
  const auto replyId = static_cast<std::uint32_t>(0x380 + can_endpoint_.node);
  const auto now = static_cast<std::uint32_t>(can_clock_.elapsed());
  const auto generation = generation_;
  device::CanFrame frame;
  while (can_transport_ && can_transport_->framesAvailable() > 0 &&
         can_transport_->readFrame(frame)) {
    if (frame.id != replyId) {
      continue;
    }
    if (!frame.isStandardClassicData() || frame.payload.isEmpty() ||
        frame.payload.size() > ISOTP_FRAME_SIZE) {
      fail(u"CAN 管理帧格式无效。"_s);
      return;
    }
    const auto ev = IsoTp_OnFrame(
        &can_isotp_,
        reinterpret_cast<const std::uint8_t*>(frame.payload.constData()),
        static_cast<std::uint8_t>(frame.payload.size()), now);
    if (ev & (ISOTP_EVENT_RX_ERROR | ISOTP_EVENT_TX_ERROR)) {
      fail(u"CAN ISO-TP 传输错误，请检查总线与固件后重新连接。"_s);
      return;
    }
    pumpCanTx();
    if (generation != generation_) {
      return;
    }
    if (IsoTp_RxReady(&can_isotp_)) {
      size_t len = 0;
      const auto* data = IsoTp_RxData(&can_isotp_, &len);
      QByteArray raw(reinterpret_cast<const char*>(data),
                     static_cast<qsizetype>(len));
      IsoTp_ConsumeRx(&can_isotp_);
      if (!raw.endsWith('\n')) {
        raw.append('\n');
      }
      receive(raw);
      if (generation != generation_) {
        return;
      }
    }
  }
}

void SerialSession::fail(const QString& message) {
  abortTrace(message);
  closePort(message);  // 应答不带请求 ID，超时后必须重开才能继续。
  emit disconnected(message);
}

QJsonObject SerialSession::simulatedSnapshot() const {
  if (!IsSimulated(source_)) return {};
  return {{"source", "simulation"},
          {"board_uid", fixture("info")["board_uid"]},
          {"parameters", simulated_parameters_.value(source_)},
          {"tables", simulated_tables_}};
}
QJsonObject SerialSession::simulatedSavedSnapshot() const {
  return IsSimulated(source_) ? simulated_flash_ : QJsonObject{};
}
bool SerialSession::rebootSimulatedConfiguration() {
  if (!IsSimulated(source_) || simulated_flash_.isEmpty()) return false;
  simulated_parameters_[source_] = simulated_flash_["parameters"].toObject();
  simulated_tables_ = simulated_flash_["tables"].toObject();
  return simulatedSnapshot() == simulated_flash_;
}

QJsonObject SerialSession::simulatedReply(const QString& action) const {
  return IsSimulated(source_) ? fixture(action) : QJsonObject{};
}
void SerialSession::setSimulatedEmergencyStop(bool latched) {
  if (IsSimulated(source_)) {
    simulated_estop_ = latched;
    if (latched) {
      simulated_tones_ = {};
    }
  }
}

void SerialSession::setSimulatedPositionReferenceValid(bool valid) {
  if (IsSimulated(source_)) simulated_reference_valid_ = valid;
}

void SerialSession::applySimulatedParameters(const QJsonObject& values) {
  if (!IsSimulated(source_)) return;
  auto& ram = simulated_parameters_[source_];
  if (values.contains("pole_pairs") &&
      values["pole_pairs"] != ram["pole_pairs"]) {
    ram["commutation_calibrated"] = 0;
    simulated_reference_valid_ = false;
  }
  if (values.contains("outer_loop_mode") &&
      values["outer_loop_mode"] != ram["outer_loop_mode"]) {
    simulated_reference_valid_ = false;
  }
  for (auto it = values.begin(); it != values.end(); ++it)
    ram[it.key()] = it.value();
}

void SerialSession::applySimulatedAction(const QString& task,
                                         const QJsonObject& options) {
  if (!IsSimulated(source_)) return;
  auto& ram = simulated_parameters_[source_];
  if (task == "config.bench-params" || task == "config.position-params") {
    applySimulatedParameters(options["values"].toObject());
  } else if (task == "config.save") {
    simulated_flash_ = simulatedSnapshot();
  } else if (task == "sense.zero") {
    ram["current_zero_valid_mask"] = 7;
    ram["offset_a"] = 2047.9;
    ram["offset_b"] = 2048.4;
    ram["offset_c"] = 2048.1;
  } else if (task == "cal.r")
    ram["phase_resistance_ohm"] = .806;
  else if (task == "cal.l")
    ram["phase_inductance_h"] = .000982;
  else if (task == "cal.rl") {
    ram["phase_resistance_ohm"] = .806;
    ram["phase_inductance_h"] = .000982;
  } else if (task == "cal.commutation" || task == "cal.encoder-basic" ||
             task == "cal.encoder" || task == "algorithm.cogging-calibration") {
    const bool cogging = task == "algorithm.cogging-calibration";
    const bool encoder = task == "cal.encoder-basic" || task == "cal.encoder";
    if (!cogging) {
      ram["commutation_calibrated"] = 1;
      ram["direction"] = -1;
      ram["electrical_offset_rad"] = -.1093;
      ram["encoder_correction_enabled"] = int(encoder);
    }
    ram["cogging_enabled"] = int(cogging);
    if (encoder || cogging) {
      ram[encoder ? "encoder_correction_scale_turns" : "cogging_scale_a"] =
          encoder ? .0006 : .042;
      QJsonArray nodes;
      for (int i = 0; i < 256; ++i) {
        const double angle = 2 * std::acos(-1.0) * i / 256;
        const double value = encoder
                                 ? 127 * (.72 * std::sin(angle) +
                                          .23 * std::sin(2 * angle + .8) +
                                          .05 * std::cos(5 * angle))
                                 : 32767 * (.78 * std::sin(7 * angle) +
                                            .22 * std::sin(14 * angle + .5));
        nodes.append(int(std::round(value)));
      }
      simulated_tables_[encoder ? "encoder_correction" : "cogging"] = nodes;
    }
  }
}

bool SerialSession::simulatedToneActive() const {
  const auto now = can_clock_.elapsed();
  return std::any_of(
      simulated_tones_.begin(), simulated_tones_.end(),
      [now](const SimulatedTone& tone) { return tone.ends_at > now; });
}

QJsonObject SerialSession::simulatedToneCommand(const QString& command) {
  const auto args = command.trimmed().split(u' ', Qt::SkipEmptyParts);
  const auto now = can_clock_.elapsed();
  constexpr int release_ms = 2;
  if (args[1] == u"stop"_s) {
    for (auto& tone : simulated_tones_) {
      tone.ends_at = std::min(tone.ends_at, now + release_ms);
    }
    return {{u"ok"_s, true}};
  }
  const auto reject = [](const QString& reason) {
    return QJsonObject{
        {u"ok"_s, false}, {u"reason"_s, reason}, {u"error"_s, reason}};
  };
  const auto ready = fixture(u"tone"_s);
  if (!ready.value(u"ready"_s).toBool()) {
    return reject(ready.value(u"reason"_s).toString());
  }

  const auto p = simulated_parameters_.value(source_);
  const double resistance = p.value(u"phase_resistance_ohm"_s).toDouble();
  const double inductance = p.value(u"phase_inductance_h"_s).toDouble();
  const double available_v = ((1 - 2 * p.value(u"min_duty"_s).toDouble()) *
                                  p.value(u"bus_voltage_v"_s).toDouble() -
                              2 * p.value(u"deadtime_comp_v"_s).toDouble()) /
                             std::sqrt(3.0);
  const double available_a = (p.value(u"trip_current_a"_s).toDouble() -
                              p.value(u"current_limit_a"_s).toDouble()) /
                             2;
  const auto ripple = [resistance, inductance](double hz, double volts) {
    return volts /
           std::hypot(resistance, 2 * std::acos(-1.0) * hz * inductance);
  };

  const bool melody = args[1] == u"play"_s;
  bool valid_channel = true;
  const int channel = melody ? 0 : args[1].toInt(&valid_channel);
  if (!valid_channel || channel < 0 ||
      channel >= static_cast<int>(simulated_tones_.size())) {
    return reject(u"tone_channel"_s);
  }
  const double volts = args[3].toDouble();
  const auto check = [&](double hz, int duration) -> QString {
    if (!(hz >= 100 && hz <= p.value(u"pwm_hz"_s).toDouble() / 4)) {
      return u"tone_frequency"_s;
    }
    if (duration < 1 || duration > 10000) {
      return u"tone_duration"_s;
    }
    const auto& current = simulated_tones_[channel];
    const auto peak =
        current.ends_at > now ? std::max(volts, current.volts) : volts;
    double total_v = peak;
    double total_a = ripple(hz, peak);
    for (int index = 0; index < static_cast<int>(simulated_tones_.size());
         ++index) {
      const auto& tone = simulated_tones_[index];
      if (index != channel && tone.ends_at > now) {
        total_v += tone.volts;
        total_a += ripple(tone.hz, tone.volts);
      }
    }
    if (!(volts > 0 && total_v <= available_v / 4)) {
      return u"tone_voltage"_s;
    }
    return total_a <= available_a ? QString{} : u"tone_current"_s;
  };

  if (melody) {
    const auto* sequence =
        phasechord::FindToneMelody(args[2].toLatin1().constData());
    if (!sequence) {
      return reject(u"tone_melody"_s);
    }
    int duration = 0;
    for (unsigned i = 0; i < sequence->count; ++i) {
      const auto& note = sequence->notes[i];
      if (const auto reason = check(note.hz, note.ms); !reason.isEmpty()) {
        return reject(reason);
      }
      duration += note.ms;
    }
    // 演练只模拟序列占用，后续预算按频率最低的音估计纹波。
    const auto* lowest = std::min_element(
        sequence->notes, sequence->notes + sequence->count,
        [](const auto& a, const auto& b) { return a.hz < b.hz; });
    simulated_tones_[channel] = {lowest->hz, volts,
                                 now + duration + release_ms};
    return {{u"ok"_s, true}};
  }

  const double hz = args[2].toDouble();
  const int duration = args[4].toInt();
  if (const auto reason = check(hz, duration); !reason.isEmpty()) {
    return reject(reason);
  }
  simulated_tones_[channel] = {hz, volts, now + duration + release_ms};
  return {{u"ok"_s, true},
          {u"tone"_s, QJsonObject{{u"channel"_s, channel},
                                  {u"hz"_s, hz},
                                  {u"v"_s, volts},
                                  {u"ms"_s, duration},
                                  {u"ripple_a"_s, ripple(hz, volts)}}}};
}

QJsonObject SerialSession::fixture(const QString& action) const {
  // 演练数据不参与实板批准。只按本模型支持的 RAM 字段和校准结果推进。
  const auto& p = simulated_parameters_.value(source_);
  if (action == "info") {
    return {{"ok", true},
            {"fw", 4},
            {"device_id", 0x10000468},
            {"build_revision", "simulation-only"},
            {"board_uid", "002900343147501832373433"},
            {"open_loop", 1},
            {"serial_impedance", 1},
            {"can_impedance", 1},
            {"tone", 1},
            {"tick_hz", 170000000}};
  }
  const int mask = p["current_zero_valid_mask"].toInt();
  if (action.startsWith(u"get "_s)) {
    const auto key = action.mid(4);
    return p.contains(key)
               ? QJsonObject{{"ok", true}, {"key", key}, {"value", p[key]}}
               : QJsonObject{{"ok", false}};
  }
  if (action == "status") {
    const bool active = simulatedToneActive();
    return {{"ok", true},
            {"state", simulated_estop_ ? "fault"
                      : active         ? "tone"
                                       : "idle"},
            {"cycle", 64231},
            {"pwm", int(active)},
            {"armed", int(active)},
            {"tone", int(active)},
            {"velocity", 0},
            {"zero_active", 0},
            {"fresh", 1},
            {"encoder_valid", 1},
            {"position_valid", 1},
            {"raw_valid", QJsonArray{1, 1, 1}},
            {"current_valid",
             QJsonArray{mask & 1, (mask >> 1) & 1, (mask >> 2) & 1}},
            {"pwm_hz", p["pwm_hz"]},
            {"outer_loop_mode", p["outer_loop_mode"]},
            {"fault", simulated_estop_ ? 9 : 0},
            {"board_fault", 0}};
  }
  if (action == "tone") {
    if (simulatedToneActive()) {
      return {{u"ok"_s, true},
              {u"action"_s, action},
              {u"ready"_s, true},
              {u"reason"_s, u"ready"_s}};
    }
    auto ready = fixture(u"current"_s);
    ready[u"action"_s] = action;
    if (ready.value(u"ready"_s) == true &&
        p.value(u"soft_min_turns"_s).toDouble() <
            p.value(u"soft_max_turns"_s).toDouble() &&
        !simulated_reference_valid_) {
      ready[u"ready"_s] = false;
      ready[u"reason"_s] = u"position_reference"_s;
    }
    return ready;
  }
  const bool open_loop = action == "open_loop";
  const bool impedance = action == "impedance";
  const bool calibration = action != "current" && action != "position" &&
                           action != "pwm" && !open_loop && !impedance;
  const bool closed = (!calibration && !open_loop) || action == "cogging";
  const bool position = action == "position" || action == "cogging";
  QString reason;
  if (simulated_estop_)
    reason = "axis_fault";
  else if ((mask & 3) != 3)
    reason = "current_zero";
  else if (action != "pwm" && p["bus_voltage_v"].toDouble() <= 0)
    reason = "bus_voltage";
  else if (action != "pwm" && !open_loop &&
           p["current_limit_a"].toDouble() <= 0)
    reason = "current_limit";
  else if (p["trip_current_a"].toDouble() <=
           ((action == "pwm" || open_loop) ? 0
                                           : p["current_limit_a"].toDouble()))
    reason = "trip_current";
  else if (action == "pwm" || open_loop)
    reason = "ready";
  else if ((closed || action == "commutation" || action == "encoder") &&
           !p["pole_pairs"].toInt())
    reason = "pole_pairs";
  else if ((closed || action == "l") &&
           p["phase_resistance_ohm"].toDouble() <= 0)
    reason = "phase_resistance";
  else if (closed && p["phase_inductance_h"].toDouble() <= 0)
    reason = "phase_inductance";
  else if (closed && !p["commutation_calibrated"].toInt())
    reason = "commutation";
  else if ((position || impedance) &&
           p["torque_constant_nm_per_a"].toDouble() <= 0)
    reason = "torque_constant";
  else if ((position || impedance) && p["torque_limit_nm"].toDouble() <= 0)
    reason = "torque_limit";
  else if ((position || impedance) &&
           p["velocity_limit_turns_s"].toDouble() <= 0)
    reason = "velocity_limit";
  else if (impedance && p["pll_filter_hz"].toDouble() <= 0)
    reason = "pll_filter_hz";
  else if (impedance && !simulated_reference_valid_)
    reason = "position_reference";
  else if (position && p["outer_loop_mode"].toInt() == 1 &&
           p["pll_filter_hz"].toDouble() <= 0)
    reason = "pll_filter_hz";
  else if (position && p["outer_loop_mode"].toInt() == 1 &&
           p["velocity_kp"].toDouble() <= 0)
    reason = "velocity_kp";
  else if (action == "cogging" && p["outer_loop_mode"].toInt() == 1 &&
           p["cascade_position_kp"].toDouble() <= 0)
    reason = "cascade_position_kp";
  else if (action == "cogging" && p["outer_loop_mode"].toInt() == 1 &&
           (!(p["trajectory_velocity_turns_s"].toDouble() > 0.0) ||
            !(static_cast<float>(p["trajectory_velocity_turns_s"].toDouble()) <
              static_cast<float>(p["velocity_limit_turns_s"].toDouble()))))
    reason = "trajectory_velocity_turns_s";
  else if (position && p["outer_loop_mode"].toInt() == 0 &&
           p["position_kp"].toDouble() <= 0)
    reason = "position_kp";
  else if (calibration && p["calibration_voltage_v"].toDouble() >
                              (1.0 - 2.0 * p["min_duty"].toDouble()) *
                                  p["bus_voltage_v"].toDouble() /
                                  std::sqrt(3.0))
    reason = "calibration_voltage_headroom";
  else if (calibration && p["calibration_current_a"].toDouble() <= 0)
    reason = "calibration_current";
  else if (calibration && p["calibration_settle_s"].toDouble() <= 0)
    reason = "calibration_settle";
  else if (calibration && action != "cogging" &&
           p["calibration_voltage_v"].toDouble() <= 0)
    reason = "calibration_voltage";
  else if ((action == "commutation" || action == "encoder") &&
           p["calibration_speed_turns_s"].toDouble() <= 0)
    reason = "calibration_speed";
  else
    reason = "ready";
  return {{"ok", true},
          {"action", action},
          {"ready", reason == "ready"},
          {"reason", reason}};
}
