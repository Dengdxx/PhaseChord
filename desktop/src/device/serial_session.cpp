/** @file serial_session.cpp
 *  @brief 工作台串口和 CAN 管理通道会话。
 */

#include "serial_session.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>
#include <cmath>
#include <utility>

#include "cli/cli.hpp"
#include "communication/can_protocol.h"
#include "motor/audio_budget.hpp"
#include "motor/tone_sequence.hpp"

using namespace Qt::StringLiterals;

namespace {
// 限制单行应答长度，防止异常固件持续输出而使接收缓冲区无限增长。
constexpr qsizetype kMaxReplyBytes = 4096;
// 单条请求的等待上限，超时按断线处理并关闭会话。
constexpr int kWireTimeoutMs = 750;
// 921600 波特率下约 10 帧（11.1 ms 线速），吸收界面重绘抖动同时限制停播排空。
constexpr qint64 kAudioTxMaxBytesToWrite = 1024;
const QStringList kToneParameters{
    u"bus_voltage_v"_s,       u"min_duty"_s,
    u"deadtime_comp_v"_s,     u"phase_resistance_ohm"_s,
    u"phase_inductance_h"_s,  u"trip_current_a"_s,
    u"current_limit_a"_s,     u"pole_pairs"_s,
    u"current_bandwidth_hz"_s};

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
  if (action.startsWith(u"telemetry "_s) || action == u"stream off"_s) {
    return object.value(u"ok"_s).isBool();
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
  simulated_audio_timer_.setInterval(10);
  connect(&simulated_audio_timer_, &QTimer::timeout, this,
          [this] { stepSimulatedAudio(); });
  // 每条请求单独计时；应答到达即停止，超时后由 fail 关闭会话。
  timeout_.setSingleShot(true);
  connect(&timeout_, &QTimer::timeout, this, [this] {
    fail(u"查询 %1 超时。请检查连接与固件后重新连接。"_s.arg(awaiting_));
  });
  connect(&port_, &QSerialPort::readyRead, this, [this] { receive(port_.readAll()); });
  connect(&port_, &QSerialPort::bytesWritten, this, [this](qint64) {
    if (audio_streaming_active_ && audio_tx_backpressured_ &&
        port_.bytesToWrite() <= kAudioTxMaxBytesToWrite) {
      audio_tx_backpressured_ = false;
      emit audioTxReady();
    }
  });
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

SerialSession::~SerialSession() = default;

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
    parameters["position_filter_hz"] = 0;
    parameters["trajectory_decel_turns_s2"] = 0;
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
      can_transport_->isFd() ? ISOTP_MAX_FRAME_SIZE : ISOTP_CLASSIC_FRAME_SIZE,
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

void SerialSession::closePort(const QString& message) {
  const auto ending_command = std::exchange(command_, Command::None);
  // 递增 generation_ 使已排入事件循环的延迟回调失效，随后清空在途状态。
  ++generation_;
  tone_supported_ = false;
  checking_tone_identity_ = false;
  reading_tone_parameters_ = false;
  tone_parameters_ = {};
  audio_streaming_active_ = false;
  audio_tx_backpressured_ = false;
  simulated_audio_ = {};
  simulated_audio_timer_.stop();
  simulated_tones_ = {};
  can_pump_.stop();
  timeout_.stop();
  pending_.clear();
  awaiting_.clear();
  buffer_.clear();
  IsoTp_Reset(&can_isotp_);
  can_tx_payload_.clear();
  uart_stream_cleared_ = false;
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
  const auto head = command.trimmed().section(u' ', 0, 0);
  if (IsSimulated(source_) || head == u"tone"_s || head == u"audio"_s) {
    return false;
  }
  return startCommand(Command::Raw, command, timeoutMs);
}

bool SerialSession::supportsTone() const {
  return connected() && (IsSimulated(source_) || tone_supported_);
}

bool SerialSession::supportsAudioStream() const {
  return supportsTone() && source_ != Source::Can;
}

void SerialSession::setAudioStreamingActive(bool active) {
  audio_streaming_active_ = active;
  if (!active) {
    audio_tx_backpressured_ = false;
  }
  if (!active && !simulated_audio_.active) {
    simulated_audio_timer_.stop();
  }
}

bool SerialSession::sendAudioFrame(const QByteArray& frame) {
  if (!connected() || !audio_streaming_active_ || source_ == Source::Can ||
      frame.size() != AUDIO_FRAME_LINE_SIZE ||
      frame.at(0) != static_cast<char>(AUDIO_FRAME_PREFIX)) {
    return false;
  }
  if (source_ == Source::Serial) {
    // 串口待发队列超过水位时暂停入队，待 bytesWritten 回落后通过
    // audioTxReady() 立即唤醒补帧。
    if (port_.bytesToWrite() > kAudioTxMaxBytesToWrite) {
      audio_tx_backpressured_ = true;
      return false;
    }
    audio_tx_backpressured_ = false;
    return port_.write(frame) == frame.size();
  }
  AudioStreamFrame decoded{};
  if (!AudioFrame_Decode(frame.constData(), static_cast<size_t>(frame.size()),
                         &decoded) ||
      !simulated_audio_.active) {
    return false;
  }
  if (simulated_audio_.buffered + decoded.count <= 1024.0) {
    simulated_audio_.buffered += decoded.count;
    ++simulated_audio_.rx_packets;
    simulated_audio_.last_seq = decoded.seq;
    simulated_audio_.in_underrun = false;
    if ((decoded.flags & AUDIO_FRAME_FLAG_EOF) != 0U) {
      simulated_audio_.eof_received = true;
    }
  } else {
    ++simulated_audio_.drops;
  }
  if (!simulated_audio_timer_.isActive()) {
    simulated_audio_.last_tick_ms = can_clock_.elapsed();
    simulated_audio_timer_.start();
  }
  return true;
}

bool SerialSession::refreshToneStatus(bool includeParameters,
                                      bool includeIdentity) {
  const bool readInfo = includeIdentity || includeParameters;
  if (!connected() || busy_ || (!readInfo && !supportsTone())) {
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
  const bool validTone =
      parts.value(0) == u"tone"_s &&
      ((parts.size() == 2 && parts[1] == u"stop"_s) ||
       (parts.size() == 4 && parts[1] == u"play"_s) ||
       (parts.size() == 5 && parts[1] != u"stop"_s && parts[1] != u"play"_s));
  const bool validAudio = parts.value(0) == u"audio"_s &&
                          ((parts.size() == 2 && (parts[1] == u"stop"_s ||
                                                  parts[1] == u"status"_s)) ||
                           (parts.size() >= 4 && parts.size() <= 6 &&
                            parts[1] == u"start"_s && source_ != Source::Can));
  if (!supportsTone() || (!validTone && !validAudio)) {
    return false;
  }
  return startCommand(Command::Tone, command, kWireTimeoutMs);
}

bool SerialSession::startCommand(Command kind, const QString& command,
                                 int timeoutMs) {
  if (!connected() || busy_ || !IsValidRawCommand(command)) {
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
  if (!audio_streaming_active_) {
    buffer_.clear();
  }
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
    QByteArray payload(8, '\0');
    payload[0] = static_cast<char>(CAN_ESTOP);
    return can_transport_->writeFrame(device::CanFrame::makeFd(
        static_cast<std::uint32_t>(0x200 + can_endpoint_.node),
        std::move(payload)));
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

void SerialSession::sendNext() {
  if (pending_.isEmpty()) {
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
  // 单条原始命令及 info/status、telemetry、stream、get
  // 均按原样发送；其余动作加 ready 前缀。
  const QString command = command_ != Command::None || awaiting_ == u"info"_s ||
                                  awaiting_ == u"status"_s ||
                                  awaiting_.startsWith(u"get "_s) ||
                                  awaiting_.startsWith(u"telemetry "_s) ||
                                  awaiting_.startsWith(u"stream "_s)
                              ? awaiting_
                              : u"ready "_s + awaiting_;
  if (!audio_streaming_active_) {
    buffer_.clear();
  }
  timeout_.start(command_ != Command::None ? command_timeout_ms_
                                           : kWireTimeoutMs);
  if (source_ == Source::Serial) {
    // 普通查询丢弃旧应答，避免残留行错位。
    port_.readAll();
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
  // 模拟应答拆成两段精确短延迟送达，既覆盖按行重组路径，又避免模拟点击等待过长。
  QTimer::singleShot(1, Qt::PreciseTimer, this,
                     [this, generation, piece = frame.left(middle)] {
                       if (generation == generation_) {
                         receive(piece);
                       }
                     });
  QTimer::singleShot(2, Qt::PreciseTimer, this,
                     [this, generation, piece = frame.mid(middle)] {
                       if (generation == generation_) {
                         receive(piece);
                       }
                     });
}

void SerialSession::receive(const QByteArray& bytes) {
  if (awaiting_.isEmpty() && !audio_streaming_active_) {
    return;
  }
  buffer_ += bytes;
  qsizetype end = buffer_.indexOf('\n');
  while (end >= 0) {
    if (end > kMaxReplyBytes) { fail(u"串口返回超过协议长度。"_s); return; }
    const auto line = buffer_.left(end).trimmed();
    buffer_.remove(0, end + 1);
    if (line.startsWith(static_cast<char>(AUDIO_FEEDBACK_PREFIX))) {
      AudioFeedback fb{};
      if (AudioFeedback_Decode(line.constData(),
                               static_cast<size_t>(line.size()), &fb)) {
        emit audioFeedbackReceived(fb);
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
    if (document.isObject() && Matches(awaiting_, document.object())) {
      timeout_.stop();
      const auto action = awaiting_;
      awaiting_.clear();
      const auto generation = generation_;
      const auto object = document.object();
      if (action == u"info"_s && object.value(u"ok"_s).toBool()) {
        const bool v5 = object.value(u"fw"_s).toInt() >= 5;
        const auto audioFlag = object.value(u"audio"_s);
        tone_supported_ = v5 && (!audioFlag.isBool() || audioFlag.toBool());
        if ((refreshing_ || checking_tone_identity_) && supportsTone()) {
          pending_.append(u"tone"_s);
          if (reading_tone_parameters_) {
            for (const auto& key : kToneParameters) {
              pending_.append(u"get "_s + key);
            }
          }
        }
        if (refreshing_ && v5 && !pending_.contains(u"impedance"_s)) {
          pending_.append(u"impedance"_s);
        }
        if (refreshing_ && object.value(u"fw"_s).toInt() >= 6 &&
            !pending_.contains(u"encoder_refine"_s)) {
          pending_.append(u"encoder_refine"_s);
        }
        if (source_ == Source::Serial && !checking_tone_identity_ && v5 &&
            !uart_stream_cleared_) {
          // 若此前试转异常断连未能关流，首次识别 fw>=5 板卡后清理残留流。
          uart_stream_cleared_ = true;
          pending_.prepend(u"stream off"_s);
        }
      }
      if (reading_tone_parameters_ && action.startsWith(u"get "_s)) {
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
  std::uint8_t txFrame[ISOTP_MAX_FRAME_SIZE];
  std::uint8_t txLen = 0;
  const bool fdMode = can_transport_->isFd();
  while (IsoTp_NextTxFrame(&can_isotp_, now, txFrame, &txLen)) {
    const auto id = static_cast<std::uint32_t>(0x300 + can_endpoint_.node);
    const QByteArray body(reinterpret_cast<const char*>(txFrame), txLen);
    const device::CanFrame out = fdMode
                                     ? device::CanFrame::makeFd(id, body)
                                     : device::CanFrame::makeClassic(id, body);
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
  const bool fdMode = can_transport_->isFd();
  const int frameMax = fdMode ? ISOTP_MAX_FRAME_SIZE : ISOTP_CLASSIC_FRAME_SIZE;
  device::CanFrame frame;
  while (can_transport_ && can_transport_->framesAvailable() > 0 &&
         can_transport_->readFrame(frame)) {
    if (frame.id != replyId) {
      continue;
    }
    if (!frame.isStandardData(fdMode) || frame.payload.isEmpty() ||
        frame.payload.size() > frameMax) {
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
      simulated_audio_.active = false;
      simulated_audio_timer_.stop();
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
  } else if (task == "cal.deadtime") {
    ram["deadtime_comp_v"] = .025;
  } else if (task == "cal.identify" || task == "cal.identify-no-loop") {
    ram["torque_constant_nm_per_a"] = .0362;
    ram["friction_positive_nm"] = .00063;
    ram["friction_negative_nm"] = .00061;
    ram["inertia_kg_m2"] = .0000184;
    if (task == "cal.identify") {
      ram["velocity_kp"] = .005;
      ram["velocity_ki"] = .20;
      ram["back_emf_feedforward_enabled"] = 1;
      if (!(ram["torque_limit_nm"].toDouble() > 0))
        ram["torque_limit_nm"] = .1;
      if (!(ram["velocity_limit_turns_s"].toDouble() > 0))
        ram["velocity_limit_turns_s"] = 20.0;
      if (!(ram["pll_filter_hz"].toDouble() > 0)) ram["pll_filter_hz"] = 350.0;
      if (!(ram["cascade_position_kp"].toDouble() > 0))
        ram["cascade_position_kp"] = 10.0;
      if (!(ram["position_kp"].toDouble() > 0)) ram["position_kp"] = 2.0;
    }
  } else if (task == "cal.commutation" || task == "cal.encoder-basic" ||
             task == "cal.encoder" || task == "cal.encoder-refine" ||
             task == "algorithm.cogging-calibration") {
    const bool cogging = task == "algorithm.cogging-calibration";
    const bool refine = task == "cal.encoder-refine";
    const bool encoder =
        task == "cal.encoder-basic" || task == "cal.encoder" || refine;
    if (!cogging && !refine) {
      ram["commutation_calibrated"] = 1;
      ram["direction"] = -1;
      ram["electrical_offset_rad"] = -.1093;
      ram["encoder_correction_enabled"] = int(encoder);
    } else if (refine) {
      ram["encoder_correction_enabled"] = 1;
    }
    ram["cogging_enabled"] = int(cogging);
    if (encoder || cogging) {
      ram[encoder ? "encoder_correction_scale_turns" : "cogging_scale_a"] =
          encoder ? .0006 : .042;
      QJsonArray nodes;
      for (int i = 0; i < 256; ++i) {
        const double angle = 2 * std::acos(-1.0) * i / 256;
        const double value = encoder
                                 ? 127 * (.82 * std::sin(2 * angle - .5) +
                                          .12 * std::sin(angle + .8) +
                                          .06 * std::sin(4 * angle + .2))
                                 : 32767 * (.78 * std::sin(7 * angle) +
                                            .22 * std::sin(14 * angle + .5));
        nodes.append(int(std::round(value)));
      }
      simulated_tables_[encoder ? "encoder_correction" : "cogging"] = nodes;
    }
  }
}

bool SerialSession::simulatedToneActive() const {
  if (simulated_audio_.active) {
    return true;
  }
  const auto now = can_clock_.elapsed();
  return std::any_of(
      simulated_tones_.begin(), simulated_tones_.end(),
      [now](const SimulatedTone& tone) { return tone.ends_at > now; });
}

void SerialSession::stepSimulatedAudio() {
  if (!simulated_audio_.active) {
    simulated_audio_timer_.stop();
    return;
  }
  const auto now = can_clock_.elapsed();
  const auto elapsedMs =
      std::max<qint64>(0, now - simulated_audio_.last_tick_ms);
  simulated_audio_.last_tick_ms = now;
  if (simulated_audio_.buffered >= 256.0 ||
      (simulated_audio_.eof_received && simulated_audio_.buffered > 0.0)) {
    simulated_audio_.started_playing = true;
  }
  bool eofFinished = false;
  if (simulated_audio_.started_playing) {
    const double consumed =
        simulated_audio_.sample_hz * (static_cast<double>(elapsedMs) / 1000.0);
    if (simulated_audio_.buffered > consumed) {
      simulated_audio_.buffered -= consumed;
      simulated_audio_.in_underrun = false;
    } else if (simulated_audio_.eof_received) {
      // 收到末帧后自然播完停播，不计欠载。
      simulated_audio_.buffered = 0.0;
      simulated_audio_.active = false;
      simulated_audio_timer_.stop();
      eofFinished = true;
    } else {
      if (!simulated_audio_.in_underrun && simulated_audio_.buffered > 0.0) {
        ++simulated_audio_.underruns;
        simulated_audio_.in_underrun = true;
      }
      simulated_audio_.buffered = 0.0;
    }
  }
  AudioFeedback fb{};
  fb.buffered_samples = static_cast<std::uint16_t>(
      std::clamp(std::lround(simulated_audio_.buffered), 0L, 1024L));
  fb.capacity_samples = 1024U;
  fb.last_seq = simulated_audio_.last_seq;
  fb.rx_packets = simulated_audio_.rx_packets;
  fb.underruns = simulated_audio_.underruns;
  fb.drops = simulated_audio_.drops;
  fb.state = eofFinished
                 ? AUDIO_STREAM_IDLE
                 : (simulated_audio_.started_playing ? AUDIO_STREAM_PLAYING
                                                     : AUDIO_STREAM_PRIMING);
  fb.flags = (eofFinished ? 0U : AUDIO_FB_FLAG_ACTIVE) |
             (simulated_audio_.d_axis ? AUDIO_FB_FLAG_D_AXIS : 0U);
  fb.rms_gain_q12 = 4096U;
  emit audioFeedbackReceived(fb);
}

QJsonObject SerialSession::simulatedToneCommand(const QString& command) {
  const auto args = command.trimmed().split(u' ', Qt::SkipEmptyParts);
  const auto now = can_clock_.elapsed();
  constexpr int release_ms = 2;
  const auto reject = [](const QString& reason) {
    return QJsonObject{{u"ok"_s, false}, {u"error"_s, reason}};
  };
  if (args[0] == u"audio"_s) {
    if (args[1] == u"stop"_s) {
      simulated_audio_.active = false;
      simulated_audio_.buffered = 0.0;
      simulated_audio_timer_.stop();
      return {{u"ok"_s, true}};
    }
    if (args[1] == u"status"_s) {
      return {{u"ok"_s, true},
              {u"active"_s, simulated_audio_.active ? 1 : 0},
              {u"state"_s, simulated_audio_.active ? u"playing"_s : u"idle"_s},
              {u"axis"_s, simulated_audio_.d_axis ? u"d"_s : u"q"_s},
              {u"buffered"_s, static_cast<int>(simulated_audio_.buffered)},
              {u"capacity"_s, 1024},
              {u"last_seq"_s, static_cast<int>(simulated_audio_.last_seq)},
              {u"rx_packets"_s, static_cast<int>(simulated_audio_.rx_packets)},
              {u"underruns"_s, static_cast<int>(simulated_audio_.underruns)},
              {u"drops"_s, static_cast<int>(simulated_audio_.drops)}};
    }
  }
  if (args[0] == u"tone"_s && args[1] == u"stop"_s) {
    for (auto& tone : simulated_tones_) {
      tone.ends_at = std::min(tone.ends_at, now + release_ms);
    }
    return {{u"ok"_s, true}};
  }
  const auto ready = fixture(u"tone"_s);
  if (!ready.value(u"ready"_s).toBool()) {
    return reject(ready.value(u"reason"_s).toString());
  }

  const auto p = simulated_parameters_.value(source_);
  const double resistance = p.value(u"phase_resistance_ohm"_s).toDouble();
  const double inductance = p.value(u"phase_inductance_h"_s).toDouble();
  const auto budget = phasechord::ComputeAudioBudget<double>(
      {p.value(u"bus_voltage_v"_s).toDouble(),
       p.value(u"min_duty"_s).toDouble(),
       p.value(u"deadtime_comp_v"_s).toDouble(),
       p.value(u"current_limit_a"_s).toDouble(),
       p.value(u"trip_current_a"_s).toDouble()},
      true);
  const auto ripple = [resistance, inductance](double hz, double v) {
    return phasechord::EstimateAudioRippleA<double>(hz, v, resistance,
                                                    inductance);
  };
  const auto checkBudget = [&](double extra_v, double extra_a,
                               int skip_channel) -> QString {
    double total_v = extra_v;
    double total_a = extra_a;
    if (simulated_audio_.active) {
      total_v += simulated_audio_.volts;
      total_a += ripple(simulated_audio_.min_hz, simulated_audio_.volts);
    }
    for (int index = 0; index < static_cast<int>(simulated_tones_.size());
         ++index) {
      const auto& tone = simulated_tones_[index];
      if (index != skip_channel && tone.ends_at > now) {
        total_v += tone.volts;
        total_a += ripple(tone.hz, tone.volts);
      }
    }
    if (!(total_v <= budget.max_volts)) {
      return u"tone_voltage"_s;
    }
    return total_a <= budget.max_ripple_a ? QString{} : u"tone_current"_s;
  };

  if (args[0] == u"audio"_s) {
    const double pwmHz = p.value(u"pwm_hz"_s).toDouble();
    const double sampleHz = args[2].toDouble();
    const double volts = args[3].toDouble();
    const bool dAxis = args.size() >= 5 && args[4] == u"d"_s;
    const double minHz = args.size() >= 6 ? args[5].toDouble() : 150.0;
    if (!(sampleHz >= 4000.0 && sampleHz <= pwmHz)) {
      return reject(u"audio_sample_rate"_s);
    }
    if (!(minHz >= 100.0 && minHz <= pwmHz / 4.0)) {
      return reject(u"audio_frequency"_s);
    }
    if (!(volts > 0.0)) {
      return reject(u"tone_voltage"_s);
    }
    if (const auto reason = checkBudget(volts, ripple(minHz, volts), -1);
        !reason.isEmpty()) {
      return reject(reason);
    }
    simulated_audio_ = {};
    simulated_audio_.active = true;
    simulated_audio_.d_axis = dAxis;
    simulated_audio_.sample_hz = sampleHz;
    simulated_audio_.volts = volts;
    simulated_audio_.min_hz = minHz;
    simulated_audio_.last_tick_ms = now;
    return {{u"ok"_s, true},
            {u"audio"_s, QJsonObject{{u"sample_hz"_s, sampleHz},
                                     {u"v"_s, volts},
                                     {u"axis"_s, dAxis ? u"d"_s : u"q"_s},
                                     {u"min_hz"_s, minHz},
                                     {u"capacity"_s, 1024},
                                     {u"prime"_s, 256},
                                     {u"ripple_a"_s, ripple(minHz, volts)}}}};
  }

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
    if (!(volts > 0.0)) {
      return u"tone_voltage"_s;
    }
    const auto& current = simulated_tones_[channel];
    const auto peak =
        current.ends_at > now ? std::max(volts, current.volts) : volts;
    return checkBudget(peak, ripple(hz, peak), channel);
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
            {"fw", 6},
            {"device_id", 0x10000468},
            {"build_revision", "simulation-only"},
            {"board_uid", "002900343147501832373433"},
            {"tick_hz", 170000000},
            {"audio", true}};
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
  const bool refine = action == "encoder_refine";
  const bool closed =
      (!calibration && !open_loop) || action == "cogging" || refine;
  const bool position = action == "position" || action == "cogging" || refine;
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
  else if (position && p["outer_loop_mode"].toInt() != 1 &&
           p["position_kp"].toDouble() <= 0 &&
           p["velocity_kp"].toDouble() <= 0)
    reason = "position_kp";
  else if ((action == "cogging" || refine) &&
           p["outer_loop_mode"].toInt() == 1 &&
           p["cascade_position_kp"].toDouble() <= 0)
    reason = "cascade_position_kp";
  else if ((action == "cogging" || refine) &&
           p["outer_loop_mode"].toInt() == 1 &&
           (!(p["trajectory_velocity_turns_s"].toDouble() > 0.0) ||
            !(static_cast<float>(p["trajectory_velocity_turns_s"].toDouble()) <
              static_cast<float>(p["velocity_limit_turns_s"].toDouble()))))
    reason = "trajectory_velocity_turns_s";
  else if (position && p["outer_loop_mode"].toInt() == 0 &&
           p["position_kp"].toDouble() <= 0)
    reason = "position_kp";
  else if (calibration && !refine &&
           p["calibration_voltage_v"].toDouble() >
               (1.0 - 2.0 * p["min_duty"].toDouble()) *
                   p["bus_voltage_v"].toDouble() / std::sqrt(3.0))
    reason = "calibration_voltage_headroom";
  else if (calibration && p["calibration_current_a"].toDouble() <= 0)
    reason = "calibration_current";
  else if (calibration && p["calibration_settle_s"].toDouble() <= 0)
    reason = "calibration_settle";
  else if (calibration && action != "cogging" && !refine &&
           p["calibration_voltage_v"].toDouble() <= 0)
    reason = "calibration_voltage";
  else if (refine && p["pll_filter_hz"].toDouble() <= 0)
    reason = "pll_filter_hz";
  else if ((action == "commutation" || action == "encoder" ||
            action == "cogging") &&
           p["calibration_speed_turns_s"].toDouble() <= 0)
    reason = "calibration_speed";
  else if (action == "cogging" && p["calibration_speed_turns_s"].toDouble() >=
                                      p["velocity_limit_turns_s"].toDouble())
    reason = "calibration_speed";
  else
    reason = "ready";
  return {{"ok", true},
          {"action", action},
          {"ready", reason == "ready"},
          {"reason", reason}};
}
