/** @file guide_model_test.cpp
 *  @brief 通过公开目录与会话接口验证安全准入、追加历史及工程候选限制。
 */
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <cstdio>
#include <cstdlib>

#include "hardware_guide/guide_catalog.hpp"
#include "hardware_guide/guide_session.hpp"

namespace {
void Require(bool value, const char* message) {
  if (!value) {
    std::fprintf(stderr, "%s\n", message);
    std::exit(1);
  }
}
QJsonObject Resource(const QString& name) {
  QFile file(":/guide-data/" + name);
  Require(file.open(QIODevice::ReadOnly), "resource exists");
  return QJsonDocument::fromJson(file.readAll()).object();
}
void CatalogRejectsUnknownBinding() {
  auto tasks = Resource("tasks.json");
  auto list = tasks["tasks"].toArray();
  auto task = list[0].toObject();
  task["binding_keys"] = QJsonArray{"unknown-auto-assembly"};
  list[0] = task;
  tasks["tasks"] = list;
  guide::Catalog catalog;
  Require(
      !catalog.load(Resource("guide.json"), Resource("components.json"), tasks),
      "unknown context binding must not silently make evidence permanent");
  Require(catalog.tasks().isEmpty() && !catalog.errors().isEmpty(),
          "bad catalog has structured errors, no partial data");
}
void CatalogBuiltIn() {
  guide::Catalog catalog;
  const bool loaded = catalog.loadBuiltIn();
  for (const auto& error : catalog.errors()) {
    std::fprintf(stderr, "%s %s: %s\n", qPrintable(error.code),
                 qPrintable(error.path), qPrintable(error.message));
  }
  Require(loaded, "built-in catalog must load from static QtCore library");
  Require(catalog.scenes().size() == 7,
          "four unchanged scenes and three candidates");
  const auto* scene = catalog.scene("power-dcbus");
  Require(scene && !scene->precise && !scene->red.contact &&
              !scene->black.contact && !scene->limitation.isEmpty(),
          "candidate must never fabricate a precise contact");
  Require(catalog.scene("logic-power")->precise &&
              !catalog.scene("logic-power")->hardware_verified,
          "legacy contacts remain engineering-only");
  Require(
      catalog.task("power.first-dcbus")->measurements.size() == 13,
      "power completion includes five rails, current, six Vgs and safe end");
  Require(
      !catalog.task("config.save")->requires.contains("position.small-move"),
      "current-only save must not require position");
  Require(catalog.task("cal.rl-reference")->action.isEmpty() &&
              catalog.task("cal.rl-reference")->measurements[0].related_tasks ==
                  QStringList{"cal.r"} &&
              catalog.task("cal.rl-reference")->measurements[1].related_tasks ==
                  QStringList{"cal.l"},
          "external R/L card must navigate two separate leaves, never execute "
          "one action for both");
  Require(catalog.task("fault.shutdown-delay")->measurements.size() == 4 &&
              catalog.task("fault.shutdown-delay")->action.isEmpty(),
          "four external fault traces independently reference leaves");
  Require(catalog.task("motion.velocity")->measurements.size() == 3 &&
              catalog.task("motion.velocity")->action.isEmpty(),
          "positive/negative velocity and mode-switch are independent external "
          "measurements");
  Require(catalog.task("algorithm.current-bandwidth")
              ->parameter_keys.contains("current_bandwidth_hz"),
          "algorithm binds real firmware parameter keys");
  for (const auto& id :
       {"board.unpowered", "power.first-dcbus", "link.identify",
        "power.sequence", "clock.hse", "driver.inputs-idle", "sense.adc-window",
        "encoder.spi-timing", "sense.gain", "pwm.complementary",
        "pwm.sample-timing", "fault.shutdown-delay", "protect.comparator",
        "protect.hardfault", "flash.power-fail"})
    Require(catalog.task(id)->conclusions.contains("board-acceptance"),
            "board admission retains electrical and protection acceptance");
  for (const auto& id :
       {"cal.rl-reference", "cal.encoder", "current.step-probe", "torque.kt",
        "motion.limits", "comp.cogging"})
    Require(!catalog.task(id)->conclusions.contains("board-acceptance"),
            "motor performance evidence does not gate board admission");
}
void CatalogRejectsMissingLeaf() {
  auto tasks = Resource("tasks.json");
  auto list = tasks["tasks"].toArray();
  auto task = list[0].toObject();
  auto measurements = task["measurements"].toArray();
  auto m = measurements[0].toObject();
  m["related_tasks"] = QJsonArray{"nonexistent.leaf"};
  measurements[0] = m;
  task["measurements"] = measurements;
  list[0] = task;
  tasks["tasks"] = list;
  guide::Catalog catalog;
  Require(
      !catalog.load(Resource("guide.json"), Resource("components.json"), tasks),
      "external measurement must reference an existing leaf task");
}
guide::Catalog ModelCatalog(bool external = false, bool comparison = false,
                            bool multiple = false, bool fileAnalysis = false,
                            bool alternatives = false) {
  auto document = Resource("tasks.json");
  auto source = document["tasks"].toArray();
  QJsonObject passive = source[0].toObject();
  passive["conclusions"] = QJsonArray{"current"};
  passive["binding_keys"] = QJsonArray{"board_id", "uid", "pcb_revision"};
  passive["measurements"] =
      QJsonArray{QJsonObject{{"id", "a"},
                             {"scene", ""},
                             {"unit", "A"},
                             {"criterion", "sample"},
                             {"description", "模拟外部采样 A"}},
                 QJsonObject{{"id", "b"},
                             {"scene", ""},
                             {"unit", "A"},
                             {"criterion", "sample"},
                             {"description", "模拟外部采样 B"}}};
  passive["criteria"] =
      QJsonObject{{"sample", QJsonObject{{"kind", "manual"},
                                         {"approval_key", "sample"},
                                         {"requires_range", true},
                                         {"required_interval", true},
                                         {"required_events", true},
                                         {"required_attachments", true},
                                         {"requires_stop", true}}}};
  passive["prepare"] = QJsonObject{{"manual", QJsonArray{"fixture"}},
                                   {"device", QJsonArray{}},
                                   {"approval", QJsonArray{}}};
  QJsonObject controlled;
  for (const auto& value : source)
    if (value.toObject()["id"].toString() == "pwm.single-duty")
      controlled = value.toObject();
  controlled["requires"] = QJsonArray{"board.unpowered"};
  controlled["conclusions"] = QJsonArray{"current"};
  controlled["binding_keys"] =
      QJsonArray{"board_id", "uid",    "pcb_revision", "firmware",
                 "assembly", "supply", "mechanical"};
  controlled["parameter_keys"] = QJsonArray{"current_limit_a"};
  controlled["measurements"] = passive["measurements"];
  controlled["criteria"] = passive["criteria"];
  controlled["prepare"] = QJsonObject{{"manual", QJsonArray{"fixture"}},
                                      {"device", QJsonArray{"ready"}},
                                      {"approval", QJsonArray{"power.entry"}}};
  if (alternatives) {
    controlled["requires_any"] =
        QJsonArray{"commutation.result", "encoder.result"};
  }
  QJsonArray modelTasks{passive, controlled};
  if (alternatives) {
    for (const auto& id : {"commutation.result", "encoder.result"}) {
      auto option = passive;
      option["id"] = id;
      option["conclusions"] = QJsonArray{};
      modelTasks.append(option);
    }
  }
  if (external) {
    QJsonObject reference = passive;
    reference["id"] = "external.reference";
    reference["title"] = "模拟外测与对照";
    reference["measurements"] = QJsonArray{
        QJsonObject{{"id", "result"},
                    {"scene", ""},
                    {"unit", "A"},
                    {"criterion", "sample"},
                    {"description", "独立引用实际叶任务 attempt"},
                    {"related_tasks", QJsonArray{"board.unpowered"}}}};
    if (multiple) {
      auto measurements = reference["measurements"].toArray();
      auto m = measurements[0].toObject();
      m["id"] = "other-round";
      measurements.append(m);
      reference["measurements"] = measurements;
    }
    reference["binding_keys"] = controlled["binding_keys"];
    reference["conclusions"] = QJsonArray{};
    if (comparison)
      reference["evidence"] = QJsonObject{
          {"comparison_pair", true},
          {"comparison_parameter_keys", QJsonArray{"current_limit_a"}}};
    modelTasks.append(reference);
  }
  if (fileAnalysis) {
    for (qsizetype i = 0; i < modelTasks.size(); ++i) {
      auto t = modelTasks[i].toObject();
      auto criteria = t["criteria"].toObject();
      auto criterion = criteria["sample"].toObject();
      criterion["kind"] = "file";
      criterion["external_measurement"] = false;
      criteria["sample"] = criterion;
      t["criteria"] = criteria;
      modelTasks[i] = t;
    }
  }
  document["tasks"] = modelTasks;
  guide::Catalog catalog;
  Require(catalog.load(Resource("guide.json"), Resource("components.json"),
                       document),
          "public small catalog fixture");
  return catalog;
}
guide::Context ModelContext(bool simulation = true) {
  guide::Context c;
  c.simulation = simulation;
  c.board_id = "fixture-board";
  c.uid = "fixture-uid";
  c.pcb_revision = "fixture-pcb";
  c.firmware = "fixture-build";
  c.assembly = {{"motor", "fixture-motor"}, {"encoder", "fixture-encoder"}};
  c.parameters = {{"current_limit_a", 1.0}, {"unrelated", 5.0}};
  c.supply = {{"fixture", "limited-supply"}};
  c.mechanical = {{"fixture", "locked"}};
  // 以下数值仅为模拟单元测试夹具，绝非硬件阈值。
  QJsonObject approval{{"approved", true},
                       {"source", "simulation-fixture"},
                       {"version", "test-v1"},
                       {"evidence", QJsonArray{"fixture-approval"}},
                       {"minimum", 0.0},
                       {"maximum", 2.0},
                       {"max_interval_s", 0.001},
                       {"max_dropped_samples", 0},
                       {"events", QJsonArray{"edge"}}};
  c.approvals = {{"sample", approval}, {"power.entry", approval}};
  return c;
}
guide::EvidenceRecord Record(const guide::Context& context,
                             const QString& attempt, const QString& task,
                             const QString& measurement) {
  guide::EvidenceRecord r;
  r.task_id = task;
  r.measurement_id = measurement;
  r.attempt_id = attempt;
  r.utc = QDateTime::currentDateTimeUtc();
  r.context = context;
  r.source = context.simulation ? "simulation" : "manual-hardware";
  r.instrument = "fixture-instrument";
  r.probe = "fixture-probe";
  r.point = "fixture-point";
  r.reference = "GND";
  r.reading = 1.0;
  r.unit = "A";
  r.approval_key = "sample";
  r.approval_source = "simulation-fixture";
  r.approval_version = "test-v1";
  r.attachments = {"fixture-data.csv"};
  r.actual_interval_s = 0.0005;
  r.dropped_samples = 0;
  r.events = {"edge"};
  r.stop_confirmed = true;
  r.verdict = "pass";
  return r;
}
void SessionEvidenceAndRetest() {
  auto catalog = ModelCatalog();
  QTemporaryDir directory;
  auto context = ModelContext();
  guide::Session session(catalog);
  QString error;
  Require(session.create(directory.path(), context, &error),
          "create evidence fixture");
  auto attempt = session.startAttempt("board.unpowered", {}, &error);
  QFile data(session.attemptDirectory(attempt) + "/fixture-data.csv");
  Require(data.open(QIODevice::WriteOnly), "external fixture attachment");
  data.write("fixture");
  data.close();
  auto a = Record(context, attempt, "board.unpowered", "a");
  Require(session.appendEvidence(a, &error), "append first measurement");
  Require(session.evaluateMeasurement("board.unpowered", "a").state ==
              guide::State::Pass,
          "sufficient evidence passes one measurement");
  Require(session.evaluate("board.unpowered").state ==
              guide::State::PendingEvidence,
          "one measurement does not pass task");
  auto b = Record(context, attempt, "board.unpowered", "b");
  Require(session.appendEvidence(b, &error), "append other measurement");
  Require(session.evaluate("board.unpowered").state == guide::State::Pass,
          "all measurements pass");
  auto retry = session.startAttempt("board.unpowered", "a", &error);
  QFile retryData(session.attemptDirectory(retry) + "/fixture-data.csv");
  Require(retryData.open(QIODevice::WriteOnly), "retry attachment");
  retryData.write("fixture");
  retryData.close();
  a = Record(context, retry, "board.unpowered", "a");
  a.reading = 3.0;
  Require(session.appendEvidence(a, &error),
          "append latest failed measurement");
  Require(session.evaluate("board.unpowered").state == guide::State::Fail,
          "latest failure cannot be hidden by older pass");
  Require(session.evaluateMeasurement("board.unpowered", "b").state ==
              guide::State::Pass,
          "single measurement retry preserves other evidence");
  Require(session.attempts().size() == 2, "retest is append-only");
}
void Attachment(const guide::Session& session, const QString& attempt) {
  QFile file(session.attemptDirectory(attempt) + "/fixture-data.csv");
  Require(file.open(QIODevice::WriteOnly), "fixture raw attachment");
  file.write("fixture");
}
void CompletePassive(guide::Session& session) {
  QString error;
  auto attempt = session.startAttempt("board.unpowered", {}, &error);
  Require(!attempt.isEmpty(), "start passive prerequisite");
  Attachment(session, attempt);
  for (const auto& id : {"a", "b"})
    Require(
        session.appendEvidence(
            Record(session.context(), attempt, "board.unpowered", id), &error),
        "record prerequisite");
}
QJsonObject Ready(const guide::Context& context) {
  return {{"uid", context.uid},
          {"source", context.simulation ? "simulation" : "device"},
          {"firmware", context.firmware},
          {"parameters", context.parameters},
          {"state", "idle"},
          {"pwm", 0},
          {"armed", 0},
          {"zero_active", 0},
          {"healthy", true},
          {"ready", true}};
}
void SessionRealRecoverySource() {
  auto catalog = ModelCatalog();
  auto context = ModelContext(false);
  QTemporaryDir directory;
  guide::Session session(catalog);
  QString error;
  Require(session.create(directory.path(), context, &error),
          "real-source incident fixture");
  const auto attempt = session.startAttempt("board.unpowered", "a", &error);
  guide::ExecutionRecord incident;
  incident.output_unknown = true;
  Require(session.finishAttempt(attempt, incident, &error),
          "record real-source unknown incident");
  QFile legacyFile(directory.path() + "/session.json");
  Require(legacyFile.open(QIODevice::ReadOnly),
          "read unresolved incident fixture");
  const auto incidentJson =
      QJsonDocument::fromJson(legacyFile.readAll()).object();
  legacyFile.close();
  auto replaced = incidentJson;
  auto replacedContext = replaced["context"].toObject();
  replacedContext["simulation"] = true;
  replaced["context"] = replacedContext;
  Require(legacyFile.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "write legacy source mismatch");
  legacyFile.write(QJsonDocument(replaced).toJson());
  legacyFile.close();
  guide::Session legacy(catalog);
  Require(!legacy.load(directory.path(), &error),
          "unresolved persisted incident must retain its original source");
  Require(legacyFile.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "restore unresolved fixture");
  legacyFile.write(QJsonDocument(incidentJson).toJson());
  legacyFile.close();
  auto simulated = context;
  simulated.simulation = true;
  Require(!session.updateContext(simulated, &error) &&
              !session.context().simulation,
          "an active real incident cannot be converted to a simulated context");
  auto changedDevice = context;
  changedDevice.uid = "other-device";
  Require(!session.updateContext(changedDevice, &error),
          "active incident identity is immutable");
  auto observed = Ready(context);
  observed["source"] = "simulation";
  session.setReadback(observed);
  Require(!session.acknowledgeRecovery(&error) && session.outputUnknown(),
          "simulated stopped readback cannot clear a real incident");
  observed["source"] = "device";
  session.setReadback(observed);
  Require(session.acknowledgeRecovery(&error) && !session.outputUnknown(),
          "matching real-source observation permits explicit recovery");
  QFile file(directory.path() + "/session.json");
  Require(file.open(QIODevice::ReadOnly), "read persisted real recovery");
  auto saved = QJsonDocument::fromJson(file.readAll()).object();
  file.close();
  auto recoveries = saved["recoveries"].toArray();
  auto recovery = recoveries.last().toObject();
  auto identity = recovery["context"].toObject();
  identity["simulation"] = true;
  recovery["context"] = identity;
  auto readback = recovery["readback"].toObject();
  readback["source"] = "simulation";
  recovery["readback"] = readback;
  recoveries[recoveries.size() - 1] = recovery;
  saved["recoveries"] = recoveries;
  Require(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
          "write mismatched recovery fixture");
  file.write(QJsonDocument(saved).toJson());
  file.close();
  guide::Session restored(catalog);
  Require(!restored.load(directory.path(), &error),
          "persisted recovery source must match the incident rather than its "
          "replacement context");
}
void SessionUnknownRecoveryIsDurable() {
  auto catalog = ModelCatalog();
  QTemporaryDir directory;
  auto context = ModelContext();
  guide::Session session(catalog);
  QString error;
  Require(session.create(directory.path(), context, &error),
          "create recovery fixture");
  CompletePassive(session);
  session.confirmPreparation("pwm.single-duty", {"fixture"}, {"ready"});
  session.setReadback(Ready(context));
  Require(session.evaluate("pwm.single-duty").action_permitted,
          "controlled action requires current prerequisites");
  auto attempt = session.startAttempt("pwm.single-duty", "a", &error);
  Require(!attempt.isEmpty(), "authorized single controlled attempt");
  guide::ExecutionRecord unknown;
  unknown.output_unknown = true;
  Require(session.finishAttempt(attempt, unknown, &error),
          "persist communication loss");
  Require(
      session.outputUnknown() &&
          !session.evaluate("pwm.single-duty").action_permitted &&
          session.evaluate("pwm.single-duty").state == guide::State::Unknown,
      "unknown latches, never auto continues");
  Require(!session.acknowledgeRecovery(&error) && session.outputUnknown(),
          "stale/missing readback cannot recover");
  session.setReadback(Ready(context));
  Require(session.acknowledgeRecovery(&error),
          "fresh read-only check plus human recovery");
  guide::Session restored(catalog);
  Require(restored.load(directory.path(), &error), "reload recovered session");
  Require(!restored.outputUnknown() &&
              restored.evaluate("board.unpowered").state == guide::State::Pass,
          "acknowledged historic unknown must not permanently lock every "
          "future session");
  Require(restored.evaluate("pwm.single-duty").state == guide::State::Unknown,
          "old unknown attempt never becomes a pass");
  restored.confirmPreparation("pwm.single-duty", {"fixture"}, {"ready"});
  restored.setReadback(Ready(context));
  Require(restored.evaluate("pwm.single-duty").action_permitted,
          "explicit recovered boundary permits a NEW attempt, not automatic "
          "replay");
  Require(!restored.startAttempt("pwm.single-duty", "a", &error).isEmpty(),
          "same task can be deliberately retested after independent recovery");
}
void SessionRejectsSimulationApproval() {
  auto catalog = ModelCatalog();
  QTemporaryDir directory;
  auto context = ModelContext(false);
  auto approval = context.approvals["power.entry"].toObject();
  approval["source"] = "simulation";
  context.approvals["power.entry"] = approval;
  guide::Session rejected(catalog);
  QString error;
  Require(!rejected.create(directory.path(), context, &error),
          "public Session rejects simulation approval in real context");
  context.simulation = true;
  guide::Session simulation(catalog);
  Require(simulation.create(directory.path(), context, &error),
          "simulation source valid for simulation");
  context.simulation = false;
  Require(!simulation.updateContext(context, &error),
          "cannot convert simulation approval to real context");
}
void SessionInterruptedRecoveryWithDifferences() {
  auto catalog = ModelCatalog();
  QTemporaryDir directory;
  auto context = ModelContext();
  guide::Session session(catalog);
  QString error;
  Require(session.create(directory.path(), context, &error),
          "interrupted create");
  CompletePassive(session);
  session.confirmPreparation("pwm.single-duty", {"fixture"}, {"ready"});
  session.setReadback(Ready(context));
  const auto id = session.startAttempt("pwm.single-duty", "a", &error);
  Require(!id.isEmpty(), "interrupted start");
  guide::Session loaded(catalog);
  Require(loaded.load(directory.path(), &error), "interrupted reload");
  auto actual = context;
  actual.parameters["current_limit_a"] = 1.5;
  actual.firmware = "actual-new-build";
  Require(
      !loaded.updateContext(actual, &error),
      "unknown differences require explicit fresh recovery, not context text");
  loaded.setReadback(Ready(actual));
  Require(
      loaded.acknowledgeRecovery(&error),
      "unknown fresh recovery can observe firmware and parameter differences");
  Require(loaded.context().firmware == actual.firmware &&
              loaded.context().parameters == actual.parameters &&
              !loaded.attempts().last().terminal &&
              loaded.attempts().last().context.firmware == context.firmware,
          "recovery preserves interrupted attempt and adopts actual context");
  guide::Session reopened(catalog);
  Require(reopened.load(directory.path(), &error),
          "recovery differences reload");
  Require(reopened.evaluate("board.unpowered").state == guide::State::Pass &&
              reopened.evaluate("pwm.single-duty").state != guide::State::Pass,
          "only affected evidence invalidated");
  reopened.confirmPreparation("pwm.single-duty", {"fixture"}, {"ready"});
  reopened.setReadback(Ready(actual));
  Require(!reopened.startAttempt("pwm.single-duty", "a", &error).isEmpty(),
          "new explicit attempt after recovery, never replay old");
}
void SessionExternalReference() {
  auto catalog = ModelCatalog(true);
  QTemporaryDir directory;
  auto context = ModelContext();
  guide::Session session(catalog);
  QString error;
  Require(session.create(directory.path(), context, &error),
          "create reference fixture");
  CompletePassive(session);
  auto related = session.attempts().last().id;
  guide::ExecutionRecord finished;
  finished.success = true;
  finished.stop_confirmed = true;
  finished.boundary = Ready(context);
  finished.artifacts = {"run/result.json"};
  Require(QDir().mkpath(session.attemptDirectory(related) + "/run"),
          "executor run subdirectory");
  QFile raw(session.attemptDirectory(related) + "/run/result.json");
  Require(raw.open(QIODevice::WriteOnly), "legacy raw result");
  raw.write("{\"legacy\":true}");
  raw.close();
  Require(session.finishAttempt(related, finished, &error),
          "finish referenced leaf");
  auto attempt = session.startAttempt("external.reference", "result", &error);
  Attachment(session, attempt);
  auto record = Record(context, attempt, "external.reference", "result");
  Require(session.appendEvidence(record, &error),
          "offline incomplete reference allowed");
  Require(session.evaluate("external.reference").state ==
              guide::State::PendingEvidence,
          "missing actual leaf reference cannot pass external measurement");
  record.related_attempts = {related};
  Require(session.appendEvidence(record, &error),
          "append explicit leaf reference");
  Require(session.evaluate("external.reference").state == guide::State::Pass,
          "same-context valid leaf and external evidence pass");
  guide::Session restored(catalog);
  Require(restored.load(directory.path(), &error), "reload reference sidecar");
  Require(
      restored.attempts().last().evidence.last().related_attempts ==
              record.related_attempts &&
          restored.evaluate("external.reference").state == guide::State::Pass,
      "references survive reload");
  Require(raw.open(QIODevice::ReadOnly) && raw.readAll() == "{\"legacy\":true}",
          "session must not rewrite executor raw result");
}
void SessionExternalRoundsCannotReuseAttempt() {
  auto catalog = ModelCatalog(true, false, true);
  QTemporaryDir directory;
  auto context = ModelContext();
  guide::Session session(catalog);
  QString error;
  Require(session.create(directory.path(), context, &error),
          "multiple external rounds");
  CompletePassive(session);
  auto leaf = session.attempts().last().id;
  guide::ExecutionRecord end;
  end.success = true;
  end.stop_confirmed = true;
  end.boundary = Ready(context);
  end.artifacts = {"run/result.json"};
  QDir().mkpath(session.attemptDirectory(leaf) + "/run");
  QFile file(session.attemptDirectory(leaf) + "/run/result.json");
  Require(file.open(QIODevice::WriteOnly), "round result");
  file.write("{}");
  file.close();
  Require(session.finishAttempt(leaf, end, &error), "round terminal");
  auto attempt = session.startAttempt("external.reference", {}, &error);
  Attachment(session, attempt);
  for (const auto& measurement : {"result", "other-round"}) {
    auto record = Record(context, attempt, "external.reference", measurement);
    record.related_attempts = {leaf};
    Require(session.appendEvidence(record, &error),
            "record distinct external round");
  }
  Require(session.evaluate("external.reference").state != guide::State::Pass,
          "two independent rounds cannot reuse one leaf attempt");
}
void FinishPassive(guide::Session& session, const QString& id) {
  QString error;
  Require(QDir().mkpath(session.attemptDirectory(id) + "/run"),
          "leaf run directory");
  QFile raw(session.attemptDirectory(id) + "/run/result.json");
  Require(raw.open(QIODevice::WriteOnly), "leaf result artifact");
  raw.write("{}");
  raw.close();
  guide::ExecutionRecord record;
  record.success = true;
  record.stop_confirmed = true;
  record.boundary = Ready(session.context());
  record.artifacts = {"run/result.json"};
  Require(session.finishAttempt(id, record, &error), "leaf terminal result");
}
void SessionComparisonEvidence() {
  auto catalog = ModelCatalog(true, true);
  QTemporaryDir directory;
  auto context = ModelContext();
  auto approval = context.approvals["sample"].toObject();
  approval["comparison_parameter_keys"] = QJsonArray{"current_limit_a"};
  context.approvals["sample"] = approval;
  guide::Session session(catalog);
  QString error;
  Require(session.create(directory.path(), context, &error),
          "create comparison fixture");
  CompletePassive(session);
  auto baseline = session.attempts().last().id;
  FinishPassive(session, baseline);
  context.parameters["current_limit_a"] = 1.5;
  Require(session.updateContext(context, &error),
          "apply external simulated candidate context");
  CompletePassive(session);
  auto candidate = session.attempts().last().id;
  FinishPassive(session, candidate);
  auto attempt = session.startAttempt("external.reference", "result", &error);
  Attachment(session, attempt);
  auto record = Record(context, attempt, "external.reference", "result");
  record.related_attempts = {baseline, candidate};
  Require(session.appendEvidence(record, &error), "append comparison evidence");
  Require(session.evaluate("external.reference").state == guide::State::Pass,
          "approved same-firmware one-variable comparison can qualify without "
          "invalidating baseline");
  auto diff = session.attempts().last().evidence.last().parameter_diff;
  Require(diff["current_limit_a"].toObject()["baseline"].toDouble() == 1.0 &&
              diff["current_limit_a"].toObject()["candidate"].toDouble() == 1.5,
          "record computed actual collected parameter delta");
  guide::Session restored(catalog);
  Require(restored.load(directory.path(), &error), "reload comparison");
  Require(restored.attempts().last().evidence.last().parameter_diff == diff,
          "computed delta persists");
  context.parameters["unrelated"] = 6.0;
  Require(session.updateContext(context, &error),
          "record confounded condition");
  Require(
      session.evaluate("external.reference").state != guide::State::Pass,
      "unapproved parameter differences cannot qualify as clean comparison");
  context.parameters["unrelated"] = 5.0;
  context.firmware = "different-fixture-build";
  Require(session.updateContext(context, &error),
          "record a different firmware for offline delta display");
  CompletePassive(session);
  auto otherFirmware = session.attempts().last().id;
  FinishPassive(session, otherFirmware);
  attempt = session.startAttempt("external.reference", "result", &error);
  Attachment(session, attempt);
  record = Record(context, attempt, "external.reference", "result");
  record.related_attempts = {baseline, otherFirmware};
  Require(session.appendEvidence(record, &error),
          "cross-firmware comparison can be recorded offline");
  Require(
      !session.attempts().last().evidence.last().parameter_diff.isEmpty() &&
          session.evaluate("external.reference").state != guide::State::Pass,
      "cross-firmware delta is readable but not automatically qualified "
      "without separate version evidence");
}
void SessionEvidenceSafetyCases() {
  auto catalog = ModelCatalog();
  QTemporaryDir directory;
  auto context = ModelContext();
  guide::Session session(catalog);
  QString error;
  Require(session.create(directory.path(), context, &error),
          "safety evidence fixture");
  CompletePassive(session);
  auto attempt = session.attempts().last().id;
  auto record = Record(context, attempt, "board.unpowered", "a");
  record.actual_interval_s = 0.1;
  Require(session.appendEvidence(record, &error),
          "append insufficient actual resolution");
  Require(session.evaluateMeasurement("board.unpowered", "a").state ==
              guide::State::PendingEvidence,
          "insufficient actual sampling resolution cannot pass");
  record.reading = 3.0;
  Require(session.appendEvidence(record, &error),
          "append measured out-of-limit despite insufficient resolution");
  Require(session.evaluateMeasurement("board.unpowered", "a").state ==
              guide::State::Fail,
          "observed limit violation fails even with resolution shortage");
  auto corrected = Record(context, attempt, "board.unpowered", "a");
  Require(session.appendEvidence(corrected, &error) &&
              session.evaluateMeasurement("board.unpowered", "a").state ==
                  guide::State::Fail,
          "later in-range reading must not hide an observed limit violation "
          "in the same attempt");
  guide::Session reloaded(catalog);
  Require(reloaded.load(directory.path(), &error) &&
              reloaded.evaluateMeasurement("board.unpowered", "a").state ==
                  guide::State::Fail,
          "reload preserves a numeric failure without an explicit fail flag");
  attempt = session.startAttempt("board.unpowered", "a", &error);
  Require(!attempt.isEmpty(), "retest creates a new attempt");
  Attachment(session, attempt);
  corrected = Record(context, attempt, "board.unpowered", "a");
  Require(session.appendEvidence(corrected, &error) &&
              session.evaluateMeasurement("board.unpowered", "a").state ==
                  guide::State::Pass,
          "a fresh in-range retest can pass without rewriting failed evidence");
  FinishPassive(session, attempt);
  record = Record(context, attempt, "board.unpowered", "a");
  record.dropped_samples = 1;
  Require(session.appendEvidence(record, &error), "append dropped samples");
  Require(session.evaluateMeasurement("board.unpowered", "a").state ==
              guide::State::PendingEvidence,
          "dropped samples need evidence");
  record.dropped_samples = 0;
  record.events = {};
  Require(session.appendEvidence(record, &error),
          "append incomplete event coverage");
  Require(session.evaluateMeasurement("board.unpowered", "a").state ==
              guide::State::PendingEvidence,
          "uncovered event cannot pass");
  record = Record(context, attempt, "board.unpowered", "a");
  Require(QDir().mkpath(session.attemptDirectory(attempt) + "/not-a-data-file"),
          "directory attachment fixture");
  record.attachments = {"not-a-data-file"};
  Require(session.appendEvidence(record, &error),
          "record incomplete attachment path");
  Require(session.evaluateMeasurement("board.unpowered", "a").state ==
              guide::State::PendingEvidence,
          "a directory is not an evidence file");
  record = Record(context, attempt, "board.unpowered", "a");
  record.source = "imported";
  record.original_source = "simulation";
  record.provenance = "fixture-import";
  Require(session.appendEvidence(record, &error),
          "import retains original simulation source");
  Require(session.evaluateMeasurement("board.unpowered", "a").state ==
              guide::State::Pass,
          "same simulation provenance may pass simulation evidence");
  record.source = "imported";
  record.original_source = "manual-hardware";
  Require(session.appendEvidence(record, &error),
          "record foreign original source without lying about it");
  Require(session.evaluateMeasurement("board.unpowered", "a").state ==
              guide::State::PendingEvidence,
          "import cannot launder physical evidence into simulation dependency");
  record = Record(context, attempt, "board.unpowered", "a");
  Require(session.appendEvidence(record, &error),
          "restore source-valid evidence");
  context.simulation = false;
  Require(session.updateContext(context, &error),
          "change session to physical mode");
  Require(session.evaluate("board.unpowered").state != guide::State::Pass &&
              !session.conclusion("current").hardware_pass,
          "simulation cannot satisfy physical conclusion");
}
void SessionSelectiveInvalidationAndMissingApproval() {
  auto catalog = ModelCatalog();
  QTemporaryDir directory;
  auto context = ModelContext();
  guide::Session session(catalog);
  QString error;
  Require(session.create(directory.path(), context, &error),
          "selective context fixture");
  CompletePassive(session);
  session.confirmPreparation("pwm.single-duty", {"fixture"}, {"ready"});
  session.setReadback(Ready(context));
  auto attempt = session.startAttempt("pwm.single-duty", {}, &error);
  Require(!attempt.isEmpty(), "start controlled evidence");
  Attachment(session, attempt);
  for (const auto& id : {"a", "b"})
    Require(session.appendEvidence(
                Record(context, attempt, "pwm.single-duty", id), &error),
            "controlled evidence");
  guide::ExecutionRecord end;
  end.success = true;
  end.stop_confirmed = true;
  end.boundary = Ready(context);
  Require(session.finishAttempt(attempt, end, &error),
          "known stopped terminal");
  Require(session.conclusion("current").complete &&
              !session.conclusion("current").hardware_pass,
          "simulation completion never claims hardware pass");
  context.parameters["unrelated"] = 6.0;
  Require(session.updateContext(context, &error), "unrelated parameter change");
  Require(session.evaluate("pwm.single-duty").state == guide::State::Pass,
          "unrelated parameter does not erase evidence");
  context.parameters["current_limit_a"] = 1.5;
  Require(session.updateContext(context, &error), "related parameter change");
  Require(session.evaluate("pwm.single-duty").state ==
                  guide::State::PendingEvidence &&
              session.evaluate("board.unpowered").state == guide::State::Pass,
          "selective parameter invalidation preserves passive board evidence");
  context.assembly["motor"] = "different-motor";
  Require(session.updateContext(context, &error), "explicit assembly change");
  Require(session.evaluate("board.unpowered").state == guide::State::Pass,
          "assembly-independent board check retained");
  context.approvals.remove("power.entry");
  Require(session.updateContext(context, &error), "remove power approval");
  session.confirmPreparation("pwm.single-duty", {"fixture"}, {"ready"});
  session.setReadback(Ready(context));
  Require(!session.evaluate("pwm.single-duty").action_permitted &&
              session.startAttempt("pwm.single-duty", "a", &error).isEmpty(),
          "manual checkbox cannot bypass missing power approval");
  context.approvals.remove("sample");
  Require(session.updateContext(context, &error),
          "remove measurement threshold approval");
  Require(session.evaluate("board.unpowered").state ==
              guide::State::PendingEvidence,
          "missing threshold cannot become pass");
  auto offline = session.startAttempt("board.unpowered", "a", &error);
  Require(!offline.isEmpty(),
          "missing approval still allows offline measurement records");
}
void SessionMissingBoundParameters() {
  auto catalog = ModelCatalog();
  auto context = ModelContext();
  // 旧会话可能未采集新增绑定键，双方都缺失不能视作数值一致。
  context.parameters.remove("current_limit_a");
  QTemporaryDir directory;
  guide::Session session(catalog);
  QString error;
  Require(session.create(directory.path(), context, &error),
          "create legacy missing-parameter context");
  CompletePassive(session);
  session.confirmPreparation("pwm.single-duty", {"fixture"}, {"ready"});
  session.setReadback(Ready(context));
  const auto attempt = session.startAttempt("pwm.single-duty", {}, &error);
  Require(!attempt.isEmpty(), "append legacy controlled evidence");
  Attachment(session, attempt);
  for (const auto& id : {"a", "b"})
    Require(session.appendEvidence(
                Record(context, attempt, "pwm.single-duty", id), &error),
            "append legacy measurement");
  guide::ExecutionRecord end;
  end.success = true;
  end.stop_confirmed = true;
  end.boundary = Ready(context);
  Require(session.finishAttempt(attempt, end, &error),
          "finish legacy controlled evidence");
  Require(session.evaluateMeasurement("pwm.single-duty", "a").state ==
              guide::State::PendingEvidence,
          "missing bound parameters cannot satisfy evidence applicability");
}
void SessionAcceptanceAcrossBenches() {
  auto document = Resource("tasks.json");
  QJsonArray tasks;
  for (const auto& value : document["tasks"].toArray()) {
    auto task = value.toObject();
    if (!QStringList{"power.sequence", "sense.gain", "cal.rl-reference"}
             .contains(task["id"].toString()))
      continue;
    task["requires"] = QJsonArray{};
    auto measurements = task["measurements"].toArray();
    for (qsizetype i = 0; i < measurements.size(); ++i) {
      auto measurement = measurements[i].toObject();
      measurement["related_tasks"] = QJsonArray{};
      measurements[i] = measurement;
    }
    task["measurements"] = measurements;
    tasks.append(task);
  }
  auto dependency = tasks.first().toObject();
  dependency["id"] = "acceptance.prerequisite";
  dependency["conclusions"] = QJsonArray{};
  for (qsizetype i = 0; i < tasks.size(); ++i) {
    auto task = tasks[i].toObject();
    if (task["id"] == "cal.rl-reference") {
      task["requires"] = QJsonArray{"acceptance.prerequisite"};
      tasks[i] = task;
    }
  }
  tasks.append(dependency);
  document["tasks"] = tasks;
  guide::Catalog catalog;
  Require(catalog.load(Resource("guide.json"), Resource("components.json"),
                       document),
          "multi-bench acceptance catalog");
  auto context = ModelContext(false);
  context.assembly["phase_wiring"] = "fixture-phase-order";
  context.approvals["protection.entry"] = context.approvals.value("sample");
  for (const auto& task : catalog.tasks())
    for (const auto& m : task.measurements)
      context.approvals
          [task.criteria[m.criterion].toObject()["approval_key"].toString()] =
          context.approvals.value("sample");
  QTemporaryDir directory;
  guide::Session session(catalog);
  QString error;
  Require(session.create(directory.path(), context, &error),
          "multi-bench session");
  const auto recordTask = [&](const guide::Task& task, bool failed = false) {
    const auto attempt = session.startAttempt(task.id, {}, &error);
    Attachment(session, attempt);
    for (const auto& m : task.measurements) {
      auto record = Record(session.context(), attempt, task.id, m.id);
      record.unit = m.unit;
      record.approval_key =
          task.criteria[m.criterion].toObject()["approval_key"].toString();
      if (failed) record.verdict = "fail";
      Require(session.appendEvidence(record, &error),
              "append qualified bench fixture");
    }
    FinishPassive(session, attempt);
  };
  for (const auto& task : catalog.tasks()) {
    context.mechanical = {{"fixture", "fixture-" + task.bench["id"].toString()},
                          {"bench_id", task.bench["id"]},
                          {"phases_connected", task.bench["id"] == "locked"}};
    context.supply["test_condition"] = task.bench["id"];
    Require(session.updateContext(context, &error),
            "switch to the task's measured bench");
    recordTask(task);
  }
  Require(session.conclusion("acceptance").hardware_pass,
          "same-board firmware acceptance must aggregate distinct qualified "
          "benches");
  auto live = context;
  live.mechanical = {{"bench_id", "free"}, {"fixture", "current-live-fixture"}};
  live.supply["test_condition"] = "current-live-supply";
  Require(session.updateContext(live, &error) &&
              session.conclusion("acceptance").hardware_pass &&
              session.evaluate("cal.rl-reference").state != guide::State::Pass,
          "historical acceptance does not replace current task conditions");
  guide::Session restored(catalog);
  Require(
      restored.load(directory.path(), &error) &&
          restored.conclusion("acceptance").hardware_pass,
      "multi-bench conclusion survives reopening without rewriting records");
  auto dependencyContext = live;
  dependencyContext.mechanical = {{"bench_id", "phases-open"},
                                  {"fixture", "dependency-fixture"}};
  Require(session.updateContext(dependencyContext, &error),
          "retest a separate prerequisite");
  recordTask(*catalog.task("acceptance.prerequisite"), true);
  Require(
      session.updateContext(live, &error) &&
          !session.conclusion("acceptance").complete,
      "qualified target records cannot bypass the latest prerequisite failure");
  Require(session.updateContext(dependencyContext, &error),
          "repeat prerequisite explicitly");
  recordTask(*catalog.task("acceptance.prerequisite"));
  Require(session.updateContext(live, &error) &&
              session.conclusion("acceptance").complete,
          "new qualified prerequisite restores the conclusion without "
          "rewriting targets");
  for (const auto& field : {"uid", "pcb", "firmware", "motor", "encoder",
                            "phase_wiring", "approval"}) {
    auto changed = live;
    const QString key = field;
    if (key == "uid")
      changed.uid = "other-board";
    else if (key == "pcb")
      changed.pcb_revision = "other-pcb";
    else if (key == "firmware")
      changed.firmware = "other-firmware";
    else if (key == "approval")
      changed.approvals.remove("power.sequence.result");
    else
      changed.assembly[key] = "other-assembly";
    Require(
        session.updateContext(changed, &error) &&
            !session.conclusion("acceptance").complete,
        "cross-bench aggregation retains identity and approval applicability");
  }
  for (const bool missing : {false, true}) {
    auto unqualified = live;
    unqualified.mechanical = {{"bench_id", "free"}, {"fixture", "wrong-bench"}};
    if (missing) unqualified.mechanical.remove("bench_id");
    Require(session.updateContext(unqualified, &error),
            "record wrong or missing bench");
    recordTask(*catalog.task("cal.rl-reference"));
    Require(
        !session.conclusion("acceptance").complete,
        "wrong or missing bench identity cannot be upgraded by aggregation");
  }
  auto qualified = context;
  qualified.mechanical["bench_id"] = "locked";
  Require(session.updateContext(qualified, &error),
          "return to qualified bench");
  recordTask(*catalog.task("cal.rl-reference"), true);
  Require(session.updateContext(live, &error) &&
              !session.conclusion("acceptance").complete,
          "latest failed measurement must not fall back to prior qualified "
          "evidence");
}
void SessionPositionGains() {
  for (const auto& id : {"position.hold", "position.small-move"}) {
    auto document = Resource("tasks.json");
    QJsonArray tasks;
    for (const auto& value : document["tasks"].toArray()) {
      auto task = value.toObject();
      if (task["id"] != id) continue;
      // 裁剪执行和依赖，仅隔离验证记录的真实参数绑定，不产生运动。
      task["kind"] = "passive";
      task["action"] = QJsonObject{};
      task["requires"] = QJsonArray{};
      task["requires_any"] = QJsonArray{};
      auto criteria = task["criteria"].toObject();
      for (const auto& key : criteria.keys()) {
        auto criterion = criteria[key].toObject();
        criterion["kind"] = "manual";
        criteria[key] = criterion;
      }
      task["criteria"] = criteria;
      tasks.append(task);
    }
    document["tasks"] = tasks;
    guide::Catalog catalog;
    Require(catalog.load(Resource("guide.json"), Resource("components.json"),
                         document),
            "position binding catalog");
    const auto* task = catalog.task(id);
    auto context = ModelContext(false);
    for (const auto& key : task->parameter_keys) context.parameters[key] = 1;
    context.parameters["position_ki"] = 1;
    context.parameters["position_kd"] = 1;
    context.parameters["position_integral_limit_nm"] = 0;
    const QJsonObject motion_parameters{{"trajectory_velocity_turns_s", .2},
                                        {"trajectory_accel_turns_s2", .4},
                                        {"inertia_kg_m2", .001},
                                        {"friction_positive_nm", .02},
                                        {"friction_negative_nm", .03},
                                        {"friction_blend_turns_s", .04},
                                        {"inductance_feedforward_enabled", 0},
                                        {"back_emf_feedforward_enabled", 0}};
    if (id == QString("position.small-move"))
      for (auto it = motion_parameters.begin(); it != motion_parameters.end();
           ++it)
        context.parameters[it.key()] = it.value();
    context.approvals["protection.entry"] = context.approvals.value("sample");
    for (const auto& m : task->measurements)
      context.approvals
          [task->criteria[m.criterion].toObject()["approval_key"].toString()] =
          context.approvals.value("sample");
    QTemporaryDir directory;
    guide::Session session(catalog);
    QString error;
    Require(session.create(directory.path(), context, &error),
            "position binding session");
    const auto attempt = session.startAttempt(id, {}, &error);
    Attachment(session, attempt);
    for (const auto& m : task->measurements) {
      auto r = Record(context, attempt, id, m.id);
      r.unit = m.unit;
      r.approval_key =
          task->criteria[m.criterion].toObject()["approval_key"].toString();
      Require(session.appendEvidence(r, &error),
              "record position controller fixture");
    }
    FinishPassive(session, attempt);
    Require(session.evaluate(id).state == guide::State::Pass,
            "initial position controller applies");
    for (const auto& key :
         {"position_ki", "position_kd", "position_integral_limit_nm"}) {
      auto changed = context;
      changed.parameters[key] =
          key == QString("position_integral_limit_nm") ? .1 : 2;
      Require(session.updateContext(changed, &error) &&
                  session.evaluate(id).state != guide::State::Pass &&
                  !session.conclusion("position").complete,
              qPrintable(
                  QString("changed %1 must invalidate %2").arg(key).arg(id)));
      Require(session.updateContext(context, &error) &&
                  session.evaluate(id).state == guide::State::Pass,
              "restoring verified position parameters reuses the original "
              "unchanged evidence");
    }
    if (id == QString("position.small-move")) {
      for (auto it = motion_parameters.begin(); it != motion_parameters.end();
           ++it) {
        auto changed = context;
        const double before = it.value().toDouble();
        changed.parameters[it.key()] = before == 0 ? 1 : before * 2;
        Require(
            session.updateContext(changed, &error) &&
                session.evaluate(id).state != guide::State::Pass &&
                !session.conclusion("position").complete,
            qPrintable(
                QString("changed %1 must invalidate small-move verification")
                    .arg(it.key())));
        Require(
            session.updateContext(context, &error) &&
                session.evaluate(id).state == guide::State::Pass &&
                session.conclusion("position").complete,
            "restoring verified motion settings reuses the original evidence");
      }
    }
  }
}
void SessionProtectionParameters() {
  auto document = Resource("tasks.json");
  QJsonArray tasks;
  for (const auto& value : document["tasks"].toArray()) {
    auto task = value.toObject();
    if (task["id"] != "protection.prepare") continue;
    task["requires"] = QJsonArray{};
    tasks.append(task);
  }
  document["tasks"] = tasks;
  guide::Catalog catalog;
  Require(catalog.load(Resource("guide.json"), Resource("components.json"),
                       document),
          "protection applicability catalog");
  auto context = ModelContext(false);
  context.parameters = {
      {"bus_voltage_v", 24},    {"current_limit_a", 2},
      {"trip_current_a", 4},    {"gain_a", .01},
      {"gain_b", .01},          {"gain_c", .01},
      {"offset_a", 2048},       {"offset_b", 2048},
      {"offset_c", 2048},       {"adc_min_counts", 100},
      {"adc_max_counts", 4000}, {"current_zero_valid_mask", 7}};
  context.approvals["protection.entry"] = context.approvals.value("sample");
  context.approvals["protection.prepare.result"] =
      context.approvals.value("sample");
  QTemporaryDir directory;
  guide::Session session(catalog);
  QString error;
  Require(session.create(directory.path(), context, &error),
          "protection session");
  const auto attempt = session.startAttempt("protection.prepare", {}, &error);
  Attachment(session, attempt);
  auto record = Record(context, attempt, "protection.prepare", "result");
  record.unit.clear();
  record.approval_key = "protection.prepare.result";
  Require(session.appendEvidence(record, &error),
          "record external protection fixture");
  FinishPassive(session, attempt);
  Require(session.evaluate("protection.prepare").state == guide::State::Pass,
          "complete protection fixture initially applies");
  for (const auto& key : context.parameters.keys()) {
    auto changed = context;
    changed.parameters[key] = context.parameters[key].toDouble() + 1;
    Require(
        session.updateContext(changed, &error) &&
            session.evaluate("protection.prepare").state != guide::State::Pass,
        "threshold and measurement parameter changes must invalidate "
        "protection evidence");
    Require(session.updateContext(context, &error),
            "restore protection fixture");
  }
}
void SessionSwapAdmission() {
  auto document = Resource("tasks.json");
  QJsonArray tasks;
  for (const auto& value : document["tasks"].toArray()) {
    auto task = value.toObject();
    const auto id = task["id"].toString();
    if (id != "power.sequence" && id != "cal.rl-reference") continue;
    // 裁剪前置与叶引用，只验证板卡准入和电机证据各自的上下文适用性。
    task["requires"] = QJsonArray{};
    auto measurements = task["measurements"].toArray();
    for (qsizetype i = 0; i < measurements.size(); ++i) {
      auto measurement = measurements[i].toObject();
      measurement["related_tasks"] = QJsonArray{};
      measurements[i] = measurement;
    }
    task["measurements"] = measurements;
    if (id == "power.sequence") {
      task["conclusions"] = QJsonArray{"acceptance", "board-acceptance"};
      auto preparation = task["prepare"].toObject();
      preparation["approval"] = QJsonArray{"power.entry"};
      task["prepare"] = preparation;
    }
    tasks.append(task);
  }
  document["tasks"] = tasks;
  guide::Catalog catalog;
  Require(catalog.load(Resource("guide.json"), Resource("components.json"),
                       document),
          "swap admission catalog fixture");
  auto context = ModelContext(false);
  context.approvals["protection.entry"] = context.approvals.value("sample");
  for (const auto& task : catalog.tasks())
    for (const auto& measurement : task.measurements)
      context.approvals[task.criteria[measurement.criterion]
                            .toObject()["approval_key"]
                            .toString()] = context.approvals.value("sample");
  QTemporaryDir directory;
  guide::Session session(catalog);
  QString error;
  Require(session.create(directory.path(), context, &error),
          "swap admission fixture is not an actual board verification");
  for (const auto& task : catalog.tasks()) {
    context.mechanical["bench_id"] = task.bench["id"];
    Require(session.updateContext(context, &error),
            "register the original measured bench");
    const auto attempt = session.startAttempt(task.id, {}, &error);
    Require(!attempt.isEmpty(), "start original acceptance evidence");
    Attachment(session, attempt);
    for (const auto& measurement : task.measurements) {
      auto record = Record(context, attempt, task.id, measurement.id);
      record.unit = measurement.unit;
      record.approval_key = task.criteria[measurement.criterion]
                                .toObject()["approval_key"]
                                .toString();
      Require(session.appendEvidence(record, &error),
              "append original acceptance fixture");
    }
    FinishPassive(session, attempt);
  }
  Require(session.conclusion("acceptance").hardware_pass &&
              session.conclusion("board-acceptance").hardware_pass,
          "original assembly has complete fixture acceptance");
  auto replacement = context;
  replacement.assembly["motor"] = "replacement-motor";
  Require(session.updateContext(replacement, &error),
          "register replacement motor");
  Require(!session.conclusion("acceptance").complete &&
              session.evaluate("cal.rl-reference").state != guide::State::Pass,
          "replacement motor still requires new motor acceptance evidence");
  Require(session.conclusion("board-acceptance").hardware_pass,
          "replacement motor must not invalidate applicable board admission");
  guide::Session restored(catalog);
  Require(restored.load(directory.path(), &error) &&
              restored.conclusion("board-acceptance").hardware_pass &&
              !restored.conclusion("acceptance").complete,
          "separate admission survives reopening without rewriting history");
  replacement.mechanical["fixture"] = "replacement-motor-lock";
  Require(session.updateContext(replacement, &error) &&
              session.conclusion("board-acceptance").hardware_pass,
          "new motor fixture does not assert new motor acceptance");
  for (const auto& key :
       {"board_id", "uid", "pcb_revision", "firmware", "supply", "encoder",
        "phase-wiring", "approval", "preparation-approval", "simulation"}) {
    auto changed = replacement;
    const QString field = key;
    if (field == "board_id")
      changed.board_id = "other-board";
    else if (field == "uid")
      changed.uid = "other-uid";
    else if (field == "pcb_revision")
      changed.pcb_revision = "other-pcb";
    else if (field == "firmware")
      changed.firmware = "other-firmware";
    else if (field == "supply")
      changed.supply["fixture"] = "other-supply";
    else if (field == "encoder")
      changed.assembly["encoder"] = "other-encoder";
    else if (field == "phase-wiring")
      changed.assembly["phase_wiring"] = "other-wiring";
    else if (field == "simulation")
      changed.simulation = true;
    else if (field == "preparation-approval")
      changed.approvals.remove("power.entry");
    else
      changed.approvals.remove("power.sequence.result");
    Require(session.updateContext(changed, &error) &&
                !session.conclusion("board-acceptance").hardware_pass,
            "board admission still rejects changed board conditions or source");
    Require(session.updateContext(replacement, &error) &&
                session.conclusion("board-acceptance").hardware_pass,
            "only applicable original board evidence can be reused");
  }
  const auto retry = session.startAttempt("power.sequence", {}, &error);
  Attachment(session, retry);
  auto failed = Record(replacement, retry, "power.sequence", "result");
  failed.unit.clear();
  failed.approval_key = "power.sequence.result";
  failed.verdict = "fail";
  Require(session.appendEvidence(failed, &error),
          "record latest board failure");
  FinishPassive(session, retry);
  Require(!session.conclusion("board-acceptance").hardware_pass,
          "board admission never falls back past the latest failure");
  const auto interrupted = session.startAttempt("power.sequence", {}, &error);
  guide::ExecutionRecord unknown;
  unknown.output_unknown = true;
  Require(session.finishAttempt(interrupted, unknown, &error) &&
              session.outputUnknown() &&
              !session.conclusion("board-acceptance").complete,
          "unknown output cannot be admitted as an accepted board");
}
void SessionCancellationAndInterruptedStart() {
  auto catalog = ModelCatalog();
  QTemporaryDir directory;
  auto context = ModelContext();
  guide::Session session(catalog);
  QString error;
  Require(session.create(directory.path(), context, &error), "cancel fixture");
  CompletePassive(session);
  session.confirmPreparation("pwm.single-duty", {"fixture"}, {"ready"});
  session.setReadback(Ready(context));
  auto attempt = session.startAttempt("pwm.single-duty", "a", &error);
  guide::ExecutionRecord end;
  end.cancelled = true;
  end.stop_confirmed = true;
  end.boundary = Ready(context);
  Require(session.finishAttempt(attempt, end, &error), "safe cancel persists");
  Require(session.evaluate("pwm.single-duty").state == guide::State::Cancelled,
          "safe cancel is not pass or unknown");
  Require(!session.finishAttempt(attempt, end, &error),
          "terminal cannot be overwritten");
  session.confirmPreparation("pwm.single-duty", {"fixture"}, {"ready"});
  auto faulted = Ready(context);
  faulted["healthy"] = false;
  session.setReadback(faulted);
  Require(!session.evaluate("pwm.single-duty").action_permitted,
          "stopped but faulted does not authorize next action");
  session.setReadback(Ready(context));
  attempt = session.startAttempt("pwm.single-duty", "a", &error);
  Require(!attempt.isEmpty(), "append new attempt after safe cancel");
  guide::Session restored(catalog);
  Require(restored.load(directory.path(), &error),
          "recover start without terminal");
  Require(restored.evaluate("pwm.single-duty").state == guide::State::Unknown &&
              restored.startAttempt("pwm.single-duty", "a", &error).isEmpty(),
          "interrupted start locks output and never auto resumes");
}
void SessionManualSourceAndContactRestrictions() {
  auto catalog = ModelCatalog();
  QTemporaryDir directory;
  auto context = ModelContext(false);
  guide::Session session(catalog);
  QString error;
  Require(session.create(directory.path(), context, &error),
          "physical-mode model fixture only, not hardware evidence");
  CompletePassive(session);
  auto attempt = session.attempts().last().id;
  auto record = Record(context, attempt, "board.unpowered", "a");
  record.source = "device";
  Require(session.appendEvidence(record, &error),
          "record board-origin readback honestly");
  Require(session.evaluateMeasurement("board.unpowered", "a").state ==
              guide::State::PendingEvidence,
          "device readback cannot stand in for independent manual external "
          "measurement");
  record.source = "manual-hardware";
  record.instrument = {};
  Require(session.appendEvidence(record, &error),
          "incomplete external instrument");
  Require(session.evaluateMeasurement("board.unpowered", "a").state ==
              guide::State::PendingEvidence,
          "independent external measurement requires instrument identity");
  guide::Catalog builtIn;
  Require(builtIn.loadBuiltIn(), "contact restriction catalog");
  QTemporaryDir powerDirectory;
  guide::Session power(builtIn);
  auto powerContext = ModelContext(false);
  auto approval = powerContext.approvals["sample"].toObject();
  powerContext.approvals["power.dcbus"] = approval;
  powerContext.approvals["power.vgs-high-a"] = approval;
  auto pcb = approval;
  pcb["pcb_revision"] = powerContext.pcb_revision;
  pcb["pcb_uuid"] = builtIn.pcb()["pcb_uuid"];
  powerContext.approvals["pcb.verification"] = pcb;
  Require(power.create(powerDirectory.path(), powerContext, &error),
          "physical-mode candidate fixture, not physical verification");
  auto powerAttempt = power.startAttempt("power.first-dcbus", "dcbus", &error);
  Attachment(power, powerAttempt);
  auto candidate =
      Record(powerContext, powerAttempt, "power.first-dcbus", "dcbus");
  candidate.point = "power-dcbus";
  candidate.reference = "PGND";
  candidate.unit = "V";
  candidate.approval_key = "power.dcbus";
  Require(power.appendEvidence(candidate, &error),
          "record region-only candidate");
  Require(power.evaluateMeasurement("power.first-dcbus", "dcbus").state ==
              guide::State::PendingEvidence,
          "approval cannot manufacture candidate contact");
  powerAttempt = power.startAttempt("power.first-dcbus", "vgs-high-a", &error);
  Attachment(power, powerAttempt);
  candidate =
      Record(powerContext, powerAttempt, "power.first-dcbus", "vgs-high-a");
  candidate.unit = "V";
  candidate.approval_key = "power.vgs-high-a";
  candidate.probe = "普通接地示波器";
  Require(power.appendEvidence(candidate, &error),
          "unmapped six Vgs record remains possible");
  Require(power.evaluateMeasurement("power.first-dcbus", "vgs-high-a").state ==
              guide::State::PendingEvidence,
          "unmapped Vgs never passes with invented contact or ordinary "
          "grounded probe");
}
void SessionDeviceFileAnalysisWithoutProbe() {
  auto catalog = ModelCatalog(true, false, false, true);
  QTemporaryDir directory;
  auto context = ModelContext(false);
  guide::Session session(catalog);
  QString error;
  Require(session.create(directory.path(), context, &error),
          "device-origin file fixture");
  auto leaf = session.startAttempt("board.unpowered", {}, &error);
  Attachment(session, leaf);
  for (const auto& id : {"a", "b"}) {
    auto r = Record(context, leaf, "board.unpowered", id);
    r.source = "device";
    r.instrument = {};
    r.probe = {};
    r.point = {};
    r.reference = {};
    Require(session.appendEvidence(r, &error), "device file-origin record");
  }
  FinishPassive(session, leaf);
  auto attempt = session.startAttempt("external.reference", "result", &error);
  Attachment(session, attempt);
  auto record = Record(context, attempt, "external.reference", "result");
  record.source = "device";
  record.instrument = {};
  record.probe = {};
  record.point = {};
  record.reference = {};
  record.related_attempts = {leaf};
  Require(session.appendEvidence(record, &error), "pure device file analysis");
  Require(session.evaluate("external.reference").state == guide::State::Pass,
          "pure board-origin file analysis does not require independent "
          "external probes");
}
void SessionAutomaticEvidenceRequiresOriginalExecution() {
  guide::Catalog catalog;
  Require(catalog.loadBuiltIn(), "auto result catalog");
  QTemporaryDir directory;
  auto context = ModelContext(false);
  context.approvals["link.identify.result"] = context.approvals["sample"];
  guide::Session session(catalog);
  QString error;
  Require(session.create(directory.path(), context, &error),
          "auto proof fixture");
  auto attempt = session.startAttempt("link.identify", "result", &error);
  Attachment(session, attempt);
  auto record = Record(context, attempt, "link.identify", "result");
  record.unit = "";
  record.reading.reset();
  record.source = "device";
  record.approval_key = "link.identify.result";
  Require(session.appendEvidence(record, &error),
          "record asserted auto verdict before execution");
  Require(session.evaluateMeasurement("link.identify", "result").state ==
              guide::State::PendingEvidence,
          "pass text alone cannot claim software execution");
  FinishPassive(session, attempt);
  Require(session.evaluateMeasurement("link.identify", "result").state ==
              guide::State::PendingEvidence,
          "terminal plus empty legacy raw result cannot upgrade manual pass");
}
void CatalogRejectsCorruption() {
  const auto guide = Resource("guide.json");
  const auto components = Resource("components.json");
  const auto tasks = Resource("tasks.json");
  auto reject = [&](const QJsonObject& g, const QJsonObject& c,
                    const QJsonObject& t, const char* message) {
    guide::Catalog catalog;
    Require(!catalog.load(g, c, t) && !catalog.errors().isEmpty() &&
                catalog.tasks().isEmpty(),
            message);
  };
  auto duplicate = tasks;
  auto list = duplicate["tasks"].toArray();
  list.append(list[0]);
  duplicate["tasks"] = list;
  reject(guide, components, duplicate, "duplicate task ID rejected");
  auto cycle = tasks;
  list = cycle["tasks"].toArray();
  auto task = list[0].toObject();
  task["requires"] = QJsonArray{task["id"]};
  list[0] = task;
  cycle["tasks"] = list;
  reject(guide, components, cycle, "dependency cycle rejected");
  auto pcb = tasks;
  auto identity = pcb["pcb"].toObject();
  identity["pcb_uuid"] = "different-pcb";
  pcb["pcb"] = identity;
  reject(guide, components, pcb, "PCB identity mismatch rejected");
  auto candidate = tasks;
  auto scenes = candidate["scenes"].toArray();
  auto scene = scenes[0].toObject();
  scene["reference"] = "GND";
  scenes[0] = scene;
  candidate["scenes"] = scenes;
  reject(guide, components, candidate, "GND and PGND never silently merged");
  auto wrongNet = components;
  auto map = wrongNet["components"].toObject();
  auto component = map["C1"].toObject();
  auto pads = component["pads"].toObject();
  auto pad = pads["e2"].toObject();
  pad["schematic_net"] = "invented-schematic-net";
  pads["e2"] = pad;
  component["pads"] = pads;
  map["C1"] = component;
  wrongNet["components"] = map;
  reject(guide, wrongNet, tasks,
         "PCB and schematic dual-net mismatch rejected");
}
void SessionPersistsStart() {
  guide::Catalog catalog;
  Require(catalog.loadBuiltIn(), "catalog for session");
  QTemporaryDir directory;
  guide::Context context;
  context.board_id = "manual-board-001";
  guide::Session session(catalog);
  QString error;
  Require(session.create(directory.path(), context, &error),
          "unknown UID session must accept manual board identity");
  auto attempt = session.startAttempt("board.unpowered", "result", &error);
  Require(!attempt.isEmpty(),
          "offline recording must be allowed without power approval");
  Require(QFile::exists(session.attemptDirectory(attempt) + "/execution.json"),
          "start sidecar durable before caller may act");
  guide::Session restored(catalog);
  Require(
      restored.load(directory.path(), &error) &&
          restored.attempts().size() == 1,
      "session start survives reload without rewriting automatic artifacts");
}
void CatalogAlgorithmExcitation() {
  guide::Catalog catalog;
  Require(catalog.loadBuiltIn(), "algorithm excitation catalog");
  const auto* deadtime = catalog.task("algorithm.deadtime");
  Require(deadtime->bench["id"] == "travel" &&
              deadtime->bench["setup"].toString().contains("解除锁轴") &&
              deadtime->requires.contains("position.small-move"),
          "moving deadtime comparison requires shaft release, safe travel and position prerequisites");
  Require(
      catalog.task("encoder.handturn")->action["max_duration_s"].toDouble() >
          15,
      "handturn total budget must include communication outside capture");
  for (const auto& id :
       {"algorithm.inductance-feedforward", "algorithm.back-emf-feedforward",
        "algorithm.mechanics", "algorithm.torque-feedforward"}) {
    const auto* task = catalog.task(id);
    Require(task && task->action["trial"] == "position-move" &&
                task->action["defaults"].toObject()["move_trace_decimation"] ==
                    400 &&
                task->prepare["device"].toArray().contains(
                    "trajectory-configured") &&
                task->parameter_keys.contains("trajectory_velocity_turns_s") &&
                task->parameter_keys.contains("trajectory_accel_turns_s2"),
            "dynamic research needs a nonzero trajectory and recorded motion");
  }
  for (const auto& id : {"cal.r", "cal.l", "cal.commutation",
                         "cal.encoder-basic", "current.step", "config.save"})
    Require(!catalog.task(id)->binding_keys.contains("mechanical"),
            "bench preparation switches must not invalidate foundational "
            "calibration");
}
void SessionAlternativeCalibration() {
  auto catalog = ModelCatalog(false, false, false, false, true);
  QTemporaryDir directory;
  guide::Session session(catalog);
  const auto context = ModelContext();
  QString error;
  Require(session.create(directory.path(), context, &error),
          "create alternative calibration session");
  CompletePassive(session);
  session.confirmPreparation("pwm.single-duty", {"fixture"}, {"ready"});
  session.setReadback(Ready(context));
  Require(!session.evaluate("pwm.single-duty").action_permitted,
          "an unsatisfied alternative group must block output");
  const auto encoder = session.startAttempt("encoder.result", {}, &error);
  Require(!encoder.isEmpty(), "start encoder calibration alternative");
  Attachment(session, encoder);
  for (const auto& id : {"a", "b"}) {
    Require(session.appendEvidence(
                Record(context, encoder, "encoder.result", id), &error),
            "record encoder alternative evidence");
  }
  Require(session.evaluate("pwm.single-duty").action_permitted,
          "encoder calibration alone must satisfy the alternative group");
}
}  // namespace
int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  if (argc == 2) {
    const QString name = app.arguments()[1];
    if (name == "--approval")
      SessionRejectsSimulationApproval();
    else if (name == "--recovery")
      SessionInterruptedRecoveryWithDifferences();
    else if (name == "--swap")
      SessionSwapAdmission();
    else if (name == "--protection")
      SessionProtectionParameters();
    else if (name == "--acceptance")
      SessionAcceptanceAcrossBenches();
    else
      Require(false, "unknown model test case");
    return 0;
  }
  CatalogBuiltIn();
  CatalogAlgorithmExcitation();
  CatalogRejectsUnknownBinding();
  CatalogRejectsMissingLeaf();
  SessionPersistsStart();
  SessionEvidenceAndRetest();
  SessionAlternativeCalibration();
  SessionRejectsSimulationApproval();
  SessionInterruptedRecoveryWithDifferences();
  SessionUnknownRecoveryIsDurable();
  SessionRealRecoverySource();
  SessionExternalReference();
  SessionExternalRoundsCannotReuseAttempt();
  SessionComparisonEvidence();
  SessionEvidenceSafetyCases();
  SessionSelectiveInvalidationAndMissingApproval();
  SessionMissingBoundParameters();
  SessionSwapAdmission();
  SessionProtectionParameters();
  SessionPositionGains();
  SessionAcceptanceAcrossBenches();
  SessionCancellationAndInterruptedStart();
  SessionManualSourceAndContactRestrictions();
  SessionDeviceFileAnalysisWithoutProbe();
  SessionAutomaticEvidenceRequiresOriginalExecution();
  CatalogRejectsCorruption();
  std::puts("guide_model: catalog behavior passed");
}
