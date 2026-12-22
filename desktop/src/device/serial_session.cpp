/** @file serial_session.cpp
 *  @brief 工作台串口和 CAN 管理通道会话。
 */

#include "serial_session.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>
#include <cmath>
#include <utility>

#include "communication/can_protocol.h"

using namespace Qt::StringLiterals;

namespace {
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
    simulated_board_.ensureInitialized();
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
  simulated_board_.resetRuntime();
  simulated_audio_timer_.stop();
  can_pump_.stop();
  timeout_.stop();
  pending_.clear();
  awaiting_.clear();
  lines_.reset();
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
  if (!active && !simulated_board_.audioActive()) {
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
  bool shouldStartTimer = false;
  if (!simulated_board_.ingestAudioFrame(frame, can_clock_.elapsed(),
                                         shouldStartTimer)) {
    return false;
  }
  if (shouldStartTimer && !simulated_audio_timer_.isActive()) {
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
  command_interrupted_ = false;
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
  const bool interrupted = std::exchange(command_interrupted_, false);
  const auto generation = generation_;
  timeout_.stop();
  awaiting_.clear();
  if (!audio_streaming_active_) {
    lines_.reset();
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
    if (interrupted || generation != generation_) {
      emit rawCommandFinished(
          false, {},
          interrupted ? u"命令已被急停打断。"_s : u"设备连接已更改。"_s);
    } else {
      emit rawCommandFinished(ok, reply, error);
    }
  }
}

bool SerialSession::sendEmergencyStop() {
  // 急停应答可能先于正在等待的命令应答；标记在途命令被打断，避免将急停回执错当原命令应答。
  if (command_ == Command::Tone || command_ == Command::Raw) {
    command_interrupted_ = true;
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
    if (written != 7) {
      return false;
    }
    port_.flush();
    return (!port_.bytesToWrite() || port_.waitForBytesWritten(100)) &&
           !port_.bytesToWrite();
  }
  if (source_ == Source::Can) {
    if (!can_transport_ || !can_transport_->isOpen() ||
        can_endpoint_.node < 1 || can_endpoint_.node > 127) {
      return false;
    }
    QByteArray payload(CAN_COMMAND_SIZE, '\0');
    Can_Encode(CAN_ESTOP, 0.0f,
               reinterpret_cast<std::uint8_t*>(payload.data()));
    const auto id =
        static_cast<std::uint32_t>(CAN_COMMAND_ID_BASE + can_endpoint_.node);
    return can_transport_->writeFrame(
        can_transport_->isFd()
            ? device::CanFrame::makeFd(id, std::move(payload))
            : device::CanFrame::makeClassic(id, std::move(payload)));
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
    lines_.reset();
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
  const auto now = can_clock_.elapsed();
  const auto object = command_ == Command::Tone
                          ? simulated_board_.handleToneCommand(command, now)
                          : simulated_board_.reply(awaiting_, now);
  if (command_ == Command::Tone && !simulated_board_.audioActive()) {
    simulated_audio_timer_.stop();
  }
  const auto frame =
      QJsonDocument(object).toJson(QJsonDocument::Compact) + "\r\n";
  const auto middle = frame.size() / 2;
  // 模拟应答短延迟后拆成两段送达，既覆盖按行重组路径，又避免模拟点击等待过长。
  // 两段须共用一个定时器：Windows 的高精度定时器各自独立，分别计时可能乱序，
  // 使应答无法解析、会话超时断开。
  QTimer::singleShot(2, Qt::PreciseTimer, this,
                     [this, generation, frame, middle] {
                       if (generation == generation_) {
                         receive(frame.left(middle));
                         receive(frame.mid(middle));
                       }
                     });
}

void SerialSession::receive(const QByteArray& bytes) {
  if (awaiting_.isEmpty() && !audio_streaming_active_) {
    return;
  }
  using phasechord::SerialLineKind;
  for (const char byte : bytes) {
    const auto record = lines_.push(byte);
    if (!record || record->kind == SerialLineKind::kStream) {
      continue;
    }
    if (record->kind == SerialLineKind::kOverflow) {
      fail(u"串口返回超过协议长度。"_s);
      return;
    }
    // 下面的信号处理器可能重入本函数，先把行从解析器缓冲里拷出来。
    const auto line = QByteArray(record->text.data(),
                                 static_cast<qsizetype>(record->text.size()))
                          .trimmed();
    const auto generation = generation_;
    if (record->kind == SerialLineKind::kAudioFeedback) {
      AudioFeedback fb{};
      if (AudioFeedback_Decode(line.constData(),
                               static_cast<size_t>(line.size()), &fb)) {
        emit audioFeedbackReceived(fb);
      }
      if (generation != generation_) {
        return;
      }
      continue;
    }
    if (awaiting_.isEmpty()) {
      continue;
    }
    if (command_ != Command::None) {
      if (line.isEmpty()) {
        continue;
      }
      const auto document = QJsonDocument::fromJson(line);
      const auto object = document.object();
      const bool valid =
          document.isObject() &&
          (command_ == Command::Raw || object.value(u"ok"_s).isBool());
      finishCommand(valid, valid ? object : QJsonObject{},
                    valid ? QString{} : u"固件返回了无效 JSON 应答。"_s);
      // 推流期间本批剩下的字节里还有水位帧，继续解析；否则一并丢弃。
      if (generation != generation_ || !audio_streaming_active_) {
        return;
      }
      continue;
    }
    const auto document = QJsonDocument::fromJson(line);
    if (document.isObject() && Matches(awaiting_, document.object())) {
      timeout_.stop();
      const auto action = awaiting_;
      awaiting_.clear();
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
  }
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
    const auto id = static_cast<std::uint32_t>(CAN_MGMT_COMMAND_ID_BASE +
                                               can_endpoint_.node);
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
  const auto replyId =
      static_cast<std::uint32_t>(CAN_MGMT_REPLY_ID_BASE + can_endpoint_.node);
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
  return IsSimulated(source_) ? simulated_board_.snapshot() : QJsonObject{};
}
QJsonObject SerialSession::simulatedSavedSnapshot() const {
  return IsSimulated(source_) ? simulated_board_.savedSnapshot()
                              : QJsonObject{};
}
bool SerialSession::rebootSimulatedConfiguration() {
  return IsSimulated(source_) && simulated_board_.rebootFromFlash();
}
QJsonObject SerialSession::simulatedReply(const QString& action) const {
  return IsSimulated(source_)
             ? simulated_board_.reply(action, can_clock_.elapsed())
             : QJsonObject{};
}
void SerialSession::setSimulatedEmergencyStop(bool latched) {
  if (!IsSimulated(source_)) {
    return;
  }
  simulated_board_.setEmergencyStop(latched);
  if (latched) {
    simulated_audio_timer_.stop();
  }
}
void SerialSession::setSimulatedPositionReferenceValid(bool valid) {
  if (IsSimulated(source_)) {
    simulated_board_.setPositionReferenceValid(valid);
  }
}
void SerialSession::applySimulatedParameters(const QJsonObject& values) {
  if (IsSimulated(source_)) {
    simulated_board_.applyParameters(values);
  }
}
void SerialSession::applySimulatedAction(const QString& task,
                                         const QJsonObject& options) {
  if (IsSimulated(source_)) {
    simulated_board_.applyAction(task, options);
  }
}
void SerialSession::stepSimulatedAudio() {
  AudioFeedback fb{};
  bool stopped = false;
  const bool emitFeedback =
      simulated_board_.stepAudio(can_clock_.elapsed(), fb, stopped);
  if (stopped) {
    simulated_audio_timer_.stop();
  }
  if (emitFeedback) {
    emit audioFeedbackReceived(fb);
  }
}
