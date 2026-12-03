/** @file task_execution.cpp
 *  @brief 独占传输上的单项台架任务与写前执行记录。
 */

#include "task_execution.hpp"

#include <QDateTime>
#include <QDir>
#include <QRegularExpression>
#include <QThread>
#include <algorithm>
#include <cmath>

#include "cli/experiment.hpp"
#include "communication/can_protocol.h"
#include "guide_execution_limits.hpp"
#include "guide_firmware_identity.hpp"

namespace guide {
namespace {
using bench::Console;
using bench::Row;
using Progress = std::function<void(const Row&)>;

const QStringList trials{"identify",      "zero-noise",    "handturn",
                         "pwm",           "fault",         "cal",
                         "iq-step",       "saturation",    "controlled-stop",
                         "position-hold", "position-move", "velocity",
                         "mode-switch",   "torque-ff",     "cal-cancel",
                         "compensation",  "can-load",      "can-watchdog",
                         "rate-step",     "parameters",    "save",
                         "recover"};
// 向导常规参数/位置试验仍要求的 14 项基础读回键。
const QStringList requiredReadbackKeys{"bus_voltage_v",
                                       "current_limit_a",
                                       "trip_current_a",
                                       "pole_pairs",
                                       "calibration_voltage_v",
                                       "calibration_current_a",
                                       "calibration_resistance_target_a",
                                       "calibration_resistance_max_beta_ratio",
                                       "calibration_settle_s",
                                       "calibration_speed_turns_s",
                                       "torque_constant_nm_per_a",
                                       "torque_limit_nm",
                                       "velocity_limit_turns_s",
                                       "position_kp"};
// GUI 可写入台架、标定和环路调参所需的 RAM 字段。
const QStringList guiWritableParamKeys{
    "bus_voltage_v",
    "current_limit_a",
    "trip_current_a",
    "pole_pairs",
    "calibration_voltage_v",
    "calibration_current_a",
    "calibration_resistance_target_a",
    "calibration_resistance_max_beta_ratio",
    "calibration_settle_s",
    "calibration_speed_turns_s",
    "current_bandwidth_hz",
    "iq_slew_a_s",
    "deadtime_comp_v",
    "deadtime_blend_a",
    "resistance_feedforward_enabled",
    "inductance_feedforward_enabled",
    "back_emf_feedforward_enabled",
    "torque_constant_nm_per_a",
    "torque_limit_nm",
    "velocity_limit_turns_s",
    "position_kp",
    "position_ki",
    "position_kd",
    "outer_loop_mode",
    "cascade_position_kp",
    "velocity_kp",
    "velocity_ki",
    "velocity_integral_limit_nm",
    "position_integral_limit_nm",
    "trajectory_velocity_turns_s",
    "trajectory_accel_turns_s2",
};

bool validUid(const QString& uid) {
  static const QRegularExpression pattern("^[0-9a-f]{24}$");
  return pattern.match(uid).hasMatch();
}
bool stopped(const Row& row) {
  return row["ok"].toBool() &&
         (row["state"] == "idle" || row["state"] == "fault") &&
         !bench::flag(row, "pwm") && !bench::flag(row, "armed") &&
         !bench::flag(row, "zero_active");
}
bool effect(const QString& command) {
  const auto verb = command.section(' ', 0, 0);
  return QStringList{"zero", "start", "pwm",      "cal",       "inject",
                     "iq",   "move",  "velocity", "torque_ff", "set",
                     "stop", "save",  "clear",    "cfg"}
             .contains(verb) &&
         command != "cal status" && !command.startsWith("cfg read ") &&
         command != "cfg snapshot";
}
bool output(const QString& command) {
  return command == "zero" || command.startsWith("start ") ||
         command.startsWith("pwm ") ||
         (command.startsWith("cal ") && command != "cal status");
}
QString readiness(const QString& command) {
  if (command.startsWith("start ")) {
    return command.mid(6);
  }
  if (command.startsWith("cal ") && command != "cal status") {
    return command.mid(4);
  }
  if (command.startsWith("pwm ")) {
    return "pwm";
  }
  return {};
}
Row options(const ExecutionRequest& request) {
  Row settings = request.profile["trial"].toObject();
  for (auto it = request.options.begin(); it != request.options.end(); ++it) {
    settings[it.key()] = it.value();
  }
  return settings;
}
void validate(const ExecutionRequest& request, bool simulation) {
  if (request.task.isEmpty() || !trials.contains(request.trial) ||
      request.directory.isEmpty() || !std::isfinite(request.max_duration_s) ||
      request.max_duration_s <= 0 || request.max_duration_s > 1800) {
    bench::fail("任务、单项名称、新结果目录或总时限无效。");
  }
  if (!simulation && request.source != "device") {
    bench::fail("实机执行来源须为 device；模拟请使用 simulate。");
  }
  if (request.trial != "identify" &&
      (!validUid(request.board_uid) || request.assembly.trimmed().isEmpty())) {
    bench::fail("请先核对本次板卡 UID 与人工装配标识。");
  }
  const auto settings = options(request);
  if (request.trial == "handturn") {
    const auto duration =
        bench::number((settings.contains("handturn_s") ? settings["handturn_s"]
                                                       : QJsonValue(15)),
                      "handturn_s", 3, 60);
    if (duration >= request.max_duration_s)
      bench::fail("手转采集时长必须小于总预算，须留出只读预检和收尾时间。");
  }
  if (request.trial == "compensation") {
    const auto duration = bench::number(settings.contains("comparison_s")
                                            ? settings["comparison_s"]
                                            : QJsonValue(2),
                                        "comparison_s", 1, 60);
    if (duration * 4 >= request.max_duration_s)
      bench::fail("四段补偿采集不适合当前总时限，须留出读取、起停与恢复预算。");
  }
  if (request.trial == "cal") {
    if (!QStringList{"r", "l", "commutation", "encoder", "cogging"}.contains(
            settings["kind"].toString())) {
      bench::fail("标定种类须为 r/l/commutation/encoder/cogging。");
    }
    bench::number(settings["timeout_s"], "timeout_s", .5, 1800);
  }
  if (request.trial == "iq-step") {
    if (bench::number(settings["amps"], "amps", -100, 100) == 0) {
      bench::fail("电流阶跃目标不能为零。");
    }
    bench::number(settings["hold_s"], "hold_s", .2, 5);
    bench::number(settings["timeout_s"], "timeout_s", .1, 30);
    const double decimation =
        bench::number(settings["trace_decimation"], "trace_decimation", 1, 500);
    if (std::floor(decimation) != decimation) {
      bench::fail("录波分频须为整数。");
    }
    bench::number(settings["max_iq_error_a"], "max_iq_error_a",
                  std::numeric_limits<double>::min());
    bench::number(settings["max_id_a"], "max_id_a",
                  std::numeric_limits<double>::min());
  }
  const auto values = settings["values"].toObject();
  if (settings.contains("values") && !settings["values"].isObject()) {
    bench::fail("values 须为结构化数值对象。");
  }
  if (request.origin == ExecutionOrigin::Gui && !guiSupportsTrial(request.trial)) {
    bench::fail("算法使能和 PWM 频率修改须使用 CLI。");
  }
  static const QRegularExpression keyPattern("^[a-z][a-z0-9_]*$");
  for (auto it = values.begin(); it != values.end(); ++it) {
    if (!keyPattern.match(it.key()).hasMatch() ||
        (request.origin == ExecutionOrigin::Gui &&
         !guiAllowsParameter(it.key()))) {
      bench::fail("此参数不在当前入口的 RAM 写入权限内：" + it.key());
    }
    bench::number(it.value(), it.key());
  }
  const bool needsApproval = executionNeedsApproval(request);
  if (needsApproval) {
    if (!simulation && request.firmware.trimmed().isEmpty())
      bench::fail("实板执行须提供预检捕获的固件构建身份。");
    if (!request.confirmed || request.approval_conditions.isEmpty() ||
        request.parameters.isEmpty()) {
      bench::fail("需要本次确认、带来源的批准条件及当前 RAM 读回。");
    }
    const bool position =
        QStringList{"position-hold", "position-move", "velocity",
                    "mode-switch",   "torque-ff",     "compensation"}
            .contains(request.trial);
    const auto requiredKeys = position || !values.isEmpty()
                                  ? requiredReadbackKeys
                                  : requiredReadbackKeys.first(10);
    for (const auto& key : requiredKeys) {
      bench::number(request.parameters[key], key);
    }
    QStringList ids;
    for (const auto& condition : request.approval_conditions) {
      const auto row = condition.toObject();
      const auto id = row["id"].toString();
      if (id.isEmpty() || ids.contains(id) || row["approved"] != true ||
          row["source"].toString().trimmed().isEmpty()) {
        bench::fail("批准条件缺失、重复或未明确批准。");
      }
      ids << id;
    }
    if (!simulation) {
      const auto error = executionApprovalError(request, request.parameters);
      if (!error.isEmpty()) bench::fail("执行批准：" + error);
    }
  }
}

// 仅包装外部传输；副作用的写前记录失败时绝不发送。传输失步后只允许独立急停写出。
class ExecutionConsole final : public Console {
 public:
  ExecutionConsole(Console& port, const ExecutionRequest& request,
                   ExecutionResult& result, const std::atomic_bool& cancel,
                   const Progress& progress)
      : port_(port),
        request_(request),
        result_(result),
        cancel_(cancel),
        progress_(progress),
        expected_(request.parameters) {
    clock_.start();
  }

  void persist() {
    result_.execution["operations"] = operations_;
    bench::writeJson(QDir(request_.directory).filePath("execution.json"),
                     result_.execution);
  }
  void boundary() {
    if (cancel_.load()) {
      result_.cancelled = true;
      bench::fail("任务已取消。");
    }
    bench::checkInterrupted();
    if (clock_.nsecsElapsed() / 1e9 >= request_.max_duration_s) {
      bench::fail("单项任务已到绝对总时限。");
    }
    if (lost_) {
      bench::fail("通信已失步，禁止继续请求。");
    }
  }
  void requireCaptureBudget(double seconds) {
    boundary();
    if (seconds >= request_.max_duration_s - clock_.nsecsElapsed() / 1e9)
      bench::fail("采集时长不适合当前剩余预算，未开始采集。");
  }
  Row exchange(const QString& command, int timeoutMs = 500) override {
    if (traceCleanup_) {
      if (command != "trace stop" || lost_) {
        bench::fail("失步或非录波收尾请求，禁止继续交换。");
      }
      operations_.append(
          Row{{"command", command}, {"state", "cleanup-planned"}});
      const int index = operations_.size() - 1;
      persist();
      QElapsedTimer clock;
      clock.start();
      Row reply;
      try {
        reply = port_.exchange(command, 100);
        if (clock.nsecsElapsed() / 1e6 > 100 || reply["ok"] != true ||
            reply["trace"] != "stop") {
          bench::fail("录波结束应答无效或超时。");
        }
      } catch (...) {
        lost_ = true;
        throw;
      }
      auto operation = operations_[index].toObject();
      operation["state"] = "acknowledged";
      operation["reply"] = reply;
      operations_[index] = operation;
      persist();
      return reply;
    }
    boundary();
    const auto verb = command.section(' ', 0, 0);
    const bool sensitive =
        output(command) || command.startsWith("set ") || command == "save" ||
        QStringList{"iq", "move", "velocity", "torque_ff", "inject"}.contains(
            verb);
    if (!verifying_ && sensitive) {
      if (output(command) || command.startsWith("set ") || command == "save")
        verify(command);
      else
        verifyFirmware(exchange("info"));
      const auto error = executionApprovalError(request_, expected_, command);
      if (!error.isEmpty()) bench::fail("执行批准：" + error);
      boundary();
    }
    if (command.startsWith("set ")) {
      const auto key = command.section(' ', 1, 1);
      if (!expected_.contains(key)) {
        expected_[key] = bench::value(exchange("get " + key), "value");
      }
    }
    const bool sideEffect = effect(command);
    int index = -1;
    if (sideEffect) {
      index = operations_.size();
      operations_.append(Row{{"command", command},
                             {"state", "planned"},
                             {"utc", QDateTime::currentDateTimeUtc().toString(
                                         Qt::ISODateWithMs)}});
      persist();
      boundary();
      if (output(command)) {
        pending_ = true;
        result_.stop_confirmed = false;
      }
    }
    boundary();
    const auto remaining =
        std::max(1, int(std::floor(request_.max_duration_s * 1000 -
                                   clock_.nsecsElapsed() / 1e6)));
    const int timeout = std::min(timeoutMs, remaining);
    QElapsedTimer exchangeClock;
    exchangeClock.start();
    Row reply;
    try {
      reply = port_.exchange(command, timeout);
      if (exchangeClock.nsecsElapsed() / 1e6 > timeout ||
          clock_.nsecsElapsed() / 1e9 > request_.max_duration_s) {
        bench::fail("应答超过请求或总时限，不能继续确认状态。");
      }
      if (!reply["ok"].isBool()) {
        bench::fail("应答无有效 ok 标志，无法保持请求同步。");
      }
    } catch (...) {
      lost_ = true;
      result_.stop_confirmed = false;
      throw;
    }
    if (sideEffect) {
      auto row = operations_[index].toObject();
      row["state"] = reply["ok"].toBool() ? "acknowledged" : "rejected";
      row["reply"] = reply;
      operations_[index] = row;
      persist();
    }
    if (command == "info") {
      result_.execution["info"] = reply;
    }
    if (command == "status") {
      result_.execution["last_status"] = reply;
      result_.stop_confirmed = stopped(reply);
      if (result_.stop_confirmed) {
        pending_ = false;
      }
      if (progress_) {
        progress_(reply);
      }
    }
    if (command.startsWith("get ") && reply["ok"].toBool()) {
      result_.parameters[command.mid(4)] = bench::value(reply, "value");
    }
    if (command.startsWith("set ") && reply["ok"].toBool()) {
      const auto key = command.section(' ', 1, 1);
      const double requested = command.section(' ', 2).toDouble();
      const auto readback = exchange("get " + key);
      const auto actual = bench::value(readback, "value");
      auto row = operations_[index].toObject();
      row["before"] = expected_[key];
      row["requested"] = requested;
      row["readback"] = actual;
      operations_[index] = row;
      persist();
      if (!bench::sameRamValue(actual, requested)) {
        bench::fail("RAM 写后读回不匹配：" + key);
      }
      expected_[key] = actual;
    }
    boundary();
    return reply;
  }
  Row exchangeCan(bench::CanLink& link, int opcode, float argument,
                  double timeout) {
    boundary();
    if (opcode == CAN_START_CURRENT || opcode == CAN_IQ) {
      if (opcode == CAN_START_CURRENT)
        verify("start current");
      else
        verifyFirmware(exchange("info"));
      const auto error = executionApprovalError(
          request_, expected_,
          opcode == CAN_IQ ? "iq " + QString::number(argument, 'g', 9)
                           : QString());
      if (!error.isEmpty()) bench::fail("执行批准：" + error);
      boundary();
    }
    operations_.append(Row{{"channel", "can"},
                           {"opcode", opcode},
                           {"argument", argument},
                           {"state", "planned"}});
    const int index = operations_.size() - 1;
    persist();
    if (opcode == CAN_START_CURRENT) {
      pending_ = true;
      result_.stop_confirmed = false;
    }
    const double remaining =
        request_.max_duration_s - clock_.nsecsElapsed() / 1e9;
    if (remaining <= 0) {
      bench::fail("CAN 请求前已到总时限。");
    }
    const auto reply =
        link.exchange(opcode, argument, std::min(timeout, remaining));
    auto row = operations_[index].toObject();
    row["state"] = "acknowledged";
    row["reply"] = reply;
    operations_[index] = row;
    persist();
    boundary();
    return reply;
  }
  void beginTraceCleanup() { traceCleanup_ = true; }
  bool isCan() const override { return port_.isCan(); }
  std::unique_ptr<bench::CanLink> borrowCanLink(int node) override {
    return port_.borrowCanLink(node);
  }
  void beginTraceStream() override { port_.beginTraceStream(); }
  bench::Rows takeTraceStream() override { return port_.takeTraceStream(); }
  bool emergencyStop() override { return port_.emergencyStop(); }

  void verifyFirmware(const Row& info) {
    const auto firmware = firmwareIdentity(info);
    result_.execution["firmware"] = firmware;
    if (!request_.firmware.isEmpty() && firmware != request_.firmware) {
      // 构建变化后不能沿用旧关桥缓存；仅取得新边界，不发停机或配置命令。
      exchange("status");
      bench::fail("固件构建与预检不符或无法识别，须重新核对后再执行。");
    }
  }

  void verify(const QString& command) {
    verifying_ = true;
    try {
      const auto info = exchange("info");
      if (info["board_uid"] != result_.board_uid ||
          !validUid(info["board_uid"].toString())) {
        bench::fail("副作用前 UID 已变化。");
      }
      verifyFirmware(info);
      const auto action = readiness(command);
      if (!action.isEmpty()) {
        const auto ready = bench::ready(*this, action);
        if (!ready["ready"].toBool()) {
          bench::fail("ready " + action + ": " + ready["reason"].toString() +
                      " — " + ready["hint"].toString());
        }
      }
      for (auto it = expected_.begin(); it != expected_.end(); ++it) {
        const auto actual = bench::value(exchange("get " + it.key()), "value");
        if (!bench::sameRamValue(actual, bench::number(it.value(), it.key()))) {
          bench::fail("副作用前 RAM 已变化：" + it.key());
        }
      }
      const auto state = exchange("status");
      if (!stopped(state) || state["state"] != "idle" ||
          !bench::flag(state, "fresh") || bench::flag(state, "config_error") ||
          bench::flag(state, "fault") || bench::flag(state, "board_fault")) {
        bench::fail("副作用前须确认健康空闲、关桥且校零结束。");
      }
      verifying_ = false;
    } catch (...) {
      verifying_ = false;
      throw;
    }
  }

  // 总任务时限不吞掉安全收尾预算；失步时不再交换，避免迟到应答伪装为 stop
  // 确认。
  bool stopAndConfirm() {
    if (lost_) {
      if (pending_) {
        emergencyStop();
      }
      result_.output_unknown = true;
      result_.stop_confirmed = false;
      return false;
    }
    if (!pending_) {
      return result_.stop_confirmed;
    }
    try {
      operations_.append(
          Row{{"command", "stop"}, {"state", "cleanup-planned"}});
      const int index = operations_.size() - 1;
      persist();
      QElapsedTimer cleanup;
      cleanup.start();
      const auto reply = port_.exchange("stop", 250);
      if (cleanup.nsecsElapsed() / 1e6 > 250) {
        bench::fail("安全停机应答超时，链路状态未知。");
      }
      auto operation = operations_[index].toObject();
      operation["reply"] = reply;
      operation["state"] = reply["ok"].toBool() ? "acknowledged" : "rejected";
      operations_[index] = operation;
      persist();
      if (!reply["ok"].toBool()) {
        bench::fail("安全停机命令被拒绝。");
      }
      while (cleanup.elapsed() < 1000) {
        const int timeout = std::min(250, int(1000 - cleanup.elapsed()));
        QElapsedTimer exchangeClock;
        exchangeClock.start();
        const auto state = port_.exchange("status", timeout);
        if (exchangeClock.nsecsElapsed() / 1e6 > timeout ||
            cleanup.nsecsElapsed() / 1e6 > 1000) {
          bench::fail("停机状态应答超时，不能作为关桥证明。");
        }
        if (progress_) {
          progress_(state);
        }
        if (stopped(state)) {
          pending_ = false;
          result_.stop_confirmed = true;
          operation["state"] = "confirmed";
          operation["status"] = state;
          operations_[index] = operation;
          persist();
          return true;
        }
        QThread::msleep(10);
      }
    } catch (const std::exception&) {
      lost_ = true;
    }
    emergencyStop();
    result_.output_unknown = true;
    result_.stop_confirmed = false;
    return false;
  }

 private:
  Console& port_;
  const ExecutionRequest& request_;
  ExecutionResult& result_;
  const std::atomic_bool& cancel_;
  const Progress& progress_;
  Row expected_;
  QJsonArray operations_;
  QElapsedTimer clock_;
  bool pending_ = false, lost_ = false, verifying_ = false,
       traceCleanup_ = false;
};

Row plan(const ExecutionRequest& request, const QString& source) {
  return {{"task", request.task},
          {"trial", request.trial},
          {"options", request.options},
          {"profile", request.profile},
          {"source", source},
          {"board_uid", request.board_uid},
          {"expected_firmware", request.firmware},
          {"assembly", request.assembly},
          {"supply", request.supply},
          {"mechanical", request.mechanical},
          {"parameters_before", request.parameters},
          {"approval_conditions", request.approval_conditions},
          {"confirmed", request.confirmed},
          {"max_duration_s", request.max_duration_s},
          {"state", "running"},
          {"started_utc",
           QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}};
}
void createAttempt(const ExecutionRequest& request, ExecutionResult& result) {
  if (QFileInfo::exists(request.directory) ||
      !QDir().mkpath(request.directory)) {
    bench::fail("需要不存在的新 attempt 目录。");
  }
  const auto path = QDir(request.directory).filePath("execution.json");
  bench::writeJson(path, result.execution, true);
  result.artifacts << path;
}
void finish(const ExecutionRequest& request, ExecutionResult& result) {
  result.execution["board_uid"] = result.board_uid;
  result.execution["state"] = result.output_unknown ? "unknown"
                              : result.cancelled    ? "cancelled"
                              : result.success      ? "completed"
                                                    : "failed";
  result.execution["success"] = result.success;
  result.execution["cancelled"] = result.cancelled;
  result.execution["stop_confirmed"] = result.stop_confirmed;
  result.execution["output_unknown"] = result.output_unknown;
  result.execution["parameters_after"] = result.parameters;
  result.execution["message"] = result.message;
  result.execution["finished_utc"] =
      QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
  if (!result.artifacts.isEmpty()) {
    bench::writeJson(QDir(request.directory).filePath("execution.json"),
                     result.execution);
  }
}
}  // namespace

bool guiSupportsTrial(const QString& trial) {
  return trials.contains(trial) && trial != "compensation" &&
         trial != "rate-step";
}

const QStringList& guiWritableKeys() { return guiWritableParamKeys; }

bool guiAllowsParameter(const QString& key) {
  return guiWritableParamKeys.contains(key);
}

ExecutionResult run(const ExecutionRequest& request, Console& console,
                    const std::atomic_bool& cancel, const Progress& progress) {
  ExecutionResult result;
  result.source = "device";
  ExecutionConsole port(console, request, result, cancel, progress);
  std::unique_ptr<bench::Experiment> experiment;
  QString error;
  try {
    validate(request, false);
    port.boundary();
    result.execution = plan(request, result.source);
    createAttempt(request, result);
    const auto info = port.exchange("info");
    result.board_uid = info["board_uid"].toString();
    if (!validUid(result.board_uid) ||
        (!request.board_uid.isEmpty() &&
         result.board_uid != request.board_uid)) {
      bench::fail("板卡 UID 无效或已变化，请重新识别。");
    }
    port.verifyFirmware(info);
    const auto initial = port.exchange("status");
    if (!result.stop_confirmed ||
        (initial["state"] != "idle" && request.trial != "recover")) {
      bench::fail("开始前须确认空闲、关桥且校零结束。");
    }
    Row profile = request.profile;
    Row settings = options(request);
    settings["strict_execution"] = true;
    settings["execution_limits_checked"] = executionNeedsApproval(request);
    settings["action"] = request.trial;
    profile["trial"] = settings;
    experiment = std::make_unique<bench::Experiment>("trial", profile, port);
    experiment->info = info;
    if (request.trial == "identify") {
      experiment->check("idle_pwm_off", result.stop_confirmed, initial);
    } else if (request.trial == "parameters" || request.trial == "recover") {
      const auto values = settings["values"].toObject();
      // 固件独立校验跨字段合法性；先提高上限，再降低请求值，避免合法组合被中间态拒绝。
      QStringList order = values.keys();
      auto priority = [&](const QString& key) {
        const double before =
            bench::value(port.exchange("get " + key), "value");
        const bool increase = values[key].toDouble() > before;
        if (key == "trip_current_a" || key == "bus_voltage_v" ||
            key == "current_limit_a" || key == "velocity_limit_turns_s") {
          return increase ? (key == "trip_current_a"    ? 0
                             : key == "bus_voltage_v"   ? 1
                             : key == "current_limit_a" ? 2
                                                        : 3)
                          : 8;
        }
        return 4;
      };
      QMap<QString, int> priorities;
      for (const auto& key : order) {
        priorities[key] = priority(key);
      }
      std::stable_sort(order.begin(), order.end(),
                       [&](const QString& a, const QString& b) {
                         return priorities[a] < priorities[b];
                       });
      for (const auto& key : order) {
        experiment->set(key, bench::number(values[key], key));
      }
      auto readbackKeys = requiredReadbackKeys;
      readbackKeys.append(values.keys());
      readbackKeys.removeDuplicates();
      for (const auto& key : readbackKeys) {
        result.parameters[key] =
            bench::value(port.exchange("get " + key), "value");
      }
      experiment->parameters = result.parameters;
      experiment->check("parameter_readback", true);
    } else if (request.trial == "save") {
      const auto snapshot = bench::readConfigurationSnapshot(
          port, result.board_uid, request.assembly);
      const auto path =
          QDir(request.directory).filePath("configuration-before-save.json");
      bench::writeJson(path, snapshot, true);
      result.artifacts << path;
      experiment->call("save");
      result.saved_configuration = snapshot;
      experiment->pending("save_reboot_verification",
                          "人工重启后重新读回全量配置并建立必要机械参考。");
    } else {
      if (request.trial.startsWith("can-")) {
        const double node = experiment->config("can_node_id");
        if (node < 1 || node > 127 || std::floor(node) != node) {
          bench::fail("CAN 节点 ID 无效。");
        }
        experiment->can = port.borrowCanLink(int(node));
        if (!experiment->can) {
          experiment->can = bench::CanLink::open(
              settings["can_interface"].toString(),
              settings["can_channel"].toString(), int(node));
        }
        experiment->canExchange = [&](int opcode, float argument,
                                      double timeout) {
          return port.exchangeCan(*experiment->can, opcode, argument, timeout);
        };
      }
      if (request.trial == "handturn")
        port.requireCaptureBudget(bench::number(
            (settings.contains("handturn_s") ? settings["handturn_s"]
                                             : QJsonValue(15)),
            "handturn_s", 3, 60));
      bench::runTrial(*experiment);
    }
    port.boundary();
    const auto finalState =
        request.trial == "identify" ? initial : port.exchange("status");
    if (!stopped(finalState)) {
      bench::fail("单项结束后尚未确认关桥及校零结束。");
    }
    result.success = std::none_of(
        experiment->checks.begin(), experiment->checks.end(),
        [](const Row& check) { return check["status"] == "fail"; });
  } catch (const bench::PendingEvidence& pending) {
    result.message = QString::fromUtf8(pending.what());
    result.execution["evidence_pending"] = true;
    result.success =
        experiment &&
        std::none_of(
            experiment->checks.begin(), experiment->checks.end(),
            [](const Row& check) { return check["status"] == "fail"; });
  } catch (const std::exception& failure) {
    error = QString::fromUtf8(failure.what());
    result.message = error;
  }
  if (experiment) {
    experiment->nextPing = -1;
    experiment->canTimeout = 0;
  }
  port.stopAndConfirm();
  if (experiment) {
    // 关桥收尾由严格包装器负责；复用 abort 的流式产物转移，不再经 estop
    // 破坏健康链路同步。
    experiment->powered = false;
    port.beginTraceCleanup();
    try {
      experiment->abort();
    } catch (const std::exception& failure) {
      result.success = false;
      result.message += QString::fromUtf8(failure.what());
      error = result.message;
    }
    if (!result.output_unknown) {
      port.stopAndConfirm();
    }
  }
  if (result.output_unknown) {
    result.success = false;
    result.message += " 输出状态未知；禁止重发或保存，请使用独立断电手段。";
  }
  try {
    if (experiment) {
      experiment->save(
          request.directory,
          error.isEmpty() && result.output_unknown ? result.message : error);
      for (const auto& name :
           QStringList{"result.json", "status.csv", "trace.csv", "tables.csv",
                       "can.csv"}) {
        const auto path = QDir(request.directory).filePath(name);
        if (QFileInfo::exists(path)) {
          result.artifacts << path;
        }
      }
    }
    finish(request, result);
  } catch (const std::exception& failure) {
    result.success = false;
    result.message += QString::fromUtf8(failure.what());
  }
  return result;
}

ExecutionResult simulate(const ExecutionRequest& request,
                         const std::atomic_bool& cancel,
                         const Progress& progress) {
  ExecutionResult result;
  result.source = "simulation";
  result.board_uid = request.board_uid;
  try {
    validate(request, true);
    result.execution = plan(request, result.source);
    createAttempt(request, result);
    if (cancel.load()) {
      result.cancelled = true;
      bench::fail("演练已取消。");
    }
    if (progress) {
      progress({{"source", "simulation"},
                {"state", "idle"},
                {"pwm", false},
                {"armed", false},
                {"zero_active", false}});
    }
    result.cancelled = cancel.load();
    result.success = !result.cancelled;
    result.stop_confirmed = true;
    result.parameters = request.parameters;
    result.execution["hardware_pass"] = false;
    result.message = "仅结构化流程演练，未测量硬件、不满足实板依赖。";
    const auto artifact = QDir(request.directory).filePath("result.json");
    bench::writeJson(artifact,
                     {{"stage", "trial"},
                      {"source", "simulation"},
                      {"result", "pending"},
                      {"hardware_pass", false},
                      {"metrics", Row{}}},
                     true);
    result.artifacts << artifact;
  } catch (const std::exception& failure) {
    result.message = QString::fromUtf8(failure.what());
  }
  try {
    finish(request, result);
  } catch (const std::exception& failure) {
    result.success = false;
    result.message += QString::fromUtf8(failure.what());
  }
  return result;
}
}  // namespace guide
