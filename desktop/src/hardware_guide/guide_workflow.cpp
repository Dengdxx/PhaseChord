/** @file guide_workflow.cpp
 *  @brief 只读任务预检、受限请求与真实执行证据的会话桥接。
 */
#include "guide_workflow.hpp"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>

#include "cli/cli.hpp"
#include "guide_execution_limits.hpp"
#include "guide_firmware_identity.hpp"
#include "guide_saved_configuration.hpp"

namespace guide {
namespace {
const QStringList guiKeys{"bus_voltage_v",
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
QStringList strings(const QJsonValue& value) {
  QStringList result;
  for (const auto& item : value.toArray()) result << item.toString();
  return result;
}
bool approved(const QJsonObject& object) {
  return object["approved"] == true &&
         !object["source"].toString().trimmed().isEmpty() &&
         !object["version"].toString().trimmed().isEmpty() &&
         !object["evidence"].toArray().isEmpty();
}
bool validUid(const QString& uid) {
  return QRegularExpression("^[0-9a-f]{24}$").match(uid).hasMatch();
}
QJsonObject boundary(QJsonObject status) {
  for (const auto* key : {"pwm", "armed", "zero_active"}) {
    if (status[key].isBool()) status[key] = status[key].toBool() ? 1 : 0;
  }
  return status;
}
bool stopped(const QJsonObject& status) {
  if (status["ok"] != true ||
      !QStringList{"idle", "fault", "off"}.contains(status["state"].toString()))
    return false;
  for (const auto* key : {"pwm", "armed", "zero_active"}) {
    const auto value = status[key];
    if (!(value.isBool() && !value.toBool()) &&
        !(value.isDouble() && value.toDouble() == 0))
      return false;
  }
  return true;
}
bool errorMessage(QString* error, const QString& message) {
  if (error) *error = message;
  return false;
}
void checkStringArray(const QJsonValue& value, const QString& name) {
  if (!value.isArray()) bench::fail(name + " 须为字符串数组。");
  for (const auto& item : value.toArray())
    if (!item.isString() || item.toString().trimmed().isEmpty())
      bench::fail(name + " 含无效来源/引用。");
}
// 按判据读取实际 trace/status
// 采集，不把轮询窗口当快环录波或把请求分频当实测间隔。
void sampling(const QString& runDirectory, const QJsonObject& result,
              const QString& source, EvidenceRecord& record) {
  const bool status = source == "status";
  const auto path = runDirectory + (status ? "/status.csv" : "/trace.csv");
  const auto actions =
      result[status ? "status_actions" : "trace_actions"].toObject();
  if (!QFileInfo(path).isFile() || actions.isEmpty()) return;
  const auto rows = bench::loadCsv(path, {"label", "tick"});
  const auto hz =
      bench::number(result["info"].toObject()["tick_hz"], "tick_hz", 1);
  double maximum = 0;
  int dropped = 0;
  bool complete = true;
  QStringList coverage;
  bool first = true;
  for (auto it = actions.begin(); it != actions.end(); ++it) {
    const auto action = it.value().toObject();
    bench::Rows selected;
    if (status) {
      const int first = action["first_index"].toInt(-1);
      const int last = action["last_index"].toInt(-1);
      if (action["complete"] != true || first < 0 || last < first ||
          last >= rows.size() ||
          action["samples"].toInt(-1) != last - first + 1) {
        complete = false;
        continue;
      }
      selected = rows.mid(first, last - first + 1);
      for (const auto& row : selected)
        if (row["label"] != it.key()) complete = false;
    } else {
      for (const auto& row : rows)
        if (row["label"] == it.key()) selected << row;
    }
    if (selected.size() < 2) {
      complete = false;
      continue;
    }
    for (int i = 1; i < selected.size(); ++i) {
      const auto before = quint32(
          bench::number(selected[i - 1]["tick"], "tick", 0, UINT32_MAX));
      const auto after =
          quint32(bench::number(selected[i]["tick"], "tick", 0, UINT32_MAX));
      const double interval = quint32(after - before) / hz;
      if (interval <= 0) complete = false;
      maximum = std::max(maximum, interval);
    }
    const auto gaps = action["sample_gaps"];
    if (!gaps.isDouble() || gaps.toDouble() < 0 ||
        std::floor(gaps.toDouble()) != gaps.toDouble() ||
        gaps.toDouble() > INT_MAX - dropped)
      complete = false;
    else
      dropped += gaps.toInt();
    const auto events = action["event_coverage"].toObject();
    QStringList observed;
    for (auto event = events.begin(); event != events.end(); ++event)
      if (event.value() == true) observed << event.key();
    if (first)
      coverage = observed;
    else
      for (auto event = coverage.begin(); event != coverage.end();)
        if (!observed.contains(*event))
          event = coverage.erase(event);
        else
          ++event;
    first = false;
  }
  if (complete && maximum > 0) {
    record.actual_interval_s = maximum;
    record.dropped_samples = dropped;
    record.events = coverage;
  }
}
}  // namespace

QString readyAction(const Task& task) {
  const auto trial = task.action["trial"].toString();
  if (trial == "cal") return task.action["kind"].toString();
  if (trial == "cal-cancel") return "r";
  if (trial == "pwm" || trial == "fault") return "pwm";
  if (QStringList{"position-hold", "position-move", "velocity", "mode-switch",
                  "torque-ff", "compensation"}
          .contains(trial))
    return "position";
  if (QStringList{"iq-step", "saturation", "controlled-stop", "rate-step",
                  "can-load", "can-watchdog"}
          .contains(trial))
    return "current";
  return {};
}

QJsonObject contextJson(const Context& c) {
  return {{"simulation", c.simulation},
          {"board_id", c.board_id},
          {"uid", c.uid},
          {"pcb_revision", c.pcb_revision},
          {"firmware", c.firmware},
          {"assembly", c.assembly},
          {"supply", c.supply},
          {"mechanical", c.mechanical},
          {"parameters", c.parameters},
          {"approvals", c.approvals}};
}
Context parseContext(const QJsonObject& object) {
  const auto allowed = contextJson(Context{});
  for (const auto& key : object.keys())
    if (!allowed.contains(key)) bench::fail("未知上下文字段：" + key);
  if (!object["simulation"].isBool())
    bench::fail("simulation 须明确为布尔值。");
  for (const auto* key : {"board_id", "uid", "pcb_revision", "firmware"})
    if (object.contains(key) && !object[key].isString())
      bench::fail(QString(key) + " 须为字符串。");
  for (const auto* key :
       {"assembly", "supply", "mechanical", "parameters", "approvals"})
    if (object.contains(key) && !object[key].isObject())
      bench::fail(QString(key) + " 须为对象。");
  Context c;
  c.simulation = object["simulation"].toBool();
  c.board_id = object["board_id"].toString().trimmed();
  c.uid = object["uid"].toString();
  if ((!c.uid.isEmpty() && !validUid(c.uid)) ||
      (c.board_id.isEmpty() && c.uid.isEmpty()))
    bench::fail("上下文须有有效 UID 或明确人工板卡标识。");
  c.pcb_revision = object["pcb_revision"].toString();
  c.firmware = object["firmware"].toString();
  c.assembly = object["assembly"].toObject();
  c.supply = object["supply"].toObject();
  c.mechanical = object["mechanical"].toObject();
  c.parameters = object["parameters"].toObject();
  const QRegularExpression keyPattern("^[a-z][a-z0-9_]*$");
  for (auto it = c.parameters.begin(); it != c.parameters.end(); ++it) {
    if (!keyPattern.match(it.key()).hasMatch())
      bench::fail("无效参数键：" + it.key());
    bench::number(it.value(), it.key());
  }
  c.approvals = object["approvals"].toObject();
  for (auto it = c.approvals.begin(); it != c.approvals.end(); ++it) {
    if (!it.value().isObject()) bench::fail("批准须为对象：" + it.key());
    const auto a = it.value().toObject();
    if (!a["approved"].isBool())
      bench::fail("批准须明确 approved：" + it.key());
    for (const auto* key : {"source", "version"})
      if (a.contains(key) && !a[key].isString())
        bench::fail("批准来源/版本须为字符串。");
    for (const auto* key : {"evidence", "events", "comparison_parameter_keys"})
      if (a.contains(key)) checkStringArray(a[key], key);
    for (const auto* key :
         {"minimum", "maximum", "max_interval_s", "max_dropped_samples"})
      if (a.contains(key) && !a[key].isNull()) bench::number(a[key], key);
    if (a["minimum"].isDouble() && a["maximum"].isDouble() &&
        a["minimum"].toDouble() > a["maximum"].toDouble())
      bench::fail("批准范围倒置。");
    if (a["max_interval_s"].isDouble() && a["max_interval_s"].toDouble() <= 0)
      bench::fail("批准采样间隔须为正数。");
    if (a["max_dropped_samples"].isDouble() &&
        (a["max_dropped_samples"].toDouble() < 0 ||
         std::floor(a["max_dropped_samples"].toDouble()) !=
             a["max_dropped_samples"].toDouble()))
      bench::fail("批准丢样上限须为非负整数。");
    if (a["approved"] == true && !approved(a))
      bench::fail("已批准条件须有来源、版本与证据引用。");
    if (!c.simulation && a["approved"] == true && a["source"] == "simulation")
      bench::fail("模拟批准不适用于实板上下文。");
  }
  return c;
}

Preparation inspectTask(const Task& task, const Context& context,
                        bench::Console& console, bool observe_changes) {
  Preparation result;
  result.context = context;
  try {
    if (context.simulation) bench::fail("模拟上下文不能查询实板。");
    const auto info = console.exchange("info");
    if (info["ok"] != true || !validUid(info["board_uid"].toString()))
      bench::fail("info 未返回有效板卡 UID。");
    if (!context.uid.isEmpty() && context.uid != info["board_uid"].toString())
      bench::fail("板卡 UID 与本会话不符。");
    result.context.uid = info["board_uid"].toString();
    // fw 是协议版本，不是构建身份；旧固件只能沿用调用者明确登记的人工版本。
    const auto identity = firmwareIdentity(info);
    const bool known_revision = !identity.isEmpty();
    const auto firmware = known_revision ? identity : context.firmware;
    if (firmware.isEmpty())
      bench::fail("固件无构建身份，请明确登记人工 firmware。");
    if (!observe_changes && known_revision && !context.firmware.isEmpty() &&
        context.firmware != firmware)
      bench::fail("固件构建已变，请人工更新会话后重新核对。");
    result.context.firmware = firmware;
    auto keys = guiKeys;
    keys.append(task.parameter_keys);
    keys.append(context.parameters.keys());
    for (const auto& approval : executionApprovals(task, context))
      keys.append(approval.toObject()["execution_limits"]
                      .toObject()["parameters"]
                      .toObject()
                      .keys());
    const bool needsTrajectory =
        strings(task.prepare["device"]).contains("trajectory-configured");
    if (needsTrajectory)
      keys << "trajectory_velocity_turns_s" << "trajectory_accel_turns_s2";
    keys.removeDuplicates();
    QJsonObject parameters;
    const QRegularExpression keyPattern("^[a-z][a-z0-9_]*$");
    for (const auto& key : keys) {
      if (!keyPattern.match(key).hasMatch()) bench::fail("无效参数键：" + key);
      const auto reply = console.exchange("get " + key);
      if (reply["ok"] != true) bench::fail("参数读回失败：" + key);
      parameters[key] = bench::value(reply, "value");
    }
    result.context.parameters = parameters;
    const auto status = console.exchange("status");
    const bool isStopped = stopped(status);
    const bool healthy = status["ok"] == true && bench::flag(status, "fresh") &&
                         !bench::flag(status, "config_error") &&
                         !bench::flag(status, "fault") &&
                         !bench::flag(status, "board_fault");
    const auto action = readyAction(task);
    bool isReady = isStopped && status["state"] == "idle" && healthy;
    QJsonObject readiness;
    if (!action.isEmpty()) {
      readiness = bench::ready(console, action);
      isReady = isReady && readiness["ready"].toBool();
    }
    const bool trajectoryConfigured =
        parameters.value("trajectory_velocity_turns_s").isDouble() &&
        parameters.value("trajectory_velocity_turns_s").toDouble() > 0 &&
        parameters.value("trajectory_accel_turns_s2").isDouble() &&
        parameters.value("trajectory_accel_turns_s2").toDouble() > 0;
    if (needsTrajectory && !trajectoryConfigured) isReady = false;
    result.readback = boundary(status);
    result.readback["uid"] = result.context.uid;
    result.readback["source"] = "device";
    result.readback["firmware"] = firmware;
    result.readback["parameters"] = parameters;
    result.readback["healthy"] = healthy;
    result.readback["ready"] = isReady;
    result.readback["info"] = info;
    if (!readiness.isEmpty()) result.readback["readiness"] = readiness;
    result.device_conditions = {"identity", "parameters"};
    if (isStopped) result.device_conditions << "stopped";
    if (healthy) result.device_conditions << "healthy";
    if (isReady) result.device_conditions << "ready";
    if (needsTrajectory && trajectoryConfigured)
      result.device_conditions << "trajectory-configured";
    // zero 有效位仅表示校零结果存在，不能验证本轮物理三相零电流。
    result.success = observe_changes ? isStopped : isReady;
    result.message = isReady ? "只读预检完成；PCB、台架与批准仍须人工核对。"
                             : "健康、关桥或动作就绪未满足。";
  } catch (const std::exception& failure) {
    result.message = QString::fromUtf8(failure.what());
  }
  return result;
}

ExecutionRequest makeExecutionRequest(const Task& task, const Context& context,
                                      const QString& directory,
                                      const QJsonObject& options,
                                      ExecutionOrigin origin,
                                      const QString& measurement_id) {
  ExecutionRequest request;
  request.task = task.id;
  request.trial = task.action["trial"].toString();
  request.options = task.action["defaults"].toObject();
  for (auto it = options.begin(); it != options.end(); ++it)
    request.options[it.key()] = it.value();
  const auto fixed = task.action["parameters"].toObject();
  for (auto it = fixed.begin(); it != fixed.end(); ++it)
    request.options[it.key()] = it.value();
  if (task.action.contains("kind"))
    request.options["kind"] = task.action["kind"];
  if (request.trial == "iq-step") {
    const auto amps = request.options.value("amps");
    const auto limit = context.parameters.value("current_limit_a");
    if (amps.isDouble() && limit.isDouble() &&
        std::abs(amps.toDouble()) > limit.toDouble())
      bench::fail(QString("请求电流 %1 A 超出本次读回的限流 %2 A。")
                      .arg(amps.toDouble())
                      .arg(limit.toDouble()));
  }
  if (task.id == "current.step") {
    const auto amps = request.options.value("amps");
    const int sign = measurement_id == "positive"   ? 1
                     : measurement_id == "negative" ? -1
                                                    : 0;
    if (!sign || !amps.isDouble() || !std::isfinite(amps.toDouble()) ||
        amps.toDouble() * sign <= 0)
      bench::fail(
          "current.step 需选择 positive/negative 并填写相应符号的 amps。");
    request.options["measurement_id"] = measurement_id;
  }
  request.directory = directory;
  request.origin = origin;
  request.board_uid = context.uid;
  request.firmware = context.firmware;
  request.assembly = QString::fromUtf8(
      QJsonValue(context.assembly).toJson(QJsonValue::JsonFormat::Compact));
  if (context.assembly.isEmpty()) request.assembly.clear();
  request.parameters = context.parameters;
  request.supply = context.supply;
  request.mechanical = context.mechanical;
  request.source = context.simulation ? "simulation" : "device";
  request.max_duration_s = task.action["max_duration_s"].toDouble(30);
  for (const auto& measurement : task.measurements) {
    const auto criterion = task.criteria[measurement.criterion].toObject();
    const auto key = criterion["approval_key"].toString();
    const auto softwareKey = criterion["external_measurement"].toBool()
                                 ? criterion["software_approval_key"].toString()
                                 : key;
    const auto software = context.approvals[softwareKey].toObject();
    if (!softwareKey.isEmpty() && approved(software)) {
      if (software["max_interval_s"].isDouble())
        request.options["required_sample_interval_s"] =
            software["max_interval_s"];
      if (software["max_dropped_samples"].isDouble())
        request.options["max_sample_gaps"] = software["max_dropped_samples"];
      if (software["events"].isArray())
        request.options["required_event_coverage"] = software["events"];
    }
  }
  request.approval_conditions = executionApprovals(task, context);
  const auto values = request.options.value("values").toObject();
  if (request.options.contains("values") &&
      !request.options["values"].isObject())
    bench::fail("values 须为 RAM 数值对象。");
  for (auto it = values.begin(); it != values.end(); ++it) {
    if (origin == ExecutionOrigin::Gui && !guiKeys.contains(it.key()))
      bench::fail("GUI 不能写入此 RAM 键：" + it.key());
    // 两个参数任务仍各自保持组权限；CLI 专家命令不借目录扩大这两个组。
    if (request.trial == "parameters" &&
        !task.parameter_keys.contains(it.key()))
      bench::fail("此 RAM 键不属于本目录参数组：" + it.key());
    bench::number(it.value(), it.key());
  }
  return request;
}

bool attachExecution(Session& session, const Task& task,
                     const QString& attempt_id, const ExecutionResult& result,
                     QString* error) {
  const Attempt* found = nullptr;
  for (const auto& attempt : session.attempts())
    if (attempt.id == attempt_id) found = &attempt;
  if (!found || found->task_id != task.id)
    return errorMessage(error, "执行任务与 attempt 不匹配。");
  const auto attempt = *found;
  const auto runDirectory = session.attemptDirectory(attempt_id) + "/run";
  ExecutionRecord execution;
  execution.success = result.success;
  execution.cancelled = result.cancelled;
  execution.stop_confirmed = result.stop_confirmed;
  execution.output_unknown = result.output_unknown;
  execution.readback_parameters = result.parameters;
  execution.boundary = boundary(result.execution["last_status"].toObject());
  for (const auto& operation : result.execution["operations"].toArray()) {
    const auto row = operation.toObject();
    if (row["state"] == "confirmed" && row["status"].isObject())
      execution.boundary = boundary(row["status"].toObject());
  }
  if (attempt.context.simulation && result.source == "simulation" &&
      result.stop_confirmed)
    execution.boundary = {
        {"state", "idle"}, {"pwm", 0}, {"armed", 0}, {"zero_active", 0}};
  execution.messages = {result.message};
  const auto root = QFileInfo(runDirectory).canonicalFilePath();
  QStringList invalid;
  for (const auto& artifact : result.artifacts) {
    const QFileInfo file(artifact);
    const auto canonical = file.canonicalFilePath();
    if (root.isEmpty() || canonical.isEmpty() || !file.isFile() ||
        !canonical.startsWith(root + "/", Qt::CaseInsensitive))
      invalid << artifact;
    else
      execution.artifacts << canonical;
  }
  if (!session.finishAttempt(attempt_id, execution, error)) return false;
  if (!invalid.isEmpty())
    return errorMessage(error,
                        "产物不属于本 attempt/run/：" + invalid.join("；"));
  if (result.source != (attempt.context.simulation ? "simulation" : "device") ||
      (!result.board_uid.isEmpty() && result.board_uid != attempt.context.uid))
    return errorMessage(error,
                        "执行来源或板卡身份与 attempt 不匹配；终态已保留。");
  try {
    const auto resultPath =
        QFileInfo(runDirectory + "/result.json").canonicalFilePath();
    if (resultPath.isEmpty() || !execution.artifacts.contains(resultPath))
      return errorMessage(error, "缺真实 result.json；终态已保留，证据待补。");
    const auto original = bench::loadJson(resultPath);
    const auto checks = original["checks"].toArray();
    const auto originalTrial =
        original["profile"].toObject()["trial"].toObject();
    // 原始旧专家结果可关联留档，但没有严格入口的动作/身份记录不能提升目录通过。
    bool pass =
        !checks.isEmpty() && original["result"] == "pass" &&
        original["stage"] == "trial" &&
        originalTrial["strict_execution"] == true &&
        originalTrial["action"] == task.action["trial"] &&
        (!original.contains("source") || original["source"] == result.source) &&
        (attempt.context.simulation ||
         original["info"].toObject()["board_uid"] == attempt.context.uid);
    bool fail = original["result"] == "fail";
    for (const auto& value : checks) {
      const auto check = value.toObject();
      pass &= !check["name"].toString().isEmpty() && check["status"] == "pass";
      fail |= check["status"] == "fail";
    }
    for (const auto& measurement : task.measurements) {
      if (!attempt.measurement_id.isEmpty() &&
          attempt.measurement_id != measurement.id)
        continue;
      EvidenceRecord record;
      record.task_id = task.id;
      record.measurement_id = measurement.id;
      record.attempt_id = attempt.id;
      record.context = attempt.context;
      record.utc = QDateTime::currentDateTimeUtc();
      record.source = result.source;
      record.unit = measurement.unit;
      record.attachments = execution.artifacts;
      // Session 可能因边界缺失将输入终态降为 unknown；证据沿用持久化后的事实。
      for (const auto& terminal : session.attempts())
        if (terminal.id == attempt.id)
          record.stop_confirmed = terminal.execution.stop_confirmed &&
                                  !terminal.execution.output_unknown;
      const auto criterion = task.criteria[measurement.criterion].toObject();
      record.approval_key = criterion["approval_key"].toString();
      const auto approval =
          attempt.context.approvals[record.approval_key].toObject();
      record.approval_source = approval["source"].toString();
      record.approval_version = approval["version"].toString();
      record.verdict =
          fail ? "fail"
               : (pass && criterion["kind"] == "auto" &&
                          !criterion["external_measurement"].toBool() &&
                          task.action["trial"] != "save"
                      ? "pass"
                      : "pending");
      record.observed_out_of_limit = fail;
      record.note =
          "原始自动检查已关联；success、未测峰值与保存应答不代表实板通过。";
      sampling(runDirectory, original,
               criterion["sampling_source"].toString("trace"), record);
      if (!session.appendEvidence(record, error)) return false;
    }
    if (pass &&
        QStringList{"parameters", "recover"}.contains(
            task.action["trial"].toString()) &&
        result.success && !result.output_unknown) {
      auto actual = attempt.context;
      for (auto it = result.parameters.begin(); it != result.parameters.end();
           ++it)
        actual.parameters[it.key()] = it.value();
      if (!session.updateContext(actual, error)) return false;
    }
    return true;
  } catch (const std::exception& failure) {
    return errorMessage(
        error, QString::fromUtf8(failure.what()) + "；终态已保留，证据待补。");
  }
}
std::optional<SaveVerificationRequest> makeSaveVerificationRequest(
    const Session& session, const QString& attempt_id, bool confirm_reboot,
    QString* error) {
  auto rejected =
      [&](const QString& message) -> std::optional<SaveVerificationRequest> {
    errorMessage(error, message);
    return std::nullopt;
  };
  if (!confirm_reboot)
    return rejected("须先人工重启，再明确确认；保存应答不能代替跨重启读回。");
  for (const auto& attempt : session.attempts()) {
    if (attempt.id != attempt_id) continue;
    if (attempt.task_id != "config.save" || attempt.context.simulation ||
        !attempt.terminal || !attempt.execution.success ||
        attempt.execution.cancelled || attempt.execution.output_unknown ||
        !attempt.execution.stop_confirmed ||
        !stopped(QJsonObject(
            {{"ok", true},
             {"state", attempt.execution.boundary["state"]},
             {"pwm", attempt.execution.boundary["pwm"]},
             {"armed", attempt.execution.boundary["armed"]},
             {"zero_active", attempt.execution.boundary["zero_active"]}})))
      return rejected("需要真实保存 attempt 的成功请求与确认关桥终态。");
    if (contextJson(attempt.context) != contextJson(session.context()))
      return rejected("保存后上下文已变，须重新核对保存边界，不自动保存。");
    const auto directory = session.attemptDirectory(attempt.id) + "/run";
    try {
      const auto rawPath =
          QFileInfo(directory + "/result.json").canonicalFilePath();
      const auto beforePath =
          QFileInfo(directory + "/configuration-before-save.json")
              .canonicalFilePath();
      if (rawPath.isEmpty() || beforePath.isEmpty() ||
          !attempt.execution.artifacts.contains(rawPath) ||
          !attempt.execution.artifacts.contains(beforePath))
        return rejected("缺实际保存原始结果或保存前全量快照。");
      const auto original = bench::loadJson(rawPath);
      const auto trial = original["profile"].toObject()["trial"].toObject();
      bool pending = false;
      for (const auto& value : original["checks"].toArray()) {
        const auto check = value.toObject();
        if (check["status"] == "fail")
          return rejected("原始保存检查失败，不能升格。");
        pending |= check["name"] == "save_reboot_verification" &&
                   check["status"] == "pending";
      }
      if (original["stage"] != "trial" || trial["strict_execution"] != true ||
          trial["action"] != "save" || original["result"] != "pending" ||
          !pending ||
          original["info"].toObject()["board_uid"] != attempt.context.uid)
        return rejected("旧结果或非严格保存结果仅可查看，不能跨重启升格。");
      const auto before = bench::loadJson(beforePath);
      if (!completeConfigurationSnapshot(before) ||
          before["board_uid"] != attempt.context.uid)
        return rejected("保存前快照不完整：需要64标量与两张256点表。");
      return SaveVerificationRequest{attempt.id, attempt.context, before, true};
    } catch (const std::exception& failure) {
      return rejected(QString::fromUtf8(failure.what()));
    }
  }
  return rejected("保存 attempt 不存在。");
}
SaveVerificationResult verifySavedConfiguration(
    const SaveVerificationRequest& request, bench::Console& console) {
  SaveVerificationResult result;
  result.request = request;
  try {
    if (!request.confirm_reboot || request.context.simulation ||
        !completeConfigurationSnapshot(request.before_snapshot) ||
        request.before_snapshot["board_uid"] != request.context.uid)
      bench::fail("需要人工重启确认及真实保存前完整快照。");
    Task diagnostic;
    const auto preparation =
        inspectTask(diagnostic, request.context, console, true);
    result.readback = preparation.readback;
    auto identity = preparation.context;
    identity.parameters = request.context.parameters;
    if (!preparation.success ||
        contextJson(identity) != contextJson(request.context))
      bench::fail(
          "重启后身份、固件、上下文或关桥核对不符；重新核对，不自动save/"
          "clear。");
    const auto assembly =
        QString::fromUtf8(QJsonValue(request.context.assembly)
                              .toJson(QJsonValue::JsonFormat::Compact));
    result.after_snapshot = bench::readConfigurationSnapshot(
        console, request.context.uid, assembly);
    const auto finalStatus = console.exchange("status");
    if (!stopped(finalStatus)) bench::fail("全量读回后尚未确认桥关断。");
    result.readback = boundary(finalStatus);
    result.readback["uid"] = preparation.context.uid;
    result.readback["firmware"] = preparation.context.firmware;
    result.readback["parameters"] = preparation.context.parameters;
    if (!completeConfigurationSnapshot(result.after_snapshot))
      bench::fail("重启后全量快照不完整。");
    const auto scalars = configurationParameters(result.after_snapshot);
    for (auto it = preparation.context.parameters.begin();
         it != preparation.context.parameters.end(); ++it)
      if (!scalars.contains(it.key()) ||
          !bench::sameRamValue(scalars[it.key()].toDouble(),
                               it.value().toDouble()))
        bench::fail("本连接参数 get 与全量快照不一致，须重新读取核对。");
    result.differences = configurationDifferences(request.before_snapshot,
                                                  result.after_snapshot);
    result.success = true;
    result.matched = result.differences.isEmpty();
    result.message =
        result.matched ? "人工重启后64标量与两张256点表完整匹配。必要机械参考仍"
                         "须重新建立。"
                       : "重启后全量配置存在差异；复验失败，不自动保存或恢复。";
  } catch (const std::exception& failure) {
    result.message = QString::fromUtf8(failure.what());
  }
  return result;
}
bool attachSaveVerification(Session& session,
                            const SaveVerificationResult& result,
                            QString* error) {
  const auto fresh = makeSaveVerificationRequest(
      session, result.request.attempt_id, result.request.confirm_reboot, error);
  if (!fresh ||
      contextJson(fresh->context) != contextJson(result.request.context) ||
      fresh->before_snapshot != result.request.before_snapshot)
    return errorMessage(error,
                        "复验期间会话或保存边界已变；结果不能用于当前上下文。");
  if (result.success &&
      (!completeConfigurationSnapshot(result.after_snapshot) ||
       result.after_snapshot["board_uid"] != fresh->context.uid ||
       !stopped(QJsonObject{{"ok", true},
                            {"state", result.readback["state"]},
                            {"pwm", result.readback["pwm"]},
                            {"armed", result.readback["armed"]},
                            {"zero_active", result.readback["zero_active"]}}) ||
       result.readback["uid"] != fresh->context.uid ||
       result.readback["firmware"] != fresh->context.firmware ||
       !result.readback["parameters"].isObject() ||
       result.differences != configurationDifferences(fresh->before_snapshot,
                                                      result.after_snapshot) ||
       result.matched != result.differences.isEmpty()))
    return errorMessage(error, "复验结果缺完整读回或身份/关桥边界。");
  if (result.success) {
    const auto scalars = configurationParameters(result.after_snapshot);
    const auto parameters = result.readback["parameters"].toObject();
    for (const auto& key : fresh->context.parameters.keys())
      if (!parameters.contains(key) || !scalars.contains(key) ||
          !bench::sameRamValue(parameters[key].toDouble(),
                               scalars[key].toDouble()))
        return errorMessage(error, "复验参数读回与全量快照不一致。");
  }
  try {
    const auto directory = session.attemptDirectory(fresh->attempt_id);
    int sequence = 1;
    QString path;
    do {
      path = directory + QString("/save-verification-%1.json")
                             .arg(sequence++, 6, 10, QChar('0'));
    } while (QFileInfo::exists(path));
    const auto utc = QDateTime::currentDateTimeUtc();
    bench::writeJson(
        path,
        {{"attempt_id", fresh->attempt_id},
         {"context", contextJson(fresh->context)},
         {"utc", utc.toString(Qt::ISODateWithMs)},
         {"confirm_reboot", true},
         {"success", result.success},
         {"matched", result.matched},
         {"before_snapshot", fresh->before_snapshot},
         {"after_snapshot", result.after_snapshot},
         {"readback", result.readback},
         {"differences", QJsonArray::fromStringList(result.differences)},
         {"message", result.message}},
        true);
    EvidenceRecord evidence;
    evidence.task_id = "config.save";
    evidence.measurement_id = "result";
    evidence.attempt_id = fresh->attempt_id;
    evidence.context = fresh->context;
    evidence.utc = utc;
    evidence.source = "device";
    evidence.verdict =
        !result.success ? "pending" : (result.matched ? "pass" : "fail");
    evidence.observed_out_of_limit = result.success && !result.matched;
    evidence.stop_confirmed = result.success;
    evidence.approval_key = "config.save.result";
    const auto approval =
        fresh->context.approvals[evidence.approval_key].toObject();
    evidence.approval_source = approval["source"].toString();
    evidence.approval_version = approval["version"].toString();
    evidence.attachments = {QFileInfo(path).absoluteFilePath()};
    evidence.note = result.message;
    return session.appendEvidence(evidence, error);
  } catch (const std::exception& failure) {
    return errorMessage(error, QString::fromUtf8(failure.what()));
  }
}
}  // namespace guide
