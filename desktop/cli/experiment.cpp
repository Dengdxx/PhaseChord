#include "experiment.hpp"

#include <QDateTime>
#include <QDir>
#include <QThread>
#include <algorithm>
#include <cmath>

#include "../../communication/can_protocol.h"

namespace bench {
Experiment::Experiment(QString name, Row p, Console& uart)
    : stage(name), profile(p), settings(p[name.toLower()].toObject()), port(uart) {
  clock.start();
}
bool isIdle(const Row& s) {
  return s["state"] == "idle" && !flag(s, "pwm") && !flag(s, "armed");
}
double Experiment::setting(QString key, double fallback, double min, double max) const {
  return number(settings.contains(key) ? settings.value(key) : QJsonValue(fallback), stage + "." + key, min,
                max);
}
void Experiment::note(QString msg) {
  print(msg);
  events.append({{"t_s", seconds()}, {"message", msg}});
}
void Experiment::check(QString key, bool yes, QJsonValue v) {
  checks.append({{"name", key}, {"status", yes ? "pass" : "fail"}, {"value", v}});
}
void Experiment::pending(QString key, QString why) {
  checks.append({{"name", key}, {"status", "pending"}, {"reason", why}});
}
void Experiment::ping() {
  const auto start = seconds();
  if (!port.exchange("ping", std::max(1, int(std::min(.25, watchdog / 3) * 1000)))["ok"].toBool()) {
    fail("UART heartbeat rejected");
  }
  nextPing = start + std::min(.1, watchdog / 4);
}
Row Experiment::call(QString cmd, bool allowRejected) {
  if (nextPing >= 0 && seconds() >= nextPing) {
    ping();
  }
  const double timeout = nextPing >= 0 ? watchdog : canTimeout;
  auto r = port.exchange(cmd, timeout > 0 ? std::max(1, int(std::min(.5, timeout / 3) * 1000)) : 500);
  if (cmd != "status" && !cmd.startsWith("trace get ") && !cmd.startsWith("table ")) {
    events.append({{"t_s", seconds()}, {"command", cmd}, {"reply", r}});
  }
  if (!allowRejected && r.value("ok") == false) {
    fail(cmd + ": " + r.value("error").toString("rejected"));
  }
  return r;
}
Row Experiment::status(QString label) {
  auto r = call("status");
  auto log = r;
  log["label"] = label;
  log["t_s"] = seconds();
  statusRows.append(log);
  return r;
}
double Experiment::config(QString key) {
  return value(call("get " + key), "value");
}
void Experiment::set(QString key, double n) {
  call("set " + key + " " + decimal(n));
}
void Experiment::recordParameters(const QStringList& keys) {
  for (const auto& key : keys) {
    auto v = call("get " + key, true).value("value");
    parameters[key] = v.isUndefined() ? QJsonValue::Null : v;
  }
}
void Experiment::power(QString cmd) {
  powered = true;
  call(cmd);
}
void Experiment::abort() {
  if (!powered) {
    return;
  }
  nextPing = -1;
  if (can) {
    try {
      can->send(CAN_ESTOP);
    } catch (const std::exception& e) {
      note(QString("CAN estop: ") + e.what());
    }
  }
  note(port.emergencyStop() ? "Sent UART estop after abort. Verify bridge outputs are off."
                            : "UART estop write failed. Use the bench cutoff.");
}
Row Experiment::wait(QString label, Predicate done, double timeout, bool allowFault) {
  auto deadline = seconds() + timeout;
  while (seconds() < deadline) {
    auto r = status(label);
    if (done(r)) {
      return r;
    }
    if (!allowFault && r["state"] == "fault") {
      fail(label + ": axis fault");
    }
    QThread::msleep(static_cast<unsigned long>(std::ceil(1000 * std::clamp(deadline - seconds(), 0., .05))));
  }
  fail(label + ": timed out");
}
Rows Experiment::capture(QString label, double duration, double gap, bool healthy, Predicate bounds) {
  auto deadline = seconds() + duration;
  Rows rows;
  do {
    auto r = status(label);
    if (healthy && (r["state"] == "fault" || !flag(r, "fresh"))) {
      fail(label + ": stale sample or fault");
    }
    if (bounds && !bounds(r)) {
      fail(label + ": exceeded motion bounds or lost position control");
    }
    rows.append(r);
    QThread::msleep(static_cast<unsigned long>(std::ceil(1000 * std::clamp(deadline - seconds(), 0., gap))));
  } while (seconds() < deadline);
  return rows;
}
Row Experiment::idle(QString label, double timeout) {
  auto r = wait(label, isIdle, timeout);
  powered = false;
  nextPing = -1;
  canTimeout = 0;
  return r;
}
void Experiment::stop(double timeout) {
  call("stop");
  nextPing = -1;
  idle("controlled_stop", timeout);
}
void Experiment::start(QString mode) {
  watchdog = config("command_timeout_ms") / 1000;
  if (!(watchdog > 0)) {
    fail("Invalid command watchdog");
  }
  wait(
      "closed_loop_ready",
      [](const Row& r) {
        return isIdle(r) && flag(r, "fresh") && flag(r, "encoder_valid") && flag(r, "position_valid");
      },
      1);
  power("start " + mode);
  ping();
  wait("start_" + mode, [&](const Row& r) { return r["state"] == mode && flag(r, "pwm"); }, 1);
}
Rows Experiment::trace(QString label, Row action) {
  const auto s = wait(label, [](const Row& r) { return flag(r, "trace_ready"); }, 2);
  int count = int(number(s.value("trace_count"), "trace_count", 0, 64));
  Rows rows;
  for (int i = 0; i < count; ++i) {
    auto r = call("trace get " + QString::number(i));
    r.remove("ok");
    rows << r;
    r["label"] = label;
    r["sample"] = i;
    traceRows << r;
  }
  check(label + "_trace_length", count == 64, count);
  metrics[label] = traceMetrics(rows, value(info, "tick_hz"));
  if (!action.isEmpty()) {
    actions[label] = action;
  }
  return rows;
}
static QJsonArray jsonRows(const Rows& rows) {
  QJsonArray a;
  for (const auto& r : rows) {
    a.append(r);
  }
  return a;
}
int Experiment::save(QString path, QString error) {
  QString result = "pass";
  for (const auto& c : checks) {
    if (c["status"] == "fail") {
      result = "fail";
      break;
    }
    if (c["status"] == "pending") {
      result = "pending";
    }
  }
  if (!error.isEmpty()) {
    result = "fail";
  }
  QDir dir(path);
  writeCsv(dir.filePath("status.csv"), statusRows);
  writeCsv(dir.filePath("trace.csv"), traceRows);
  writeCsv(dir.filePath("tables.csv"), tableRows);
  writeCsv(dir.filePath("can.csv"), canRows);
  writeJson(dir.filePath("result.json"),
            {{"stage", stage},
             {"timestamp", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
             {"result", result},
             {"error", error.isEmpty() ? QJsonValue::Null : QJsonValue(error)},
             {"info", info},
             {"profile", profile},
             {"checks", jsonRows(checks)},
             {"metrics", metrics},
             {"events", jsonRows(events)},
             {"runtime_parameters", parameters},
             {"trace_actions", actions}});
  print(result.toUpper() + " " + stage + " -> " + path + (error.isEmpty() ? QString() : " (" + error + ")"));
  return result == "fail";
}
int runExperiment(const Arguments& a, Console& port) {
  Row profile;
  QString stage = a.command;
  double captureSeconds = 0;
  if (stage == "capture") {
    captureSeconds = a.numeric("seconds", std::numeric_limits<double>::min(), 600);
  } else if (stage == "trial") {
    Row settings{
        {"action", a.action},
        {"timeout_s", a.numeric("timeout-s", a.action == "cal" ? .5 : .1, a.action == "cal" ? 1800 : 30)}};
    if (a.action == "cal") {
      auto kind = a.positional.first();
      if (!QStringList{"r", "l", "commutation", "encoder", "cogging"}.contains(kind)) {
        throw UsageError("Unknown calibration");
      }
      settings["kind"] = kind;
    } else {
      auto amps = a.numeric("amps", -100, 100);
      if (!amps) {
        throw UsageError("Expected nonzero --amps");
      }
      auto d = a.has("trace-decimation") ? a.numeric("trace-decimation", 1, 500) : 16;
      auto hold = a.numeric("hold-s", .2, 5);
      if (std::floor(d) != d || 63 * d > hold * 40000) {
        throw UsageError("Trace does not fit the hold interval");
      }
      settings["trace_decimation"] = d;
      settings["amps"] = amps;
      settings["hold_s"] = hold;
      settings["max_iq_error_a"] = a.numeric("max-iq-error-a", std::numeric_limits<double>::min(), 100);
      settings["max_id_a"] = a.numeric("max-id-a", std::numeric_limits<double>::min(), 100);
    }
    profile["trial"] = settings;
    if (a.has("dry-run")) {
      print("Trial: " + a.action + "\nNo transport opened.");
      printJson(settings);
      return 0;
    }
    if (!a.has("power")) {
      throw UsageError("Live trials require --power");
    }
  } else {
    stage = a.positional.first();
    if (!stageDescriptions().contains(stage)) {
      throw UsageError("Expected stage P0-P6");
    }
    if (a.has("dry-run")) {
      print(stage + " " + stageDescriptions()[stage].join("\n") + "\nNo transport opened.");
      return 0;
    }
    if (stage > "P1" && !a.has("power")) {
      throw UsageError("Powered stages require --power");
    }
    if (a.has("can-interface") != a.has("can-channel") || (a.has("can-interface") && stage != "P6")) {
      throw UsageError("Specify both CAN adapter options for P6");
    }
    profile = loadJson(a.get("profile", ":/bench-profile.example.json"));
  }
  const auto portName = a.require("port"), path = a.require("out");
  QFileInfo out(path);
  if (!QDir().mkpath(out.absolutePath()) || !out.dir().mkdir(out.fileName())) {
    fail("Expected a new output directory: " + path);
  }
  Experiment b(stage, profile, port);
  for (const auto& item : stageDescriptions().value(stage).mid(1)) {
    b.pending(item, "record in docs/hardware-tests/" + stage + ".md");
  }
  QString error;
  try {
    port.open(portName);
    b.info = b.call("info");
    const auto initial = b.status("initial");
    if (stage != "trial" && !isIdle(initial)) {
      fail("Begin with axis idle and PWM off");
    }
    if (a.has("can-interface")) {
      const double node = b.config("can_node_id");
      if (node < 1 || node > 127 || std::floor(node) != node) {
        fail("Invalid firmware CAN node ID");
      }
      b.can = CanLink::open(a.require("can-interface"), a.require("can-channel"), int(node));
    }
    if (stage == "capture") {
      b.capture("passive", captureSeconds, .1, false);
    } else if (stage == "trial") {
      runTrial(b);
    } else {
      runStage(b);
    }
  } catch (const std::exception& e) {
    error = QString::fromUtf8(e.what());
  }
  b.abort();
  return b.save(path, error);
}
}  // namespace bench
