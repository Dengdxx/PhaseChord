/** @file guide_session.cpp
 *  @brief 追加式 sidecar 会话与安全准入，历史证据按绑定上下文重新评估。
 */
#include "hardware_guide/guide_session.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <algorithm>
#include <cmath>

#include "guide_execution_limits.hpp"
#include "guide_firmware_identity.hpp"
#include "guide_saved_configuration.hpp"
#include "task_execution.hpp"

namespace guide {
namespace {
bool Error(QString* error, const QString& message) {
  if (error) *error = message;
  return false;
}
QStringList Strings(const QJsonValue& value) {
  QStringList result;
  for (const auto& v : value.toArray()) result.append(v.toString());
  return result;
}
QJsonArray Array(const QStringList& values) {
  return QJsonArray::fromStringList(values);
}
QString Utc(const QDateTime& value) {
  return value.toUTC().toString(Qt::ISODateWithMs);
}
QJsonObject ContextJson(const Context& c) {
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
Context ReadContext(const QJsonObject& o) {
  Context c;
  c.simulation = o["simulation"].toBool();
  c.board_id = o["board_id"].toString();
  c.uid = o["uid"].toString();
  c.pcb_revision = o["pcb_revision"].toString();
  c.firmware = o["firmware"].toString();
  c.assembly = o["assembly"].toObject();
  c.supply = o["supply"].toObject();
  c.mechanical = o["mechanical"].toObject();
  c.parameters = o["parameters"].toObject();
  c.approvals = o["approvals"].toObject();
  return c;
}
QJsonObject ExecutionJson(const ExecutionRecord& r) {
  return {{"success", r.success},
          {"cancelled", r.cancelled},
          {"stop_confirmed", r.stop_confirmed},
          {"output_unknown", r.output_unknown},
          {"artifacts", Array(r.artifacts)},
          {"readback_parameters", r.readback_parameters},
          {"boundary", r.boundary},
          {"messages", Array(r.messages)}};
}
ExecutionRecord ReadExecution(const QJsonObject& o) {
  ExecutionRecord r;
  r.success = o["success"].toBool();
  r.cancelled = o["cancelled"].toBool();
  r.stop_confirmed = o["stop_confirmed"].toBool();
  r.output_unknown = o["output_unknown"].toBool();
  r.artifacts = Strings(o["artifacts"]);
  r.readback_parameters = o["readback_parameters"].toObject();
  r.boundary = o["boundary"].toObject();
  r.messages = Strings(o["messages"]);
  return r;
}
QJsonObject EvidenceJson(const EvidenceRecord& r) {
  QJsonObject o{{"task_id", r.task_id},
                {"measurement_id", r.measurement_id},
                {"attempt_id", r.attempt_id},
                {"utc", Utc(r.utc)},
                {"source", r.source},
                {"original_source", r.original_source},
                {"provenance", r.provenance},
                {"context", ContextJson(r.context)},
                {"instrument", r.instrument},
                {"probe", r.probe},
                {"point", r.point},
                {"reference", r.reference},
                {"unit", r.unit},
                {"approval_key", r.approval_key},
                {"approval_source", r.approval_source},
                {"approval_version", r.approval_version},
                {"attachments", Array(r.attachments)},
                {"events", Array(r.events)},
                {"observed_out_of_limit", r.observed_out_of_limit},
                {"stop_confirmed", r.stop_confirmed},
                {"note", r.note},
                {"verdict", r.verdict},
                {"related_attempts", Array(r.related_attempts)},
                {"parameter_diff", r.parameter_diff}};
  o["reading"] = r.reading ? QJsonValue(*r.reading) : QJsonValue();
  o["actual_interval_s"] =
      r.actual_interval_s ? QJsonValue(*r.actual_interval_s) : QJsonValue();
  o["dropped_samples"] =
      r.dropped_samples ? QJsonValue(*r.dropped_samples) : QJsonValue();
  return o;
}
EvidenceRecord ReadEvidence(const QJsonObject& o) {
  EvidenceRecord r;
  r.task_id = o["task_id"].toString();
  r.measurement_id = o["measurement_id"].toString();
  r.attempt_id = o["attempt_id"].toString();
  r.utc = QDateTime::fromString(o["utc"].toString(), Qt::ISODateWithMs);
  r.source = o["source"].toString();
  r.original_source = o["original_source"].toString();
  r.provenance = o["provenance"].toString();
  r.context = ReadContext(o["context"].toObject());
  r.instrument = o["instrument"].toString();
  r.probe = o["probe"].toString();
  r.point = o["point"].toString();
  r.reference = o["reference"].toString();
  r.unit = o["unit"].toString();
  r.approval_key = o["approval_key"].toString();
  r.approval_source = o["approval_source"].toString();
  r.approval_version = o["approval_version"].toString();
  r.attachments = Strings(o["attachments"]);
  if (o["reading"].isDouble()) r.reading = o["reading"].toDouble();
  if (o["actual_interval_s"].isDouble())
    r.actual_interval_s = o["actual_interval_s"].toDouble();
  if (o["dropped_samples"].isDouble())
    r.dropped_samples = o["dropped_samples"].toInt(-1);
  r.events = Strings(o["events"]);
  r.observed_out_of_limit = o["observed_out_of_limit"].toBool();
  r.stop_confirmed = o["stop_confirmed"].toBool();
  r.note = o["note"].toString();
  r.verdict = o["verdict"].toString();
  r.related_attempts = Strings(o["related_attempts"]);
  r.parameter_diff = o["parameter_diff"].toObject();
  return r;
}
QJsonObject AttemptJson(const Attempt& a) {
  return {{"id", a.id},
          {"task_id", a.task_id},
          {"measurement_id", a.measurement_id},
          {"started_utc", Utc(a.started_utc)},
          {"context", ContextJson(a.context)},
          {"controlled", a.controlled}};
}
bool WriteJson(const QString& path, const QJsonObject& object, QString* error) {
  QSaveFile file(path);
  const auto bytes = QJsonDocument(object).toJson();
  if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() ||
      !file.commit())
    return Error(error, "无法持久化 " + path + "：" + file.errorString());
  return true;
}
bool ReadJson(const QString& path, QJsonObject& object, QString* error) {
  QFile file(path);
  QJsonParseError parse;
  if (!file.open(QIODevice::ReadOnly))
    return Error(error, "无法读取 " + path + "：" + file.errorString());
  const auto document = QJsonDocument::fromJson(file.readAll(), &parse);
  if (!document.isObject())
    return Error(error, "无效 JSON 对象 " + path + "：" + parse.errorString());
  object = document.object();
  return true;
}
const Measurement* FindMeasurement(const Task& t, const QString& id) {
  for (const auto& m : t.measurements)
    if (m.id == id) return &m;
  return nullptr;
}
bool Stopped(const QJsonObject& o) {
  return QStringList{"idle", "fault", "off"}.contains(o["state"].toString()) &&
         o["pwm"].isDouble() && o["pwm"].toInt(-1) == 0 &&
         o["armed"].isDouble() && o["armed"].toInt(-1) == 0 &&
         o["zero_active"].isDouble() && o["zero_active"].toInt(-1) == 0;
}
struct OriginalChecks {
  bool pass = false;
  bool fail = false;
  bool save_pending = false;
  bool trace_sampling = false;
  bool status_sampling = false;
  int current_sign = 0;
  int velocity_sign = 0;
};
OriginalChecks ReadOriginalChecks(const QString& directory, const Attempt& a,
                                  const Task& task) {
  OriginalChecks result;
  const auto expected =
      QFileInfo(directory + "/run/result.json").canonicalFilePath();
  if (expected.isEmpty() || !a.execution.artifacts.contains(expected))
    return result;
  QJsonObject original;
  if (!ReadJson(expected, original, nullptr)) return result;
  result.trace_sampling = !original["trace_actions"].toObject().isEmpty() &&
                          QFileInfo(directory + "/run/trace.csv").isFile();
  result.status_sampling = !original["status_actions"].toObject().isEmpty() &&
                           QFileInfo(directory + "/run/status.csv").isFile();
  result.fail = original["result"] == "fail";
  const auto trial = original["profile"].toObject()["trial"].toObject();
  const auto checks = original["checks"].toArray();
  const auto firmware = firmwareIdentity(original["info"].toObject());
  const auto action = trial["action"].toString();
  const bool powered = action != "identify" && action != "handturn" &&
                       !((action == "parameters" || action == "recover") &&
                         trial["values"].toObject().isEmpty());
  const bool strict =
      !checks.isEmpty() && original["stage"] == "trial" &&
      trial["strict_execution"] == true &&
      (a.context.simulation || !powered ||
       trial["execution_limits_checked"] == true) &&
      trial["action"] == task.action["trial"] &&
      (!original.contains("source") ||
       original["source"] ==
           (a.context.simulation ? "simulation" : "device")) &&
      (a.context.simulation ||
       (original["info"].toObject()["board_uid"] == a.context.uid &&
        !firmware.isEmpty() && firmware == a.context.firmware));
  const auto amps = trial.value("amps");
  const auto metrics = original.value("metrics").toObject();
  if (amps.isDouble() && amps.toDouble() > 0 && metrics.contains("iq_positive"))
    result.current_sign = 1;
  else if (amps.isDouble() && amps.toDouble() < 0 &&
           metrics.contains("iq_negative"))
    result.current_sign = -1;
  if (action == "velocity") {
    const auto speed = trial["speed_turns_s"];
    QJsonObject execution;
    if (speed.isDouble() && std::isfinite(speed.toDouble()) &&
        speed.toDouble() != 0 &&
        ReadJson(directory + "/run/execution.json", execution, nullptr)) {
      bool observed = false, matching = true;
      for (const auto& value : execution["operations"].toArray()) {
        const auto operation = value.toObject();
        const auto command = operation["command"].toString();
        if (operation["state"] != "acknowledged" ||
            !command.startsWith("velocity "))
          continue;
        bool valid = false;
        const auto actual = command.section(' ', 1, 1).toDouble(&valid);
        if (!valid || !std::isfinite(actual))
          matching = false;
        else if (actual != 0) {
          observed = true;
          matching = matching && actual * speed.toDouble() > 0;
        }
      }
      if (observed && matching)
        result.velocity_sign = speed.toDouble() > 0 ? 1 : -1;
    }
  }
  result.pass = strict && original["result"] == "pass";
  bool save_pending = false;
  bool only_save_pending = true;
  bool cancel_reason = false, cancel_original = false;
  for (const auto& value : checks) {
    const auto check = value.toObject();
    result.fail |= check["status"] == "fail";
    result.pass &=
        !check["name"].toString().isEmpty() && check["status"] == "pass";
    cancel_reason |= check["name"] == "cal_cancel_reason";
    cancel_original |= check["name"] == "cal_cancel_original_resistance";
    const bool reboot = check["name"] == "save_reboot_verification" &&
                        check["status"] == "pending";
    save_pending |= reboot;
    only_save_pending &= !check["name"].toString().isEmpty() &&
                         (check["status"] == "pass" || reboot);
  }
  // 旧取消结果只核对关桥，缺取消原因或原值核对时不能升级为通过。
  if (action == "cal-cancel") result.pass &= cancel_reason && cancel_original;
  result.save_pending = strict && original["result"] == "pending" &&
                        task.action["trial"] == "save" && save_pending &&
                        only_save_pending && !result.fail;
  return result;
}
bool RuntimeContext(const QString& directory, const Context& context,
                    Context& captured) {
  QJsonObject original;
  if (!ReadJson(directory + "/run/result.json", original, nullptr) ||
      !original["runtime_parameters"].isObject())
    return false;
  const auto parameters = original["runtime_parameters"].toObject();
  if (parameters.isEmpty()) return false;
  for (auto it = parameters.begin(); it != parameters.end(); ++it)
    if (!it.value().isDouble() || !std::isfinite(it.value().toDouble()))
      return false;
  captured = context;
  captured.parameters = parameters;
  return true;
}
QJsonObject OriginalExcitation(const QString& directory) {
  QJsonObject original;
  if (!ReadJson(directory + "/run/result.json", original, nullptr)) return {};
  const auto trial = original["profile"].toObject()["trial"].toObject();
  QJsonObject excitation;
  // 主机超时预算和采样统计不改变激励；动作输入与实际录波命令须一致。
  // key 决定补偿开关对象，comparison_s 决定运动时长，二者都属于激励。
  for (const auto& key :
       QStringList{"action", "kind", "key", "amps", "hold_s", "duty", "duties",
                   "pwm_duration_ms", "fault", "injection_duration_ms",
                   "move_turns", "speed_turns_s", "torque_ff_hold_s",
                   "comparison_speed_turns_s", "comparison_s"})
    if (trial.contains(key)) excitation[key] = trial[key];
  QJsonObject commands;
  const auto actions = original["trace_actions"].toObject();
  for (auto it = actions.begin(); it != actions.end(); ++it) {
    const auto action = it.value().toObject();
    QJsonObject command;
    for (const auto& key : QStringList{"command", "hold_s"})
      if (action.contains(key)) command[key] = action[key];
    if (!command.isEmpty()) commands[it.key()] = command;
  }
  if (!commands.isEmpty()) excitation["trace_actions"] = commands;
  return excitation;
}
bool VerifiedSave(const QString& directory, const Attempt& attempt,
                  const EvidenceRecord& evidence) {
  QJsonObject before;
  if (!ReadJson(directory + "/run/configuration-before-save.json", before,
                nullptr) ||
      !completeConfigurationSnapshot(before) ||
      before["board_uid"] != attempt.context.uid)
    return false;
  for (const auto& path : evidence.attachments) {
    const auto file = QFileInfo(path);
    if (!file.fileName().startsWith("save-verification-") ||
        file.canonicalPath() != QFileInfo(directory).canonicalFilePath())
      continue;
    QJsonObject verification;
    if (!ReadJson(path, verification, nullptr)) continue;
    const auto after = verification["after_snapshot"].toObject();
    const auto readback = verification["readback"].toObject();
    if (verification["attempt_id"] == attempt.id &&
        verification["context"].toObject() == ContextJson(attempt.context) &&
        verification["confirm_reboot"] == true &&
        verification["success"] == true && verification["matched"] == true &&
        verification["before_snapshot"].toObject() == before &&
        completeConfigurationSnapshot(after) &&
        after["board_uid"] == attempt.context.uid &&
        configurationDifferences(before, after).isEmpty() &&
        Stopped(readback) && readback["uid"] == attempt.context.uid &&
        readback["firmware"] == attempt.context.firmware &&
        readback["parameters"].toObject() == attempt.context.parameters)
      return true;
  }
  return false;
}
bool Approved(const QJsonObject& o) {
  return o["approved"].isBool() && o["approved"].toBool() &&
         !o["source"].toString().isEmpty() &&
         !o["version"].toString().isEmpty() &&
         !o["evidence"].toArray().isEmpty();
}
bool ValidSource(const EvidenceRecord& r) {
  return QStringList{"simulation", "manual-hardware", "device", "imported"}
             .contains(r.source) &&
         (r.source != "imported" ||
          (!r.provenance.isEmpty() &&
           QStringList{"simulation", "manual-hardware", "device"}.contains(
               r.original_source)));
}
bool HardwareApprovals(const Context& context) {
  if (context.simulation) return true;
  for (const auto& value : context.approvals) {
    const auto approval = value.toObject();
    if (approval["approved"] == true && approval["source"] == "simulation")
      return false;
  }
  return true;
}
QString EffectiveSource(const EvidenceRecord& r) {
  return r.source == "imported" ? r.original_source : r.source;
}
QJsonObject ParameterDiff(const Context& baseline, const Context& candidate) {
  QSet<QString> keys;
  for (const auto& key : baseline.parameters.keys()) keys.insert(key);
  for (const auto& key : candidate.parameters.keys()) keys.insert(key);
  QJsonObject diff;
  for (const auto& key : keys) {
    if (!baseline.parameters.contains(key) ||
        !candidate.parameters.contains(key) ||
        baseline.parameters[key] != candidate.parameters[key])
      diff[key] = QJsonObject{{"baseline", baseline.parameters.value(key)},
                              {"candidate", candidate.parameters.value(key)}};
  }
  return diff;
}
bool SameIdentityAndConditions(const Context& left, const Context& right) {
  return left.simulation == right.simulation &&
         left.board_id == right.board_id && left.uid == right.uid &&
         left.pcb_revision == right.pcb_revision &&
         left.firmware == right.firmware && left.assembly == right.assembly &&
         left.supply == right.supply && left.mechanical == right.mechanical;
}
}  // namespace
QString stateName(State state) {
  switch (state) {
    case State::NeedsPreparation:
      return "needs-preparation";
    case State::Blocked:
      return "blocked";
    case State::Running:
      return "running";
    case State::PendingEvidence:
      return "pending-evidence";
    case State::Pass:
      return "pass";
    case State::Fail:
      return "fail";
    case State::Cancelled:
      return "cancelled";
    case State::Aborted:
      return "aborted";
    case State::Unknown:
      return "unknown";
  }
  return "unknown";
}
Session::Session(const Catalog& catalog) : catalog_(catalog) {}
bool Session::persist(QString* error) const {
  QJsonArray attempts;
  for (const auto& a : attempts_) attempts.append(AttemptJson(a));
  return WriteJson(directory_ + "/session.json",
                   {{"schema_version", 1},
                    {"context", ContextJson(context_)},
                    {"attempts", attempts},
                    {"output_unknown", unknown_},
                    {"recoveries", recovery_records_}},
                   error);
}
bool Session::create(const QString& directory, const Context& context,
                     QString* error) {
  if (catalog_.tasks().isEmpty() ||
      (context.board_id.isEmpty() && context.uid.isEmpty()) ||
      directory.isEmpty() || !HardwareApprovals(context))
    return Error(error, "需要有效目录与人工板卡标识或 UID。");
  if (!directory_.isEmpty() || QFile::exists(directory + "/session.json"))
    return Error(error, "会话已存在；请加载而非覆盖。");
  if (!QDir().mkpath(directory)) return Error(error, "无法创建会话目录。");
  directory_ = QDir(directory).absolutePath();
  context_ = context;
  if (!persist(error)) {
    directory_.clear();
    context_ = {};
    return false;
  }
  return true;
}
bool Session::load(const QString& directory, QString* error) {
  if (!directory_.isEmpty()) return Error(error, "会话对象已打开。");
  QJsonObject root;
  if (!ReadJson(directory + "/session.json", root, error)) return false;
  const auto context = ReadContext(root["context"].toObject());
  if (root["schema_version"].toInt() != 1 || !root["attempts"].isArray() ||
      (context.board_id.isEmpty() && context.uid.isEmpty()) ||
      !HardwareApprovals(context))
    return Error(error, "会话版本、身份、批准来源或 attempt 索引无效。");
  QList<Attempt> attempts;
  QSet<QString> ids;
  bool unknown = root["output_unknown"].toBool();
  QSet<QString> recovered;
  const auto recoveries = root["recoveries"].toArray();
  for (const auto& value : recoveries) {
    const auto recovery = value.toObject();
    const auto readback = recovery["readback"].toObject();
    const auto identity = ReadContext(recovery["context"].toObject());
    if ((readback.contains("source") &&
         readback["source"] !=
             (identity.simulation ? "simulation" : "device")) ||
        !Stopped(readback) || identity.uid.isEmpty() ||
        readback["uid"].toString() != identity.uid ||
        identity.firmware.isEmpty() ||
        readback["firmware"].toString() != identity.firmware ||
        readback["parameters"].toObject() != identity.parameters ||
        !recovery["attempt_ids"].isArray())
      return Error(error, "恢复记录缺少独立身份/关桥核对。");
    for (const auto& id : Strings(recovery["attempt_ids"]))
      recovered.insert(id);
  }
  for (const auto& value : root["attempts"].toArray()) {
    const auto o = value.toObject();
    Attempt a;
    a.id = o["id"].toString();
    a.task_id = o["task_id"].toString();
    a.measurement_id = o["measurement_id"].toString();
    a.started_utc =
        QDateTime::fromString(o["started_utc"].toString(), Qt::ISODateWithMs);
    a.context = ReadContext(o["context"].toObject());
    const auto* task = catalog_.task(a.task_id);
    const auto parts = a.id.split('/');
    bool numeric = parts.size() == 2 && parts[1].size() == 6;
    if (numeric)
      for (const auto c : parts[1])
        if (c < '0' || c > '9') numeric = false;
    if (!task || !numeric || parts[0] != a.task_id || ids.contains(a.id) ||
        !a.started_utc.isValid() ||
        (!a.measurement_id.isEmpty() &&
         !FindMeasurement(*task, a.measurement_id)))
      return Error(error, "无效或重复 attempt 身份。");
    ids.insert(a.id);
    for (const auto& value : recoveries) {
      const auto recovery = value.toObject();
      if (Strings(recovery["attempt_ids"]).contains(a.id) &&
          ReadContext(recovery["context"].toObject()).simulation !=
              a.context.simulation)
        return Error(error, "恢复记录来源与原事件不符，不能确认该事件已恢复。");
    }
    a.controlled = task->kind == "controlled";
    QJsonObject sidecar;
    if (!ReadJson(directory + "/" + a.id + "/execution.json", sidecar, error))
      return false;
    if (sidecar["attempt"].toObject() != AttemptJson(a) ||
        !sidecar["terminal"].isBool())
      return Error(error, "执行 sidecar 与索引身份不匹配。");
    a.terminal = sidecar["terminal"].toBool();
    a.execution = ReadExecution(sidecar["execution"].toObject());
    if (a.controlled &&
        (!a.terminal || a.execution.output_unknown ||
         !a.execution.stop_confirmed || !Stopped(a.execution.boundary))) {
      a.execution.output_unknown = true;
      if (!recovered.contains(a.id)) unknown = true;
    }
    if (a.execution.output_unknown && !recovered.contains(a.id) &&
        (a.context.simulation != context.simulation ||
         (!a.context.uid.isEmpty() && a.context.uid != context.uid)))
      return Error(error, "未恢复事件的来源或设备身份与当前会话不符。");
    const auto evidence_path = directory + "/" + a.id + "/evidence.json";
    if (QFile::exists(evidence_path)) {
      QJsonObject evidence;
      if (!ReadJson(evidence_path, evidence, error) ||
          !evidence["records"].isArray())
        return Error(error, "证据 sidecar 无效。");
      for (const auto& record : evidence["records"].toArray()) {
        auto r = ReadEvidence(record.toObject());
        if (r.task_id != a.task_id || r.attempt_id != a.id ||
            !FindMeasurement(*task, r.measurement_id) ||
            (!a.measurement_id.isEmpty() &&
             r.measurement_id != a.measurement_id) ||
            !r.utc.isValid() || !ValidSource(r) ||
            ContextJson(r.context) != ContextJson(a.context))
          return Error(error, "证据身份、来源或上下文不匹配。");
        a.evidence.append(r);
      }
    }
    attempts.append(a);
  }
  directory_ = QDir(directory).absolutePath();
  context_ = context;
  attempts_ = attempts;
  unknown_ = unknown;
  recovery_records_ = recoveries;
  manual_.clear();
  device_.clear();
  readback_ = {};
  return true;
}
bool Session::updateContext(const Context& context, QString* error) {
  if (directory_.isEmpty() ||
      (context.board_id.isEmpty() && context.uid.isEmpty()) ||
      !HardwareApprovals(context))
    return Error(error, "需要已打开会话、身份与非模拟的实板批准来源。");
  if (unknown_ &&
      (context.simulation != context_.simulation ||
       context.uid != context_.uid || context.board_id != context_.board_id ||
       context.firmware != context_.firmware ||
       context.parameters != context_.parameters))
    return Error(error,
                 "状态未知时不得改来源或设备身份；实际固件/"
                 "参数差异须经新连接人工恢复确认。");
  for (const auto& a : attempts_)
    if (a.controlled && !a.terminal && !recovered(a.id))
      return Error(error, "执行中禁止更改上下文；先明确结束或恢复未知状态。");
  const auto previous = context_;
  context_ = context;
  if (!persist(error)) {
    context_ = previous;
    return false;
  }
  manual_.clear();
  device_.clear();
  readback_ = {};
  return true;
}
void Session::confirmPreparation(const QString& task_id,
                                 const QStringList& manual,
                                 const QStringList& device) {
  if (catalog_.task(task_id)) {
    manual_[task_id] = manual;
    device_[task_id] = device;
  }
}
void Session::setReadback(const QJsonObject& readback) { readback_ = readback; }
bool Session::readyReadback() const {
  return Stopped(readback_) && readback_["state"] == "idle" &&
         readback_["healthy"].isBool() && readback_["healthy"].toBool() &&
         readback_["ready"].isBool() && readback_["ready"].toBool() &&
         !context_.uid.isEmpty() &&
         readback_["uid"].toString() == context_.uid &&
         !context_.firmware.isEmpty() &&
         readback_["firmware"].toString() == context_.firmware &&
         readback_["parameters"].isObject() &&
         readback_["parameters"].toObject() == context_.parameters;
}
bool Session::acknowledgeRecovery(QString* error) {
  const auto expected_source =
      context_.simulation ? QString("simulation") : QString("device");
  if (readback_["source"] != expected_source)
    return Error(error, "恢复读回来源与原事件不符，模拟不能确认实板关桥。");
  const auto observed_uid = readback_["uid"].toString();
  const bool same_uid =
      context_.uid.isEmpty()
          ? !context_.board_id.isEmpty() && QRegularExpression("^[0-9a-f]{24}$")
                                                .match(observed_uid)
                                                .hasMatch()
          : observed_uid == context_.uid;
  const bool identity_checked = Stopped(readback_) && same_uid &&
                                !readback_["firmware"].toString().isEmpty() &&
                                readback_["parameters"].isObject() &&
                                !readback_["parameters"].toObject().isEmpty();
  if (directory_.isEmpty() || !(unknown_ ? identity_checked : readyReadback()))
    return Error(
        error, "须新连接核对身份、参数、健康与关桥状态，不能用迟到应答续跑。");
  const auto readback = readback_;
  QStringList ids;
  for (const auto& a : attempts_)
    if (a.execution.output_unknown || (a.controlled && !a.terminal))
      ids.append(a.id);
  // 只追加独立恢复边界；不改旧 attempt，不把故障关桥变成可执行。
  const auto previous = context_;
  if (unknown_) {
    context_.uid = observed_uid;
    context_.firmware = readback["firmware"].toString();
    context_.parameters = readback["parameters"].toObject();
  }
  recovery_records_.append(
      QJsonObject{{"utc", Utc(QDateTime::currentDateTimeUtc())},
                  {"attempt_ids", Array(ids)},
                  {"readback", readback},
                  {"context", ContextJson(context_)}});
  unknown_ = false;
  if (!persist(error)) {
    recovery_records_.removeLast();
    context_ = previous;
    unknown_ = true;
    return false;
  }
  manual_.clear();
  device_.clear();
  readback_ = readback;
  return true;
}
bool Session::recovered(const QString& attempt_id) const {
  for (const auto& value : recovery_records_)
    if (Strings(value.toObject()["attempt_ids"]).contains(attempt_id))
      return true;
  return false;
}
Context Session::evidenceContext(const Attempt& attempt,
                                 const Task& task) const {
  auto result = attempt.context;
  if (QStringList{"parameters", "recover"}.contains(
          task.action["trial"].toString()) &&
      attempt.terminal && attempt.execution.success &&
      !attempt.execution.output_unknown &&
      ReadOriginalChecks(attemptDirectory(attempt.id), attempt, task).pass) {
    for (auto it = attempt.execution.readback_parameters.begin();
         it != attempt.execution.readback_parameters.end(); ++it)
      result.parameters[it.key()] = it.value();
  }
  return result;
}

bool Session::compatible(const Context& recorded, const Task& task) const {
  if (recorded.simulation != context_.simulation) return false;
  const auto before = ContextJson(recorded), now = ContextJson(context_);
  for (const auto& key : task.binding_keys) {
    if (key == "uid" && recorded.uid.isEmpty() &&
        !recorded.board_id.isEmpty() && recorded.board_id == context_.board_id)
      continue;
    if (before[key] != now[key]) return false;
  }
  for (const auto& key : task.parameter_keys)
    if (recorded.parameters[key] != context_.parameters[key]) return false;
  return true;
}
QString Session::startAttempt(const QString& task_id,
                              const QString& measurement_id, QString* error) {
  const auto* task = catalog_.task(task_id);
  if (directory_.isEmpty() || !task ||
      (!measurement_id.isEmpty() && !FindMeasurement(*task, measurement_id))) {
    Error(error, "未打开会话或任务/测项不存在。");
    return {};
  }
  for (const auto& a : attempts_)
    if (a.controlled && !a.terminal && !recovered(a.id)) {
      Error(error, "一次只能执行一个受控测项。");
      return {};
    }
  if (task->kind == "controlled" && !evaluate(task_id).action_permitted) {
    Error(error, "任务准入未满足：" + evaluate(task_id).blockers.join("；"));
    return {};
  }
  Attempt a;
  a.task_id = task_id;
  a.measurement_id = measurement_id;
  a.context = context_;
  a.started_utc = QDateTime::currentDateTimeUtc();
  a.controlled = task->kind == "controlled";
  int sequence = 1;
  do {
    a.id = task_id + "/" + QString::number(sequence++).rightJustified(6, '0');
  } while (QFile::exists(directory_ + "/" + a.id));
  if (sequence > 1000000 || !QDir().mkpath(directory_ + "/" + a.id)) {
    Error(error, "无法创建唯一 attempt 目录。");
    return {};
  }
  const QJsonObject planned{{"schema_version", 1},
                            {"attempt", AttemptJson(a)},
                            {"planned_action", task->action},
                            {"terminal", false},
                            {"execution", ExecutionJson(a.execution)}};
  if (!WriteJson(directory_ + "/" + a.id + "/execution.json", planned, error)) {
    QDir(directory_ + "/" + a.id).removeRecursively();
    return {};
  }
  attempts_.append(a);
  if (!persist(error)) {
    attempts_.removeLast();
    QDir(directory_ + "/" + a.id).removeRecursively();
    return {};
  }
  if (a.controlled) {
    manual_.remove(task_id);
    device_.remove(task_id);
    readback_ = {};
  }
  return a.id;
}
bool Session::appendEvidence(const EvidenceRecord& record, QString* error) {
  for (auto& a : attempts_)
    if (a.id == record.attempt_id) {
      const auto* task = catalog_.task(a.task_id);
      if (record.task_id != a.task_id ||
          !FindMeasurement(*task, record.measurement_id) ||
          (!a.measurement_id.isEmpty() &&
           record.measurement_id != a.measurement_id) ||
          !record.utc.isValid() || record.utc.timeSpec() != Qt::UTC ||
          !ValidSource(record) ||
          ContextJson(record.context) != ContextJson(a.context) ||
          (record.reading && !std::isfinite(*record.reading)) ||
          (record.actual_interval_s &&
           (!std::isfinite(*record.actual_interval_s) ||
            *record.actual_interval_s <= 0)) ||
          (record.dropped_samples && *record.dropped_samples < 0) ||
          !QStringList{"pass", "fail", "pending"}.contains(record.verdict))
        return Error(error,
                     "证据必须有匹配身份、UTC、有效来源、上下文与明确结论。");
      auto saved = record;
      if (task->evidence["comparison_pair"].toBool()) {
        saved.parameter_diff = {};
        if (saved.related_attempts.size() == 2) {
          const Attempt* baseline = nullptr;
          const Attempt* candidate = nullptr;
          for (const auto& related : attempts_) {
            if (related.id == saved.related_attempts[0]) baseline = &related;
            if (related.id == saved.related_attempts[1]) candidate = &related;
          }
          if (baseline && candidate) {
            auto before = baseline->context, after = candidate->context;
            const bool runtime =
                !catalog_.task(baseline->task_id)->action.isEmpty() ||
                !catalog_.task(candidate->task_id)->action.isEmpty();
            if (runtime) {
              Context capturedBefore, capturedAfter;
              if (RuntimeContext(attemptDirectory(baseline->id), before,
                                 capturedBefore) &&
                  RuntimeContext(attemptDirectory(candidate->id), after,
                                 capturedAfter)) {
                before = capturedBefore;
                after = capturedAfter;
              }
            }
            saved.parameter_diff = ParameterDiff(before, after);
          }
        }
      }
      QJsonArray records;
      for (const auto& r : a.evidence) records.append(EvidenceJson(r));
      records.append(EvidenceJson(saved));
      if (!WriteJson(attemptDirectory(a.id) + "/evidence.json",
                     {{"schema_version", 1}, {"records", records}}, error))
        return false;
      a.evidence.append(saved);
      return true;
    }
  return Error(error, "attempt 不存在，不能创建未计划的证据。");
}
bool Session::finishAttempt(const QString& attempt_id,
                            const ExecutionRecord& record, QString* error) {
  for (auto& a : attempts_)
    if (a.id == attempt_id) {
      if (a.terminal) return Error(error, "终态不可覆盖；重测须新增 attempt。");
      auto saved = record;
      if (a.controlled && (!saved.stop_confirmed || !Stopped(saved.boundary))) {
        saved.output_unknown = true;
        saved.stop_confirmed = false;
      }
      if (saved.output_unknown) saved.success = false;
      const auto* task = catalog_.task(a.task_id);
      if (!WriteJson(attemptDirectory(a.id) + "/execution.json",
                     {{"schema_version", 1},
                      {"attempt", AttemptJson(a)},
                      {"planned_action", task->action},
                      {"terminal", true},
                      {"execution", ExecutionJson(saved)}},
                     error))
        return false;
      a.execution = saved;
      a.terminal = true;
      if (saved.output_unknown) {
        unknown_ = true;
        readback_ = {};
        manual_.clear();
        device_.clear();
        if (!persist(error)) return false;
      }
      return true;
    }
  return Error(error, "attempt 不存在。");
}
const Context& Session::context() const { return context_; }
const QList<Attempt>& Session::attempts() const { return attempts_; }
QString Session::attemptDirectory(const QString& attempt_id) const {
  for (const auto& a : attempts_)
    if (a.id == attempt_id) return directory_ + "/" + a.id;
  return {};
}
// 证据评估与动作许可独立，离线记录从不代表允许带电。
Evaluation Session::measurementEvidence(
    const Task& task, const Measurement& measurement, const Attempt* selected,
    const Context* evaluation_context) const {
  const auto& current = evaluation_context ? *evaluation_context : context_;
  Evaluation result;
  const Attempt* latest = selected;
  for (auto it = attempts_.crbegin(); !latest && it != attempts_.crend();
       ++it) {
    if (it->task_id == task.id && (it->measurement_id.isEmpty() ||
                                   it->measurement_id == measurement.id)) {
      latest = &*it;
      break;
    }
  }
  auto missing = [&](const QString& message) {
    result.missing_evidence.append(measurement.id + "：" + message);
  };
  if (!latest) {
    missing("尚无测量记录");
    return result;
  }
  const auto applicable = evidenceContext(*latest, task);
  bool context_matches = applicable.simulation == current.simulation;
  const auto before = ContextJson(applicable), after = ContextJson(current);
  for (const auto& key : task.binding_keys) {
    if (key == "uid" && latest->context.uid.isEmpty() &&
        !latest->context.board_id.isEmpty() &&
        latest->context.board_id == current.board_id)
      continue;
    if (before[key] != after[key]) context_matches = false;
  }
  for (const auto& key : task.parameter_keys)
    if (applicable.parameters[key] != current.parameters[key])
      context_matches = false;
  if (task.action["trial"] == "save") {
    // 保存结论属于当时的 RAM 状态，不能沿用到后来改过的已采集参数。
    const auto keys = applicable.parameters.keys();
    if (keys != current.parameters.keys()) context_matches = false;
    for (const auto& key : keys)
      if (!current.parameters.value(key).isDouble() ||
          float(applicable.parameters.value(key).toDouble()) !=
              float(current.parameters.value(key).toDouble()))
        context_matches = false;
  }
  if (!context_matches) {
    missing("身份、装配、供电/机械或相关参数已变，须按影响重测");
    return result;
  }
  if (latest->execution.output_unknown) {
    result.state = State::Unknown;
    result.blockers = {"旧执行状态未知；须独立断电并人工核对"};
    return result;
  }
  if (latest->controlled && !latest->terminal) {
    result.state = State::Running;
    return result;
  }
  if (latest->terminal && latest->execution.cancelled) {
    result.state =
        latest->execution.stop_confirmed ? State::Cancelled : State::Aborted;
    return result;
  }
  if (latest->terminal && !latest->execution.success) {
    result.state = State::Fail;
    return result;
  }
  const EvidenceRecord* evidence = nullptr;
  for (auto it = latest->evidence.crbegin(); it != latest->evidence.crend();
       ++it)
    if (it->measurement_id == measurement.id) {
      evidence = &*it;
      break;
    }
  if (!evidence) {
    missing("本次重测尚无证据；不会回退到早期通过");
    return result;
  }
  if (task.action["trial"] != "save") {
    for (const auto& observed : latest->evidence) {
      if (observed.measurement_id != measurement.id) continue;
      const auto recorded_approval =
          observed.context.approvals.value(observed.approval_key).toObject();
      // 数值越限也是本次已观察到的失败，后续合格读数不能覆盖；按记录时的批准判断。
      const bool numeric_failure =
          observed.reading && Approved(recorded_approval) &&
          ((recorded_approval["minimum"].isDouble() &&
            *observed.reading < recorded_approval["minimum"].toDouble()) ||
           (recorded_approval["maximum"].isDouble() &&
            *observed.reading > recorded_approval["maximum"].toDouble()));
      if (observed.observed_out_of_limit || observed.verdict == "fail" ||
          numeric_failure) {
        result.state = State::Fail;
        return result;
      }
    }
  }
  const auto& record = *evidence;
  const auto source = EffectiveSource(record);
  if (!ValidSource(record) ||
      (current.simulation ? source != "simulation" : source == "simulation")) {
    missing("来源不适用于本会话；模拟不满足实板依赖");
    return result;
  }
  const auto criterion = task.criteria[measurement.criterion].toObject();
  const auto approval_key = criterion["approval_key"].toString();
  const auto approval = current.approvals[approval_key].toObject();
  const auto recorded_approval =
      record.context.approvals[approval_key].toObject();
  bool failed = record.observed_out_of_limit || record.verdict == "fail";
  if (record.reading && Approved(approval) && approval == recorded_approval) {
    if ((approval["minimum"].isDouble() &&
         *record.reading < approval["minimum"].toDouble()) ||
        (approval["maximum"].isDouble() &&
         *record.reading > approval["maximum"].toDouble()))
      failed = true;
  }
  if (failed) {
    result.state = State::Fail;
    return result;
  }
  if (record.verdict != "pass") missing("尚无明确通过结论");
  const bool external = criterion["kind"].toString() == "manual" ||
                        criterion["external_measurement"].toBool();
  const auto softwareKey = criterion["software_approval_key"].toString();
  if (!softwareKey.isEmpty()) {
    const auto software = current.approvals[softwareKey].toObject();
    if (!Approved(software) || !software["max_interval_s"].isDouble() ||
        software["max_interval_s"].toDouble() <= 0 ||
        software != record.context.approvals[softwareKey].toObject())
      missing("软件采样批准缺失或已变化，须重新取得适用软件证据");
  }
  if (!current.simulation && external && source != "manual-hardware")
    missing("独立外测须 manual-hardware 来源；板上 device 读回不能代替仪器");
  if (criterion["kind"].toString() == "auto") {
    const auto original =
        ReadOriginalChecks(attemptDirectory(latest->id), *latest, task);
    if (task.id == "current.step") {
      const int expected = measurement.id == "positive"   ? 1
                           : measurement.id == "negative" ? -1
                                                          : 0;
      if (!expected || original.current_sign != expected)
        missing("原始电流方向与本测项不符；正负须分别执行和记录");
    }
    if (original.fail) {
      result.state = State::Fail;
      return result;
    }
    if (!external && (criterion["required_interval"].toBool() ||
                      criterion["required_events"].toBool())) {
      const bool sampling = criterion["sampling_source"] == "status"
                                ? original.status_sampling
                                : original.trace_sampling;
      if (!sampling) missing("缺声明来源的实际采样产物，status 不能代替 trace");
    }
    const bool verified_save =
        original.save_pending && !current.simulation &&
        VerifiedSave(attemptDirectory(latest->id), *latest, record);
    if (!latest->terminal || !latest->execution.success ||
        !(original.pass || verified_save))
      missing(
          "自动检查缺实际执行终态与原始 result.json；人工 pass 不是软件验证");
  }
  if (record.unit != measurement.unit) missing("单位与测项不符");
  if (criterion["requires_range"].toBool() && !record.reading)
    missing("缺少数值读数");
  if (!Approved(approval) || approval != recorded_approval ||
      record.approval_key != approval_key ||
      record.approval_source != approval["source"].toString() ||
      record.approval_version != approval["version"].toString())
    missing("批准判据来源/版本缺失或已变");
  if (criterion["requires_range"].toBool() &&
      ((!approval["minimum"].isDouble() && !approval["maximum"].isDouble()) ||
       (approval["minimum"].isDouble() && approval["maximum"].isDouble() &&
        approval["minimum"].toDouble() > approval["maximum"].toDouble())))
    missing("未批准上下限；标称值不生成容差");
  const auto bound = ContextJson(current);
  for (const auto& key : task.binding_keys) {
    if (key == "uid" && !current.board_id.isEmpty()) continue;
    const auto value = bound[key];
    if ((value.isString() && value.toString().isEmpty()) ||
        (value.isObject() && value.toObject().isEmpty()))
      missing("未登记绑定上下文 " + key);
  }
  for (const auto& key : task.parameter_keys)
    if (!current.parameters.contains(key)) missing("缺相关参数读回 " + key);
  if (criterion["required_interval"].toBool()) {
    if (!approval["max_interval_s"].isDouble() ||
        approval["max_interval_s"].toDouble() <= 0 ||
        !record.actual_interval_s ||
        *record.actual_interval_s > approval["max_interval_s"].toDouble())
      missing("实际采样间隔缺失或分辨率不足");
    if (!approval["max_dropped_samples"].isDouble() ||
        !record.dropped_samples ||
        *record.dropped_samples > approval["max_dropped_samples"].toInt(-1))
      missing("实际丢样或允许丢样依据不足");
  }
  if (criterion["required_events"].toBool()) {
    const auto events = Strings(approval["events"]);
    if (events.isEmpty()) missing("缺批准事件覆盖要求");
    for (const auto& event : events)
      if (!record.events.contains(event)) missing("缺事件覆盖 " + event);
  }
  if (criterion["required_attachments"].toBool()) {
    if (record.attachments.isEmpty()) missing("缺原始附件");
    for (const auto& attachment : record.attachments) {
      const auto path =
          QDir::isAbsolutePath(attachment)
              ? attachment
              : attemptDirectory(record.attempt_id) + "/" + attachment;
      if (attachment.isEmpty() || !QFileInfo(path).isFile() ||
          !QFileInfo(path).isReadable())
        missing("附件不是可读文件 " + attachment);
    }
  }
  if (criterion["requires_stop"].toBool() && !record.stop_confirmed)
    missing("缺安全结束证据");
  if ((source == "manual-hardware" || (!current.simulation && external)) &&
      (record.instrument.isEmpty() || record.probe.isEmpty() ||
       record.point.isEmpty() || record.reference.isEmpty()))
    missing("缺仪器/探头与点/参考身份");
  if (measurement.localization_required && !current.simulation) {
    const auto* scene = catalog_.scene(measurement.scene);
    const auto pcb = current.approvals["pcb.verification"].toObject();
    if (!scene || !scene->precise)
      missing("缺可靠原理图映射/接触点；只允许区域定位");
    if (!Approved(pcb) ||
        pcb["pcb_revision"].toString() != current.pcb_revision ||
        pcb["pcb_uuid"] != catalog_.pcb()["pcb_uuid"])
      missing("PCB 修订与工程接触点未实物核对批准");
    if (scene &&
        (record.point != scene->id || record.reference != scene->reference))
      missing("测点与参考网络不匹配");
    if (scene && scene->reference != "GND" && scene->reference != "PGND" &&
        !record.probe.contains("差分") && !record.probe.contains("隔离"))
      missing("浮动参考须差分/隔离探头");
  }
  const bool comparison = task.evidence["comparison_pair"].toBool();
  QStringList comparison_keys;
  const Attempt* baseline = nullptr;
  const Attempt* candidate = nullptr;
  if (comparison) {
    const auto allowed = Strings(task.evidence["comparison_parameter_keys"]);
    const auto approved = Strings(approval["comparison_parameter_keys"]);
    for (const auto& key : allowed)
      if (approved.contains(key)) comparison_keys.append(key);
    if (record.related_attempts.size() != 2 ||
        record.related_attempts[0] == record.related_attempts[1])
      missing("同工况比较须引用两个不同的实际 attempt，顺序为基线/候选");
    else
      for (const auto& a : attempts_) {
        if (a.id == record.related_attempts[0]) baseline = &a;
        if (a.id == record.related_attempts[1]) candidate = &a;
      }
    if (baseline && candidate) {
      if (!SameIdentityAndConditions(baseline->context, candidate->context) ||
          !SameIdentityAndConditions(candidate->context, current))
        missing(
            "身份、固件或供电/机械工况不一致；跨固件可离线展示 "
            "delta，但须分别验证，不自动判合格");
      if (OriginalExcitation(attemptDirectory(baseline->id)) !=
          OriginalExcitation(attemptDirectory(candidate->id)))
        missing(
            "基线/候选动作、幅值/方向、持续时间或实际命令不同，不是同工况激励");
      auto before = baseline->context, after = candidate->context;
      const bool runtime =
          !catalog_.task(baseline->task_id)->action.isEmpty() ||
          !catalog_.task(candidate->task_id)->action.isEmpty();
      if (runtime) {
        Context capturedBefore, capturedAfter;
        if (!RuntimeContext(attemptDirectory(baseline->id), before,
                            capturedBefore) ||
            !RuntimeContext(attemptDirectory(candidate->id), after,
                            capturedAfter)) {
          missing(
              "缺完整、有效的原始 runtime_parameters；空值不能视作相同参数");
        } else {
          before = capturedBefore;
          after = capturedAfter;
          if (before.parameters.keys() != after.parameters.keys())
            missing("基线/候选运行时参数未完整采集相同键集合");
        }
      }
      const auto diff = ParameterDiff(before, after);
      if (diff != record.parameter_diff)
        missing("未记录已采集参数的完整实际差异");
      if (diff.isEmpty() || comparison_keys.isEmpty())
        missing("须声明并批准本轮研究变量");
      for (const auto& key : diff.keys()) {
        if (!comparison_keys.contains(key))
          missing("存在非批准研究变量混杂差异 " + key);
        if (!before.parameters.contains(key) || !after.parameters.contains(key))
          missing("基线/候选参数未完整采集 " + key);
      }
      for (const auto& key : ParameterDiff(candidate->context, current).keys())
        if (!comparison_keys.contains(key))
          missing("当前非研究参数已变 " + key);
    } else
      missing("基线/候选 attempt 不存在");
  }
  const auto accepted_tasks = comparison && measurement.related_tasks.isEmpty()
                                  ? Strings(task.evidence["comparison_tasks"])
                                  : measurement.related_tasks;
  if (!accepted_tasks.isEmpty() || comparison) {
    QSet<QString> related_tasks;
    QSet<QString> related_ids;
    for (const auto& id : record.related_attempts) {
      const Attempt* related = nullptr;
      for (const auto& a : attempts_)
        if (a.id == id) {
          related = &a;
          break;
        }
      if (!related || related_ids.contains(id) ||
          !accepted_tasks.contains(related->task_id)) {
        missing("不存在、重复或错误的叶任务 attempt 引用 " + id);
        continue;
      }
      related_ids.insert(id);
      if (!comparison) {
        for (const auto& other : task.measurements) {
          if (other.id == measurement.id) continue;
          const Attempt* other_attempt = nullptr;
          for (auto it = attempts_.crbegin(); it != attempts_.crend(); ++it) {
            if (it->task_id == task.id && (it->measurement_id.isEmpty() ||
                                           it->measurement_id == other.id)) {
              other_attempt = &*it;
              break;
            }
          }
          if (!other_attempt) continue;
          for (auto it = other_attempt->evidence.crbegin();
               it != other_attempt->evidence.crend(); ++it) {
            if (it->measurement_id != other.id) continue;
            if (it->related_attempts.contains(id))
              missing("不同测项/方向/轮次必须独立叶 attempt，不能复用 " + id);
            break;
          }
        }
      }
      const auto* related_task = catalog_.task(related->task_id);
      bool direction_matches = true;
      if (task.id == "motion.velocity" &&
          related_task->id == "algorithm.velocity") {
        const int expected = measurement.id == "positive"   ? 1
                             : measurement.id == "negative" ? -1
                                                            : 0;
        direction_matches =
            expected != 0 &&
            ReadOriginalChecks(attemptDirectory(id), *related, *related_task)
                    .velocity_sign == expected;
        if (!direction_matches) missing("引用速度执行的实际方向与本测项不符");
      }
      bool valid = direction_matches &&
                   SameIdentityAndConditions(related->context, current) &&
                   related->terminal && related->execution.success &&
                   !related->execution.cancelled &&
                   !related->execution.output_unknown;
      if (related->controlled)
        valid = valid && related->execution.stop_confirmed &&
                Stopped(related->execution.boundary);
      bool has_result = false;
      QStringList artifacts = related->execution.artifacts;
      artifacts.append("result.json");
      for (const auto& artifact : artifacts) {
        const auto path = QDir::isAbsolutePath(artifact)
                              ? artifact
                              : attemptDirectory(id) + "/" + artifact;
        if (QFileInfo(path).fileName() == "result.json" &&
            QFileInfo(path).isFile() && QFileInfo(path).isReadable())
          has_result = true;
      }
      valid = valid && has_result &&
              QFile::exists(attemptDirectory(id) + "/evidence.json");
      for (const auto& m : related_task->measurements) {
        if (!related->measurement_id.isEmpty() &&
            related->measurement_id != m.id)
          continue;
        if (comparison) {
          auto captured = related->context;
          if (!related_task->action.isEmpty() &&
              !RuntimeContext(attemptDirectory(id), related->context, captured))
            valid = false;
          for (const auto& key : related_task->parameter_keys) {
            if (!captured.parameters.contains(key)) valid = false;
          }
          for (const auto& key : comparison_keys)
            if (!captured.parameters.contains(key)) valid = false;
          for (const auto& key :
               ParameterDiff(related->context, current).keys())
            if (!comparison_keys.contains(key)) valid = false;
          const auto related_approval_key = related_task->criteria[m.criterion]
                                                .toObject()["approval_key"]
                                                .toString();
          if (related->context.approvals[related_approval_key] !=
              current.approvals[related_approval_key])
            valid = false;
        }
        if (measurementEvidence(*related_task, m, related,
                                comparison ? &related->context : &current)
                .state != State::Pass)
          valid = false;
      }
      if (valid)
        related_tasks.insert(related->task_id);
      else
        missing("叶任务终态、原 result/sidecar、来源或适用证据不足 " + id);
    }
    if (comparison && related_ids.size() != 2)
      missing("缺两个可追溯且符合目录刺激范围的基线/候选引用");
    for (const auto& id : measurement.related_tasks)
      if (!related_tasks.contains(id))
        missing("缺合格叶任务与实际产物引用 " + id);
  }
  result.state =
      result.missing_evidence.isEmpty() ? State::Pass : State::PendingEvidence;
  return result;
}
Evaluation Session::evaluateTask(const Task& task,
                                 QSet<QString>& visiting) const {
  Evaluation result;
  if (visiting.contains(task.id)) {
    result.state = State::Blocked;
    result.blockers = {"依赖环"};
    return result;
  }
  visiting.insert(task.id);
  bool dependency_blocked = false;
  for (const auto& dependency : task.requires) {
    const auto* prerequisite = catalog_.task(dependency);
    if (!prerequisite ||
        evaluateTask(*prerequisite, visiting).state != State::Pass) {
      result.blockers.append("依赖未满足：" + dependency);
      result.next_steps.append(dependency);
      dependency_blocked = true;
    }
  }
  if (!task.requires_any.isEmpty()) {
    bool alternative_passed = false;
    for (const auto& dependency : task.requires_any) {
      const auto* prerequisite = catalog_.task(dependency);
      if (prerequisite &&
          evaluateTask(*prerequisite, visiting).state == State::Pass) {
        alternative_passed = true;
        break;
      }
    }
    if (!alternative_passed) {
      result.blockers.append("替代前置至少通过一项：" +
                             task.requires_any.join(" / "));
      result.next_steps.append(task.requires_any);
      dependency_blocked = true;
    }
  }
  visiting.remove(task.id);
  State evidence_state = State::Pass;
  auto rank = [](State state) {
    switch (state) {
      case State::Unknown:
        return 8;
      case State::Fail:
        return 7;
      case State::Running:
        return 6;
      case State::Cancelled:
        return 5;
      case State::Aborted:
        return 4;
      case State::PendingEvidence:
        return 3;
      default:
        return 0;
    }
  };
  for (const auto& measurement : task.measurements) {
    const auto evaluated = measurementEvidence(task, measurement);
    if (rank(evaluated.state) > rank(evidence_state))
      evidence_state = evaluated.state;
    result.missing_evidence.append(evaluated.missing_evidence);
    result.blockers.append(evaluated.blockers);
  }
  bool hard_blocked = dependency_blocked;
  if (directory_.isEmpty()) {
    result.blockers.append("须先创建或加载会话");
    result.record_permitted = false;
    hard_blocked = true;
  }
  if (unknown_) {
    result.blockers.append(
        "输出状态未知：独立断电，新连接只读核对后人工选择继续");
    hard_blocked = true;
  }
  for (const auto& a : attempts_)
    if (a.controlled && !a.terminal && !recovered(a.id)) {
      result.blockers.append("已有受控测项执行中");
      hard_blocked = true;
      break;
    }
  for (const auto& key : Strings(task.prepare["approval"])) {
    const auto approval = context_.approvals[key].toObject();
    if (!Approved(approval)) {
      result.blockers.append("缺维护者批准：" + key);
      hard_blocked = true;
    }
    if (key == "pcb.verification" &&
        (approval["pcb_revision"].toString() != context_.pcb_revision ||
         approval["pcb_uuid"] != catalog_.pcb()["pcb_uuid"])) {
      result.blockers.append("PCB 批准与当前修订/工程身份不符");
      hard_blocked = true;
    }
  }
  QStringList softwareKeys;
  for (auto it = task.criteria.begin(); it != task.criteria.end(); ++it) {
    const auto key = it.value().toObject()["software_approval_key"].toString();
    if (!key.isEmpty()) softwareKeys.append(key);
  }
  softwareKeys.removeDuplicates();
  for (const auto& key : softwareKeys) {
    const auto software = context_.approvals[key].toObject();
    if (!Approved(software) || !software["max_interval_s"].isDouble() ||
        software["max_interval_s"].toDouble() <= 0) {
      result.blockers.append("缺独立的软件采样批准与间隔：" + key);
      hard_blocked = true;
    }
  }
  if (!context_.simulation && task.kind == "controlled" &&
      !task.action.isEmpty()) {
    ExecutionRequest request;
    request.task = task.id;
    request.trial = task.action["trial"].toString();
    request.options = task.action["defaults"].toObject();
    const auto fixed = task.action["parameters"].toObject();
    for (auto it = fixed.begin(); it != fixed.end(); ++it)
      request.options[it.key()] = it.value();
    if (task.action.contains("kind"))
      request.options["kind"] = task.action["kind"];
    request.board_uid = context_.uid;
    request.firmware = context_.firmware;
    request.assembly = QString::fromUtf8(
        QJsonValue(context_.assembly).toJson(QJsonValue::JsonFormat::Compact));
    request.supply = context_.supply;
    request.mechanical = context_.mechanical;
    request.max_duration_s = task.action["max_duration_s"].toDouble(30);
    request.approval_conditions = executionApprovals(task, context_);
    const auto error = executionApprovalError(request, context_.parameters);
    if (!error.isEmpty()) {
      result.blockers.append("执行批准：" + error);
      hard_blocked = true;
    }
  }
  bool preparation_missing = false;
  for (const auto& key : Strings(task.prepare["manual"]))
    if (!manual_.value(task.id).contains(key)) {
      result.blockers.append("人工准备待确认：" + key);
      preparation_missing = true;
    }
  for (const auto& key : Strings(task.prepare["device"]))
    if (!device_.value(task.id).contains(key)) {
      result.blockers.append("设备准备待核对：" + key);
      preparation_missing = true;
    }
  if (task.kind == "controlled" && !readyReadback()) {
    result.blockers.append("缺当前身份、参数、健康/就绪及关桥读回");
    preparation_missing = true;
  }
  result.action_permitted = !task.action.isEmpty() && !hard_blocked &&
                            !preparation_missing &&
                            evidence_state != State::Running;
  // 历史 unknown 保留为证据事实；当前锁止由 unknown_ 和新鲜人工恢复边界决定。
  result.state = evidence_state;
  if (unknown_)
    result.state = State::Unknown;
  else if (evidence_state == State::Pass && dependency_blocked)
    result.state = State::Blocked;
  else if (evidence_state == State::PendingEvidence) {
    bool has_attempt = false;
    for (const auto& a : attempts_)
      if (a.task_id == task.id) {
        has_attempt = true;
        break;
      }
    if (!has_attempt)
      result.state = hard_blocked          ? State::Blocked
                     : preparation_missing ? State::NeedsPreparation
                                           : State::PendingEvidence;
  }
  if (!result.missing_evidence.isEmpty())
    result.next_steps.append("补充或单独重测本任务缺失测项；不能自动续跑");
  result.blockers.removeDuplicates();
  result.missing_evidence.removeDuplicates();
  result.next_steps.removeDuplicates();
  return result;
}
Evaluation Session::evaluate(const QString& task_id) const {
  const auto* task = catalog_.task(task_id);
  QSet<QString> visiting;
  if (task) return evaluateTask(*task, visiting);
  Evaluation result;
  result.state = State::Blocked;
  result.action_permitted = false;
  result.record_permitted = false;
  result.blockers = {"任务不存在"};
  return result;
}
Evaluation Session::evaluateMeasurement(const QString& task_id,
                                        const QString& measurement_id) const {
  const auto* task = catalog_.task(task_id);
  const auto* measurement =
      task ? FindMeasurement(*task, measurement_id) : nullptr;
  if (!measurement) {
    auto result = evaluate(QString());
    result.blockers = {"测项不存在"};
    return result;
  }
  auto result = measurementEvidence(*task, *measurement);
  const auto permission = evaluate(task_id);
  result.action_permitted = permission.action_permitted;
  result.record_permitted = permission.record_permitted;
  result.blockers.append(permission.blockers);
  result.next_steps = permission.next_steps;
  if (unknown_) result.state = State::Unknown;
  return result;
}
QStringList Session::nextTasks(const QString& scope) const {
  QStringList result;
  for (const auto& task : catalog_.tasks()) {
    if (!scope.isEmpty() && task.scope != scope) continue;
    const auto evaluated = evaluate(task.id);
    if (evaluated.state != State::Pass &&
        (evaluated.action_permitted ||
         (task.action.isEmpty() && evaluated.state != State::Blocked &&
          evaluated.state != State::Unknown)))
      result.append(task.id);
  }
  return result;
}
bool Session::measuredTaskPassed(const Task& task, bool fullAcceptance) const {
  // 目录已校验引用和依赖环；按各节点的最新记录核对，不绕过前置失败。
  if (fullAcceptance) {
    for (const auto& id : task.requires)
      if (!measuredTaskPassed(*catalog_.task(id), true)) return false;
    if (!task.requires_any.isEmpty()) {
      bool passed = false;
      for (const auto& id : task.requires_any)
        passed = passed || measuredTaskPassed(*catalog_.task(id), true);
      if (!passed) return false;
    }
  }
  for (const auto& measurement : task.measurements) {
    const Attempt* latest = nullptr;
    for (auto it = attempts_.crbegin(); it != attempts_.crend(); ++it)
      if (it->task_id == task.id && (it->measurement_id.isEmpty() ||
                                     it->measurement_id == measurement.id)) {
        latest = &*it;
        break;
      }
    if (!latest) return false;
    auto measured_context = context_;
    if (fullAcceptance) {
      const auto bench = task.bench["id"].toString();
      if (bench.isEmpty() ||
          latest->context.mechanical.value("bench_id") != bench)
        return false;
      measured_context.supply = latest->context.supply;
    }
    if (!fullAcceptance || task.conclusions.contains("board-acceptance"))
      measured_context.assembly.insert("motor",
                                       latest->context.assembly.value("motor"));
    measured_context.mechanical = latest->context.mechanical;
    for (const auto& key : Strings(task.prepare["approval"])) {
      const auto approval = context_.approvals.value(key).toObject();
      if (!Approved(approval) ||
          context_.approvals.value(key) != latest->context.approvals.value(key))
        return false;
    }
    if (measurementEvidence(task, measurement, latest, &measured_context)
            .state != State::Pass)
      return false;
  }
  return true;
}
Conclusion Session::conclusion(const QString& mode) const {
  Conclusion result;
  result.mode = mode;
  bool any = false;
  for (const auto& task : catalog_.tasks())
    if (task.conclusions.contains(mode)) {
      any = true;
      const bool passed = mode == "acceptance" ? measuredTaskPassed(task, true)
                          : mode == "board-acceptance"
                              ? measuredTaskPassed(task, false)
                              : evaluate(task.id).state == State::Pass;
      if (!passed) result.outstanding_tasks.append(task.id);
    }
  result.complete = any && result.outstanding_tasks.isEmpty() && !unknown_;
  result.hardware_pass = result.complete && !context_.simulation;
  return result;
}
}  // namespace guide
