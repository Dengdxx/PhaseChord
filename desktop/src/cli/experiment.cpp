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
#include "hardware_guide/task_execution.hpp"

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
  // 高频状态轮询另有 statusRows
  // 记录；其他命令在发送前留计划，丢失回复仍可追溯。
  const bool recorded = cmd != "status";
  const int index = events.size();
  if (recorded) {
    events.append({{"t_s", seconds()}, {"command", cmd}, {"state", "planned"}});
  }
  auto r = port.exchange(cmd, timeout > 0 ? std::max(1, int(std::min(.5, timeout / 3) * 1000)) : 500);
  if (recorded) {
    events[index]["reply"] = r;
    events[index]["state"] =
        r.value("ok") == false ? "rejected" : "acknowledged";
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
  const double before = config(key);
  const int index = events.size();
  events.append({{"t_s", seconds()},
                 {"parameter", key},
                 {"before", before},
                 {"requested", n},
                 {"state", "planned"}});
  const auto reply = call("set " + key + " " + decimal(n));
  events[index]["reply"] = reply;
  const double readback =
      verifiedSetReadback ? verifiedSetReadback(key) : config(key);
  events[index]["readback"] = readback;
  const bool matched = sameRamValue(readback, decimal(n).toDouble());
  events[index]["state"] = matched ? "verified" : "mismatch";
  if (!matched) {
    fail("RAM readback mismatch: " + key);
  }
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
  const int first = statusRows.size();
  const double started = seconds();
  const double deadline = started + duration;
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
  double maximumGap = gap;
  for (int i = first + 1; i < statusRows.size(); ++i)
    maximumGap = std::max(maximumGap, value(statusRows[i], "t_s") -
                                          value(statusRows[i - 1], "t_s"));
  // 窗口按实际返回时间核对，首个应答迟到不能伪造起始覆盖。
  const bool begin = value(statusRows[first], "t_s") - started <= maximumGap;
  const bool end = deadline - value(statusRows.last(), "t_s") <= maximumGap;
  statusActions[label] =
      Row{{"source", "status_poll"},
          {"complete", true},
          {"first_index", first},
          {"last_index", statusRows.size() - 1},
          {"samples", rows.size()},
          {"duration_s", duration},
          {"window_start_s", started},
          {"window_end_s", deadline},
          {"sample_gaps", 0},
          {"event_coverage", Row{{"begin", begin}, {"end", end}}}};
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
Rows Experiment::trace(QString label, Row action) {
  action["source"] = "unavailable";
  action["evidence_sufficient"] = false;
  actions[label] = action;
  pending(label + "_trace_resolution",
          "Firmware provides no trace. Use an external oscilloscope for "
          "transient evidence.");
  return {};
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
             {"trace_actions", actions},
             {"status_actions", statusActions}});
  print(result.toUpper() + " " + stage + " -> " + path + (error.isEmpty() ? QString() : " (" + error + ")"));
  return result == "fail";
}
namespace {
// 新单项入口用严格执行器；旧 cal/iq-step 与 P0–P6 保留旧固件适配语义。
int runSingleTrial(const Arguments& args, Console& port) {
  guide::ExecutionRequest request;
  request.task = args.action;
  request.trial = args.action;
  request.origin = guide::ExecutionOrigin::Cli;
  if (args.has("profile")) {
    request.profile = loadJson(args.require("profile"));
  }
  const bool allowDualCan =
      args.action == "can-load" || args.action == "can-watchdog";
  const auto target = resolveDeviceTarget(args, allowDualCan);
  const QStringList strings{"fault", "key", "can-interface", "can-channel",
                            "can-mode"};
  const QStringList metadata{"port",    "can-node", "profile",       "out",
                             "uid",     "assembly", "firmware",      "values",
                             "dry-run", "power",    "max-duration-s"};
  for (auto it = args.options.begin(); it != args.options.end(); ++it) {
    if (metadata.contains(it.key())) {
      continue;
    }
    if ((it.key() == "can-interface" || it.key() == "can-channel" ||
         it.key() == "can-mode") &&
        !args.action.startsWith("can-")) {
      continue;
    }
    auto key = it.key();
    key.replace('-', '_');
    request.options[key] =
        strings.contains(it.key())
            ? QJsonValue(it.value())
            : QJsonValue(args.numeric(it.key(), -infinity, infinity));
  }
  if (args.has("duty-a") || args.has("duty-b") || args.has("duty-c")) {
    request.options["duty"] =
        QJsonArray{args.numeric("duty-a", 0, 1), args.numeric("duty-b", 0, 1),
                   args.numeric("duty-c", 0, 1)};
  }
  if (args.has("values")) {
    request.options["values"] = loadJson(args.require("values"));
  }
  if (args.has("max-duration-s")) {
    request.max_duration_s = args.numeric(
        "max-duration-s", std::numeric_limits<double>::min(), 1800);
  }
  if (args.has("dry-run") || !target.isSet()) {
    print("Trial: " + args.action + "\nNo transport opened.");
    printJson({{"trial", request.trial},
               {"profile", request.profile},
               {"options", request.options},
               {"max_duration_s", request.max_duration_s}});
    return 0;
  }
  request.directory = args.get("out");
  request.board_uid = args.get("uid");
  request.firmware = args.get("firmware");
  request.assembly = args.get("assembly");
  request.confirmed = args.has("power");
  openDevice(args, port, allowDualCan);
  // 显式端口但无新目录仅做只读准备，不会发送下一项或任何输出命令。
  if (request.directory.isEmpty()) {
    printJson({{"info", port.exchange("info")},
               {"status", port.exchange("status")},
               {"message", "只读准备；实际执行需新 --out 及 --power。"}});
    return 0;
  }
  std::atomic_bool cancel{false};
  const auto result = guide::run(request, port, cancel);
  printJson(result.execution);
  if (!result.message.isEmpty()) {
    print(result.message);
  }
  return result.success ? 0 : 1;
}
}  // namespace
// 离线演练不创建输出目录，也不打开串口或 CAN。
int runExperiment(const Arguments& a, Console& port) {
  if (a.command == "trial" && a.action != "cal" && a.action != "iq-step") {
    return runSingleTrial(a, port);
  }
  Row profile;
  QString stage = a.command;
  double captureSeconds = 0;
  if (stage == "capture") {
    // 上限 600 s，避免无人值守时长时间占用通信链路。
    captureSeconds = a.numeric("seconds", std::numeric_limits<double>::min(), 600);
    requireDeviceTarget(a);
  } else if (stage == "trial") {
    // 标定试验的超时约束标定等待窗口，电流阶跃的超时约束受控停机窗口。
    Row settings{
        {"action", a.action},
        {"timeout_s", a.numeric("timeout-s", a.action == "cal" ? .5 : .1, a.action == "cal" ? 1800 : 30)}};
    if (a.action == "cal") {
      auto kind = a.positional.first();
      if (!QStringList{"r", "l", "commutation", "encoder", "encoder_refine",
                       "cogging"}
               .contains(kind)) {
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
    const auto target = resolveDeviceTarget(a);
    if (a.has("dry-run") || !target.isSet()) {
      print("Trial: " + a.action + "\nNo transport opened.");
      printJson(settings);
      return 0;
    }
    if (!a.has("power")) {
      throw UsageError("Live trials require --power");
    }
  } else if (stage == "identify-load") {
    // 上限 5 Hz 使半周期容得下拟合所需的 60 ms 积分窗。
    const double low = a.has("low-hz") ? a.numeric("low-hz", .2, 5) : 1;
    const double high = a.has("high-hz") ? a.numeric("high-hz", .2, 5) : 2;
    // 两个频率太近时，残差不能反映与转角成正比的外力矩被并入惯量。
    if (high < 1.5 * low) {
      throw UsageError("Expected --high-hz at least 1.5 times --low-hz");
    }
    const Row settings{{"amplitude_turns",
                        a.numeric("amplitude-turns",
                                  std::numeric_limits<double>::min(), 1000)},
                       {"low_hz", low},
                       {"high_hz", high},
                       {"apply", a.has("apply")}};
    profile[stage] = settings;
    if (a.has("dry-run") || !resolveDeviceTarget(a).isSet()) {
      print("Load identification\nNo transport opened.");
      printJson(settings);
      return 0;
    }
    if (!a.has("power")) {
      throw UsageError("Load identification requires --power");
    }
  } else {
    stage = a.positional.first();
    if (!stageDescriptions().contains(stage)) {
      throw UsageError("Expected stage P0-P6");
    }
    const auto target = resolveDeviceTarget(a, stage == "P6");
    if (a.has("dry-run") || !target.isSet()) {
      print(stage + " " + stageDescriptions()[stage].join("\n") + "\nNo transport opened.");
      return 0;
    }
    if (stage > "P1" && !a.has("power")) {
      // P0/P1 不使能输出（P1 会校零）；已校验阶段名，可以直接按字符串比较。
      throw UsageError("Powered stages require --power");
    }
    // 默认台架配置编入 EXE 资源。
    profile = loadJson(a.get("profile", ":/bench-profile.example.json"));
  }
  const bool allowDualCan = stage == "P6";
  const auto target = requireDeviceTarget(a, allowDualCan);
  const auto path = a.require("out");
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
    openDevice(a, port, allowDualCan);
    b.info = b.call("info");
    const auto initial = b.status("initial");
    // trial 由后续就绪查询和启动流程判断能否运行；其他实机入口在此要求关桥且未 armed。
    if (stage != "trial" && !isIdle(initial)) {
      fail("Begin with axis idle and PWM off");
    }
    if (stage == "P6" && (port.isCan() || a.has("can-interface"))) {
      // 节点地址由固件配置决定，须为 1–127 的整数。
      const double node = b.config("can_node_id");
      if (node < 1 || node > 127 || std::floor(node) != node) {
        fail("Invalid firmware CAN node ID");
      }
      b.can = port.borrowCanLink(int(node));
      if (!b.can) {
        b.can =
            CanLink::open(a.require("can-interface"), a.require("can-channel"),
                          int(node), target.can.fd);
      }
    }
    if (stage == "capture") {
      b.capture("passive", captureSeconds, .1, false);
    } else if (stage == "trial") {
      runTrial(b);
    } else if (stage == "identify-load") {
      runLoadIdentification(b);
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
