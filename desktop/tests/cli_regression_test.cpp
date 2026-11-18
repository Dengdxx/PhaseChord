#include <QCoreApplication>
#include <QTemporaryDir>
#include <cmath>
#include <cstring>

#include "cli/experiment.hpp"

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

// Deliver fragments only when the receiver waits, as a serial driver would.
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
  expect(rejects([&] { exchangeLine(wire, "status", 10); }), "missing UART reply accepted");
  Rows rows;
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
  for (double iq : {0., .05, .5, .91, 1.12, .99, 1., 1.}) {
    rows.append({{"tick", qint64(quint32(0xfffffffeu + rows.size()))}, {"iq", -iq}});
  }
  const auto step = stepResponse(rows, -1, .02, 1000);
  expect(value(step, "iq_rise_10_90_s") > .001 && value(step, "iq_rise_10_90_s") < .002 &&
             std::abs(value(step, "iq_overshoot_a") - .12) < 1e-12 &&
             std::abs(value(step, "iq_settled_in_capture_s") - .005) < 1e-12,
         "signed step timing");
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
    fail("unexpected diagnostic operation: " + s);
  }
};
void diagnostics() {
  Diag d;
  expect(runCli({"doctor", "--port", "COM5", "--for", "position"}, d) == 1 &&
             d.calls == QStringList{"info", "status", "ready position"},
         "diagnostic command order");
  expect(ready(d, "position")["hint"].toString().contains("torque_constant_nm_per_a"),
         "lost board-specific guidance");
  d.reason = "future_sensor";
  expect(ready(d, "position")["hint"] == "future_sensor", "unknown reason was suppressed");
  d.fw = 2;
  d.calls.clear();
  expect(runCli({"doctor", "--port", "COM5"}, d) == 0 && d.calls == QStringList{"info", "status"},
         "legacy firmware queried for readiness");
}
void offline(QTemporaryDir& tmp) {
  auto zero = tmp.filePath("zero.csv"), known = tmp.filePath("known.csv");
  Row raw{{"fresh", true}, {"raw", QJsonArray{2048, 2000, 2048}}};
  writeCsv(zero, {raw});
  raw["raw"] = QJsonArray{2048, 1900, 2048};
  writeCsv(known, {raw});
  expect(std::abs(.9 / (meanRaw(known, 1) - meanRaw(zero, 1)) + .009) < 1e-12, "phase sign");
  auto invalid = [&](Row sample) {
    writeCsv(known, {sample});
    expect(rejects([&] { meanRaw(known, 2); }), "used invalid ADC phase");
  };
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
    offline(tmp);
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
  }
}
