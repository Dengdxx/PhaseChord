/** @file guide_commands.cpp
 *  @brief 离线任务计划、追加人工证据与受许可的单次执行/只读恢复。
 */
#include "guide_commands.hpp"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <atomic>
#include <cmath>

#include "hardware_guide/guide_execution_limits.hpp"
#include "hardware_guide/guide_workflow.hpp"

namespace bench {
namespace {
QJsonValue json(const QString& value, const QString& name) {
  if (QFileInfo(value).isFile()) return loadJson(value);
  QJsonParseError error;
  const auto document = QJsonDocument::fromJson(value.toUtf8(), &error);
  if (error.error != QJsonParseError::NoError || document.isNull())
    throw UsageError(
        (name + ": expected JSON object/array or object file").toStdString());
  return document.isObject() ? QJsonValue(document.object())
                             : QJsonValue(document.array());
}
QJsonObject objectOption(const Arguments& args, const QString& name) {
  if (!args.has(name)) return {};
  const auto value = json(args.require(name), name);
  if (!value.isObject())
    throw UsageError((name + ": expected JSON object").toStdString());
  return value.toObject();
}
QStringList arrayOption(const Arguments& args, const QString& name) {
  if (!args.has(name)) return {};
  const auto value = json(args.require(name), name);
  if (!value.isArray())
    throw UsageError((name + ": expected JSON string array").toStdString());
  QStringList list;
  for (const auto& item : value.toArray()) {
    if (!item.isString() || item.toString().isEmpty())
      throw UsageError((name + ": expected nonempty strings").toStdString());
    list << item.toString();
  }
  return list;
}
QJsonArray array(const QStringList& strings) {
  return QJsonArray::fromStringList(strings);
}
QStringList strings(const QJsonValue& value) {
  QStringList result;
  for (const auto& item : value.toArray()) result << item.toString();
  return result;
}
QJsonObject evaluation(const guide::Evaluation& result) {
  return {{"state", guide::stateName(result.state)},
          {"action_permitted", result.action_permitted},
          {"record_permitted", result.record_permitted},
          {"blockers", array(result.blockers)},
          {"missing_evidence", array(result.missing_evidence)},
          {"next_steps", array(result.next_steps)}};
}
QJsonObject taskJson(const guide::Task& task) {
  QJsonArray measurements;
  for (const auto& measurement : task.measurements) {
    measurements.append(QJsonObject{
        {"id", measurement.id},
        {"scene", measurement.scene},
        {"unit", measurement.unit},
        {"criterion", measurement.criterion},
        {"description", measurement.description},
        {"related_tasks", array(measurement.related_tasks)},
        {"localization_required", measurement.localization_required}});
  }
  return {{"id", task.id},
          {"title", task.title},
          {"scope", task.scope},
          {"kind", task.kind},
          {"requires", array(task.requires)},
          {"requires_any", array(task.requires_any)},
          {"binding_keys", array(task.binding_keys)},
          {"parameter_keys", array(task.parameter_keys)},
          {"bench", task.bench},
          {"prepare", task.prepare},
          {"measurements", measurements},
          {"action", task.action},
          {"criteria", task.criteria},
          {"evidence", task.evidence},
          {"on_failure", task.on_failure}};
}
void checked(bool result, const QString& error) {
  if (!result) fail(error);
}
guide::Preparation simulationPreparation(const guide::Context& context) {
  guide::Preparation result;
  result.success = true;
  result.context = context;
  result.readback = {{"uid", context.uid},
                     {"firmware", context.firmware},
                     {"parameters", context.parameters},
                     {"state", "idle"},
                     {"pwm", 0},
                     {"armed", 0},
                     {"zero_active", 0},
                     {"healthy", true},
                     {"ready", true},
                     {"source", "simulation"}};
  result.device_conditions = {"identity", "parameters", "ready",
                              "stopped",  "healthy",    "zero-current"};
  result.message = "simulation：仅流程演练，不是实板预检或测量。";
  return result;
}
void appendManual(guide::Session& session, const guide::Task& task,
                  const Arguments& args) {
  const auto measurementId = args.positional[1];
  const guide::Measurement* measurement = nullptr;
  for (const auto& item : task.measurements)
    if (item.id == measurementId) measurement = &item;
  if (!measurement) throw UsageError("Unknown measurement ID");
  const auto input = objectOption(args, "record");
  const QStringList allowed{"source",
                            "original_source",
                            "provenance",
                            "instrument",
                            "probe",
                            "point",
                            "reference",
                            "reading",
                            "unit",
                            "approval_key",
                            "approval_source",
                            "approval_version",
                            "attachments",
                            "actual_interval_s",
                            "dropped_samples",
                            "events",
                            "observed_out_of_limit",
                            "stop_confirmed",
                            "note",
                            "verdict",
                            "related_attempts"};
  for (const auto& key : input.keys()) {
    if (!allowed.contains(key))
      throw UsageError(("Unknown record field: " + key).toStdString());
    const auto v = input[key];
    if (QStringList{"reading", "actual_interval_s", "dropped_samples"}.contains(
            key)) {
      if (!v.isNull()) number(v, key);
    } else if (QStringList{"stop_confirmed", "observed_out_of_limit"}.contains(
                   key)) {
      if (!v.isBool())
        throw UsageError((key + " must be boolean").toStdString());
    } else if (QStringList{"attachments", "events", "related_attempts"}
                   .contains(key)) {
      if (!v.isArray())
        throw UsageError((key + " must be a string array").toStdString());
      for (const auto& item : v.toArray())
        if (!item.isString() || item.toString().isEmpty())
          throw UsageError("Invalid record array");
    } else if (!v.isString())
      throw UsageError((key + " must be a string").toStdString());
  }
  auto text = [&](const QString& name, const QString& fallback = QString{}) {
    return args.get(name, input[name].toString(fallback));
  };
  guide::EvidenceRecord record;
  record.task_id = task.id;
  record.measurement_id = measurementId;
  record.context = session.context();
  record.utc = QDateTime::currentDateTimeUtc();
  record.source = text("source");
  record.original_source = input["original_source"].toString();
  record.provenance = input["provenance"].toString();
  if (!QStringList{"simulation", "manual-hardware", "device", "imported"}
           .contains(record.source))
    throw UsageError("record requires explicit --source or record.source");
  // 实机手工记录不能自称软件自动检查；导入的设备证据仍由 Session 验证实际终态。
  if (record.source == "device")
    throw UsageError(
        "Use run for device evidence; manual readings require manual-hardware");
  record.instrument = text("instrument");
  record.probe = text("probe");
  record.point = text("point");
  record.reference = text("reference");
  record.unit = text("unit", measurement->unit);
  record.note = text("note");
  record.verdict = text("verdict", "pending");
  record.stop_confirmed =
      args.has("stop-confirmed") || input["stop_confirmed"] == true;
  record.observed_out_of_limit =
      args.has("out-of-limit") || input["observed_out_of_limit"] == true;
  if (input["reading"].isDouble()) record.reading = input["reading"].toDouble();
  if (args.has("reading"))
    record.reading = args.numeric("reading", -infinity, infinity);
  if (input["actual_interval_s"].isDouble())
    record.actual_interval_s = input["actual_interval_s"].toDouble();
  if (args.has("interval-s"))
    record.actual_interval_s = args.numeric(
        "interval-s", std::numeric_limits<double>::min(), infinity);
  auto drops = input["dropped_samples"];
  if (args.has("dropped-samples"))
    drops = args.numeric("dropped-samples", 0, INT_MAX);
  if (drops.isDouble()) {
    const auto n = number(drops, "dropped_samples", 0, INT_MAX);
    if (std::floor(n) != n)
      throw UsageError("dropped_samples must be integral");
    record.dropped_samples = int(n);
  }
  record.events = args.has("events") ? arrayOption(args, "events")
                                     : strings(input["events"]);
  record.related_attempts = args.has("related")
                                ? arrayOption(args, "related")
                                : strings(input["related_attempts"]);
  record.attachments = strings(input["attachments"]);
  if (args.has("attachment")) record.attachments << args.require("attachment");
  // 记录命令的附件相对当前工作目录解析；保存绝对路径便于 sidecar 跨目录引用。
  for (auto& attachment : record.attachments) {
    if (!QFileInfo(attachment).isFile())
      throw UsageError(("Unreadable attachment: " + attachment).toStdString());
    attachment = QFileInfo(attachment).absoluteFilePath();
  }
  const auto key = task.criteria[measurement->criterion]
                       .toObject()["approval_key"]
                       .toString();
  record.approval_key = input["approval_key"].toString(key);
  const auto approval =
      session.context().approvals[record.approval_key].toObject();
  record.approval_source =
      input["approval_source"].toString(approval["source"].toString());
  record.approval_version =
      input["approval_version"].toString(approval["version"].toString());
  if (!QStringList{"pass", "fail", "pending"}.contains(record.verdict))
    throw UsageError("Invalid verdict");
  const auto criterion = task.criteria[measurement->criterion].toObject();
  if (record.verdict == "pass" && criterion["kind"] == "auto" &&
      !criterion["external_measurement"].toBool())
    throw UsageError(
        "Manual/imported pass cannot replace software checks or reboot "
        "verification; use run, retain missing evidence as pending");
  QString error;
  // 人工补录受控执行须显式引用同会话已有 attempt，不捏造成功终态。
  record.attempt_id = args.get("attempt");
  if (record.attempt_id.isEmpty()) {
    if (task.kind == "controlled")
      throw UsageError("controlled record requires --attempt from run");
    record.attempt_id = session.startAttempt(task.id, measurementId, &error);
    if (record.attempt_id.isEmpty()) fail(error);
  }
  checked(session.appendEvidence(record, &error), error);
  printJson({{"attempt_id", record.attempt_id},
             {"evaluation", evaluation(session.evaluateMeasurement(
                                task.id, measurementId))}});
}
}  // namespace

int runGuideCommand(const Arguments& args, Console& console) {
  guide::Catalog catalog;
  if (!catalog.loadBuiltIn()) fail("Cannot load task catalog");
  if (args.action == "list") {
    QJsonArray tasks;
    for (const auto& task : catalog.tasks())
      if (!args.has("scope") || task.scope == args.get("scope"))
        tasks.append(taskJson(task));
    printJson({{"tasks", tasks}});
    return 0;
  }
  guide::Session session(catalog);
  QString error;
  if (args.action == "create") {
    if (!args.has("context"))
      throw UsageError("create requires --context JSON/file");
    const auto context = guide::parseContext(objectOption(args, "context"));
    checked(session.create(args.require("session"), context, &error), error);
    printJson(
        {{"session", QFileInfo(args.require("session")).absoluteFilePath()},
         {"context", guide::contextJson(context)}});
    return 0;
  }
  const bool offlinePlan = args.action == "plan";
  if (args.has("session"))
    checked(session.load(args.require("session"), &error), error);
  else if (!offlinePlan)
    throw UsageError("--session is required");
  auto context = session.context();
  if (args.has("context"))
    context = guide::parseContext(objectOption(args, "context"));
  const bool changedContext =
      guide::contextJson(context) != guide::contextJson(session.context());
  if (changedContext && !offlinePlan && args.action != "recover")
    checked(session.updateContext(context, &error), error);
  if (args.action == "summary") {
    QJsonArray tasks, attempts;
    for (const auto& task : catalog.tasks())
      tasks.append(
          QJsonObject{{"id", task.id},
                      {"evaluation", evaluation(session.evaluate(task.id))}});
    for (const auto& attempt : session.attempts())
      attempts.append(QJsonObject{{"id", attempt.id},
                                  {"task_id", attempt.task_id},
                                  {"measurement_id", attempt.measurement_id},
                                  {"terminal", attempt.terminal}});
    const auto conclusion = session.conclusion(args.get("mode", "current"));
    printJson(
        {{"tasks", tasks},
         {"attempts", attempts},
         {"next_tasks", array(session.nextTasks())},
         {"conclusion", QJsonObject{{"mode", conclusion.mode},
                                    {"complete", conclusion.complete},
                                    {"hardware_pass", conclusion.hardware_pass},
                                    {"outstanding_tasks",
                                     array(conclusion.outstanding_tasks)}}}});
    return 0;
  }
  if (args.action == "recover") {
    if (context.simulation)
      throw UsageError(
          "recover requires a new real device connection, not simulation");
    // 无叶动作，不调用执行器；人工选择之前只读显示新边界。
    guide::Task diagnostic;
    openDevice(args, console);
    const auto preparation =
        guide::inspectTask(diagnostic, context, console, true);
    printJson({{"success", preparation.success},
               {"message", preparation.message},
               {"context", guide::contextJson(preparation.context)},
               {"readback", preparation.readback}});
    if (!preparation.success) fail(preparation.message);
    // 差异先展示；仅显式人工确认后由 Session 在 unknown 恢复边界接纳实际读回。
    if (changedContext)
      throw UsageError(
          "recover observes actual context; do not replace it with --context");
    session.setReadback(preparation.readback);
    if (args.has("acknowledge"))
      checked(session.acknowledgeRecovery(&error), error);
    return 0;
  }
  if (args.action == "verify-save") {
    if (!args.has("confirm-reboot"))
      throw UsageError(
          "verify-save requires --confirm-reboot AFTER manual reboot");
    const auto request = guide::makeSaveVerificationRequest(
        session, args.require("attempt"), true, &error);
    if (!request) fail(error);
    openDevice(args, console);
    const auto result = guide::verifySavedConfiguration(*request, console);
    checked(guide::attachSaveVerification(session, result, &error), error);
    printJson({{"attempt_id", request->attempt_id},
               {"success", result.success},
               {"matched", result.matched},
               {"message", result.message},
               {"differences", array(result.differences)},
               {"evaluation", evaluation(session.evaluate("config.save"))}});
    return result.success && result.matched ? 0 : 1;
  }
  const auto* task = catalog.task(args.positional[0]);
  if (!task) throw UsageError("Unknown task ID");
  if (args.action == "record") {
    appendManual(session, *task, args);
    return 0;
  }
  if (offlinePlan) {
    const auto target = resolveDeviceTarget(args);
    auto result = evaluation(session.evaluate(task->id));
    QJsonObject report{{"task", taskJson(*task)},
                       {"context", guide::contextJson(context)},
                       {"options", objectOption(args, "options")},
                       {"offline", !target.isSet()}};
    if (target.isSet()) {
      openDevice(args, console);
      const auto preparation = guide::inspectTask(*task, context, console);
      report["preflight"] = QJsonObject{
          {"success", preparation.success},
          {"message", preparation.message},
          {"context", guide::contextJson(preparation.context)},
          {"readback", preparation.readback},
          {"device_conditions", array(preparation.device_conditions)}};
      if (!preparation.success) {
        report["evaluation"] = result;
        printJson(report);
        return 1;
      }
      if (guide::contextJson(preparation.context) ==
          guide::contextJson(session.context())) {
        session.setReadback(preparation.readback);
        session.confirmPreparation(task->id, arrayOption(args, "manual"),
                                   preparation.device_conditions);
        result = evaluation(session.evaluate(task->id));
      } else
        result["action_permitted"] = false;
    }
    if (changedContext) {
      result["action_permitted"] = false;
      report["context_requires_revalidation"] = true;
    }
    report["evaluation"] = result;
    printJson(report);
    return 0;
  }
  if (args.action != "run") throw UsageError("Unknown task command");
  if (!args.has("confirm"))
    throw UsageError("run requires independent --confirm for this one task");
  if (task->action.isEmpty())
    throw UsageError(
        "No software action; use record and referenced leaf tasks");
  const bool simulation = args.has("simulate");
  const auto target = resolveDeviceTarget(args);
  if (simulation != context.simulation || (simulation && target.isSet()))
    throw UsageError(
        "--simulate requires simulation session and no connection target; "
        "real sessions cannot be simulated in place");
  const auto options = objectOption(args, "options");
  guide::Preparation preparation;
  if (simulation)
    preparation = simulationPreparation(context);
  else {
    openDevice(args, console);
    preparation = guide::inspectTask(*task, context, console);
  }
  if (!preparation.success) fail(preparation.message);
  if (guide::contextJson(preparation.context) !=
      guide::contextJson(session.context()))
    checked(session.updateContext(preparation.context, &error), error);
  session.setReadback(preparation.readback);
  session.confirmPreparation(task->id, arrayOption(args, "manual"),
                             preparation.device_conditions);
  const auto permission = session.evaluate(task->id);
  if (!permission.action_permitted)
    fail("Task admission denied: " + permission.blockers.join("; "));
  const auto measurement = args.get("measurement");
  // 先验证请求权限，再持久化 attempt；confirmed 仅在同Session许可后置位。
  auto request = guide::makeExecutionRequest(
      *task, session.context(), "validated-before-start", options,
      guide::ExecutionOrigin::Cli, measurement);
  if (!simulation && guide::executionNeedsApproval(request)) {
    const auto boundary_error =
        guide::executionApprovalError(request, session.context().parameters);
    if (!boundary_error.isEmpty()) fail("执行批准：" + boundary_error);
  }
  const auto attempt = session.startAttempt(task->id, measurement, &error);
  if (attempt.isEmpty()) fail(error);
  request.directory = session.attemptDirectory(attempt) + "/run";
  request.confirmed = true;
  std::atomic_bool cancel{false};
  const auto result = simulation ? guide::simulate(request, cancel)
                                 : guide::run(request, console, cancel);
  const bool attached =
      guide::attachExecution(session, *task, attempt, result, &error);
  printJson({{"attempt_id", attempt},
             {"success", result.success},
             {"cancelled", result.cancelled},
             {"stop_confirmed", result.stop_confirmed},
             {"output_unknown", result.output_unknown},
             {"source", result.source},
             {"message", result.message},
             {"artifacts", array(result.artifacts)},
             {"evidence_attached", attached},
             {"attachment_error", error},
             {"evaluation", evaluation(session.evaluate(task->id))}});
  // pending 保持旧退出码0；失败/unknown/证据写入失败才非0，不把0当通过。
  return !result.success || result.output_unknown || !attached;
}
}  // namespace bench
