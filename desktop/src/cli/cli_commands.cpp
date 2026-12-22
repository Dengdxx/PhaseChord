/** @file cli_commands.cpp
 *  @brief 实现 runCli 的独立子命令处理器（力学辨识、音频流、诊断等）。
 */

#include "cli/cli_commands.hpp"

#include <QElapsedTimer>
#include <QMap>
#include <QSerialPortInfo>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>

#include "audio/audio_processor.hpp"
#include "commissioning/parameter_identification.hpp"
#include "device/can_isotp.hpp"
#include "device/gui_proxy.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
// clang-format off
#include <windows.h>
#include <timeapi.h>
// clang-format on
#endif

namespace bench::cli_detail {
namespace {

#ifdef _WIN32
// 在 CLI 音频流播放期间将 Windows 定时等待粒度收紧到 1 ms，退出作用域自动恢复。
struct HighResTimerGuard {
  HighResTimerGuard() : active(timeBeginPeriod(1U) == TIMERR_NOERROR) {}
  ~HighResTimerGuard() {
    if (active) {
      timeEndPeriod(1U);
    }
  }
  HighResTimerGuard(const HighResTimerGuard&) = delete;
  HighResTimerGuard& operator=(const HighResTimerGuard&) = delete;
  bool active = false;
};
#endif

}  // namespace

int runIdentifyMechanics(const Arguments& a, const QStringList& labels) {
  try {
    printJson(identifyMechanics(a, labels));
  } catch (const std::runtime_error& error) {
    // 此子命令把无法读取数据或完成拟合也归为用法错误（退出码 2）。
    throw UsageError(error.what());
  }
  return 0;
}

int runIdentifyMotor(const Arguments& a, Console& console) {
  if (!a.has("power")) {
    throw UsageError("identify-motor requires --power confirmation");
  }
  openDevice(a, console);
  const auto info = console.exchange("info");
  if (!info.value("ok").toBool()) {
    fail("无法读取板卡 info");
  }
  const double tickHz = info.value("tick_hz").toDouble(170000000.0);
  const std::atomic_bool cancel{false};
  QJsonObject out;
  if (a.has("deadtime")) {
    const auto res = commissioning::runDeadtimeIdentification(
        console, {}, cancel, a.has("apply"));
    out = res.toJson();
    out["applied"] = res.ok && a.has("apply");
    if (!a.get("out").isEmpty()) writeJson(a.get("out"), out);
    printJson(out);
    return res.ok ? 0 : 1;
  }
  const double velBwHz =
      a.has("vel-bw-hz") ? a.numeric("vel-bw-hz", 3.0, 80.0) : 0.0;
  const auto res = commissioning::runElectromechanicalIdentification(
      console, {}, tickHz, !a.has("no-loop-init"), cancel, a.has("apply"), {},
      velBwHz);
  out = res.toJson();
  out["applied"] = res.ok && a.has("apply");
  if (!a.get("out").isEmpty()) writeJson(a.get("out"), out);
  printJson(out);
  return res.ok ? 0 : 1;
}

int runListStages() {
  // 只列标题；各阶段的证据项由 run <stage> --dry-run 输出。
  const auto& stages = stageDescriptions();
  for (auto it = stages.begin(); it != stages.end(); ++it) {
    print(it.key() + "  " + it.value().first());
  }
  return 0;
}

int runListPorts() {
  const auto ports = QSerialPortInfo::availablePorts();
  for (const auto& p : ports) {
    print(p.portName() + "\t" + p.description());
  }
  // 未列出端口时提示也走 stdout，退出码仍为 0；提示覆盖最常见的连线与驱动原因。
  if (ports.isEmpty()) {
    print("系统未列出串口。请检查 USB 数据线、驱动及设备供电。");
  }
  return 0;
}

int runListCanChannels(const Arguments& a) {
  const QStringList backends = a.has("can-interface")
                                   ? QStringList{a.require("can-interface")}
                                   : device::availableCanBackends();
  bool anyChannel = false;
  for (const auto& backend : backends) {
    QString error;
    const auto channels = device::availableCanChannels(backend, &error);
    for (const auto& ch : channels) {
      anyChannel = true;
      print(ch.backend + "\t" + ch.channel +
            (ch.description.isEmpty() ? QString() : "\t" + ch.description));
    }
    if (channels.isEmpty() && !error.isEmpty()) {
      print(backend + "\t(unavailable: " + error + ")");
    } else if (channels.isEmpty()) {
      print(backend + "\t(no channels)");
    }
  }
  if (!anyChannel) {
    print(
        "未检测到 CAN 通道。请检查 CAN 适配器、驱动或指定 "
        "--can-interface。");
  }
  return 0;
}

int runAnalyze(const Arguments& a) {
  // 按 label 分组计算，默认使用 G431 的 170 MHz。其他时基须通过 --tick-hz
  // 指定。
  const auto hz =
      a.has("tick-hz") ? a.numeric("tick-hz", 1, infinity) : 170000000;
  QMap<QString, Rows> groups;
  for (const auto& r : loadCsv(a.positional.first())) {
    if (!r.contains("label")) {
      fail("CSV requires a label column");
    }
    groups[r["label"].toString()].append(r);
  }
  Row summary;
  for (auto it = groups.begin(); it != groups.end(); ++it) {
    summary[it.key()] = traceMetrics(it.value(), hz);
  }
  printJson(summary);
  return 0;
}

int runCompare(const Arguments& a) {
  printJson(
      compareRuns(a.positional[0], a.positional[1], a.require("action-label")));
  return 0;
}

int runGain(const Arguments& a) {
  QString phase = a.require("phase");
  int i = QString("abc").indexOf(phase);
  if (phase.size() != 1 || i < 0) {
    throw UsageError("Expected --phase a, b or c");
  }
  double amps = a.numeric("amps", -infinity, infinity);
  double zero = meanRaw(a.require("zero"), i),
         known = meanRaw(a.require("known"), i);
  if (amps == 0 || known == zero) {
    fail("Expected nonzero reference current and distinct ADC means");
  }
  // 两次采集的均值差给出有符号 A/count；command
  // 字段可直接粘贴回固件或串口会话。
  printJson({{"phase", phase},
             {"zero_counts", zero},
             {"known_counts", known},
             {"gain_a_per_count", amps / (known - zero)},
             {"command",
              "set gain_" + phase + " " + decimal(amps / (known - zero))}});
  return 0;
}

int runSingleCommand(const Arguments& a, Console& console) {
  const auto line = a.positional.first();
  const bool invalid_char = std::any_of(
      line.cbegin(), line.cend(),
      [](QChar ch) { return ch.unicode() < u' ' || ch.unicode() > u'~'; });
  if (line.trimmed().isEmpty() || invalid_char) {
    fail("Expected a single printable ASCII command");
  }
  // 这些命令需由限时试验处理人工确认与停机；保留只读的 cal status 与 audio
  // status。
  const auto words = line.simplified().split(' ');
  if (words != QStringList{"cal", "status"} &&
      words != QStringList{"audio", "status"} &&
      QStringList{"start", "iq", "move", "velocity", "torque_ff", "pwm", "cal",
                  "inject", "tone", "audio", "impedance"}
          .contains(words.first().toLower())) {
    fail("Use a bounded run or trial for powered operations");
  }
  openDevice(a, console);
  auto reply = console.exchange(line);
  printJson(reply);
  // 固件拒绝时以退出码 1 结束，回复本身照常打印供排查。
  return reply.value("ok") == false;
}

int runAudioStream(const Arguments& a, Console& console) {
  const QString file = a.positional.first();
  const double volts = a.has("volts") ? a.numeric("volts", 0.001, 50.0) : 0.25;
  const bool followPwm =
      a.has("sample-hz") &&
      a.get("sample-hz").compare("pwm", Qt::CaseInsensitive) == 0;
  int sampleHz = 16000;
  if (a.has("sample-hz") && !followPwm) {
    sampleHz =
        static_cast<int>(std::llround(a.numeric("sample-hz", 4000, 40000)));
  }
  const QString axisName = a.get("axis", "q").toLower();
  if (axisName != "q" && axisName != "d") {
    throw UsageError("Expected --axis q or d");
  }
  const QString codecName = a.get("codec", "adpcm").toLower();
  if (codecName != "adpcm" && codecName != "pcm8" && codecName != "pcm16") {
    throw UsageError("Expected --codec adpcm, pcm8, or pcm16");
  }
  const AudioCodec codec =
      codecName == "pcm16"
          ? AUDIO_CODEC_PCM16
          : (codecName == "pcm8" ? AUDIO_CODEC_PCM8 : AUDIO_CODEC_IMA_ADPCM);
  const double minHz =
      a.has("min-hz") ? a.numeric("min-hz", 100.0, 10000.0) : 180.0;
  const double maxSeconds =
      a.has("max-seconds") ? a.numeric("max-seconds", 0.1, 3600.0) : 600.0;
  const bool rlEq = !a.has("no-rl-eq");

  const auto decoded = phasechord::audio::LoadAudioFile(file);
  if (!decoded.ok) {
    fail(decoded.error);
  }

  const auto target = resolveDeviceTarget(a);
  double pwmHz = 20000.0;
  double resistance = 2.55;
  double inductance = 0.00086;
  double currentBandwidthHz = 0.0;
  const bool live = !a.has("dry-run") && target.isSet();
  if (live) {
    if (!a.has("power")) {
      throw UsageError("Live audio streaming requires --power");
    }
    openDevice(a, console);
    if (console.isCan()) {
      fail(
          "Real-time PCM audio streaming is only supported over USB "
          "serial; use --port");
    }
    const auto info = console.exchange("info");
    if (value(info, "fw") < 5) {
      fail("Firmware protocol v5+ is required for audio streaming");
    }
    if (info.contains("audio") && info["audio"].isBool() &&
        !info["audio"].toBool()) {
      fail(
          "Firmware was built with PHASECHORD_AUDIO=OFF "
          "(info.audio=false)");
    }
    const auto status = console.exchange("status");
    if (status["pwm_hz"].toDouble() > 0.0) {
      pwmHz = status["pwm_hz"].toDouble();
    }
    if (followPwm) {
      sampleHz = static_cast<int>(std::llround(pwmHz));
    }
    if (sampleHz < 4000 || sampleHz > static_cast<int>(std::llround(pwmHz))) {
      fail(QString("Sample rate %1 Hz exceeds valid 4000..%2 Hz range")
               .arg(sampleHz)
               .arg(static_cast<int>(std::llround(pwmHz))));
    }
    const int maxSamples =
        codec == AUDIO_CODEC_PCM16
            ? AUDIO_PCM16_MAX_SAMPLES
            : (codec == AUDIO_CODEC_PCM8 ? AUDIO_PCM8_MAX_SAMPLES
                                         : AUDIO_ADPCM_MAX_SAMPLES);
    const double wireBitsPerSec =
        (static_cast<double>(sampleHz) / static_cast<double>(maxSamples)) *
        static_cast<double>(AUDIO_FRAME_LINE_SIZE) * 10.0;
    if (wireBitsPerSec > 921600.0 * 0.85) {
      fail("Sample rate and codec exceed 921600 baud UART bandwidth budget");
    }
    const auto rd = ready(console, "audio");
    if (!rd["ready"].toBool()) {
      fail("Device not ready for audio: " + rd["reason"].toString());
    }
    const auto rReply = console.exchange("get phase_resistance_ohm");
    const auto lReply = console.exchange("get phase_inductance_h");
    const auto bwReply = console.exchange("get current_bandwidth_hz");
    if (rReply["ok"].toBool()) resistance = rReply["value"].toDouble();
    if (lReply["ok"].toBool()) inductance = lReply["value"].toDouble();
    if (bwReply["ok"].toBool()) {
      currentBandwidthHz = bwReply["value"].toDouble();
    }
  } else if (followPwm) {
    sampleHz = 20000;
  }

  phasechord::audio::AudioDspOptions dsp;
  dsp.targetSampleHz = sampleHz;
  dsp.pwmHz = pwmHz;
  dsp.highPassHz = minHz;
  dsp.rlPreEmphasis = rlEq;
  dsp.phaseResistanceOhm = resistance;
  dsp.phaseInductanceH = inductance;
  dsp.currentBandwidthHz = currentBandwidthHz;
  const auto processed = phasechord::audio::ProcessAudio(decoded.buffer, dsp);
  phasechord::audio::AudioStreamPacketizer packetizer(
      processed.pcm16, processed.sampleRateHz, codec);
  if (packetizer.empty()) {
    fail("Audio contains no playable samples");
  }
  if (!live) {
    printJson({{"dry_run", true},
               {"file", file},
               {"sample_hz", processed.sampleRateHz},
               {"codec", codecName},
               {"axis", axisName},
               {"volts", volts},
               {"min_hz", minHz},
               {"rl_eq", rlEq},
               {"duration_s", packetizer.durationS()},
               {"frames", static_cast<qint64>(packetizer.totalFrames())},
               {"peak_norm", processed.peakNorm},
               {"rms_norm", processed.rmsNorm}});
    return 0;
  }

  AudioFeedback latestFb{};
  bool haveFb = false;
  int ringCapacity = 512;
  std::size_t ackedFrame = 0;
  std::size_t ackedSamples = 0;
  std::size_t nextFrame = 0;
  QElapsedTimer wall;
  qint64 lastFbMs = 0;
  console.setAudioFeedbackCallback([&](const AudioFeedback& fb) {
    latestFb = fb;
    haveFb = true;
    if (fb.capacity_samples > 0U) {
      ringCapacity = static_cast<int>(fb.capacity_samples);
    }
    lastFbMs = wall.elapsed();
    while (ackedFrame < nextFrame) {
      const auto seq = packetizer.frameAt(ackedFrame).seq;
      if (seq == fb.last_seq) {
        ++ackedFrame;
        ackedSamples = packetizer.sampleOffsetAtFrame(ackedFrame);
        break;
      }
      const std::uint16_t delta = static_cast<std::uint16_t>(fb.last_seq - seq);
      if (delta == 0U || delta > 1024U) break;
      ++ackedFrame;
      ackedSamples = packetizer.sampleOffsetAtFrame(ackedFrame);
    }
  });

  const auto startCmd = QString("audio start %1 %2 %3 %4")
                            .arg(processed.sampleRateHz)
                            .arg(decimal(volts), axisName, decimal(minHz));
  const auto started = console.exchange(startCmd);
  if (!started["ok"].toBool()) {
    console.setAudioFeedbackCallback({});
    fail("Firmware rejected audio start: " + started["error"].toString());
  }
  const int startedCapacity = started["audio"].toObject()["capacity"].toInt(0);
  if (startedCapacity > 0) {
    ringCapacity = startedCapacity;
  }

  wall.start();
  const qint64 maxMs = static_cast<qint64>(std::llround(maxSeconds * 1000.0));
  const int maxSamplesPerFrame =
      codec == AUDIO_CODEC_PCM16
          ? AUDIO_PCM16_MAX_SAMPLES
          : (codec == AUDIO_CODEC_PCM8 ? AUDIO_PCM8_MAX_SAMPLES
                                       : AUDIO_ADPCM_MAX_SAMPLES);
  const double framesPerSec = static_cast<double>(processed.sampleRateHz) /
                              static_cast<double>(maxSamplesPerFrame);
  // 40 kHz PCM8 与 20 kHz PCM16 同为 645 fps，须按帧率与采样率缩短等待。
  const int feedbackWaitMs =
      (framesPerSec >= 400.0 || processed.sampleRateHz >= 30000) ? 1 : 2;
  bool interrupted = false;
  QString stallReason;
  try {
#ifdef _WIN32
    HighResTimerGuard timerGuard;
#endif
    while (wall.elapsed() < maxMs) {
      checkInterrupted();
      console.pumpAudioFeedback(0);
      if (haveFb && (latestFb.flags & AUDIO_FB_FLAG_ACTIVE) == 0U) {
        if (nextFrame >= packetizer.totalFrames()) {
          break;
        }
        stallReason = "Firmware stopped audio playback early";
        break;
      }
      if (wall.elapsed() - lastFbMs >= 500) {
        stallReason = "Timed out waiting for audio feedback (@) from firmware";
        break;
      }
      const auto sentSamples = packetizer.sampleOffsetAtFrame(nextFrame);
      const double inFlight =
          sentSamples > ackedSamples
              ? static_cast<double>(sentSamples - ackedSamples)
              : 0.0;
      double consumed = 0.0;
      if (haveFb && latestFb.state == AUDIO_STREAM_PLAYING) {
        consumed = static_cast<double>(
                       std::max<qint64>(0, wall.elapsed() - lastFbMs)) *
                   processed.sampleRateHz / 1000.0;
      }
      double estFill =
          std::max(0.0, (haveFb ? latestFb.buffered_samples : 0.0) + inFlight -
                            consumed);
      const double targetFill =
          std::clamp(std::floor(static_cast<double>(ringCapacity) * 0.75),
                     256.0, std::max(256.0, ringCapacity - 128.0));
      QList<QByteArray> batch;
      std::size_t pendingFrame = nextFrame;
      while (batch.size() < 8 && pendingFrame < packetizer.totalFrames() &&
             estFill + packetizer.frameAt(pendingFrame).count <= targetFill) {
        batch.append(packetizer.encodedLineAt(pendingFrame));
        estFill += packetizer.frameAt(pendingFrame).count;
        ++pendingFrame;
      }
      const int sentThisPass = static_cast<int>(batch.size());
      if (sentThisPass > 0) {
        if (!console.writeRawFrames(batch)) {
          fail("Failed while writing audio frame batch to serial port");
        }
        nextFrame = pendingFrame;
      }
      if (nextFrame >= packetizer.totalFrames() &&
          (!haveFb || latestFb.buffered_samples <= 8U ||
           (latestFb.flags & AUDIO_FB_FLAG_ACTIVE) == 0U)) {
        break;
      }
      const bool bufferFull =
          nextFrame < packetizer.totalFrames() &&
          estFill + packetizer.frameAt(nextFrame).count > targetFill;
      console.pumpAudioFeedback(
          (sentThisPass == 0 || bufferFull) ? feedbackWaitMs : 0);
    }
  } catch (const std::runtime_error&) {
    interrupted = true;
  }

  console.setAudioFeedbackCallback({});
  if (interrupted) {
    const bool sent = console.emergencyStop();
    fail(sent ? "Audio stream interrupted; emergencyStop sent"
              : "Audio stream interrupted; failed to send emergencyStop — "
                "disconnect power immediately");
  }
  if (!stallReason.isEmpty()) {
    QString details;
    try {
      (void)console.exchange("audio stop");
      const auto st = console.exchange("status");
      details = QString(" (state=%1, fault=%2)")
                    .arg(st["state"].toString())
                    .arg(st["fault"].toInt());
    } catch (const std::runtime_error&) {
    }
    fail(stallReason + details);
  }
  (void)console.exchange("audio stop");
  const auto finalStatus = console.exchange("audio status");
  printJson({{"ok", true},
             {"file", file},
             {"frames_sent", static_cast<qint64>(nextFrame)},
             {"frames_total", static_cast<qint64>(packetizer.totalFrames())},
             {"elapsed_s", wall.elapsed() / 1000.0},
             {"rx_packets", finalStatus["rx_packets"]},
             {"underruns", finalStatus["underruns"]},
             {"drops", finalStatus["drops"]},
             {"thermal_scale", finalStatus["thermal_scale"]}});
  return 0;
}

int runExportScope(const Arguments& a) {
  if (!a.has("via-gui")) {
    throw UsageError("export-scope requires --via-gui");
  }
  device::GuiProxyClient client;
  const QJsonObject result = client.exportScope(a.positional.first());
  printJson(result);
  return 0;
}

int runDoctor(const Arguments& a, Console& console) {
  // doctor：先读 info/status；固件协议 v3 起才支持逐动作 ready
  // 查询，旧固件只报告基本状态。
  QStringList actions{"current",     "position", "r",      "l",
                      "commutation", "encoder",  "cogging"};
  if (a.has("for")) {
    QStringList allowed = actions;
    allowed.append("encoder_refine");
    allowed.append("impedance");
    allowed.append("audio");
    if (!allowed.contains(a.get("for"))) {
      throw UsageError("Unknown readiness action");
    }
    actions = {a.get("for")};
  }
  const auto target = openDevice(a, console);
  const auto info = console.exchange("info"),
             status = console.exchange("status");
  if (!info["ok"].toBool() || !status["state"].isString()) {
    fail("Invalid info/status reply");
  }
  bool supported = value(info, "fw") >= 3;
  Row checks;
  if (supported) {
    for (const auto& action : actions) {
      checks[action] = ready(console, action);
    }
  }
  if (a.has("json")) {
    printJson({{"info", info},
               {"status", status},
               {"actions", checks},
               {"readiness_supported", supported}});
  } else {
    print(target.displayName() + " · 固件协议 " + decimal(value(info, "fw")) +
          " · " + info.value("board_uid").toString("UID 未提供"));
    const auto pwm = status.contains("pwm")
                         ? (flag(status, "pwm") ? "已启用" : "关闭")
                         : "未报告";
    print(
        "轴状态 " + status["state"].toString() + " · PWM " + pwm + " · 编码器" +
        (status["encoder_valid"].toVariant().toBool() ? "有效" : "无有效读数"));
    for (const auto& reason : faultDescriptions(status)) print(reason);
    if (!supported) {
      print("固件不支持按动作查询");
    }
    for (const auto& action : actions) {
      if (checks.contains(action)) {
        const auto r = checks[action].toObject();
        print(action.leftJustified(14) +
              (r["ready"].toBool() ? QString("就绪")
                                   : "未就绪 [" + r["reason"].toString() +
                                         "] " + r["hint"].toString()));
      }
    }
  }
  // 指定 --for 时，未就绪或协议版本不支持动作查询都返回 1。
  return a.has("for") && !checks[a.get("for")].toObject()["ready"].toBool();
}

}  // namespace bench::cli_detail
