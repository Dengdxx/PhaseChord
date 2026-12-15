/** @file cli_regression_test.cpp
 *  @brief 命令行解析与串口分帧回归测试。
 */

// 覆盖原生 CLI 的串口分行解析、诊断命令顺序、零偏增益与配置比较；全部使用假串口和临时文件。
#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <cmath>
#include <cstring>

#include "cli/experiment.hpp"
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
  // tone stop 同样被挡下。
  board.calls.clear();
  for (const QString& line :
       QStringList{"tone 0 1000 0.5 200", "tone stop", "pwm 0.5 0.5 0.5 100",
                   "impedance 0 0 0.1 0.005 0"}) {
    expect(runCli({"command", "--port", "mock", line}, board) != 0 &&
               board.calls.isEmpty(),
           "powered direct command reached firmware");
  }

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
void metricsAndExport(QTemporaryDir& tmp) {
  // 四个间隔为 1/2/3/4 ms，偶数中位数应取中间两值的平均 2.5 ms。
  Rows rows;
  quint32 tick = 0;
  const double periods[] = {1, 2, 3, 4};
  const double iq[] = {.1, -.2, .3, -.4, .5};
  const double position_error[] = {.1, -.3, .2, -.4, .6};
  const double velocity_ref[] = {0, 1, 2, 3, 4};
  const double acceleration_ref[] = {0, -1, -2, -3, -4};
  for (int i = 0; i < 5; ++i) {
    if (i) {
      tick += quint32(periods[i - 1] * 1000);
    }
    rows.append({{"tick", qint64(tick)},
                 {"iq", iq[i]},
                 {"iq_ref", .2},
                 {"id", 0.},
                 {"da", .3},
                 {"db", .3},
                 {"dc", .3},
                 {"position_error", position_error[i]},
                 {"velocity_ref", velocity_ref[i]},
                 {"acceleration_ref", acceleration_ref[i]},
                 {"voltage_limited", i % 2 == 0},
                 {"current_limited", i == 4}});
  }
  auto metrics = traceMetrics(rows, 1000000);
  expect(metrics["sample_period_s"].toDouble() == .0025,
         "even sample period median");
  double squares = 0;
  for (int i = 0; i < 5; ++i) {
    squares += position_error[i] * position_error[i];
  }
  expect(std::abs(metrics["position_error_rms_turns"].toDouble() -
                  std::sqrt(squares / 5)) < 1e-12 &&
             metrics["position_error_peak_turns"].toDouble() == .6 &&
             metrics["velocity_ref_max_turns_s"].toDouble() == 4 &&
             metrics["acceleration_ref_min_turns_s2"].toDouble() == -4 &&
             metrics["voltage_limited_samples"].toInt() == 3 &&
             metrics["current_limited_samples"].toInt() == 1,
         "optional trace metrics");
  // 某一行的类型无效时只跳过该指标，其余指标仍发布。
  rows[2]["velocity_ref"] = "bad";
  rows[1].remove("acceleration_ref");
  metrics = traceMetrics(rows, 1000000);
  expect(!metrics.contains("velocity_ref_min_turns_s") &&
             !metrics.contains("velocity_ref_max_turns_s") &&
             !metrics.contains("acceleration_ref_min_turns_s2") &&
             metrics.contains("position_error_rms_turns") &&
             metrics["current_limited_samples"].toInt() == 1,
         "invalid row drops only its own optional metric");
  // 导出列按首次出现顺序排列：首行内按行键顺序，之后追加新列。
  const auto path = tmp.filePath("order.csv");
  writeCsv(path, Rows{{{"zeta", 1.}, {"alpha", 2.}}, {{"mid", 3.}}});
  QFile file(path);
  expect(file.open(QIODevice::ReadOnly), "read exported csv");
  expect(QString::fromUtf8(file.readAll()) == "alpha,zeta,mid\n2,1,\n,,3\n",
         "export column order");
}

void optionalMetricErrorPriority() {
  const Row sample{
      {"tick", 0},         {"iq", .1}, {"iq_ref", .1}, {"id", 0.},
      {"da", .3},          {"db", .3}, {"dc", .3},     {"position_error", .1},
      {"velocity_ref", .2}};
  // 类型无效时整项跳过，即使另一行是保留为 Double 的 Inf。
  for (int badRow : {0, 1}) {
    Rows rows{sample, sample};
    rows[badRow]["velocity_ref"] = "bad";
    rows[1 - badRow]["velocity_ref"] = infinity;
    expect(rows[1 - badRow]["velocity_ref"].isDouble(),
           "optional metric Inf remains a numeric JSON value");
    const auto metrics = traceMetrics(rows, 1000000);
    expect(!metrics.contains("velocity_ref_min_turns_s") &&
               !metrics.contains("velocity_ref_max_turns_s") &&
               metrics.contains("position_error_rms_turns"),
           "invalid optional metric type suppresses its nonfinite value");
  }

  // 指标的错误顺序保持 position_error 在前，与非有限值所在行的顺序无关。
  Rows rows{sample, sample};
  rows[0]["velocity_ref"] = infinity;
  rows[1]["position_error"] = infinity;
  QString error;
  try {
    traceMetrics(rows, 1000000);
  } catch (const std::runtime_error& e) {
    error = QString::fromUtf8(e.what());
  }
  expect(error == "Invalid or missing numeric value: position_error",
         "optional metric errors follow metric order instead of row order");
}

void csvExportEdges(QTemporaryDir& tmp) {
  const auto path = tmp.filePath("types.csv");
  writeCsv(path,
           Rows{{{"", "empty"},
                 {"alpha", false},
                 {"zeta", QJsonValue(QJsonValue::Null)},
                 {"中文", "逗号,引号\"换行\n回车\r🍊"}},
                {{"alpha", QJsonArray{1, true, QJsonValue(QJsonValue::Null)}},
                 {"mid", Row{{"x", 1}}},
                 {"zeta", ""},
                 {"é", qint64(9007199254740993LL)}},
                {},
                {{"alpha", true},
                 {"mid", QJsonValue(QJsonValue::Null)},
                 {"é", -1.25},
                 {"中文", false}}});
  QFile file(path);
  expect(file.open(QIODevice::ReadOnly), "read typed CSV export");
  const auto expected =
      QStringLiteral(
          ",alpha,zeta,中文,mid,é\n"
          "empty,false,,\"逗号,引号\"\"换行\n回车\r🍊\",,\n"
          ",\"[1,true,null]\",,,\"{\"\"x\"\":1}\",9007199254740993\n"
          ",,,,,\n"
          ",true,,false,,-1.25\n")
          .toUtf8();
  expect(file.readAll() == expected,
         "CSV Unicode keys, JSON types and empty row");
  file.close();
  writeCsv(path, {});
  expect(file.open(QIODevice::ReadOnly) && file.readAll() == expected,
         "empty export changed an existing file");
  const auto missing = tmp.filePath("missing/empty.csv");
  writeCsv(missing, {});
  expect(!QFile::exists(missing), "empty export created a file");
  expect(rejects([&] { writeCsv(tmp.path(), Rows{{}}); }),
         "CSV export accepted a directory target");
  // JSON 解析得到的 UTF-8 键与直接构造的 UTF-16 键可在同表混用。
  const auto parsed = QJsonDocument::fromJson(
                          QStringLiteral("{\"\ue000\":1,\"🍊\":1}").toUtf8())
                          .object();
  const auto mixed = tmp.filePath("mixed-keys.csv");
  writeCsv(mixed, Rows{parsed, Row{{QStringLiteral("\ue000"), 1}}});
  QFile mixedFile(mixed);
  expect(mixedFile.open(QIODevice::ReadOnly) &&
             mixedFile.readAll() ==
                 QStringLiteral("\ue000,🍊\n1,1\n1,\n").toUtf8(),
         "mixed UTF-8 and UTF-16 keys duplicated a column");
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
    metricsAndExport(tmp);
    optionalMetricErrorPriority();
    csvExportEdges(tmp);
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
  }
}
