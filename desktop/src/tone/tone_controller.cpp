/** @file tone_controller.cpp
 *  @brief 音频预算计算、受理队列及设备状态核对。
 */

#include "tone/tone_controller.hpp"

#include <QDateTime>
#include <QFileInfo>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <utility>

#include "device/serial_session.hpp"
#include "motor/audio_budget.hpp"
#include "motor/tone_sequence.hpp"

using namespace Qt::StringLiterals;

namespace {

constexpr int kReleaseMs = 2;
constexpr int kPollMs = 250;

bool flag(QJsonValue value) { return value.toBool() || value.toInt() == 1; }

bool zeroFlag(const QJsonValue& value) {
  return value == QJsonValue(false) || value == QJsonValue(0);
}

QString reasonFor(const QJsonObject& object) {
  return object["reason"_L1].toString(object["error"_L1].toString());
}

bool canInject(const QString& state) {
  return state == "idle"_L1 || state == "current"_L1 ||
         state == "position"_L1 || state == "tone"_L1;
}

ToneController::Check rejected(const QString& code, const QString& message) {
  ToneController::Check result;
  result.code = code;
  result.message = message;
  return result;
}

QString number(double value) { return QString::number(value, 'g', 9); }

}  // namespace

ToneController::ToneController(SerialSession* session, QObject* parent)
    : QObject(parent), session_(session) {
  clock_.start();
  timer_.setInterval(25);
  connect(&timer_, &QTimer::timeout, this, &ToneController::advance);
  audioPumpTimer_.setTimerType(Qt::PreciseTimer);
  audioPumpTimer_.setInterval(2);
  connect(&audioPumpTimer_, &QTimer::timeout, this,
          &ToneController::pumpAudioFrames);
  connect(session_, &SerialSession::audioFeedbackReceived, this,
          &ToneController::onAudioFeedback);
  connect(session_, &SerialSession::audioTxReady, this,
          &ToneController::pumpAudioFrames);
  connect(session_, &SerialSession::reply, this, &ToneController::readReply);
  connect(session_, &SerialSession::toneCommandFinished, this,
          &ToneController::finished);
  connect(session_, &SerialSession::toneParametersRead, this,
          [this](const QJsonObject& parameters) {
            parameters_ = parameters;
            emitFullChanged();
          });
  connect(session_, &SerialSession::busyChanged, this, [this](bool busy) {
    if (busy) {
      identityReadForStatus_ = false;
      emitFullChanged();
    } else {
      QTimer::singleShot(0, this, &ToneController::advance);
    }
  });
  connect(session_, &SerialSession::disconnected, this,
          [this] { deviceChanged(); });
  deviceChanged();
}

ToneController::~ToneController() {
  if (streamPrepCancel_) {
    *streamPrepCancel_ = true;
    streamPrepCancel_.reset();
  }
  streamPreparing_ = false;
  ++streamPrepGeneration_;
  const auto threads = std::move(streamPrepThreads_);
  streamPrepThreads_.clear();
  for (QThread* thread : threads) {
    if (thread == nullptr) continue;
    thread->disconnect(this);
    thread->disconnect(thread);
    thread->wait();
    delete thread;
  }
}

void ToneController::deviceChanged() {
  QString target;
  if (session_->connected()) {
    target = session_->source() == SerialSession::Source::Calibrated
                 ? u"simulated"_s
                 : QString::number(static_cast<int>(session_->source())) +
                       "/"_L1 + session_->targetDisplayName();
  }
  if (target == target_) return;

  if (snapshot().localOutputLocked && !target_.isEmpty()) {
    markUnknown({});
  }
  lostUnidentifiedOutput_ |= unidentifiedOutput_;
  unidentifiedOutput_ = false;
  identityReadForStatus_ = verifiedQuiet_ = false;
  target_ = target;
  info_ = {};
  status_ = {};
  ready_ = {};
  parameters_ = {};
  pending_ = Request::None;
  queuedNotes_.clear();
  stopQueued_ = verifyQueued_ = verifying_ = superseded_ = confirmingStop_ =
      streamStopQueued_ = false;
  cancelAudioStreamPrep();
  stopLocalAudioStream();
  clearPlayback();
  awaitingPlaybackStatus_ = false;
  discardStatusUntilQuery_ = false;
  tracks_ = {};
  lastCommand_.clear();
  message_.clear();
  if (session_->connected() &&
      session_->source() == SerialSession::Source::Calibrated) {
    info_ = session_->simulatedReply(u"info"_s);
    readStatus(session_->simulatedReply(u"status"_s));
    ready_ = session_->simulatedReply(u"tone"_s);
    parameters_ = session_->simulatedSnapshot()["parameters"_L1].toObject();
  }
  emitFullChanged();
}

void ToneController::updateDevice(const QJsonObject& info,
                                  const QJsonObject& status,
                                  const QJsonObject& ready,
                                  const QJsonObject& parameters) {
  deviceChanged();
  if (!session_->connected()) return;
  if (!info.isEmpty()) readInfo(info);
  if (!parameters.isEmpty()) parameters_ = parameters;
  if (!ready.isEmpty()) ready_ = ready;
  if (!status.isEmpty() && status != status_) readStatus(status);
  emitFullChanged();
}

void ToneController::setExternalBlocked(bool blocked) {
  if (externallyBlocked_ == blocked) return;
  externallyBlocked_ = blocked;
  if (blocked) {
    queuedNotes_.clear();
    cancelAudioStreamPrep();
  }
  emitFullChanged();
}

void ToneController::externalStop() {
  cancelAudioStreamPrep();
  if (!snapshot().localOutputLocked) return;
  queuedNotes_.clear();
  stopQueued_ = false;
  streamStopQueued_ = false;
  stopLocalAudioStream();
  superseded_ = pending_ != Request::None;
  discardStatusUntilQuery_ = true;
  markUnknown(u"收到外部停机请求，等待读回音频状态。"_s);
  nextPoll_ = clock_.elapsed() + kReleaseMs;
  verifyQueued_ = true;
  timer_.start();
  emitFullChanged();
}

bool ToneController::emergencyStop() {
  deviceChanged();
  externalStop();
  const bool sent = session_->sendEmergencyStop();
  if (sent) {
    message_ = u"急停指令已写出，等待状态核对。"_s;
    reconcile();
  } else {
    message_ = u"急停指令未能写出，请立即断电并核对。"_s;
  }
  emitFullChanged();
  return sent;
}

QString ToneController::currentBoardKey() const {
  const auto uid = info_["board_uid"_L1].toString();
  if (uid.isEmpty()) return {};
  return target_ == "simulated"_L1 ? "simulated/"_L1 + uid : uid;
}

ToneController::Snapshot ToneController::snapshot() const {
  Snapshot snap;
  snap.connected = session_->connected();
  snap.can = session_->source() == SerialSession::Source::Can;
  snap.simulated = session_->source() == SerialSession::Source::Calibrated;
  const auto audioFlag = info_["audio"_L1];
  snap.supported = info_["fw"_L1].toInt() >= 5 &&
                   (!audioFlag.isBool() || audioFlag.toBool());
  snap.audioStreamSupported =
      snap.supported && session_->source() != SerialSession::Source::Can;
  snap.melodySupported = snap.supported;
  snap.canStop = snap.connected && session_->supportsTone() &&
                 pending_ != Request::Stop && !stopQueued_;
  snap.busy = externallyBlocked_ || session_->busy() ||
              pending_ != Request::None || !queuedNotes_.isEmpty() ||
              stopQueued_ || verifyQueued_ || verifying_ || streamPreparing_;
  const bool unknownCurrent =
      unidentifiedOutput_ || unknownBoards_.contains(currentBoardKey());
  snap.unknown = unknownCurrent ||
                 ((lostUnidentifiedOutput_ || !unknownBoards_.isEmpty()) &&
                  !verifiedQuiet_);
  snap.axisState = status_["state"_L1].toString();
  snap.reportedActive = flag(status_["tone"_L1]) || snap.axisState == "tone"_L1;
  snap.ready = flag(ready_["ready"_L1]) && canInject(snap.axisState);
  snap.reason = reasonFor(ready_);
  snap.message = message_;
  if (snap.unknown && !unknownCurrent) {
    snap.message = lostUnidentifiedOutput_
                       ? u"曾有板卡失联且未取得 UID，请独立断电核对。"_s
                       : u"仍有板卡音频状态未知，请重连原板核对。"_s;
  }
  snap.lastCommand = lastCommand_;

  const double pwm = status_["pwm_hz"_L1].toDouble();
  const double vbus = parameters_["bus_voltage_v"_L1].toDouble();
  const double minDuty = parameters_["min_duty"_L1].toDouble(-1);
  const double compensation = parameters_["deadtime_comp_v"_L1].toDouble(-1);
  const double resistance = parameters_["phase_resistance_ohm"_L1].toDouble();
  const double inductance = parameters_["phase_inductance_h"_L1].toDouble();
  const double currentLimit = parameters_["current_limit_a"_L1].toDouble(-1);
  const double tripCurrent = parameters_["trip_current_a"_L1].toDouble();
  const double polePairs = parameters_["pole_pairs"_L1].toDouble();
  const bool positionValid = flag(status_["position_valid"_L1]);
  snap.parametersKnown = pwm > 0 && vbus > 0 && minDuty >= 0 &&
                         compensation >= 0 && resistance > 0 &&
                         inductance > 0 && currentLimit >= 0 &&
                         tripCurrent > 0 && polePairs > 0 &&
                         (!positionValid || status_["velocity"_L1].isDouble());
  snap.pwmHz = pwm;
  snap.maxHz = pwm * 0.25;
  snap.bandwidthHz = parameters_["current_bandwidth_hz"_L1].toDouble();
  const bool idleExclusive =
      snap.axisState == "idle"_L1 || snap.axisState == "tone"_L1;
  const auto budget = phasechord::ComputeAudioBudget<double>(
      {vbus, minDuty, compensation, currentLimit, tripCurrent}, idleExclusive);
  snap.idleBudget = budget.idle_exclusive;
  snap.maxVolts = budget.max_volts;
  snap.rippleLimitA = budget.max_ripple_a;
  snap.quantFloorV = pwm > 0 ? vbus / (4250. * 20000. / pwm) : 0;
  snap.electricalHz =
      positionValid ? std::abs(status_["velocity"_L1].toDouble()) * polePairs
                    : 0;

  const auto now = clock_.elapsed();
  for (size_t i = 0; i < tracks_.size(); ++i) {
    const auto& track = tracks_[i];
    auto& channel = snap.channels[i];
    channel = track.channel;
    channel.active = track.endsAt > now;
    channel.releasing = channel.active && track.endsAt - now <= kReleaseMs;
    channel.remainingMs =
        channel.active ? static_cast<int>(track.endsAt - now) : 0;
    if (channel.active) {
      const double volts = now < track.transitionUntil ? track.transitionVolts
                                                       : channel.note.volts;
      channel.budgetVolts = volts;
      snap.activeVolts += volts;
      snap.activeRippleA += estimate(channel.note.hz, volts, snap.electricalHz);
    }
  }
  if (!melody_.isEmpty()) {
    auto elapsed = now - melodyStart_;
    for (qsizetype i = 0; i < melodyNotes_.size(); ++i) {
      const auto& note = melodyNotes_[i];
      const bool last = i + 1 == melodyNotes_.size();
      const int remaining = note.durationMs + (last ? kReleaseMs : 0);
      if (elapsed < remaining) {
        const auto& first = snap.channels[0];
        snap.activeVolts -= first.active ? first.budgetVolts : 0;
        snap.activeRippleA -=
            first.active
                ? estimate(first.note.hz, first.budgetVolts, snap.electricalHz)
                : 0;
        const double ripple = estimate(note.hz, note.volts, snap.electricalHz);
        snap.channels[0] = {note,   remaining - static_cast<int>(elapsed),
                            ripple, note.volts,
                            true,   elapsed >= note.durationMs,
                            false};
        snap.activeVolts += note.volts;
        snap.activeRippleA += ripple;
        snap.melodyId = melody_;
        snap.melodyStep = static_cast<int>(i);
        break;
      }
      elapsed -= note.durationMs;
    }
  }
  if (streamActive_) {
    const double streamRipple =
        estimate(streamConfig_.minHz, streamConfig_.volts, snap.electricalHz);
    snap.activeVolts += streamConfig_.volts;
    snap.activeRippleA += streamRipple;
    auto& st = snap.stream;
    st.active = true;
    st.priming =
        streamHasFeedback_ && streamFeedback_.state == AUDIO_STREAM_PRIMING;
    st.playing =
        streamHasFeedback_ && streamFeedback_.state == AUDIO_STREAM_PLAYING;
    st.releasing =
        streamHasFeedback_ && streamFeedback_.state == AUDIO_STREAM_RELEASING;
    st.draining = !streamSending_;
    st.dAxis = streamConfig_.dAxis;
    st.thermalLimited =
        streamHasFeedback_ &&
        (streamFeedback_.flags & AUDIO_FB_FLAG_THERMAL_LIMITED) != 0U;
    st.voltageLimited =
        streamHasFeedback_ &&
        (streamFeedback_.flags & AUDIO_FB_FLAG_VOLTAGE_LIMITED) != 0U;
    st.fileName = QFileInfo(streamConfig_.filePath).fileName();
    st.totalDurationS =
        streamPacketizer_ ? streamPacketizer_->durationS() : 0.0;
    st.elapsedS = streamConfig_.sampleRateHz > 0
                      ? static_cast<double>(streamAckedSamples_) /
                            static_cast<double>(streamConfig_.sampleRateHz)
                      : 0.0;
    st.sampleRateHz = streamConfig_.sampleRateHz;
    st.codec = streamConfig_.codec;
    st.streamVolts = streamConfig_.volts;
    st.minHz = streamConfig_.minHz;
    st.rippleA = streamRipple;
    st.thermalScale =
        streamHasFeedback_
            ? static_cast<double>(streamFeedback_.rms_gain_q12) / 4096.0
            : 1.0;
    st.bufferedSamples = streamFeedback_.buffered_samples;
    st.capacitySamples = streamFeedback_.capacity_samples > 0
                             ? streamFeedback_.capacity_samples
                             : streamCapacitySamples_;
    st.rxPackets = streamFeedback_.rx_packets;
    st.underruns = streamFeedback_.underruns;
    st.drops = streamFeedback_.drops;
  } else if (streamPreparing_) {
    auto& st = snap.stream;
    st.preparing = true;
    st.fileName = QFileInfo(streamConfig_.filePath).fileName();
    st.sampleRateHz = streamConfig_.sampleRateHz;
    st.codec = streamConfig_.codec;
    st.dAxis = streamConfig_.dAxis;
    st.streamVolts = streamConfig_.volts;
    st.minHz = streamConfig_.minHz;
  }
  snap.localOutputLocked =
      unknownCurrent || snap.reportedActive || snap.activeVolts > 0 ||
      streamActive_ || pending_ != Request::None || !queuedNotes_.isEmpty() ||
      stopQueued_ || streamStopQueued_ || confirmingStop_ ||
      awaitingPlaybackStatus_;
  snap.outputLocked = snap.localOutputLocked || snap.unknown;
  return snap;
}

ToneController::Check ToneController::preflight(const Snapshot& snap) const {
  if (snap.unknown)
    return rejected(u"unknown"_s, u"音频状态未知，请先停音或核对。"_s);
  if (!snap.connected) return rejected(u"disconnected"_s, u"请先连接设备。"_s);
  if (!snap.supported)
    return rejected(u"tone_unsupported"_s, u"设备未报告音频能力。"_s);
  if (streamPreparing_)
    return rejected(u"busy"_s, u"正在后台解码与预处理音频。"_s);
  if (snap.busy) return rejected(u"busy"_s, u"正在等待设备应答。"_s);
  if (!snap.ready) {
    return rejected(snap.reason.isEmpty() ? u"tone_state"_s : snap.reason,
                    u"设备尚未就绪。"_s);
  }
  if (!snap.parametersKnown || status_["tone"_L1].isUndefined()) {
    return rejected(u"parameters"_s, u"请先读取当前设备的音频预算和状态。"_s);
  }
  return {true, {}, {}, snap.activeVolts, snap.activeRippleA, 0};
}

int ToneController::resolveChannel(const Snapshot& snap, int preferred) {
  if (preferred != -1) return preferred;
  for (size_t i = 0; i < snap.channels.size(); ++i) {
    if (!snap.channels[i].active) return static_cast<int>(i);
  }
  return 0;
}

double ToneController::estimate(double hz, double volts,
                                double electricalHz) const {
  return phasechord::EstimateAudioRippleA<double>(
      hz, volts, parameters_["phase_resistance_ohm"_L1].toDouble(),
      parameters_["phase_inductance_h"_L1].toDouble(), electricalHz);
}

ToneController::Check ToneController::evaluate(const Snapshot& snap,
                                               Note note) const {
  note.channel = resolveChannel(snap, note.channel);
  if (note.channel < 0 ||
      static_cast<size_t>(note.channel) >= snap.channels.size()) {
    return rejected(u"tone_channel"_s, u"通道须为 0 至 3。"_s);
  }
  if (!(note.hz >= 100 && note.hz <= snap.maxHz)) {
    return rejected(u"tone_frequency"_s,
                    u"频率须在 100 Hz 至 PWM/4 范围内。"_s);
  }
  if (note.durationMs < 1 || note.durationMs > 10000) {
    return rejected(u"tone_duration"_s, u"时长须为 1 至 10000 ms。"_s);
  }

  double volts = snap.stream.active ? snap.stream.streamVolts : 0.0;
  double ripple = snap.stream.active ? snap.stream.rippleA : 0.0;
  for (size_t i = 0; i < snap.channels.size(); ++i) {
    const auto& channel = snap.channels[i];
    double amplitude = channel.active ? channel.budgetVolts : 0;
    double hz = channel.note.hz;
    if (i == static_cast<size_t>(note.channel)) {
      amplitude = std::max(amplitude, note.volts);
      hz = note.hz;
    }
    volts += amplitude;
    ripple += estimate(hz, amplitude, snap.electricalHz);
  }
  Check result{true,  {},     {},
               volts, ripple, estimate(note.hz, note.volts, snap.electricalHz)};
  if (!(note.volts > 0 && volts <= snap.maxVolts)) {
    result = rejected(u"tone_voltage"_s, u"音频电压超出相压预算。"_s);
  } else if (!(ripple <= snap.rippleLimitA)) {
    result = rejected(u"tone_current"_s, u"估算纹波超出电流预算。"_s);
  }
  result.totalVolts = volts;
  result.totalRippleA = ripple;
  return result;
}

ToneController::Check ToneController::checkTone(Note note) const {
  return checkTone(note, preview());
}

ToneController::Preview ToneController::preview() const {
  auto snap = snapshot();
  auto check = preflight(snap);
  return {std::move(snap), std::move(check)};
}

ToneController::Check ToneController::checkTone(Note note,
                                                const Preview& preview) const {
  return preview.readiness.ok ? evaluate(preview.state, note)
                              : preview.readiness;
}

ToneController::Check ToneController::checkChord(
    const QList<Note>& notes) const {
  auto snap = snapshot();
  auto result = preflight(snap);
  if (!result.ok) return result;
  if (notes.isEmpty() ||
      notes.size() > static_cast<qsizetype>(snap.channels.size())) {
    return rejected(u"tone_channel"_s, u"和弦须包含 1 至 4 个不同通道。"_s);
  }
  QSet<int> used;
  for (auto note : notes) {
    if (used.contains(note.channel) || note.channel == -1) {
      return rejected(u"tone_channel"_s, u"和弦须为每个音符指定不同通道。"_s);
    }
    result = evaluate(snap, note);
    if (!result.ok) return result;
    used.insert(note.channel);
    auto& channel = snap.channels[note.channel];
    if (channel.active) note.volts = std::max(note.volts, channel.budgetVolts);
    channel.budgetVolts = note.volts;
    channel.note = note;
    channel.active = true;
  }
  return result;
}

QList<ToneController::Note> ToneController::melodyNotes(const QString& id) {
  QList<Note> notes;
  const auto key = id.toLatin1();
  const auto* melody = phasechord::FindToneMelody(key.constData());
  if (melody && id == QString::fromLatin1(melody->name)) {
    for (unsigned i = 0; i < melody->count; ++i) {
      notes.append({0, melody->notes[i].hz, 0, melody->notes[i].ms});
    }
  }
  return notes;
}

ToneController::Check ToneController::checkMelody(const QString& id,
                                                  double volts) const {
  return checkMelody(id, volts, preview());
}

ToneController::Check ToneController::checkMelody(
    const QString& id, double volts, const Preview& preview) const {
  const auto& snap = preview.state;
  auto result = preview.readiness;
  if (!result.ok) return result;
  const auto notes = melodyNotes(id);
  if (notes.isEmpty()) return rejected(u"tone_melody"_s, u"未知内置序列。"_s);
  result.totalVolts = result.totalRippleA = result.worstRippleA = 0;
  for (auto note : notes) {
    note.volts = volts;
    const auto check = evaluate(snap, note);
    if (!check.ok) return check;
    result.totalVolts = std::max(result.totalVolts, check.totalVolts);
    result.totalRippleA = std::max(result.totalRippleA, check.totalRippleA);
    result.worstRippleA = std::max(result.worstRippleA, check.worstRippleA);
  }
  return result;
}

ToneController::Check ToneController::checkAudioStream(
    const AudioStreamConfig& config) const {
  const auto snap = snapshot();
  auto check = preflight(snap);
  if (!check.ok) return check;
  if (!snap.audioStreamSupported) {
    return rejected(
        u"audio_can"_s,
        u"实时音频流当前仅支持 USB 串口连接（CAN FD 暂未接入音频流）。"_s);
  }
  if (streamActive_) {
    return rejected(u"busy"_s, u"已有实时音频流正在播放，请先停止。"_s);
  }
  if (config.filePath.trimmed().isEmpty()) {
    return rejected(u"audio_file"_s, u"请先选择要播放的 WAV 音频文件。"_s);
  }
  const double pwmHz = status_["pwm_hz"_L1].toDouble();
  if (!(config.sampleRateHz >= 4000 && config.sampleRateHz <= pwmHz)) {
    return rejected(u"audio_sample_rate"_s,
                    u"流采样率须在 4000 Hz 至 PWM 频率范围内。"_s);
  }
  const int maxSamples =
      config.codec == AUDIO_CODEC_PCM16
          ? AUDIO_PCM16_MAX_SAMPLES
          : (config.codec == AUDIO_CODEC_PCM8 ? AUDIO_PCM8_MAX_SAMPLES
                                              : AUDIO_ADPCM_MAX_SAMPLES);
  const double wireBitsPerSec = (static_cast<double>(config.sampleRateHz) /
                                 static_cast<double>(maxSamples)) *
                                static_cast<double>(AUDIO_FRAME_LINE_SIZE) *
                                10.0;
  if (wireBitsPerSec > 921600.0 * 0.85) {
    return rejected(
        u"audio_bandwidth"_s,
        u"当前采样率与编码超出 921600 baud 串口安全带宽（请降低采样率或改用 "
        u"ADPCM / PCM-8）。"_s);
  }
  if (!(config.minHz >= 100.0 && config.minHz <= snap.maxHz)) {
    return rejected(u"audio_frequency"_s,
                    u"高通与纹波估算下限须在 100 Hz 至 PWM/4 范围内。"_s);
  }
  const double ripple = estimate(config.minHz, config.volts, snap.electricalHz);
  const double totalVolts = snap.activeVolts + config.volts;
  const double totalRipple = snap.activeRippleA + ripple;
  Check result{true, {}, {}, totalVolts, totalRipple, ripple};
  if (!(config.volts > 0.0 && totalVolts <= snap.maxVolts)) {
    result = rejected(u"tone_voltage"_s, u"音频电压超出相压预算。"_s);
  } else if (!(totalRipple <= snap.rippleLimitA)) {
    result = rejected(u"tone_current"_s, u"估算纹波超出电流预算。"_s);
  }
  result.totalVolts = totalVolts;
  result.totalRippleA = totalRipple;
  result.worstRippleA = ripple;
  return result;
}

void ToneController::cancelAudioStreamPrep(const QString& message) {
  if (!streamPreparing_) return;
  streamPreparing_ = false;
  ++streamPrepGeneration_;
  if (streamPrepCancel_) {
    *streamPrepCancel_ = true;
    streamPrepCancel_.reset();
  }
  if (!message.isEmpty()) {
    message_ = message;
  }
}

ToneController::UiStateKey ToneController::makeUiStateKey(
    const Snapshot& snap) {
  UiStateKey key;
  key.connected = snap.connected;
  key.supported = snap.supported;
  key.audioStreamSupported = snap.audioStreamSupported;
  key.ready = snap.ready;
  key.busy = snap.busy;
  key.unknown = snap.unknown;
  key.melodySupported = snap.melodySupported;
  key.can = snap.can;
  key.simulated = snap.simulated;
  key.parametersKnown = snap.parametersKnown;
  key.canStop = snap.canStop;
  key.reportedActive = snap.reportedActive;
  key.outputLocked = snap.outputLocked;
  key.localOutputLocked = snap.localOutputLocked;
  key.axisState = snap.axisState;
  key.reason = snap.reason;
  key.message = snap.message;
  key.lastCommand = snap.lastCommand;
  key.melodyId = snap.melodyId;
  key.melodyStep = snap.melodyStep;
  key.maxHz = snap.maxHz;
  key.pwmHz = snap.pwmHz;
  key.bandwidthHz = snap.bandwidthHz;
  key.idleBudget = snap.idleBudget;
  key.maxVolts = snap.maxVolts;
  key.rippleLimitA = snap.rippleLimitA;
  key.quantFloorV = snap.quantFloorV;
  key.electricalHz = snap.electricalHz;
  for (std::size_t i = 0; i < snap.channels.size(); ++i) {
    const auto& src = snap.channels[i];
    key.channels[i] = {src.active,          src.releasing, src.hasNote,
                       src.note.channel,    src.note.hz,   src.note.volts,
                       src.note.durationMs, src.rippleA,   src.budgetVolts};
  }
  key.activeVolts = snap.activeVolts;
  key.activeRippleA = snap.activeRippleA;
  const auto& st = snap.stream;
  key.stream = {st.active,   st.preparing,      st.priming,
                st.playing,  st.releasing,      st.draining,
                st.dAxis,    st.thermalLimited, st.voltageLimited,
                st.fileName, st.totalDurationS, st.sampleRateHz,
                st.codec,    st.streamVolts,    st.minHz,
                st.rippleA,  st.underruns,      st.drops};
  return key;
}

void ToneController::emitFullChanged() {
  hasUiStateKey_ = false;
  emit changed();
}

void ToneController::emitStateOrProgress(const Snapshot& snap) {
  auto nextKey = makeUiStateKey(snap);
  if (hasUiStateKey_ && nextKey == lastUiStateKey_) {
    emit progressChanged();
    return;
  }
  lastUiStateKey_ = std::move(nextKey);
  hasUiStateKey_ = true;
  emit changed();
}

void ToneController::submitPreparedAudioStream(
    const AudioStreamConfig& config,
    std::shared_ptr<const phasechord::audio::AudioStreamPacketizer>
        packetizer) {
  streamConfig_ = config;
  streamPacketizer_ = std::move(packetizer);
  streamNextFrame_ = 0;
  streamAckedFrame_ = 0;
  streamAckedSamples_ = 0;
  streamFeedback_ = {};
  streamCapacitySamples_ = 1024;
  streamHasFeedback_ = false;
  streamDrainDeadlineMs_ = 0;
  streamLastUiEmitMs_ = 0;
  submit(Request::AudioStart,
         u"audio start %1 %2 %3 %4"_s.arg(config.sampleRateHz)
             .arg(number(config.volts))
             .arg(config.dAxis ? u"d"_s : u"q"_s)
             .arg(number(config.minHz)));
}

bool ToneController::startAudioStream(const AudioStreamConfig& config) {
  const auto check = checkAudioStream(config);
  if (!check.ok) {
    showCheck(check);
    return false;
  }
  const QFileInfo fileInfo(config.filePath);
  if (!fileInfo.exists() || !fileInfo.isFile()) {
    message_ = u"找不到音频文件：%1"_s.arg(config.filePath);
    emitFullChanged();
    return false;
  }

  phasechord::audio::AudioDspOptions dsp;
  dsp.targetSampleHz = config.sampleRateHz;
  dsp.pwmHz = status_["pwm_hz"_L1].toDouble();
  dsp.highPassHz = config.minHz;
  dsp.rlPreEmphasis = config.rlPreEmphasis;
  dsp.phaseResistanceOhm = parameters_["phase_resistance_ohm"_L1].toDouble();
  dsp.phaseInductanceH = parameters_["phase_inductance_h"_L1].toDouble();
  dsp.currentBandwidthHz = parameters_["current_bandwidth_hz"_L1].toDouble();

  const StreamCacheKey cacheKey{fileInfo.canonicalFilePath().isEmpty()
                                    ? fileInfo.absoluteFilePath()
                                    : fileInfo.canonicalFilePath(),
                                fileInfo.size(),
                                fileInfo.lastModified().toMSecsSinceEpoch(),
                                dsp.targetSampleHz,
                                dsp.pwmHz,
                                dsp.highPassHz,
                                dsp.rlPreEmphasis,
                                dsp.phaseResistanceOhm,
                                dsp.phaseInductanceH,
                                dsp.currentBandwidthHz,
                                config.codec};
  if (hasStreamCache_ && streamCacheKey_ == cacheKey &&
      streamCachePacketizer_ && !streamCachePacketizer_->empty()) {
    submitPreparedAudioStream(config, streamCachePacketizer_);
    return true;
  }

  struct PrepResult {
    bool ok = false;
    bool canceled = false;
    QString error;
    std::shared_ptr<const phasechord::audio::AudioStreamPacketizer> packetizer;
  };
  streamConfig_ = config;
  streamPreparing_ = true;
  const quint64 generation = ++streamPrepGeneration_;
  auto cancel = std::make_shared<std::atomic<bool>>(false);
  streamPrepCancel_ = cancel;
  message_ = u"正在后台解码与预处理音频：%1"_s.arg(fileInfo.fileName());
  emitFullChanged();

  auto result = std::make_shared<PrepResult>();
  const QString filePath = config.filePath;
  const AudioCodec codec = config.codec;
  QThread* thread = QThread::create([filePath, dsp, codec, cancel, result] {
    if (cancel->load(std::memory_order_relaxed)) {
      result->canceled = true;
      return;
    }
    const auto decoded =
        phasechord::audio::LoadAudioFile(filePath, cancel.get());
    if (cancel->load(std::memory_order_relaxed)) {
      result->canceled = true;
      return;
    }
    if (!decoded.ok) {
      result->error = decoded.error;
      return;
    }
    auto processed =
        phasechord::audio::ProcessAudio(decoded.buffer, dsp, cancel.get());
    if (cancel->load(std::memory_order_relaxed)) {
      result->canceled = true;
      return;
    }
    auto packetizer =
        std::make_shared<const phasechord::audio::AudioStreamPacketizer>(
            std::move(processed.pcm16), processed.sampleRateHz, codec);
    if (packetizer->empty()) {
      result->error = u"音频解码后没有可播放样本。"_s;
      return;
    }
    result->packetizer = std::move(packetizer);
    result->ok = true;
  });
  streamPrepThreads_.append(thread);
  connect(thread, &QThread::finished, this,
          [this, thread, generation, config, cacheKey, result] {
            streamPrepThreads_.removeOne(thread);
            thread->deleteLater();
            if (!streamPreparing_ || generation != streamPrepGeneration_) {
              return;
            }
            streamPreparing_ = false;
            streamPrepCancel_.reset();
            if (result->canceled) {
              return;
            }
            if (!result->ok) {
              message_ = result->error;
              emitFullChanged();
              return;
            }
            streamCacheKey_ = cacheKey;
            streamCachePacketizer_ = result->packetizer;
            hasStreamCache_ = true;
            const auto recheck = checkAudioStream(config);
            if (!recheck.ok) {
              showCheck(recheck);
              return;
            }
            submitPreparedAudioStream(config, std::move(result->packetizer));
          });
  thread->start();
  return true;
}

void ToneController::stopAudioStream() {
  if (streamPreparing_) {
    cancelAudioStreamPrep(u"已取消音频预处理。"_s);
    emitFullChanged();
    return;
  }
  audioPumpTimer_.stop();
  streamSending_ = false;
  if (session_->audioStreamingActive()) {
    session_->setAudioStreamingActive(false);
  }
  if (!snapshot().canStop) {
    streamActive_ = false;
    streamHasFeedback_ = false;
    return;
  }
  streamStopQueued_ = true;
  advance();
}

void ToneController::showCheck(const Check& result) {
  message_ = result.message + u"（%1）"_s.arg(result.code);
  emitFullChanged();
}

void ToneController::playTone(Note note) {
  const auto check = checkTone(note);
  if (!check.ok) return showCheck(check);
  note.channel = resolveChannel(snapshot(), note.channel);
  queuedNotes_ = {note};
  groupSize_ = 1;
  accepted_ = 0;
  sendNext();
}

void ToneController::playChord(const QList<Note>& notes) {
  const auto check = checkChord(notes);
  if (!check.ok) return showCheck(check);
  queuedNotes_ = notes;
  groupSize_ = static_cast<int>(notes.size());
  accepted_ = 0;
  sendNext();
}

void ToneController::playMelody(const QString& id, double volts) {
  const auto check = checkMelody(id, volts);
  if (!check.ok) return showCheck(check);
  pendingMelody_ = id;
  pendingNote_.volts = volts;
  submit(Request::Melody, u"tone play %1 %2"_s.arg(id, number(volts)));
}

void ToneController::sendNext() {
  pendingNote_ = queuedNotes_.takeFirst();
  submit(Request::Note,
         u"tone %1 %2 %3 %4"_s.arg(pendingNote_.channel)
             .arg(number(pendingNote_.hz), number(pendingNote_.volts))
             .arg(pendingNote_.durationMs));
}

void ToneController::submit(Request request, const QString& command) {
  pending_ = request;
  const auto previous = lastCommand_;
  lastCommand_ = command;
  message_ = u"等待设备受理回执。"_s;
  if (!session_->sendToneCommand(command) && pending_ != Request::None) {
    pending_ = Request::None;
    lastCommand_ = previous;
    queuedNotes_.clear();
    message_ = u"会话未能提交音频命令。"_s;
    if (request == Request::Stop || request == Request::AudioStop) {
      markUnknown(message_);
    }
  }
  timer_.start();
  emitFullChanged();
}

void ToneController::stop() {
  const bool wasPreparing = streamPreparing_;
  if (wasPreparing) {
    cancelAudioStreamPrep(u"已取消音频预处理。"_s);
  }
  if (!snapshot().canStop) {
    if (wasPreparing) emitFullChanged();
    return;
  }
  const bool hadTone =
      !melody_.isEmpty() || !queuedNotes_.isEmpty() ||
      std::any_of(tracks_.begin(), tracks_.end(),
                  [](const TrackedChannel& t) { return t.endsAt > 0; });
  queuedNotes_.clear();
  if (streamActive_ || pending_ == Request::AudioStart) {
    audioPumpTimer_.stop();
    streamSending_ = false;
    session_->setAudioStreamingActive(false);
    streamStopQueued_ = true;
  }
  if (wasPreparing && !hadTone && !streamStopQueued_) {
    emitFullChanged();
    return;
  }
  if (hadTone || !streamStopQueued_) {
    stopQueued_ = true;
  }
  advance();
}

void ToneController::reconcile() {
  deviceChanged();
  if (!session_->connected()) return;
  verifyQueued_ = true;
  nextPoll_ = clock_.elapsed();
  advance();
}

void ToneController::finished(bool received, const QJsonObject& result,
                              const QString& error) {
  const auto request = pending_;
  if (request == Request::None) return;
  pending_ = Request::None;
  if (superseded_) {
    superseded_ = false;
    return;
  }
  const auto now = clock_.elapsed();
  if (!received || !result["ok"_L1].isBool()) {
    queuedNotes_.clear();
    if (request == Request::AudioStart) streamStopQueued_ = false;
    markUnknown(u"音频指令无有效回执，输出待核对。%1"_s.arg(error));
  } else if (!result["ok"_L1].toBool()) {
    queuedNotes_.clear();
    if (request == Request::AudioStart) streamStopQueued_ = false;
    const QString reason = reasonFor(result);
    if (request == Request::Note && groupSize_ > 1) {
      message_ = u"设备拒绝和弦中的下一音，已受理 %1 / %2。%3"_s.arg(accepted_)
                     .arg(groupSize_)
                     .arg(reason);
    } else {
      message_ = u"设备拒绝音频指令。%1"_s.arg(reason);
    }
    if (request == Request::Stop || request == Request::AudioStop) {
      markUnknown(message_);
    }
  } else if (request == Request::Note) {
    const auto response = result["tone"_L1].toObject();
    const auto hz = response["hz"_L1].toDouble();
    const auto volts = response["v"_L1].toDouble();
    // 文本回执来自固件 float32，允许浮点序列化误差。
    if (response["channel"_L1].toInt(-1) != pendingNote_.channel ||
        std::abs(hz - pendingNote_.hz) > pendingNote_.hz * 1e-6 ||
        std::abs(volts - pendingNote_.volts) > pendingNote_.volts * 1e-6 ||
        response["ms"_L1].toInt() != pendingNote_.durationMs) {
      queuedNotes_.clear();
      markUnknown(u"单音回执字段与请求不符，输出待核对。"_s);
    } else {
      auto& track = tracks_[pendingNote_.channel];
      const auto snap = snapshot();
      const auto& prior = snap.channels[pendingNote_.channel];
      pendingNote_.hz = hz;
      pendingNote_.volts = volts;
      const double ripple = response["ripple_a"_L1].toDouble(
          estimate(pendingNote_.hz, pendingNote_.volts, snap.electricalHz));
      if (!melody_.isEmpty() && pendingNote_.channel != 0 &&
          snap.channels[0].active) {
        // 固件取消后续音符，当前音仍按原时长释放。
        tracks_[0].channel = snap.channels[0];
        const bool last = snap.melodyStep + 1 == melodyNotes_.size();
        tracks_[0].endsAt =
            now + snap.channels[0].remainingMs +
            (last ? 0 : kReleaseMs + phasechord::ToneSequencer::kOverlapMs);
      }
      melody_.clear();
      track.channel = {
          pendingNote_, pendingNote_.durationMs, ripple, volts, true, false,
          true};
      track.transitionVolts =
          prior.active ? std::max(prior.budgetVolts, pendingNote_.volts)
                       : pendingNote_.volts;
      track.transitionUntil = now + kReleaseMs;
      track.endsAt = now + pendingNote_.durationMs + kReleaseMs;
      ++accepted_;
      message_ =
          groupSize_ > 1
              ? u"设备已受理和弦中的 %1 / %2 个音。"_s.arg(accepted_).arg(
                    groupSize_)
              : u"设备已受理单音。"_s;
      nextPoll_ = now + 30;
      verifyQueued_ = awaitingPlaybackStatus_ = true;
    }
  } else if (request == Request::Melody) {
    melody_ = pendingMelody_;
    melodyNotes_ = melodyNotes(melody_);
    for (auto& note : melodyNotes_) note.volts = pendingNote_.volts;
    tracks_[0].endsAt = 0;
    melodyStart_ = now;
    nextPoll_ = now + 30;
    verifyQueued_ = awaitingPlaybackStatus_ = true;
    message_ = u"设备已受理提示音序列。"_s;
  } else if (request == Request::AudioStart) {
    streamActive_ = true;
    streamLastFeedbackMs_ = now;
    streamLastUiEmitMs_ = now;
    const int reportedCap =
        result["audio"_L1].toObject()["capacity"_L1].toInt(0);
    streamCapacitySamples_ = reportedCap > 0 ? reportedCap : 512;
    if (streamStopQueued_) {
      streamSending_ = false;
      message_ = u"音频流已请求停止，等待关闭。"_s;
    } else {
      streamSending_ = true;
      session_->setAudioStreamingActive(true);
      message_ = u"正在实时流式播放音频：%1"_s.arg(
          QFileInfo(streamConfig_.filePath).fileName());
      audioPumpTimer_.start();
      pumpAudioFrames();
    }
  } else if (request == Request::AudioStop) {
    stopLocalAudioStream();
    nextPoll_ = now + kReleaseMs;
    verifyQueued_ = true;
    confirmingStop_ = true;
    message_ = u"设备已受理音频流停止，等待状态核对。"_s;
  } else {
    for (auto& track : tracks_) {
      if (track.endsAt > now) track.endsAt = now + kReleaseMs;
    }
    melody_.clear();
    nextPoll_ = now + kReleaseMs;
    verifyQueued_ = true;
    confirmingStop_ = true;
    message_ = u"设备已受理停音，等待状态核对。"_s;
  }
  emitFullChanged();
  QTimer::singleShot(0, this, &ToneController::advance);
}

void ToneController::readReply(const QString& action,
                               const QJsonObject& object) {
  if (!session_->connected()) return;
  deviceChanged();
  if (action == "info"_L1) {
    readInfo(object);
  } else if (action == "status"_L1) {
    readStatus(object);
  } else if (action == "tone"_L1) {
    ready_ = object;
  } else {
    return;
  }
  emitFullChanged();
}

void ToneController::readInfo(const QJsonObject& object) {
  const auto priorUid = info_["board_uid"_L1].toString();
  const auto uid = object["board_uid"_L1].toString();
  const bool valid = object["ok"_L1].toBool() && !uid.isEmpty();
  if (!valid || (!priorUid.isEmpty() && uid != priorUid)) {
    if (snapshot().localOutputLocked) {
      markUnknown(u"板卡身份已变化或无法确认，请重新核对音频状态。"_s);
    }
    clearPlayback();
    awaitingPlaybackStatus_ = confirmingStop_ = verifiedQuiet_ = false;
    tracks_ = {};
    queuedNotes_.clear();
    parameters_ = {};
    status_ = {};
    ready_ = {};
    lastCommand_.clear();
  }
  info_ = valid ? object : QJsonObject();
  identityReadForStatus_ = valid;
  if (valid && unidentifiedOutput_) {
    unknownBoards_.insert(currentBoardKey());
    unidentifiedOutput_ = false;
  }
}

void ToneController::readStatus(const QJsonObject& object) {
  // 急停前发出的状态查询不能解除待核对锁。
  if (discardStatusUntilQuery_) return;
  const bool identified = std::exchange(identityReadForStatus_, false);
  // 实板静音读回只能核对同一轮查询中已确认的 UID。
  const bool verified =
      identified || session_->source() == SerialSession::Source::Calibrated;
  const bool wasLocallyLocked = snapshot().localOutputLocked;
  status_ = object;
  const auto tone = object["tone"_L1];
  const QString state = object["state"_L1].toString();
  const bool validTone =
      tone.isBool() || tone == QJsonValue(0) || tone == QJsonValue(1);
  // 旧固件没有音频字段；同轮身份与空闲关桥读回足以核对这块板。
  const bool legacyIdle = verified && !currentBoardKey().isEmpty() &&
                          info_["fw"_L1].toInt() < 5 && tone.isUndefined() &&
                          state == "idle"_L1 && zeroFlag(object["pwm"_L1]) &&
                          zeroFlag(object["armed"_L1]);
  if (!object["ok"_L1].toBool() || (!validTone && !legacyIdle) ||
      state.isEmpty()) {
    if (wasLocallyLocked) {
      markUnknown(u"音频状态读回不完整。"_s);
      verifyQueued_ = awaitingPlaybackStatus_ || confirmingStop_;
    }
    return;
  }
  if (!flag(tone) && state != "tone"_L1) {
    const bool closedLoop = state == "current"_L1 || state == "position"_L1;
    const bool bridgeOff =
        zeroFlag(object["pwm"_L1]) && zeroFlag(object["armed"_L1]);
    if (!closedLoop && !bridgeOff) {
      if (wasLocallyLocked || state == "idle"_L1) {
        markUnknown(u"音频活动已停止，关桥状态仍待核对。"_s);
        verifyQueued_ = true;
      }
      return;
    }
    if (!verified || currentBoardKey().isEmpty()) {
      if (wasLocallyLocked) verifyQueued_ = true;
      return;
    }
    verifiedQuiet_ = true;
    const bool wasUnknown = unknownBoards_.remove(currentBoardKey());
    awaitingPlaybackStatus_ = false;
    clearPlayback();
    if (wasUnknown || confirmingStop_) message_ = u"状态读回确认音频已静音。"_s;
    confirmingStop_ = false;
  } else if (flag(tone) && snapshot().activeVolts <= 0 &&
             pending_ == Request::None) {
    markUnknown(u"设备仍报告音频活动，缺少可核对的通道受理信息。"_s);
  }
}

void ToneController::markUnknown(const QString& message) {
  const auto board = currentBoardKey();
  if (!board.isEmpty()) {
    unknownBoards_.insert(board);
  } else if (!target_.isEmpty()) {
    unidentifiedOutput_ = true;
  }
  message_ = message;
}

void ToneController::clearPlayback() {
  for (auto& track : tracks_) track.endsAt = 0;
  melody_.clear();
}

void ToneController::stopLocalAudioStream() {
  audioPumpTimer_.stop();
  streamSending_ = false;
  streamActive_ = false;
  streamHasFeedback_ = false;
  if (session_->audioStreamingActive()) {
    session_->setAudioStreamingActive(false);
  }
}

void ToneController::onAudioFeedback(const AudioFeedback& feedback) {
  if (!streamActive_) return;
  const bool firstFeedback = !streamHasFeedback_;
  const bool stateOrErrorChanged =
      firstFeedback || streamFeedback_.state != feedback.state ||
      streamFeedback_.flags != feedback.flags ||
      streamFeedback_.underruns != feedback.underruns ||
      streamFeedback_.drops != feedback.drops;
  streamFeedback_ = feedback;
  if (feedback.capacity_samples > 0U) {
    streamCapacitySamples_ = static_cast<int>(feedback.capacity_samples);
  }
  streamHasFeedback_ = true;
  streamLastFeedbackMs_ = clock_.elapsed();

  // 将 16-bit
  // 帧序号无符号前推对齐到本地已发送游标，得到真实的在途待确认样本数。
  while (streamPacketizer_ && streamAckedFrame_ < streamNextFrame_) {
    const auto frameSeq = streamPacketizer_->frameAt(streamAckedFrame_).seq;
    if (frameSeq == feedback.last_seq) {
      ++streamAckedFrame_;
      streamAckedSamples_ =
          streamPacketizer_->sampleOffsetAtFrame(streamAckedFrame_);
      break;
    }
    const std::uint16_t delta =
        static_cast<std::uint16_t>(feedback.last_seq - frameSeq);
    if (delta == 0U || delta > 1024U) {
      break;
    }
    ++streamAckedFrame_;
    streamAckedSamples_ =
        streamPacketizer_->sampleOffsetAtFrame(streamAckedFrame_);
  }

  if (!streamSending_ && (feedback.buffered_samples <= 8U ||
                          (feedback.flags & AUDIO_FB_FLAG_ACTIVE) == 0U)) {
    if (pending_ != Request::AudioStop && !streamStopQueued_) {
      streamDrainDeadlineMs_ = 0;
      stopAudioStream();
    }
    return;
  }
  const qint64 prevEmitMs = streamLastUiEmitMs_;
  pumpAudioFrames();
  const qint64 now = clock_.elapsed();
  if (streamLastUiEmitMs_ == prevEmitMs &&
      (stateOrErrorChanged || now - streamLastUiEmitMs_ >= 40)) {
    streamLastUiEmitMs_ = now;
    if (stateOrErrorChanged) {
      emitFullChanged();
    } else {
      emitStateOrProgress(snapshot());
    }
  }
}

void ToneController::pumpAudioFrames() {
  if (!streamActive_) {
    audioPumpTimer_.stop();
    return;
  }
  const auto now = clock_.elapsed();
  if (!streamSending_) {
    if (streamDrainDeadlineMs_ > 0 && now >= streamDrainDeadlineMs_) {
      streamDrainDeadlineMs_ = 0;
      if (pending_ != Request::AudioStop && !streamStopQueued_) {
        stopAudioStream();
      }
    }
    return;
  }
  if (!session_->connected() || !session_->audioStreamingActive()) {
    stopLocalAudioStream();
    markUnknown(u"音频流连接已中断，等待状态核对。"_s);
    emitFullChanged();
    return;
  }

  if (!streamPacketizer_) {
    streamSending_ = false;
    return;
  }

  const auto sentSamples =
      streamPacketizer_->sampleOffsetAtFrame(streamNextFrame_);
  const double inFlight =
      sentSamples > streamAckedSamples_
          ? static_cast<double>(sentSamples - streamAckedSamples_)
          : 0.0;
  double estimatedConsumed = 0.0;
  if (streamHasFeedback_ && streamFeedback_.state == AUDIO_STREAM_PLAYING) {
    const double elapsedMs =
        static_cast<double>(std::max<qint64>(0, now - streamLastFeedbackMs_));
    estimatedConsumed =
        elapsedMs * static_cast<double>(streamConfig_.sampleRateHz) / 1000.0;
  }
  const double baseFill =
      streamHasFeedback_ ? static_cast<double>(streamFeedback_.buffered_samples)
                         : 0.0;
  double estimatedFill = std::max(0.0, baseFill + inFlight - estimatedConsumed);

  // 按固件环容量的 75%（如 768/1024）作为目标水位，单次最多补 8 帧以吸收
  // 界面重绘抖动，同时受 targetFill 与串口待发队列水位双约束。
  const double capacity = static_cast<double>(
      streamHasFeedback_ && streamFeedback_.capacity_samples > 0U
          ? streamFeedback_.capacity_samples
          : streamCapacitySamples_);
  const double targetFill = std::clamp(std::floor(capacity * 0.75), 256.0,
                                       std::max(256.0, capacity - 128.0));
  constexpr int kMaxFramesPerPump = 8;
  int sent = 0;
  bool pushed = false;
  while (sent < kMaxFramesPerPump &&
         streamNextFrame_ < streamPacketizer_->totalFrames()) {
    const double nextCount =
        static_cast<double>(streamPacketizer_->frameAt(streamNextFrame_).count);
    if (estimatedFill + nextCount > targetFill) {
      break;
    }
    if (!session_->sendAudioFrame(
            streamPacketizer_->encodedLineAt(streamNextFrame_))) {
      break;
    }
    estimatedFill += nextCount;
    ++streamNextFrame_;
    ++sent;
    pushed = true;
  }

  bool finishedSending = false;
  if (streamNextFrame_ >= streamPacketizer_->totalFrames()) {
    streamSending_ = false;
    finishedSending = true;
    const auto drainMs = static_cast<qint64>(std::ceil(
                             estimatedFill * 1000.0 /
                             std::max(4000, streamConfig_.sampleRateHz))) +
                         120;
    streamDrainDeadlineMs_ = now + drainMs;
  }
  if (finishedSending) {
    streamLastUiEmitMs_ = now;
    emitFullChanged();
  } else if (pushed && now - streamLastUiEmitMs_ >= 40) {
    streamLastUiEmitMs_ = now;
    emitStateOrProgress(snapshot());
  }
}

void ToneController::advance() {
  if (!session_->connected()) {
    deviceChanged();
    timer_.stop();
    return;
  }
  const auto now = clock_.elapsed();
  if (session_->busy() || pending_ != Request::None) {
    emitStateOrProgress(snapshot());
    return;
  }
  verifying_ = false;
  if (streamStopQueued_) {
    streamStopQueued_ = false;
    submit(Request::AudioStop, u"audio stop"_s);
    return;
  }
  if (stopQueued_) {
    stopQueued_ = false;
    submit(Request::Stop, u"tone stop"_s);
    return;
  }
  if (!queuedNotes_.isEmpty()) {
    sendNext();
    return;
  }
  const auto snap = snapshot();
  const bool needPoll =
      !streamActive_ && !streamStopQueued_ &&
      (verifyQueued_ || snap.activeVolts > 0 || snap.reportedActive);
  bool startedPoll = false;
  if (needPoll) {
    if (now >= nextPoll_) {
      nextPoll_ = now + kPollMs;
      const bool discarded = std::exchange(discardStatusUntilQuery_, false);
      verifying_ = session_->refreshToneStatus(
          !snap.parametersKnown || !snap.supported, true);
      if (!verifying_) discardStatusUntilQuery_ = discarded;
      if (verifying_) {
        verifyQueued_ = false;
        startedPoll = true;
      }
    } else if (nextPoll_ - now < timer_.interval()) {
      QTimer::singleShot(std::max(1, static_cast<int>(nextPoll_ - now)),
                         Qt::PreciseTimer, this, &ToneController::advance);
    }
  }
  if (!snap.activeVolts && !snap.reportedActive && !verifyQueued_ &&
      !verifying_ && !streamActive_) {
    timer_.stop();
  } else if (!timer_.isActive()) {
    timer_.start();
  }
  emitStateOrProgress(startedPoll ? snapshot() : snap);
}
