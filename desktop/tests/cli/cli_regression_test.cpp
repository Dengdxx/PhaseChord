/** @file cli_regression_test.cpp
 *  @brief 命令行解析与串口分帧回归测试。
 */

// 覆盖原生 CLI 的串口分行解析、诊断命令顺序、零偏增益与配置比较；全部使用假串口和临时文件。
#include <QCoreApplication>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <cmath>
#include <cstring>

#include "cli/experiment.hpp"
#include "communication/audio_stream_wire.h"
#include "communication/stream_wire.h"

using namespace bench;
namespace {
void expect(bool ok, QString what) {
  if (!ok) {
    fail(what);
  }
}
bool rejects(const std::function<void()>& f) {
  try {
    f();
    return false;
  } catch (const std::runtime_error&) {
    return true;
  }
}

// 模拟串口驱动：只在接收方等待读取时交付下一片数据，以覆盖一行 JSON 跨多次 read 的情况。
class Wire : public QIODevice {
 public:
  Wire() {
    open(ReadWrite | Unbuffered);
  }
  QByteArray incoming, request;
  QList<QByteArray> chunks;
  bool isSequential() const override {
    return true;
  }
  bool canReadLine() const override {
    return incoming.contains('\n');
  }
  qint64 bytesAvailable() const override {
    return incoming.size() + QIODevice::bytesAvailable();
  }
  bool waitForReadyRead(int) override {
    if (chunks.isEmpty()) {
      return false;
    }
    incoming += chunks.takeFirst();
    return true;
  }
  qint64 readData(char* dest, qint64 count) override {
    auto n = std::min<qint64>(count, incoming.size());
    std::memcpy(dest, incoming.constData(), n);
    incoming.remove(0, n);
    return n;
  }
  qint64 writeData(const char* data, qint64 count) override {
    request.append(data, count);
    return count;
  }
};
void protocol() {
  Wire wire;
  wire.chunks = {"{\"ok\"", ":true}\r\n"};
  expect(exchangeLine(wire, "ping", 50)["ok"] == true && wire.request == "ping\n", "fragmented UART reply");
  // 精简推流帧（$）与损坏流帧须与 JSON 命令应答隔离，无论是否注册回调。
  StreamSample wireSample{};
  wireSample.tick = 987654U;
  wireSample.state = 3U;
  wireSample.flags = STREAM_FLAG_PWM | STREAM_FLAG_ENCODER_VALID;
  wireSample.iq = 0.75f;
  wireSample.seq = 9U;
  char encodedStream[STREAM_LINE_SIZE + 1];
  expect(StreamWire_Encode(&wireSample, encodedStream) == STREAM_LINE_SIZE,
         "failed to encode compact stream test frame");
  QList<StreamSample> streamFrames;
  wire.chunks = {QByteArray("$malformed\r\n") +
                     QByteArray(encodedStream, STREAM_LINE_SIZE),
                 "{\"ok\":true,\"state\":\"position\"}\n"};
  const auto statusReply =
      exchangeLine(wire, "status", 50,
                   [&](const StreamSample& s) { streamFrames.append(s); });
  expect(statusReply["ok"] == true && statusReply["state"] == "position" &&
             streamFrames.size() == 1 && streamFrames.front().tick == 987654U &&
             streamFrames.front().seq == 9U &&
             std::abs(streamFrames.front().iq - 0.75f) < 1e-6f,
         "compact stream frames were not separated cleanly");
  wire.chunks = {QByteArray(encodedStream, STREAM_LINE_SIZE),
                 "{\"ok\":true}\n"};
  expect(exchangeLine(wire, "ping", 50)["ok"] == true,
         "unsubscribed compact stream frame must still be skipped");
  // @ 音频水位帧在同步命令行等待 JSON 应答时同样须被安全跳过。
  AudioFeedback fbSample{};
  fbSample.buffered_samples = 180U;
  fbSample.capacity_samples = 512U;
  fbSample.last_seq = 3U;
  fbSample.state = AUDIO_STREAM_PLAYING;
  fbSample.flags = AUDIO_FB_FLAG_ACTIVE;
  fbSample.rms_gain_q12 = 4096U;
  char encodedFb[AUDIO_FEEDBACK_LINE_SIZE + 1]{};
  expect(AudioFeedback_Encode(&fbSample, encodedFb) == AUDIO_FEEDBACK_LINE_SIZE,
         "failed to encode audio feedback test frame");
  wire.chunks = {QByteArray(encodedFb, AUDIO_FEEDBACK_LINE_SIZE),
                 "{\"ok\":true,\"active\":1}\n"};
  expect(exchangeLine(wire, "audio status", 50)["active"] == 1,
         "audio feedback frame must not break synchronous JSON reply");
  expect(rejects([&] { exchangeLine(wire, "status", 10); }), "missing UART reply accepted");
  Rows rows;
  // 170 MHz 计数按 uint32 回绕；85 000 000 计数为 0.5 s，64 点首末相距 31.5 s。
  for (int i = 0; i < 64; ++i) {
    rows.append({{"tick", qint64(quint32(0xffffff00u + quint32(i) * 85000000u))},
                 {"iq", .2},
                 {"iq_ref", .3},
                 {"id", -.04},
                 {"da", .4},
                 {"db", .5},
                 {"dc", .6}});
  }
  auto metrics = traceMetrics(rows, 170000000);
  expect(metrics["duration_s"] == 31.5 && metrics["sample_period_s"] == .5 &&
             std::abs(metrics["iq_error_rms_a"].toDouble() - .1) < 1e-10,
         "duration or RMS across timer rollover");
  rows.clear();
  // 目标为负，iq 取反；1.12 相对 1 给出 12% 超调，尾部连续进入容差后才算稳定。
  for (double iq : {0., .05, .5, .91, 1.12, .99, 1., 1.}) {
    rows.append({{"tick", qint64(quint32(0xfffffffeu + rows.size()))}, {"iq", -iq}});
  }
  const auto step = stepResponse(rows, -1, .02, 1000);
  expect(value(step, "iq_rise_10_90_s") > .001 && value(step, "iq_rise_10_90_s") < .002 &&
             std::abs(value(step, "iq_overshoot_a") - .12) < 1e-12 &&
             std::abs(value(step, "iq_settled_in_capture_s") - .005) < 1e-12,
         "signed step timing");
  // 截掉起始段后无法给出上升时间；在进入容差前结束的采集不能报告稳定时间。
  expect(stepResponse(rows.mid(2), -1, .02, 1000)["iq_rise_10_90_s"].isNull() &&
             stepResponse(rows.first(5), -1, .02, 1000)["iq_settled_in_capture_s"].isNull(),
         "partial step reported full response");
}
class Diag : public Console {
 public:
  QStringList calls;
  int fw = 3;
  QString reason = "torque_constant";
  void open(const QString&) override {}
  Row exchange(const QString& s, int) override {
    calls << s;
    if (s == "info") {
      return {{"ok", true}, {"fw", fw}};
    }
    if (s == "status") {
      return {{"state", fw < 3 ? "fault" : "idle"}, {"fault", fw < 3 ? 6 : 0}};
    }
    if (s == "ready position") {
      return {{"ok", true}, {"reason", reason}, {"ready", false}};
    }
    if (s == "open_loop 0 0") {
      return {{"ok", true}};
    }
    if (s == "start current") {
      return {{"ok", false}, {"error", "not_ready"}};
    }
    fail("unexpected diagnostic operation: " + s);
  }
};
void singleTrialParsing() {
  Diag board;
  for (const auto& action : QStringList{"identify",
                                        "zero-noise",
                                        "handturn",
                                        "pwm",
                                        "fault",
                                        "saturation",
                                        "controlled-stop",
                                        "position-hold",
                                        "position-move",
                                        "velocity",
                                        "mode-switch",
                                        "torque-ff",
                                        "cal-cancel",
                                        "compensation",
                                        "can-load",
                                        "can-watchdog",
                                        "rate-step",
                                        "parameters",
                                        "save",
                                        "recover"}) {
    expect(runCli({"trial", action}, board) == 0,
           "default single trial was not dry-run: " + action);
    expect(runCli({"trial", action, "--dry-run"}, board) == 0,
           "explicit single trial dry-run: " + action);
  }
  expect(runCli({"run", "P0"}, board) == 0, "default legacy stage dry-run");
  expect(board.calls.isEmpty(), "default dry-run touched the transport");
}
void diagnostics() {
  Diag d;
  expect(runCli({"doctor", "--port", "COM5", "--for", "position"}, d) == 1 &&
             d.calls == QStringList{"info", "status", "ready position"},
         "diagnostic command order");
  expect(ready(d, "position")["hint"].toString().contains("torque_constant_nm_per_a"),
         "lost board-specific guidance");
  // 已知原因映射为含参数名的详细建议；未知原因原样返回，避免吞掉新固件的信息。
  d.reason = "future_sensor";
  expect(ready(d, "position")["hint"] == "future_sensor", "unknown reason was suppressed");
  d.fw = 2;
  d.calls.clear();
  // fw < 3 的固件不支持 ready 查询，只做 info/status 检查。
  expect(runCli({"doctor", "--port", "COM5"}, d) == 0 && d.calls == QStringList{"info", "status"},
         "legacy firmware queried for readiness");
}
class AudioStreamBoard : public Console {
 public:
  bool simulatedCan = false;
  QStringList calls;
  int rawFrames = 0;
  int buffered = 0;
  std::uint16_t lastSeq = 0;
  std::uint16_t rxPackets = 0;
  AudioFeedbackCallback fbCb;

  void open(const QString&) override {}
  void openCan(const device::CanEndpoint&) override { simulatedCan = true; }
  bool isCan() const override { return simulatedCan; }
  void setAudioFeedbackCallback(AudioFeedbackCallback cb) override {
    fbCb = std::move(cb);
  }
  Row exchange(const QString& s, int) override {
    calls << s;
    if (s == "info") return {{"ok", true}, {"fw", 5}};
    if (s == "status")
      return {{"ok", true}, {"state", "idle"}, {"pwm_hz", 20000.0}};
    if (s == "ready audio") {
      return {{"ok", true},
              {"action", "audio"},
              {"ready", true},
              {"reason", "none"}};
    }
    if (s == "get phase_resistance_ohm") return {{"ok", true}, {"value", 0.8}};
    if (s == "get phase_inductance_h") return {{"ok", true}, {"value", 0.0005}};
    if (s.startsWith("audio start ")) return {{"ok", true}};
    if (s == "audio stop") return {{"ok", true}};
    if (s == "audio status") {
      return {{"ok", true},
              {"rx_packets", rxPackets},
              {"underruns", 0},
              {"drops", 0},
              {"thermal_scale", 1.0}};
    }
    fail("unexpected audio-stream command: " + s);
  }
  bool writeRawFrame(const QByteArray& frame) override {
    AudioStreamFrame decoded{};
    if (!AudioFrame_Decode(frame.constData(), static_cast<size_t>(frame.size()),
                           &decoded)) {
      return false;
    }
    std::int16_t samples[AUDIO_ADPCM_MAX_SAMPLES]{};
    if (AudioFrame_DecodeSamples(&decoded, samples, AUDIO_ADPCM_MAX_SAMPLES) !=
        decoded.count) {
      return false;
    }
    ++rawFrames;
    ++rxPackets;
    lastSeq = decoded.seq;
    buffered += decoded.count;
    return true;
  }
  void pumpAudioFeedback(int) override {
    if (!fbCb || rxPackets == 0U) return;
    buffered = std::max(0, buffered - 200);
    AudioFeedback fb{};
    fb.buffered_samples = static_cast<std::uint16_t>(buffered);
    fb.capacity_samples = 512U;
    fb.last_seq = lastSeq;
    fb.rx_packets = rxPackets;
    fb.state = buffered > 0 ? AUDIO_STREAM_PLAYING : AUDIO_STREAM_IDLE;
    fb.flags = AUDIO_FB_FLAG_ACTIVE | AUDIO_FB_FLAG_D_AXIS;
    fb.rms_gain_q12 = 4096U;
    fbCb(fb);
  }
};

void directCommand() {
  Diag board;
  expect(runCli({"command", "--port", "mock", "status"}, board) == 0 && board.calls == QStringList{"status"},
         "printable ASCII command rejected");
  expect(
      runCli({"command", "--port", "mock", "open_loop 0 0"}, board) == 0 &&
          runCli({"command", "--port", "mock", "start current"}, board) != 0 &&
          board.calls == QStringList{"status", "open_loop 0 0"},
      "direct command must leave powered operations to a bounded trial");

  // 音频注入会向绕组加电压，与直接 PWM 一样不走原始命令入口；
  // tone stop / audio start / audio stop 同样被挡下（只保留只读 audio
  // status）。
  board.calls.clear();
  for (const QString& line : QStringList{
           "tone 0 1000 0.5 200", "tone stop", "audio start 16000 0.3",
           "audio stop", "pwm 0.5 0.5 0.5 100", "impedance 0 0 0.1 0.005 0"}) {
    expect(runCli({"command", "--port", "mock", line}, board) != 0 &&
               board.calls.isEmpty(),
           "powered direct command reached firmware");
  }
  expect(runCli({"audio-stream", "missing.wav"}, board) != 0 &&
             board.calls.isEmpty(),
         "audio-stream rejects nonexistent file before opening transport");
  expect(
      runCli({"audio-stream", "--port", "COM5", "missing.wav"}, board) != 0 &&
          board.calls.isEmpty(),
      "audio-stream rejects live run without --power");

  // 写入临时 WAV 验证 audio-stream --dry-run
  // 不打开设备即可完成重采样与分包预检。
  QTemporaryFile wavFile;
  wavFile.setFileTemplate(QStringLiteral("XXXXXX.wav"));
  expect(wavFile.open(), "open temp wav for cli dry-run");
  QByteArray wav;
  auto put16 = [&](std::uint16_t v) {
    wav.append(static_cast<char>(v & 0xffU));
    wav.append(static_cast<char>((v >> 8U) & 0xffU));
  };
  auto put32 = [&](std::uint32_t v) {
    wav.append(static_cast<char>(v & 0xffU));
    wav.append(static_cast<char>((v >> 8U) & 0xffU));
    wav.append(static_cast<char>((v >> 16U) & 0xffU));
    wav.append(static_cast<char>((v >> 24U) & 0xffU));
  };
  wav.append("RIFF", 4);
  put32(36U + 3200U * 2U);
  wav.append("WAVE", 4);
  wav.append("fmt ", 4);
  put32(16U);
  put16(1U);
  put16(1U);
  put32(16000U);
  put32(32000U);
  put16(2U);
  put16(16U);
  wav.append("data", 4);
  put32(3200U * 2U);
  for (int i = 0; i < 3200; ++i) {
    put16(static_cast<std::uint16_t>(static_cast<std::int16_t>(std::lround(
        12000.0 * std::sin(2.0 * 3.1415926535 * 500.0 * i / 16000.0)))));
  }
  wavFile.write(wav);
  wavFile.flush();
  expect(
      runCli({"audio-stream", "--dry-run", "--codec", "adpcm", "--axis", "d",
              wavFile.fileName()},
             board) == 0 &&
          board.calls.isEmpty(),
      "audio-stream --dry-run decodes and packetizes without opening device");

  // CAN 链路必须被 audio-stream 拒绝；串口加 --power 须走完握手、! 喂帧与 @
  // 反馈闭环。
  AudioStreamBoard canBoard;
  expect(runCli({"audio-stream", "--can-interface", "peakcan", "--power",
                 wavFile.fileName()},
                canBoard) != 0 &&
             canBoard.calls.isEmpty(),
         "audio-stream rejects classic CAN transport");

  AudioStreamBoard streamBoard;
  expect(runCli({"audio-stream", "--port", "COM5", "--power", "--codec",
                 "adpcm", "--axis", "d", wavFile.fileName()},
                streamBoard) == 0,
         "audio-stream live playback succeeds on mock serial console");
  expect(streamBoard.calls.contains("ready audio") &&
             streamBoard.calls.contains("audio start 16000 0.25 d 180") &&
             streamBoard.calls.contains("audio stop") &&
             streamBoard.calls.contains("audio status") &&
             streamBoard.rawFrames ==
                 (3200 + AUDIO_ADPCM_MAX_SAMPLES - 1) / AUDIO_ADPCM_MAX_SAMPLES,
         "audio-stream sent every ADPCM packet and closed cleanly");

  // 控制字符和非 ASCII 字符都须在打开串口前拒绝。
  board.calls.clear();
  for (const QString& line : QStringList{"status\t", QStringLiteral("status é")}) {
    expect(runCli({"command", "--port", "mock", line}, board) != 0 && board.calls.isEmpty(),
           "invalid direct command reached firmware");
  }
}
void offline(QTemporaryDir& tmp) {
  auto zero = tmp.filePath("zero.csv"), known = tmp.filePath("known.csv");
  Row raw{{"fresh", true}, {"raw", QJsonArray{2048, 2000, 2048}}};
  writeCsv(zero, {raw});
  raw["raw"] = QJsonArray{2048, 1900, 2048};
  writeCsv(known, {raw});
  // 零点相与已知电流相的原始均值差为 −100 计数，0.9 A 对应 −0.009 A/count。
  expect(std::abs(.9 / (meanRaw(known, 1) - meanRaw(zero, 1)) + .009) < 1e-12, "phase sign");
  auto invalid = [&](Row sample) {
    writeCsv(known, {sample});
    expect(rejects([&] { meanRaw(known, 2); }), "used invalid ADC phase");
  };
  // 所选 C 相的 raw_valid 为 0、原始码超出 adc_range 或达到 4095 时，均值计算应失败。
  raw["raw_valid"] = QJsonArray{1, 1, 0};
  invalid(raw);
  raw["raw_valid"] = QJsonArray{1, 1, 1};
  raw["adc_range"] = QJsonArray{100, 1800};
  invalid(raw);
  raw.remove("adc_range");
  raw["raw"] = QJsonArray{2048, 2048, 4095};
  invalid(raw);
  auto first = tmp.filePath("base.json"), second = tmp.filePath("new.json");
  Row a{{"stage", "P3"}, {"metrics", Row{{"step", Row{{"iq_peak_a", .1}, {"sample_period_s", .001}}}}}};
  Row b{{"stage", "P3"},
        {"metrics",
         Row{{"step", Row{{"iq_peak_a", .15}, {"sample_period_s", .002}, {"current_limited_samples", 0}}}}}};
  writeJson(first, a);
  writeJson(second, b);
  const auto old = compareRuns(first, second, "step");
  // 旧记录没有运行时参数、动作设置和台架信息；应列入 unrecorded，而不是编造为一致。
  expect(std::abs(old["metrics"]["iq_peak_a"]["delta"].toDouble() - .05) < 1e-12 &&
             old["unrecorded"].toArray().contains("runtime_parameters") &&
             old["unrecorded"].toArray().contains("action_settings"),
         "legacy comparison");
  a["runtime_parameters"] = Row{{"ff", 0}, {"bus_voltage_v", 12}};
  b["runtime_parameters"] = Row{{"ff", 1}};
  a["trace_actions"] = Row{{"step", Row{{"command", "iq .1"}}}};
  b["trace_actions"] = Row{{"step", Row{{"command", "iq .2"}}}};
  a["profile"] = Row{{"bench", Row{{"fixture_and_temperature", "22 C"}}}};
  b["profile"] = Row{{"bench", Row{{"fixture_and_temperature", "23 C"}}}};
  writeJson(first, a);
  writeJson(second, b);
  const auto report = compareRuns(first, second, "step");
  // 参数变化、条件差异和只在一侧出现的指标分开报告，避免把条件差异算成调参效果。
  expect(report["changed_parameters"]["ff"] == QJsonArray{0, 1} &&
             report["unrecorded"].toArray().contains("runtime_parameters.bus_voltage_v") &&
             report["unpaired_metrics"] == QJsonArray{"current_limited_samples"} &&
             report["condition_differences"].toObject().contains("trace.sample_period_s") &&
             report["condition_differences"].toObject().contains("action_settings") &&
             report["condition_differences"]["bench.fixture_and_temperature"] == QJsonArray{"22 C", "23 C"},
         "comparison mismatches");
  expect(rejects([&] { compareRuns(first, second, "missing"); }), "missing comparison accepted");
  b["stage"] = "P4";
  writeJson(second, b);
  expect(rejects([&] { compareRuns(first, second, "step"); }), "cross-stage comparison accepted");
}
}  // namespace
int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  try {
    QTemporaryDir tmp;
    expect(tmp.isValid(), "temp dir");
    protocol();
    diagnostics();
    singleTrialParsing();
    directCommand();
    offline(tmp);
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
  }
}
