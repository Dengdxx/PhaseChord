/** @file experiment.cpp
 *  @brief 台架试验的命令调度、采集和结果输出。
 */

#include "experiment.hpp"

#include <QDateTime>
#include <QDir>
#include <QThread>
#include <algorithm>
#include <cmath>

#include "communication/can_protocol.h"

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
  // 心跳间隔按发送起点计算，取看门狗时限的 1/4（至多 100 ms）。
  if (!port.exchange("ping", std::max(1, int(std::min(.25, watchdog / 3) * 1000)))["ok"].toBool()) {
    fail("UART heartbeat rejected");
  }
  nextPing = start + std::min(.1, watchdog / 4);
}
Row Experiment::call(QString cmd, bool allowRejected) {
  if (nextPing >= 0 && seconds() >= nextPing) {
    ping();
  }
  // 心跳维持期及 CAN 负载期，UART 请求用看门狗时限的 1/3（限于 1..500 ms）。
  const double timeout = nextPing >= 0 ? watchdog : canTimeout;
  auto r = port.exchange(cmd, timeout > 0 ? std::max(1, int(std::min(.5, timeout / 3) * 1000)) : 500);
  // 高频查询另有状态、录波或表格记录，避免在 events 中重复写入。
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
  // 允许被旧固件拒绝：缺失的键记 null，仍保留可用的运行记录。
  for (const auto& key : keys) {
    auto v = call("get " + key, true).value("value");
    parameters[key] = v.isUndefined() ? QJsonValue::Null : v;
  }
}
void Experiment::power(QString cmd) {
  powered = true;
  call(cmd);
}
// 相邻设备周期跨过的分频点记入 CSV 序号，导入时保留断点。
static qint64 appendStreamTrace(Rows& destination, const Rows& rows, const QString& label, int decimation) {
  qint64 sequence = 0, gaps = 0;
  quint32 previous = 0;
  for (auto row : rows) {
    const auto cycle = quint32(row["cycle"].toInteger());
    const quint32 delta = cycle - previous;
    if (sequence && decimation > 0 && delta != quint32(decimation)) {
      const auto missing = delta ? std::max(1u, (delta - 1) / quint32(decimation)) : 1u;
      sequence += missing;
      gaps += missing;
    }
    row["label"] = label;
    row["sample"] = sequence++;
    destination.append(row);
    previous = cycle;
  }
  return gaps;
}
void Experiment::abort() {
  if (powered) {
    // 先停本机心跳；急停只尽力写出，不代表固件已执行。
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
  if (!streamLabel_.isEmpty()) {
    try {
      // 急停先写出。其应答可能仍在接收队列，停止录波只尽力执行。
      port.exchange("trace stop", 100);
    } catch (const std::exception& e) {
      note(QString("Trace stop: ") + e.what());
    }
    const auto rows = port.takeTraceStream();
    if (!rows.isEmpty()) {
      const auto gaps = appendStreamTrace(traceRows, rows, streamLabel_, streamDecimation_);
      actions[streamLabel_] = Row{{"source", "uart_stream"}, {"aborted", true},
                                  {"decimation", streamDecimation_}, {"requested_decimation", requestedDecimation_},
                                  {"sample_gaps", gaps}};
    }
    streamLabel_.clear();
  }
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
    // 轮询休眠最多约 50 ms，临近截止时按剩余时间缩短并向上取整到毫秒。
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
    // do-while 保证即使时长为零也至少取一个样本。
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
  // 受控停机期间只轮询 status，不再发 ping。
  nextPing = -1;
  idle("controlled_stop", timeout);
}
void Experiment::start(QString mode) {
  watchdog = config("command_timeout_ms") / 1000;
  if (!(watchdog > 0)) {
    fail("Invalid command watchdog");
  }
  // 先在主机侧检查新鲜反馈；固件仍会独立判定是否允许进入闭环。
  wait(
      "closed_loop_ready",
      [](const Row& r) {
        return isIdle(r) && flag(r, "fresh") && flag(r, "encoder_valid") && flag(r, "position_valid");
      },
      1);
  power("start " + mode);
  // 尽早发首个心跳；若启动往返已经耗尽看门狗时限，后面的状态确认仍会失败。
  ping();
  wait("start_" + mode, [&](const Row& r) { return r["state"] == mode && flag(r, "pwm"); }, 1);
}
void Experiment::armTrace(const QString& label, int decimation) {
  const auto command = "trace arm " + QString::number(decimation);
  if (!streamsTrace()) {
    call(command);
    return;
  }
  streamLabel_ = label;
  requestedDecimation_ = decimation;
  streamDecimation_ = 0;
  port.beginTraceStream();
  const auto reply = call(command);
  if (reply["trace"] != "arm" || value(reply, "tick_hz") != value(info, "tick_hz")) {
    fail(label + ": unexpected trace acknowledgement or timer frequency");
  }
  const double actual = number(reply["decimation"], "trace decimation", decimation, 10000);
  if (std::floor(actual) != actual) {
    fail(label + ": invalid trace decimation");
  }
  streamDecimation_ = int(actual);
}

// 流持续到主机停发请求，试验指标只使用触发动作的状态和保持窗口。
static Rows streamActionRows(const Rows& raw, const Row& action, double hz) {
  const auto command = action["command"].toString();
  const bool stop = command == "stop";
  // 数值为串口样本中的 AxisState。
  const int state = command.startsWith("pwm ") ? 1 : command.startsWith("iq ") ? 2 :
                    command.startsWith("move ") ? 3 : stop ? 5 : -1;
  const double duration = action["hold_s"].toDouble(infinity);
  Rows rows;
  quint64 elapsed = 0;
  quint32 previous = 0;
  for (qsizetype i = 0; i < raw.size(); ++i) {
    const auto& row = raw[i];
    const auto tick = quint32(row["tick"].toInteger());
    if (i) { elapsed += quint32(tick - previous); }
    previous = tick;
    if (elapsed / hz > duration) { break; }
    const int observed = row["state"].toInt(-1);
    if (stop && observed == 0) {
      rows.append(row);
      break;
    }
    if (state < 0 || observed == state) { rows.append(row); }
  }
  return rows;
}

Rows Experiment::trace(QString label, Row action) {
  if (streamsTrace()) {
    if (streamLabel_ != label) { fail(label + ": trace was not armed"); }
    if (call("trace stop")["trace"] != "stop") { fail(label + ": unexpected trace stop acknowledgement"); }
    const auto rows = streamActionRows(port.takeTraceStream(), action, value(info, "tick_hz"));
    streamLabel_.clear();
    const auto gaps = appendStreamTrace(traceRows, rows, label, streamDecimation_);
    const bool limited = streamDecimation_ > requestedDecimation_ || gaps != 0;
    action["source"] = "uart_stream";
    action["decimation"] = streamDecimation_;
    action["requested_decimation"] = requestedDecimation_;
    action["sample_gaps"] = gaps;
    action["resolution_limited"] = limited;
    actions[label] = action;
    if (rows.isEmpty()) { fail(label + ": no trace samples in the action window"); }
    check(label + "_trace_samples", rows.size() >= 2, rows.size());
    if (limited) {
      pending(label + "_trace_resolution", "UART sampling interval or gaps limit transient evidence");
    }
    metrics[label] = traceMetrics(rows, value(info, "tick_hz"));
    return rows;
  }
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
  // 64 点是固件记录深度；不足仍保存已读点，但检查项会失败。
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
  // 检查项优先级 fail > pending > pass；error 非空时强制 fail。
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
// 离线演练不创建输出目录，也不打开串口或 CAN。
int runExperiment(const Arguments& a, Console& port) {
  Row profile;
  QString stage = a.command;
  double captureSeconds = 0;
  if (stage == "capture") {
    // 上限 600 s，避免无人值守时长时间占用串口。
    captureSeconds = a.numeric("seconds", std::numeric_limits<double>::min(), 600);
  } else if (stage == "trial") {
    // 标定试验的超时约束标定等待窗口，电流阶跃的超时约束受控停机窗口。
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
      // 是否要求固定点数取决于实机录波协议，连接后再核对保持窗口。
      if (std::floor(d) != d) {
        throw UsageError("Trace decimation must be integral");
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
      // P0/P1 不使能输出（P1 会校零）；已校验阶段名，可以直接按字符串比较。
      throw UsageError("Powered stages require --power");
    }
    if (a.has("can-interface") != a.has("can-channel") || (a.has("can-interface") && stage != "P6")) {
      // CAN 只在 P6 且两项适配器参数都给出时启用。
      throw UsageError("Specify both CAN adapter options for P6");
    }
    // 默认台架配置编入 EXE 资源。
    profile = loadJson(a.get("profile", ":/bench-profile.example.json"));
  }
  const auto portName = a.require("port"), path = a.require("out");
  QFileInfo out(path);
  // 输出目录必须新建，避免本次结果与旧记录混在一起。
  if (!QDir().mkpath(out.absolutePath()) || !out.dir().mkdir(out.fileName())) {
    fail("Expected a new output directory: " + path);
  }
  Experiment b(stage, profile, port);
  // 阶段描述的首项是标题，其余是本流程无法代测的台架证据。
  for (const auto& item : stageDescriptions().value(stage).mid(1)) {
    b.pending(item, "record bench measurements and supporting evidence");
  }
  QString error;
  try {
    port.open(portName);
    b.info = b.call("info");
    const auto initial = b.status("initial");
    // trial 由后续就绪查询和启动流程判断能否运行；其他实机入口在此要求关桥且未 armed。
    if (stage != "trial" && !isIdle(initial)) {
      fail("Begin with axis idle and PWM off");
    }
    if (a.has("can-interface")) {
      // 节点地址由固件配置决定，须为 1–127 的整数。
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
  // 即使正常返回，只要本轮曾尝试使能输出且尚未确认 IDLE，也要先尝试急停再存记录。
  b.abort();
  return b.save(path, error);
}
}  // namespace bench
