/** @file tone_controller_test.cpp
 *  @brief 离线验证音频预检、逐音受理以及状态丢失后的核对。
 */

#include "tone/tone_controller.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QTemporaryFile>
#include <QThread>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>

#include "device/serial_session.hpp"
#include "device/simulated_board.hpp"

using namespace Qt::StringLiterals;

namespace {

void require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

template <typename Predicate>
bool waitUntil(Predicate predicate) {
  QElapsedTimer clock;
  clock.start();
  while (!predicate() && clock.elapsed() < 1500) {
    QCoreApplication::processEvents();
    QThread::msleep(2);
  }
  return predicate();
}

void preflightUsesReadback() {
  SerialSession session;
  session.select(SerialSession::Source::Calibrated);
  ToneController controller(&session);
  const QJsonObject parameters{{"min_duty", 0.15},
                               {"bus_voltage_v", 12},
                               {"deadtime_comp_v", 0},
                               {"current_limit_a", 2},
                               {"trip_current_a", 4},
                               {"pole_pairs", 7},
                               {"phase_resistance_ohm", 0.2},
                               {"phase_inductance_h", 0.001},
                               {"current_bandwidth_hz", 200}};
  const QJsonObject status{{"ok", true},          {"state", "current"},
                           {"tone", 0},           {"pwm_hz", 20000},
                           {"position_valid", 1}, {"velocity", -100}};
  controller.updateDevice({}, status, {{"ready", true}}, parameters);
  const auto snap = controller.snapshot();
  require(snap.parametersKnown, "snap.parametersKnown");
  require(snap.maxHz == 5000.0, "snap.maxHz == 5000.0");
  require(snap.electricalHz == 700.0, "snap.electricalHz == 700.0");
  require(std::abs(snap.maxVolts - 12 * 0.7 / (4 * std::sqrt(3.0))) < 1e-12,
          "std::abs(snap.maxVolts - 12 * 0.7 / (4 * std::sqrt(3.0))) < 1e-12");

  require(
      controller.checkTone({0, 600, 0.3, 100}).code == u"tone_current"_s,
      "controller.checkTone({0, 600, 0.3, 100}).code == u\"tone_current\"_s");
  const auto rotated = controller.checkTone({0, 1000, 0.3, 100});
  require(rotated.ok, "rotated.ok");
  require(
      std::abs(rotated.totalRippleA -
               0.3 / std::hypot(0.2, 2 * std::acos(-1.0) * 300 * 0.001)) <
          1e-12,
      "std::abs(rotated.totalRippleA -                    0.3 / "
      "std::hypot(0.2, 2 * std::acos(-1.0) * 300 * 0.001)) <           1e-12");

  require(controller.checkTone({0, 5001, 0.3, 100}).code == u"tone_frequency"_s,
          "controller.checkTone({0, 5001, 0.3, 100}).code == "
          "u\"tone_frequency\"_s");
  require(
      controller.checkTone({4, 1000, 0.3, 100}).code == u"tone_channel"_s,
      "controller.checkTone({4, 1000, 0.3, 100}).code == u\"tone_channel\"_s");
  require(
      controller.checkChord({{0, 1000, 0.7, 100}, {1, 1200, 0.7, 100}}).code ==
          u"tone_voltage"_s,
      "controller.checkChord({{0, 1000, 0.7, 100}, {1, 1200, 0.7, 100}}).code "
      "== u\"tone_voltage\"_s");

  require(
      controller.checkChord({{0, 1000, 0.3, 100}, {0, 1200, 0.3, 100}}).code ==
          u"tone_channel"_s,
      "controller.checkChord({{0, 1000, 0.3, 100}, {0, 1200, 0.3, 100}}).code "
      "== u\"tone_channel\"_s");

  const auto melody = controller.checkMelody(u"startup"_s, 0.3);
  require(melody.ok, "melody.ok");
  const auto first = controller.checkTone({0, 1047, 0.3, 90});
  require(melody.worstRippleA == first.totalRippleA,
          "melody.worstRippleA == first.totalRippleA");
  require(
      controller.checkMelody(u"custom"_s, 0.3).code == u"tone_melody"_s,
      "controller.checkMelody(u\"custom\"_s, 0.3).code == u\"tone_melody\"_s");

  controller.updateDevice({},
                          {{"ok", true},
                           {"state", "impedance"},
                           {"tone", 0},
                           {"pwm_hz", 20000},
                           {"pwm", 0},
                           {"armed", 0}},
                          {});
  require(
      controller.checkTone({0, 1000, 0.3, 100}).code == u"tone_state"_s,
      "controller.checkTone({0, 1000, 0.3, 100}).code == u\"tone_state\"_s");
}

void chordWaitsForEachAcceptance() {
  SerialSession session;
  session.select(SerialSession::Source::Calibrated);
  ToneController controller(&session);
  const QList<ToneController::Note> chord{
      {0, 1000, 0.2, 1000}, {1, 1100, 0.2, 1000}, {2, 1200, 0.2, 1000}};
  require(controller.checkChord(chord).ok, "controller.checkChord(chord).ok");

  // 在首音受理后改小模拟母线预算，证明每个后续音仍须收到板端受理。
  QObject::connect(&controller, &ToneController::changed, &session, [&] {
    if (controller.snapshot().channels[0].hasNote) {
      session.applySimulatedParameters({{"bus_voltage_v", 1}});
    }
  });
  controller.playChord(chord);
  require(controller.snapshot().outputLocked,
          "controller.snapshot().outputLocked");
  require(!controller.snapshot().channels[0].hasNote,
          "!controller.snapshot().channels[0].hasNote");
  require(!controller.snapshot().channels[1].hasNote,
          "!controller.snapshot().channels[1].hasNote");
  require(waitUntil([&] {
            return controller.snapshot().message.contains(u"1 / 3"_s) &&
                   controller.snapshot().message.contains(u"拒绝"_s);
          }),
          "controller.snapshot().message.contains(u\"1 / 3\"_s) &&             "
          "  controller.snapshot().message.contains(u\"拒绝\"_s)");

  require(controller.snapshot().channels[0].hasNote,
          "controller.snapshot().channels[0].hasNote");
  require(!controller.snapshot().channels[1].hasNote,
          "!controller.snapshot().channels[1].hasNote");
  require(!controller.snapshot().channels[2].hasNote,
          "!controller.snapshot().channels[2].hasNote");
  require(controller.snapshot().lastCommand.startsWith(u"tone 1 "_s),
          "controller.snapshot().lastCommand.startsWith(u\"tone 1 \"_s)");
  controller.stop();
  require(waitUntil([&] { return !controller.snapshot().outputLocked; }),
          "!controller.snapshot().outputLocked");
}

void interruptedReplyLocksUntilStatus() {
  SerialSession session;
  session.select(SerialSession::Source::Calibrated);
  ToneController controller(&session);
  controller.playTone({0, 1000, 0.2, 500});
  require(controller.snapshot().busy, "controller.snapshot().busy");
  require(!controller.snapshot().channels[0].hasNote,
          "!controller.snapshot().channels[0].hasNote");
  session.close();
  require(controller.snapshot().unknown, "controller.snapshot().unknown");
  require(!controller.snapshot().channels[0].hasNote,
          "!controller.snapshot().channels[0].hasNote");
  require(controller.checkTone({0, 1000, 0.2, 100}).code == u"unknown"_s,
          "controller.checkTone({0, 1000, 0.2, 100}).code == u\"unknown\"_s");

  session.reply(
      u"status"_s,
      {{"ok", true}, {"state", "idle"}, {"tone", 0}, {"pwm", 1}, {"armed", 0}});
  require(controller.snapshot().unknown,
          "idle axis with PWM enabled must stay locked");
  controller.reconcile();
  require(waitUntil([&] { return !controller.snapshot().busy; }),
          "!controller.snapshot().busy");
  require(!controller.snapshot().unknown, "!controller.snapshot().unknown");
  require(!controller.snapshot().outputLocked,
          "!controller.snapshot().outputLocked");
  require(controller.checkTone({0, 1000, 0.2, 100}).ok,
          "controller.checkTone({0, 1000, 0.2, 100}).ok");
}

void melodyAndStopFollowAcknowledgements() {
  SerialSession session;
  session.select(SerialSession::Source::Calibrated);
  ToneController controller(&session);
  const auto notes = ToneController::melodyNotes(u"alert"_s);
  require(notes.size() == 4, "notes.size() == 4");
  require(notes.first().hz == 880.0, "notes.first().hz == 880.0");
  controller.playMelody(u"alert"_s, 0.2);
  require(controller.snapshot().melodyId.isEmpty(),
          "controller.snapshot().melodyId.isEmpty()");
  require(
      waitUntil([&] { return controller.snapshot().melodyId == u"alert"_s; }),
      "controller.snapshot().melodyId == u\"alert\"_s");
  require(controller.snapshot().channels[0].active,
          "controller.snapshot().channels[0].active");
  controller.stop();
  require(controller.snapshot().outputLocked,
          "controller.snapshot().outputLocked");
  require(waitUntil([&] { return !controller.snapshot().outputLocked; }),
          "!controller.snapshot().outputLocked");
  require(controller.snapshot().melodyId.isEmpty(),
          "controller.snapshot().melodyId.isEmpty()");
  require(controller.snapshot().lastCommand == u"tone stop"_s,
          "controller.snapshot().lastCommand == u\"tone stop\"_s");
}

void identityChangeInvalidatesDeviceReadback() {
  SerialSession session;
  session.select(SerialSession::Source::Calibrated);
  ToneController controller(&session);
  require(controller.snapshot().ready, "test needs original board readiness");
  require(controller.snapshot().parametersKnown,
          "test needs original board budget");
  session.reply(u"info"_s,
                {{"ok", true}, {"board_uid", "replacement"}, {"fw", 5}});
  require(!controller.snapshot().ready, "changed board retained old ready");
  require(!controller.snapshot().parametersKnown,
          "changed board retained old budget");
  session.reply(u"info"_s, {{"ok", false}});
  require(!controller.snapshot().supported,
          "invalid identity retained old capability");
}

// 连接仅提供逻辑端点，测试直接驱动已经解码的会话回执。
class OfflineCanEndpoint final : public device::CanTransport {
 public:
  bool isOpen() const override { return true; }
  void close() override {}
  bool writeFrame(const device::CanFrame&) override { return true; }
  bool waitForFramesWritten(int) override { return true; }
  qint64 framesAvailable() const override { return 0; }
  bool readFrame(device::CanFrame&) override { return false; }
  bool waitForFramesReceived(int) override { return false; }
  QString errorString() const override { return {}; }
};

void verifiesUnknownOutputOnlyForItsBoard() {
  SerialSession session;
  session.select(SerialSession::Source::Can);
  ToneController controller(&session);
  const auto attach = [&](const QString& channel) {
    require(session.openCanTransport(std::make_shared<OfflineCanEndpoint>(), 1,
                                     {u"offline"_s, channel, 1}),
            "offline CAN endpoint did not open");
    controller.deviceChanged();
  };
  const auto identify = [&](const QString& uid) {
    session.reply(u"info"_s, {{"ok", true}, {"board_uid", uid}, {"fw", 5}});
  };
  const auto silent = [&] {
    session.reply(u"status"_s, {{"ok", true},
                                {"state", "idle"},
                                {"tone", 0},
                                {"pwm", 0},
                                {"armed", 0}});
  };
  const auto disconnect = [&] {
    session.close();
    controller.deviceChanged();
  };

  attach(u"original"_s);
  identify(u"board-A"_s);
  session.reply(
      u"status"_s,
      {{"ok", true}, {"state", "tone"}, {"tone", 1}, {"pwm", 1}, {"armed", 1}});
  require(controller.snapshot().localOutputLocked,
          "untracked active A must lock");

  silent();
  require(controller.snapshot().unknown, "status alone cleared board A");
  identify(u"board-B"_s);
  require(controller.snapshot().outputLocked &&
              !controller.snapshot().localOutputLocked,
          "replacement board has not completed quiet readback");
  silent();
  require(!controller.snapshot().outputLocked,
          "verified quiet replacement board should be usable");

  disconnect();
  require(controller.snapshot().unknown,
          "replacement board erased A on disconnect");
  attach(u"different-endpoint"_s);
  silent();
  require(controller.snapshot().unknown, "unidentified replacement erased A");
  identify(u"board-A"_s);
  require(controller.snapshot().localOutputLocked, "A did not regain its lock");
  silent();
  require(!controller.snapshot().outputLocked,
          "A could not verify on new endpoint");

  session.reply(
      u"status"_s,
      {{"ok", true}, {"state", "tone"}, {"tone", 1}, {"pwm", 1}, {"armed", 1}});
  disconnect();
  require(controller.snapshot().unknown, "disconnect erased the active UID");
  attach(u"different-endpoint"_s);
  identify(u"board-B"_s);
  silent();
  require(!controller.snapshot().outputLocked,
          "B could not verify after A disconnected");
  disconnect();
  require(controller.snapshot().unknown, "B wrongly resolved disconnected A");
  attach(u"original"_s);
  identify(u"board-A"_s);
  silent();
  require(!controller.snapshot().outputLocked,
          "A's original endpoint could not verify");

  disconnect();
  attach(u"unknown-endpoint"_s);
  session.reply(u"status"_s, {{"ok", true}, {"state", "tone"}, {"tone", 1}});
  disconnect();
  attach(u"legacy-endpoint"_s);
  session.reply(u"info"_s,
                {{"ok", true}, {"board_uid", "legacy-board"}, {"fw", 4}});
  session.reply(u"status"_s,
                {{"ok", true}, {"state", "idle"}, {"pwm", 0}, {"armed", 0}});
  require(!controller.snapshot().outputLocked,
          "a verified idle legacy device must not inherit another board's "
          "unknown output");
}

void emergencyStopDiscardsInFlightStatus() {
  SerialSession session;
  session.select(SerialSession::Source::Calibrated);
  ToneController controller(&session);
  controller.playTone({0, 1000, 0.2, 500});
  require(controller.emergencyStop(), "emergency stop submission failed");
  session.reply(
      u"status"_s,
      {{"ok", true}, {"state", "idle"}, {"tone", 0}, {"pwm", 0}, {"armed", 0}});
  require(controller.snapshot().unknown,
          "stale status cleared emergency stop lock");
  require(waitUntil([&] { return !controller.snapshot().outputLocked; }),
          "emergency stop did not recover after fresh readback");
  require(!controller.snapshot().channels[0].hasNote,
          "interrupted ACK was treated as a successful note");
  require(controller.snapshot().axisState == u"fault"_s,
          "fresh emergency-stop readback must report fault");
}

void shortNoteReturnsToIdle() {
  SerialSession session;
  session.select(SerialSession::Source::Calibrated);
  ToneController controller(&session);
  controller.playTone({0, 1000, 0.2, 1});
  require(controller.snapshot().outputLocked,
          "short tone must wait for acknowledgement");
  require(waitUntil([&] { return !controller.snapshot().outputLocked; }),
          "short tone must receive an idle readback");
  require(controller.snapshot().channels[0].hasNote,
          "short tone must retain acknowledgement");
  require(controller.snapshot().axisState == u"idle"_s,
          "short tone must report idle");
}

QByteArray makeTestWav(int sampleRate, double seconds) {
  const int count = static_cast<int>(sampleRate * seconds);
  const std::uint32_t dataBytes = static_cast<std::uint32_t>(count * 2);
  auto put16 = [](QByteArray& out, std::uint16_t v) {
    out.append(static_cast<char>(v & 0xffU));
    out.append(static_cast<char>((v >> 8U) & 0xffU));
  };
  auto put32 = [](QByteArray& out, std::uint32_t v) {
    out.append(static_cast<char>(v & 0xffU));
    out.append(static_cast<char>((v >> 8U) & 0xffU));
    out.append(static_cast<char>((v >> 16U) & 0xffU));
    out.append(static_cast<char>((v >> 24U) & 0xffU));
  };
  QByteArray wav;
  wav.append("RIFF", 4);
  put32(wav, 36U + dataBytes);
  wav.append("WAVE", 4);
  wav.append("fmt ", 4);
  put32(wav, 16U);
  put16(wav, 1U);
  put16(wav, 1U);
  put32(wav, static_cast<std::uint32_t>(sampleRate));
  put32(wav, static_cast<std::uint32_t>(sampleRate * 2));
  put16(wav, 2U);
  put16(wav, 16U);
  wav.append("data", 4);
  put32(wav, dataBytes);
  for (int i = 0; i < count; ++i) {
    const double s = std::sin(2.0 * std::acos(-1.0) * 600.0 *
                              static_cast<double>(i) / sampleRate);
    put16(wav, static_cast<std::uint16_t>(
                   static_cast<std::int16_t>(std::lround(14000.0 * s))));
  }
  return wav;
}

void audioStreamStartsPacesAndStops() {
  QTemporaryFile wavFile;
  wavFile.setFileTemplate(QStringLiteral("XXXXXX.wav"));
  require(wavFile.open(), "open temp stream WAV");
  wavFile.write(makeTestWav(16000, 0.25));
  wavFile.flush();

  SerialSession session;
  session.select(SerialSession::Source::Calibrated);
  ToneController controller(&session);

  ToneController::AudioStreamConfig cfg;
  cfg.filePath = wavFile.fileName();
  cfg.sampleRateHz = 16000;
  cfg.volts = 0.80;
  cfg.dAxis = false;
  cfg.minHz = 180.0;

  const auto idleSnap = controller.snapshot();
  require(idleSnap.idleBudget && controller.checkTone({0, 1000, 2.0, 200}).ok &&
              controller.checkAudioStream(cfg).ok,
          "idle tone and audio stream share enlarged 75% budget");

  auto badRate = cfg;
  badRate.sampleRateHz = 2000;
  require(controller.checkAudioStream(badRate).code == u"audio_sample_rate"_s,
          "reject sample rate below 4 kHz");

  auto badVolts = cfg;
  badVolts.volts = 4.0;
  require(controller.checkAudioStream(badVolts).code == u"tone_voltage"_s,
          "reject oversized idle stream voltage");

  auto badCurrent = cfg;
  badCurrent.volts = 1.2;
  require(controller.checkAudioStream(badCurrent).code == u"tone_current"_s,
          "reject idle stream exceeding 0.75 * current_limit_a ripple");

  require(controller.startAudioStream(cfg), "start audio stream");
  require(waitUntil([&] {
            const auto snap = controller.snapshot();
            return snap.stream.active && snap.stream.rxPackets > 0;
          }),
          "stream activates and pumps packets with @ feedback");

  const auto runningSnap = controller.snapshot();
  require(controller.checkTone({0, 500, 0.80, 200}).code == u"tone_current"_s,
          "active stream ripples count toward shared tone budget");
  require(runningSnap.stream.capacitySamples == 1024,
          "running stream exposes 1024-sample capacity");
  require(runningSnap.stream.drops == 0 && runningSnap.stream.underruns == 0,
          "watermark pacing avoids drops and underruns");
  require(runningSnap.activeVolts >= cfg.volts,
          "active stream accounts for shared voltage budget");
  // 自动播放完毕后或主动停机后均回到未锁定的空闲状态。
  require(waitUntil([&] {
            const auto snap = controller.snapshot();
            return !snap.stream.active && !snap.outputLocked && !snap.busy &&
                   snap.axisState == u"idle"_s;
          }),
          "completed stream automatically stops and unlocks axis");

  // 再次启动并调整幅值与注入轴时应直接命中预处理缓存，并用 emergencyStop
  // 立即中断。
  auto cachedCfg = cfg;
  cachedCfg.volts = 0.60;
  cachedCfg.dAxis = true;
  require(controller.startAudioStream(cachedCfg),
          "restart cached audio stream for estop");
  require(!controller.snapshot().stream.preparing,
          "cached replay skips background preprocessing");
  require(controller.snapshot().lastCommand.contains(u" d "_s),
          "cached replay applies updated axis and voltage");
  require(waitUntil([&] { return controller.snapshot().stream.active; }),
          "second stream becomes active");
  require(controller.emergencyStop(), "estop succeeds during audio stream");
  require(waitUntil([&] {
            const auto snap = controller.snapshot();
            return !snap.stream.active && !snap.outputLocked &&
                   snap.axisState == u"fault"_s;
          }),
          "estop silences stream and verifies fault state");

  // 音频流进行中切换离开设备（模拟掉线）时，控制器进入 unknown
  // 并清除本地流发送态。
  SerialSession dropSession;
  dropSession.select(SerialSession::Source::Calibrated);
  ToneController dropController(&dropSession);
  require(dropController.startAudioStream(cfg), "start stream before drop");
  require(waitUntil([&] { return dropController.snapshot().stream.active; }),
          "drop test stream active");
  dropSession.select(SerialSession::Source::Serial);
  dropController.deviceChanged();
  require(dropController.snapshot().unknown &&
              dropController.snapshot().outputLocked &&
              !dropController.snapshot().stream.active,
          "disconnect during active stream locks output unknown");

  // 在后台重采样预处理期间取消应立即释放忙碌态且不会错误启动播放。
  QTemporaryFile longWavFile;
  longWavFile.setFileTemplate(QStringLiteral("XXXXXX.wav"));
  require(longWavFile.open(), "open temp long stream WAV");
  longWavFile.write(makeTestWav(44100, 1.5));
  longWavFile.flush();

  SerialSession cancelSession;
  cancelSession.select(SerialSession::Source::Calibrated);
  ToneController cancelController(&cancelSession);
  auto cancelCfg = cfg;
  cancelCfg.filePath = longWavFile.fileName();
  require(cancelController.startAudioStream(cancelCfg),
          "start async audio prep before cancel");
  require(cancelController.snapshot().stream.preparing &&
              !cancelController.snapshot().outputLocked,
          "async prep reports preparing without locking board output");
  cancelController.stopAudioStream();
  require(!cancelController.snapshot().stream.preparing &&
              !cancelController.snapshot().stream.active &&
              !cancelController.snapshot().outputLocked &&
              !cancelController.snapshot().unknown,
          "canceling audio prep resets cleanly without locking board");
  QElapsedTimer settleClock;
  settleClock.start();
  while (settleClock.elapsed() < 80) {
    QCoreApplication::processEvents();
    QThread::msleep(5);
  }
  require(!cancelController.snapshot().stream.active &&
              !cancelController.snapshot().stream.preparing &&
              !cancelController.snapshot().outputLocked,
          "canceled prep thread completion does not start playback");

  // 20 kHz PCM16 对齐播放、串口带宽上限拒绝以及 current_bandwidth_hz 缓存失效。
  SerialSession pcm16Session;
  pcm16Session.select(SerialSession::Source::Calibrated);
  ToneController pcm16Ctrl(&pcm16Session);
  require(pcm16Ctrl.snapshot().pwmHz == 20000.0,
          "snapshot exposes reported pwm_hz");
  auto pcm16Cfg = cfg;
  pcm16Cfg.filePath = wavFile.fileName();
  pcm16Cfg.sampleRateHz = 20000;
  pcm16Cfg.codec = AUDIO_CODEC_PCM16;
  require(pcm16Ctrl.checkAudioStream(pcm16Cfg).ok,
          "20 kHz PCM16 clears 921600 baud bandwidth budget");
  require(pcm16Ctrl.startAudioStream(pcm16Cfg), "start 20 kHz PCM16 stream");
  int pcm16MaxUnderruns = 0;
  QObject::connect(&pcm16Session, &SerialSession::audioFeedbackReceived,
                   &pcm16Ctrl, [&](const AudioFeedback& fb) {
                     pcm16MaxUnderruns =
                         std::max(pcm16MaxUnderruns, int(fb.underruns));
                   });
  require(waitUntil([&] {
            const auto snap = pcm16Ctrl.snapshot();
            return snap.stream.active && snap.stream.rxPackets > 0;
          }),
          "20 kHz PCM16 stream activates and pumps packets");
  require(pcm16Ctrl.snapshot().stream.codec == AUDIO_CODEC_PCM16 &&
              pcm16Ctrl.snapshot().stream.sampleRateHz == 20000,
          "20 kHz PCM16 stream snapshot reports exact rate and codec");
  require(waitUntil([&] {
            const auto snap = pcm16Ctrl.snapshot();
            return !snap.stream.active && !snap.outputLocked && !snap.busy &&
                   snap.axisState == u"idle"_s;
          }),
          "20 kHz PCM16 stream completes back to idle");
  require(pcm16MaxUnderruns == 0,
          "20 kHz PCM16 simulated EOF stream finishes with zero underruns");

  // 修改板卡 current_bandwidth_hz 后须使旧预处理缓存失效并重新触发后台准备。
  pcm16Session.applySimulatedParameters({{"current_bandwidth_hz", 500.0}});
  pcm16Ctrl.updateDevice(
      {}, {}, {}, pcm16Session.simulatedSnapshot()["parameters"_L1].toObject());
  require(pcm16Ctrl.startAudioStream(pcm16Cfg),
          "restart 20 kHz PCM16 after current_bandwidth_hz change");
  require(pcm16Ctrl.snapshot().stream.preparing,
          "current_bandwidth_hz change invalidates cached stream");
  pcm16Ctrl.stopAudioStream();

  SerialSession bwSession;
  bwSession.select(SerialSession::Source::Calibrated);
  ToneController bwCtrl(&bwSession);
  bwCtrl.updateDevice(
      {{"ok", true}, {"fw", 5}, {"board_uid", u"002900343147501832373433"_s}},
      {{"ok", true},
       {"state", "idle"},
       {"tone", 0},
       {"pwm", 0},
       {"armed", 0},
       {"pwm_hz", 40000}},
      {{"ready", true}},
      bwSession.simulatedSnapshot()["parameters"_L1].toObject());
  auto tooFastPcm16 = pcm16Cfg;
  tooFastPcm16.sampleRateHz = 40000;
  require(bwCtrl.checkAudioStream(tooFastPcm16).code == u"audio_bandwidth"_s,
          "40 kHz PCM16 exceeds 921600 baud UART bandwidth budget");

  // 40 kHz PCM8 通过带宽预检，且 SerialSession::audioTxReady
  // 可驱动立即补帧并播完。
  bwSession.applySimulatedParameters({{"pwm_hz", 40000.0}});
  auto pcm8Cfg40k = pcm16Cfg;
  pcm8Cfg40k.sampleRateHz = 40000;
  pcm8Cfg40k.codec = AUDIO_CODEC_PCM8;
  require(bwCtrl.checkAudioStream(pcm8Cfg40k).ok,
          "40 kHz PCM8 clears 921600 baud bandwidth budget");
  require(bwCtrl.startAudioStream(pcm8Cfg40k), "start 40 kHz PCM8 stream");
  int pcm8MaxUnderruns = 0;
  QObject::connect(&bwSession, &SerialSession::audioFeedbackReceived, &bwCtrl,
                   [&](const AudioFeedback& fb) {
                     pcm8MaxUnderruns =
                         std::max(pcm8MaxUnderruns, int(fb.underruns));
                   });
  require(waitUntil([&] {
            const auto snap = bwCtrl.snapshot();
            return snap.stream.active && snap.stream.rxPackets > 0;
          }),
          "40 kHz PCM8 stream activates and pumps packets");
  emit bwSession.audioTxReady();
  require(waitUntil([&] {
            const auto snap = bwCtrl.snapshot();
            return !snap.stream.active && !snap.outputLocked && !snap.busy &&
                   snap.axisState == u"idle"_s;
          }),
          "40 kHz PCM8 stream completes back to idle after audioTxReady");
  require(pcm8MaxUnderruns == 0,
          "40 kHz PCM8 simulated EOF stream finishes with zero underruns");

  // 闭环运行时（state=current）自动回落至 25% 相压 / 50% 过流余量。
  SerialSession closedSession;
  closedSession.select(SerialSession::Source::Calibrated);
  ToneController closedCtrl(&closedSession);
  closedCtrl.updateDevice(
      {{"ok", true}, {"fw", 5}, {"board_uid", u"002900343147501832373433"_s}},
      {{"ok", true},
       {"state", "current"},
       {"tone", 0},
       {"pwm_hz", 20000},
       {"position_valid", 0}},
      {{"ready", true}},
      closedSession.simulatedSnapshot()["parameters"_L1].toObject());
  const auto closedSnap = closedCtrl.snapshot();
  require(
      !closedSnap.idleBudget &&
          closedCtrl.checkTone({0, 1000, 1.5, 200}).code == u"tone_voltage"_s,
      "closed-loop state reverts to strict 25% voltage budget");
}

void simulatedBoardPlaysWhileReceiving() {
  // 每毫秒补一帧、每 10 ms 推进一次，供给与 40 kHz 播放速率相等，不应丢帧。
  device::SimulatedBoard board;
  board.ensureInitialized();
  board.applyParameters({{"pwm_hz", 40000.0}});
  require(board.handleToneCommand(u"audio start 40000 0.1 q 150"_s, 0)["ok"_L1]
              .toBool(),
          "simulated board accepts a 40 kHz stream");
  int sent = 0;
  const auto send = [&](int samples, qint64 nowMs, bool last = false) {
    AudioStreamFrame frame{};
    frame.seq = static_cast<std::uint16_t>(sent);
    frame.codec = AUDIO_CODEC_PCM8;
    frame.count = static_cast<std::uint8_t>(samples);
    frame.flags = last ? AUDIO_FRAME_FLAG_EOF : 0U;
    char line[AUDIO_FRAME_LINE_SIZE + 1]{};
    const auto size = AudioFrame_Encode(&frame, line);
    bool startTimer = false;
    require(
        board.ingestAudioFrame(QByteArray(line, static_cast<qsizetype>(size)),
                               nowMs, startTimer),
        "simulated board decodes the frame");
    ++sent;
  };
  for (int i = 0; i < 12; ++i) send(60, 0);

  AudioFeedback feedback{};
  bool stopped = false;
  for (qint64 now = 1; now <= 210; ++now) {
    if (now > 10) send(40, now, now == 210);
    if (now % 10 == 0) board.stepAudio(now, feedback, stopped);
  }
  require(feedback.drops == 0 && feedback.rx_packets == sent,
          "simulated board accepts every frame supplied at the playback rate");
  for (qint64 now = 220; !stopped && now <= 300; now += 10) {
    board.stepAudio(now, feedback, stopped);
  }
  require(
      stopped && feedback.state == AUDIO_STREAM_IDLE && feedback.underruns == 0,
      "simulated board finishes at EOF without an underrun");
}

void infoAudioCapabilityFlag() {
  SerialSession session;
  session.select(SerialSession::Source::Calibrated);
  ToneController controller(&session);
  const QString uid = u"002900343147501832373433"_s;

  // fw=5 且显式声明 audio=false 时应整页禁用单音、提示音序列和实时音频流。
  controller.updateDevice(
      {{"ok", true}, {"fw", 5}, {"board_uid", uid}, {"audio", false}},
      {{"ok", true}, {"state", "idle"}, {"tone", 0}},
      {{"ready", false}, {"reason", "audio_disabled"}});
  const auto disabledSnap = controller.snapshot();
  require(!disabledSnap.supported && !disabledSnap.audioStreamSupported &&
              !disabledSnap.melodySupported,
          "info.audio=false disables tone and audio stream support");

  // 旧版 fw=5 未携带 audio 字段或携带 audio=true 时仍兼容启用。
  controller.updateDevice({{"ok", true}, {"fw", 5}, {"board_uid", uid}},
                          {{"ok", true}, {"state", "idle"}, {"tone", 0}},
                          {{"ready", true}});
  const auto legacySnap = controller.snapshot();
  require(legacySnap.supported && legacySnap.audioStreamSupported &&
              legacySnap.melodySupported,
          "legacy fw=5 info without audio key keeps audio enabled");

  controller.updateDevice(
      {{"ok", true}, {"fw", 5}, {"board_uid", uid}, {"audio", true}},
      {{"ok", true}, {"state", "idle"}, {"tone", 0}}, {{"ready", true}});
  const auto enabledSnap = controller.snapshot();
  require(enabledSnap.supported && enabledSnap.audioStreamSupported &&
              enabledSnap.melodySupported,
          "info.audio=true enables audio support");
}

}  // namespace

int main(int argc, char* argv[]) {
  QCoreApplication app(argc, argv);
  try {
    preflightUsesReadback();
    chordWaitsForEachAcceptance();
    interruptedReplyLocksUntilStatus();
    melodyAndStopFollowAcknowledgements();
    shortNoteReturnsToIdle();
    identityChangeInvalidatesDeviceReadback();
    emergencyStopDiscardsInFlightStatus();
    verifiesUnknownOutputOnlyForItsBoard();
    audioStreamStartsPacesAndStops();
    simulatedBoardPlaysWhileReceiving();
    infoAudioCapabilityFlag();
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
