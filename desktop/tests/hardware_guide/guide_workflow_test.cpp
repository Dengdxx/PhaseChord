/** @file guide_workflow_test.cpp
 *  @brief 公开 Catalog/Session/执行桥接集成，仅注入外部设备与文件。
 */
#include "hardware_guide/guide_workflow.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QThread>
#include <algorithm>
#include <atomic>
#include <cstdio>

#include "cli/cli.hpp"
#include "cli/experiment.hpp"
#include "guide_approval_fixture.hpp"
#include "guide_configuration_fixture.hpp"
#include "hardware_guide/guide_execution_limits.hpp"

namespace {
void require(bool value, const char* message) {
  if (!value) bench::fail(message);
}
QJsonObject resource(const QString& name) {
  QFile file(":/guide-data/" + name);
  require(file.open(QIODevice::ReadOnly), "resource open");
  return QJsonDocument::fromJson(file.readAll()).object();
}
class Board : public bench::Console {
 public:
  QStringList calls;
  QString uid = "00112233445566778899aabb";
  QString revision = "fixture-build";
  bool healthy = true;
  bool mismatch = false;
  QString state = "idle";
  int fault = 0;
  bench::Row parameters{{"bus_voltage_v", 24},
                        {"current_limit_a", 2},
                        {"trip_current_a", 4},
                        {"pole_pairs", 7},
                        {"calibration_voltage_v", 1},
                        {"calibration_current_a", 1},
                        {"calibration_resistance_target_a", 0},
                        {"calibration_resistance_max_beta_ratio", .15},
                        {"calibration_settle_s", .1},
                        {"calibration_speed_turns_s", .5},
                        {"torque_constant_nm_per_a", .1},
                        {"torque_limit_nm", .1},
                        {"velocity_limit_turns_s", .5},
                        {"position_kp", 1},
                        {"current_bandwidth_hz", 100}};
  bench::Row exchange(const QString& command, int) override {
    calls << command;
    if (command == "info") {
      bench::Row info{
          {"ok", true}, {"board_uid", uid}, {"fw", 4}, {"tick_hz", 1000}};
      if (!revision.isEmpty()) {
        info["build_revision"] = revision;
        info["build_type"] = "Debug";
      }
      return info;
    }
    if (command == "status")
      return {{"ok", true},
              {"state", state},
              {"pwm", false},
              {"armed", false},
              {"zero_active", false},
              {"fresh", healthy},
              {"config_error", false},
              {"fault", fault},
              {"board_fault", 0},
              {"zero", QJsonArray{true, true, true}}};
    if (command.startsWith("ready "))
      return {{"ok", true},
              {"ready", healthy},
              {"reason", healthy ? "ready" : "stale"}};
    if (command.startsWith("get ")) {
      const auto key = command.mid(4);
      return parameters.contains(key)
                 ? bench::Row{{"ok", true},
                              {"value",
                               double(float(parameters[key].toDouble()))}}
                 : bench::Row{{"ok", false}};
    }
    if (command.startsWith("set ")) {
      parameters[command.section(' ', 1, 1)] =
          command.section(' ', 2).toDouble() + (mismatch ? .1 : 0);
      return {{"ok", true}};
    }
    bench::fail("unexpected board command: " + command);
  }
};
guide::Context context(const Board& board) {
  guide::Context c;
  c.board_id = "external-fixture";
  c.uid = board.uid;
  c.firmware = board.revision.isEmpty() ? QString("manual-fixture-build")
                                        : board.revision + "/Debug";
  c.pcb_revision = "engineering-fixture-not-verified";
  c.assembly = {{"motor", "fixture"}};
  c.supply = {{"source", "fixture"}};
  c.mechanical = {{"fixture", "test-only"}};
  c.parameters = board.parameters;
  // 全部数值仅为外部假设备测试夹具，非实板批准或阈值。
  const QJsonObject approval{{"approved", true},
                             {"source", "external-test-fixture"},
                             {"version", "test-v1"},
                             {"evidence", QJsonArray{"fixture-approval"}}};
  c.approvals = {{"power.entry", approval},
                 {"protection.entry", approval},
                 {"config.position-params.result", approval}};
  guide_fixture::approveExecution(c);
  return c;
}
guide::Catalog leafCatalog(const QString& taskId, bool comparison = false) {
  auto root = resource("tasks.json");
  QJsonArray selected;
  for (const auto& value : root["tasks"].toArray()) {
    auto t = value.toObject();
    if (t["id"] != taskId && !(comparison && t["id"] == "algorithm.compare"))
      continue;
    t["requires"] = QJsonArray{};
    t["requires_any"] = QJsonArray{};
    if (t["id"] == "algorithm.compare") {
      auto evidence = t["evidence"].toObject();
      evidence["comparison_tasks"] = QJsonArray{taskId};
      t["evidence"] = evidence;
    }
    // 测试仅裁剪依赖与比较叶范围，不更改真实动作/测项/批准/参数组。
    selected << t;
  }
  root["tasks"] = selected;
  guide::Catalog catalog;
  require(
      catalog.load(resource("guide.json"), resource("components.json"), root),
      "public catalog fixture");
  return catalog;
}
class StatusCaptureBoard : public Board {
 public:
  quint32 tick = 0xfffffe00u;
  bool delayNextStatus = false;
  int calibrationPolls = 0;
  StatusCaptureBoard() { parameters["phase_resistance_ohm"] = .1; }
  bench::Row exchange(const QString& command, int timeout) override {
    if (command.startsWith("cal ")) {
      calls << command;
      if (command != "cal status") {
        state = "calibration";
        calibrationPolls = 0;
      }
      return {{"ok", true}};
    }
    if (command.startsWith("pwm ") || command.startsWith("inject ")) {
      calls << command;
      state = command.startsWith("pwm ") ? "pwm_test" : "fault";
      fault = state == "fault" ? 2 : 0;
      return {{"ok", true}};
    }
    if (command == "zero") {
      calls << command;
      return {{"ok", true}};
    }
    if (command == "status" && state == "calibration" && ++calibrationPolls > 1)
      state = "idle";
    auto row = Board::exchange(command, timeout);
    if (command == "status") {
      if (delayNextStatus) {
        delayNextStatus = false;
        QThread::msleep(250);
      }
      tick += 100;
      row["tick"] = double(tick);
      row["raw"] = QJsonArray{2048, 2048, 2048};
      row["amps"] = QJsonArray{0, 0, 0};
      row["current_valid"] = QJsonArray{1, 1, 1};
      row["pwm"] = state == "pwm_test" || state == "calibration";
      row["board_fault"] = fault;
      row["cal_progress"] = state == "idle" ? 1 : .5;
      row["cal_failure"] = 0;
    }
    return row;
  }
};
void statusCaptureEvidence() {
  auto catalog = leafCatalog("sense.static");
  const auto* task = catalog.task("sense.static");
  StatusCaptureBoard board;
  auto c = context(board);
  auto approval = c.approvals["power.entry"].toObject();
  // 采样判据不携带执行范围，必须由目录显式引用通用执行批准。
  approval.remove("execution_limits");
  approval["max_interval_s"] = .2;
  approval["max_dropped_samples"] = 0;
  approval["events"] = QJsonArray{"begin", "end"};
  c.approvals["sense.static.result"] = approval;
  const auto measurementApproval =
      c.approvals["sense.static.result"].toObject();
  const auto conditions = guide::executionApprovals(*task, c);
  require(
      !measurementApproval.contains("execution_limits") &&
          std::any_of(conditions.begin(), conditions.end(),
                      [](const QJsonValue& value) {
                        return value["id"] == "power.entry" &&
                               value.toObject().contains("execution_limits");
                      }) &&
          std::any_of(conditions.begin(), conditions.end(),
                      [](const QJsonValue& value) {
                        return value["id"] == "protection.entry";
                      }),
      "static acquisition uses referenced execution approvals, not copied "
      "measurement boundaries");
  QTemporaryDir directory;
  guide::Session session(catalog);
  QString error;
  require(session.create(directory.path(), c, &error),
          "status evidence session");
  QStringList preparation;
  for (const auto& value : task->prepare["manual"].toArray())
    preparation << value.toString();
  session.confirmPreparation(task->id, preparation, {});
  require(session.evaluate(task->id).action_permitted,
          "static acquisition execution approvals permit the action");
  for (const auto& key : {"power.entry", "protection.entry"}) {
    auto missing = c;
    missing.approvals.remove(key);
    require(session.updateContext(missing, &error),
            "remove one required execution approval");
    session.confirmPreparation(task->id, preparation, {});
    require(!session.evaluate(task->id).action_permitted,
            "measurement approval cannot replace a missing execution approval");
  }
  require(session.updateContext(c, &error),
          "restore valid execution approvals");
  session.confirmPreparation(task->id, preparation, {});
  const auto attempt = session.startAttempt(task->id, "result", &error);
  auto request = guide::makeExecutionRequest(
      *task, c, session.attemptDirectory(attempt) + "/run",
      {{"noise_s", 1}, {"max_zero_noise_a", .01}}, guide::ExecutionOrigin::Cli);
  request.confirmed = true;
  std::atomic_bool cancel{false};
  const auto result = guide::run(request, board, cancel);
  require(result.success, result.message.toUtf8().constData());
  const auto raw = bench::loadJson(request.directory + "/result.json");
  require(raw["trace_actions"].toObject().isEmpty(), "no fake hardware trace");
  require(guide::attachExecution(session, *task, attempt, result, &error),
          "attach real status capture");
  require(session.evaluate(task->id).state == guide::State::Pass,
          "status-only sampling evidence must permit task completion");
  const auto evidence = session.attempts().last().evidence.last();
  require(evidence.actual_interval_s == .1 && evidence.dropped_samples == 0 &&
              evidence.events.contains("begin") &&
              evidence.events.contains("end"),
          "status evidence uses actual device tick gaps and capture coverage");
  auto traceData = resource("tasks.json");
  QJsonArray traceTasks;
  for (const auto& value : traceData["tasks"].toArray()) {
    auto traceTask = value.toObject();
    if (traceTask["id"] != task->id) continue;
    traceTask["requires"] = QJsonArray{};
    auto criteria = traceTask["criteria"].toObject();
    auto criterion = criteria["result"].toObject();
    criterion.remove("sampling_source");
    criteria["result"] = criterion;
    traceTask["criteria"] = criteria;
    traceTasks.append(traceTask);
  }
  traceData["tasks"] = traceTasks;
  guide::Catalog traceCatalog;
  require(traceCatalog.load(resource("guide.json"), resource("components.json"),
                            traceData),
          "default trace sampling catalog");
  guide::Session traceSession(traceCatalog);
  require(traceSession.load(directory.path(), &error) &&
              traceSession.evaluate(task->id).state != guide::State::Pass,
          "status evidence cannot satisfy a trace-required criterion");
  board.delayNextStatus = true;
  bench::Experiment late("trial", {{"trial", QJsonObject{}}}, board);
  late.capture("late_status", .6, .05);
  require(late.statusActions["late_status"]
                  .toObject()["event_coverage"]
                  .toObject()["begin"] == false,
          "late first status cannot fabricate full-window beginning coverage");
  for (const auto& taskId : {"cal.r", "fault.inject-spi"}) {
    auto binaryCatalog = leafCatalog(taskId);
    const auto* binaryTask = binaryCatalog.task(taskId);
    StatusCaptureBoard binaryBoard;
    auto binaryContext = context(binaryBoard);
    binaryContext.approvals[QString(taskId) + ".result"] = approval;
    QTemporaryDir binaryDirectory;
    guide::Session binarySession(binaryCatalog);
    require(binarySession.create(binaryDirectory.path(), binaryContext, &error),
            "binary result session");
    const auto prepared =
        guide::inspectTask(*binaryTask, binaryContext, binaryBoard);
    require(prepared.success, "binary result preflight");
    binaryContext = prepared.context;
    require(binarySession.updateContext(binaryContext, &error),
            "binary actual context");
    binarySession.setReadback(prepared.readback);
    QStringList manual;
    for (const auto& value : binaryTask->prepare["manual"].toArray())
      manual << value.toString();
    binarySession.confirmPreparation(taskId, manual,
                                     prepared.device_conditions);
    const auto id = binarySession.startAttempt(taskId, "result", &error);
    require(!id.isEmpty(), "binary attempt starts");
    auto binaryRequest = guide::makeExecutionRequest(
        *binaryTask, binaryContext, binarySession.attemptDirectory(id) + "/run",
        {{"timeout_s", 1}}, guide::ExecutionOrigin::Cli);
    binaryRequest.confirmed = true;
    const auto outcome = guide::run(binaryRequest, binaryBoard, cancel);
    require(outcome.success, outcome.message.toUtf8().constData());
    require(
        guide::attachExecution(binarySession, *binaryTask, id, outcome, &error),
        "attach binary software checks");
    require(
        binarySession.evaluate(taskId).state == guide::State::Pass,
        "basic calibration/fault checks must not require nonexistent traces");
  }
}
void inspectAndContext() {
  guide::Catalog catalog;
  require(catalog.loadBuiltIn(), "built-in catalog");
  Board board;
  board.revision.clear();
  auto c = context(board);
  const auto* task = catalog.task("algorithm.current-bandwidth");
  auto p = guide::inspectTask(*task, c, board);
  require(p.success && p.context.firmware == c.firmware &&
              p.context.parameters.contains("current_bandwidth_hz") &&
              p.readback["parameters"] == p.context.parameters &&
              p.readback["pwm"] == 0,
          "legacy manual build and complete real readback");
  require(!p.device_conditions.contains("zero-current"),
          "zero valid mask is not verified physical zero current");
  board.calls.clear();
  require(
      guide::inspectTask(*catalog.task("fault.inject-adc"), c, board).success &&
          board.calls.contains("ready pwm") &&
          !board.calls.contains("ready current"),
      "fault injection requires PWM readiness, not R/L");
  board.state = "fault";
  board.fault = 1;
  p = guide::inspectTask(*task, c, board);
  require(!p.success && p.device_conditions.contains("stopped") &&
              !p.device_conditions.contains("ready"),
          "fault with bridge off is stopped but never executable");
  board.state = "idle";
  board.fault = 0;
  p = guide::inspectTask(*task, c, board);
  require(p.device_conditions.contains("identity") &&
              p.device_conditions.contains("ready") &&
              !p.device_conditions.contains("pcb.verification") &&
              p.context.approvals == c.approvals,
          "device conditions cannot claim manual PCB or approvals");
  for (const auto& call : board.calls)
    require(call == "info" || call == "status" || call.startsWith("get ") ||
                call.startsWith("ready "),
            "inspect is strictly read-only");
  c.firmware.clear();
  p = guide::inspectTask(*task, c, board);
  require(!p.success && p.context.firmware.isEmpty(),
          "protocol fw must never become build identity");
  board.revision = "unknown";
  p = guide::inspectTask(*task, c, board);
  require(!p.success,
          "unknown build revision must require explicit manual identity");
  board.revision = "fixture-revision";
  p = guide::inspectTask(*task, c, board);
  require(p.success && p.context.firmware == "fixture-revision/Debug",
          "real build tuple");
  board.healthy = false;
  p = guide::inspectTask(*task, c, board);
  require(!p.success && !p.device_conditions.contains("healthy") &&
              !p.device_conditions.contains("ready"),
          "unhealthy cannot claim ready");
  board.uid = "ffeeddccbbaa998877665544";
  require(!guide::inspectTask(*task, c, board).success, "UID mismatch blocks");
  c = context(Board{});
  require(guide::contextJson(guide::parseContext(guide::contextJson(c))) ==
              guide::contextJson(c),
          "context roundtrip");
  auto bad = guide::contextJson(c);
  bad["simulation"] = "false";
  bool rejected = false;
  try {
    guide::parseContext(bad);
  } catch (const std::exception&) {
    rejected = true;
  }
  require(rejected, "string false cannot enable real hardware");
  bad = guide::contextJson(c);
  bad["approvals"] = QJsonObject{
      {"sample", QJsonObject{{"approved", true}, {"source", "operator"}}}};
  rejected = false;
  try {
    guide::parseContext(bad);
  } catch (const std::exception&) {
    rejected = true;
  }
  require(rejected, "expert source alone is not catalog approval");
}
void requestMapping() {
  guide::Catalog catalog;
  require(catalog.loadBuiltIn(), "request catalog");
  Board board;
  const auto c = context(board);
  auto request = guide::makeExecutionRequest(*catalog.task("fault.inject-adc"),
                                             c, "new-run", {{"fault", "break"}},
                                             guide::ExecutionOrigin::Cli);
  require(request.options["fault"] == "adc" && !request.confirmed &&
              request.trial == "fault",
          "fixed leaf prevents action override");
  request = guide::makeExecutionRequest(*catalog.task("cal.r"), c, "new-run",
                                        {{"kind", "encoder"}, {"timeout_s", 3}},
                                        guide::ExecutionOrigin::Gui);
  require(request.options["kind"] == "r" && request.options["timeout_s"] == 3 &&
              request.approval_conditions.size() == 2 &&
              request.parameters == c.parameters,
          "cal kind, original underscored options and structured approvals");
  bool rejected = false;
  try {
    guide::makeExecutionRequest(*catalog.task("config.bench-params"), c,
                                "new-run",
                                {{"values", QJsonObject{{"position_kp", 2}}}},
                                guide::ExecutionOrigin::Cli);
  } catch (const std::exception&) {
    rejected = true;
  }
  require(rejected, "bench parameter group cannot write position group");
  rejected = false;
  try {
    guide::makeExecutionRequest(
        *catalog.task("algorithm.recover"), c, "new-run",
        {{"values", QJsonObject{{"current_bandwidth_hz", 200}}}},
        guide::ExecutionOrigin::Gui);
  } catch (const std::exception&) {
    rejected = true;
  }
  require(rejected, "GUI cannot write algorithm keys");
  request = guide::makeExecutionRequest(
      *catalog.task("algorithm.recover"), c, "new-run",
      {{"values", QJsonObject{{"current_bandwidth_hz", 200}}}},
      guide::ExecutionOrigin::Cli);
  require(request.options["values"].isObject(),
          "expert CLI algorithm values retained");
  for (const auto& id :
       {"algorithm.deadtime", "algorithm.cogging-comparison"}) {
    const auto expected = id == QString("algorithm.deadtime")
                              ? QString("deadtime_comp_v")
                              : QString("cogging_enabled");
    const auto replacement =
        expected == "deadtime_comp_v" ? "cogging_enabled" : "deadtime_comp_v";
    request = guide::makeExecutionRequest(
        *catalog.task(id), c, "new-compensation", {{"key", replacement}},
        guide::ExecutionOrigin::Cli);
    require(request.options["key"] == expected,
            "catalog compensation task must retain its fixed experiment key");
    const auto capture = request.options["comparison_s"].toDouble(8);
    require(capture >= 1 && capture * 4 < request.max_duration_s,
            "four default compensation captures must fit the catalog execution "
            "budget");
  }
}
void readOnlyExecutionBoundary() {
  guide::Catalog catalog;
  require(catalog.loadBuiltIn(), "read-only boundary catalog");
  Board board;
  auto current = context(board);
  const QJsonObject measurementApproval{
      {"approved", true},
      {"source", "external-measurement-fixture"},
      {"version", "v1"},
      {"evidence", QJsonArray{"fixture"}}};
  current.approvals = {{"link.identify.result", measurementApproval},
                       {"encoder.handturn.result", measurementApproval}};
  QTemporaryDir directory;
  for (const auto& id : {"link.identify", "encoder.handturn"}) {
    auto request = guide::makeExecutionRequest(*catalog.task(id), current,
                                               directory.path() + "/" + id, {},
                                               guide::ExecutionOrigin::Gui);
    require(
        guide::executionApprovalError(request, current.parameters).isEmpty(),
        "read-only task must retain measurement approval without requiring "
        "power execution limits");
    if (id == QString("link.identify")) {
      std::atomic_bool cancel{false};
      require(guide::run(request, board, cancel).success,
              "read-only identification still executes");
    }
  }
}
void executionLimits() {
  auto catalog = leafCatalog("config.position-params");
  const auto* task = catalog.task("config.position-params");
  ConfigurationBoard board;
  auto initial = context(Board{});
  initial.firmware.clear();
  initial.parameters = {};
  const auto prepared = guide::inspectTask(*task, initial, board);
  require(prepared.success, "capture execution-limit fixture");
  auto current = prepared.context;
  guide_fixture::approveExecution(current);
  auto approval = current.approvals["power.entry"].toObject();
  auto limits = approval["execution_limits"].toObject();
  auto parameters = limits["parameters"].toObject();
  parameters["position_kp"] = guide_fixture::range("N*m/turn", 0, 1);
  limits["parameters"] = parameters;
  approval["execution_limits"] = limits;
  current.approvals["power.entry"] = approval;
  QTemporaryDir directory;
  auto request = guide::makeExecutionRequest(
      *task, current, directory.path() + "/run",
      {{"values", QJsonObject{{"position_kp", 1.5}}}},
      guide::ExecutionOrigin::Gui);
  request.confirmed = true;
  board.calls.clear();
  std::atomic_bool cancel{false};
  const auto result = guide::run(request, board, cancel);
  require(!result.success && result.message.contains("position_kp"),
          "RAM write exceeding the approved execution range must be rejected");
  for (const auto& call : board.calls)
    require(!call.startsWith("set "),
            "unapproved parameter reached the device");
  for (const auto& field : {"valid", "corrective", "unit", "supply",
                            "measurement", "mechanical", "missing-boundary"}) {
    ConfigurationBoard fixture;
    auto candidate = current;
    if (field == QString("corrective")) {
      fixture.config.position_kp = 2;
      candidate.parameters["position_kp"] = 2;
    }
    auto approved = candidate.approvals["power.entry"].toObject();
    auto boundary = approved["execution_limits"].toObject();
    if (field == QString("unit")) {
      auto ranges = boundary["parameters"].toObject();
      ranges["position_kp"] = guide_fixture::range("A", 0, 1);
      boundary["parameters"] = ranges;
    } else if (field == QString("supply"))
      candidate.supply["current_limit_a"] = 2000;
    else if (field == QString("measurement"))
      candidate.supply.remove("measured_bus_voltage_v");
    else if (field == QString("mechanical"))
      candidate.mechanical["fixture"] = "different-fixture";
    if (field == QString("missing-boundary"))
      approved.remove("execution_limits");
    else
      approved["execution_limits"] = boundary;
    candidate.approvals["power.entry"] = approved;
    QTemporaryDir output;
    guide::Session session(catalog);
    QString error;
    require(session.create(output.path() + "/session", candidate, &error),
            "execution-boundary session fixture");
    auto currentReadback = prepared.readback;
    currentReadback["parameters"] = candidate.parameters;
    session.setReadback(currentReadback);
    QStringList manual;
    for (const auto& value : task->prepare["manual"].toArray())
      manual << value.toString();
    session.confirmPreparation(task->id, manual, prepared.device_conditions);
    auto planned = guide::makeExecutionRequest(
        *task, candidate, output.path() + "/run",
        {{"values", QJsonObject{{"position_kp", .5}}}},
        guide::ExecutionOrigin::Gui);
    planned.confirmed = true;
    const auto observed = guide::run(planned, fixture, cancel);
    const bool valid =
        field == QString("valid") || field == QString("corrective");
    require(observed.success == valid &&
                session.evaluate(task->id).action_permitted == valid,
            "same typed execution boundary must govern Session and executor");
    if (!valid)
      for (const auto& call : fixture.calls)
        require(!call.startsWith("set "),
                "invalid approval boundary sent a write");
  }
}
void firmwareChangedAfterInspection() {
  auto catalog = leafCatalog("config.bench-params");
  const auto* task = catalog.task("config.bench-params");
  for (const auto& phase :
       {"before-execution", "after-initial-info", "build-type",
        "missing-preflight", "missing-build", "unknown-build"}) {
    ConfigurationBoard board;
    auto initial = context(Board{});
    initial.firmware.clear();
    initial.parameters = {};
    const auto prepared = guide::inspectTask(*task, initial, board);
    require(prepared.success, "capture original firmware preflight");
    QTemporaryDir directory;
    auto request = guide::makeExecutionRequest(
        *task, prepared.context, directory.path() + "/run",
        {{"values", QJsonObject{{"current_limit_a", 1}}}},
        guide::ExecutionOrigin::Gui);
    request.confirmed = true;
    if (phase == QString("before-execution"))
      board.revision = "replacement-build";
    else if (phase == QString("build-type"))
      board.buildType = "Release";
    else if (phase == QString("missing-preflight"))
      request.firmware.clear();
    else if (phase == QString("missing-build"))
      board.revision.clear();
    else if (phase == QString("unknown-build"))
      board.revision = "unknown";
    board.calls.clear();
    std::atomic_bool cancel{false};
    const auto result =
        guide::run(request, board, cancel, [&](const QJsonObject&) {
          if (phase == QString("after-initial-info"))
            board.revision = "replacement-build";
        });
    require(!result.success && result.message.contains("固件"),
            "firmware changed after preflight must reject the execution");
    for (const auto& call : board.calls)
      require(!call.startsWith("set ") && call != "save",
              "firmware mismatch must be rejected before any RAM/Flash write");
  }
}
void parameterExecution(bool mismatch) {
  auto catalog = leafCatalog("config.position-params");
  const auto* task = catalog.task("config.position-params");
  Board board;
  board.mismatch = mismatch;
  QTemporaryDir directory;
  guide::Session session(catalog);
  QString error;
  auto c = context(board);
  auto preparation = guide::inspectTask(*task, c, board);
  require(preparation.success, "parameter preflight");
  c = preparation.context;
  require(session.create(directory.path(), c, &error), "parameter session");
  session.setReadback(preparation.readback);
  QStringList manual;
  for (const auto& v : task->prepare["manual"].toArray())
    manual << v.toString();
  session.confirmPreparation(task->id, manual, preparation.device_conditions);
  require(session.evaluate(task->id).action_permitted,
          "same Session permission");
  const auto attempt = session.startAttempt(task->id, {}, &error);
  require(!attempt.isEmpty(), "planned parameter attempt");
  auto request = guide::makeExecutionRequest(
      *task, c, session.attemptDirectory(attempt) + "/run",
      {{"values", QJsonObject{{"position_kp", .123456789}}}},
      guide::ExecutionOrigin::Gui);
  request.confirmed = true;
  std::atomic_bool cancel{false};
  const auto result = guide::run(request, board, cancel);
  require(result.success != mismatch && result.stop_confirmed,
          "real executor verifies float32 write and mismatch");
  require(guide::attachExecution(session, *task, attempt, result, &error),
          qPrintable(error));
  require(session.attempts().last().terminal &&
              session.attempts().last().execution.readback_parameters.contains(
                  "position_kp"),
          "terminal and actual RAM preserved");
  require(session.evaluate(task->id).state ==
              (mismatch ? guide::State::Fail : guide::State::Pass),
          "pass requires actual checks, mismatch fails");
  if (!mismatch) {
    const auto after = guide::inspectTask(*task, session.context(), board);
    require(after.success && session.updateContext(after.context, &error),
            "actual post-write context");
    require(session.attempts().last().context.parameters["position_kp"] == 1 &&
                session.context().parameters["position_kp"] != 1 &&
                session.evaluate(task->id).state == guide::State::Pass,
            "RAM evidence applies to verified post-value; pre-value audit "
            "unchanged");
  }
  require(!board.calls.contains("save"), "RAM task never saves");
  guide::Session reopened(catalog);
  require(reopened.load(directory.path(), &error),
          "sidecars reload without overwriting raw result");
}
void faultStoppedSession() {
  auto catalog = leafCatalog("config.position-params");
  const auto* task = catalog.task("config.position-params");
  ConfigurationBoard board;
  auto c = context(Board{});
  c.parameters = {};
  c.firmware.clear();
  const auto preparation = guide::inspectTask(*task, c, board);
  c = preparation.context;
  QTemporaryDir directory;
  guide::Session session(catalog);
  QString error;
  require(session.create(directory.path(), c, &error), "fault Session");
  for (const auto& state : {QString("fault"), QString("off")}) {
    board.state = "idle";
    session.setReadback(preparation.readback);
    QStringList manual;
    for (const auto& value : task->prepare["manual"].toArray())
      manual << value.toString();
    session.confirmPreparation(task->id, manual, preparation.device_conditions);
    const auto id = session.startAttempt(task->id, {}, &error);
    require(!id.isEmpty(), "fault boundary attempt");
    board.state = state;
    const auto stopped = guide::inspectTask(*task, c, board, true);
    require(stopped.success && stopped.device_conditions.contains("stopped") &&
                !stopped.device_conditions.contains("ready"),
            "actual fault/off stops only");
    guide::ExecutionRecord end;
    end.success = true;
    end.stop_confirmed = true;
    end.boundary = stopped.readback;
    require(session.finishAttempt(id, end, &error) &&
                !session.attempts().last().execution.output_unknown &&
                session.attempts().last().execution.stop_confirmed,
            "public Session retains real fault/off confirmed bridge shutdown");
    session.setReadback(stopped.readback);
    session.confirmPreparation(task->id, manual, stopped.device_conditions);
    require(!session.evaluate(task->id).action_permitted,
            "fault/off never permits automatic new action");
  }
  guide::Session loaded(catalog);
  require(loaded.load(directory.path(), &error) &&
              !loaded.attempts().last().execution.output_unknown,
          "safe fault shutdown not downgraded on load");
  require(!board.calls.contains("clear"), "fault observation never clears");
}
void trajectoryAndParameterOrder() {
  guide::Catalog builtIn;
  require(builtIn.loadBuiltIn(), "trajectory catalog");
  auto task = *builtIn.task("config.position-params");
  task.prepare["device"] =
      QJsonArray{"identity", "parameters", "stopped",
                 "healthy",  "ready",      "trajectory-configured"};
  ConfigurationBoard board;
  auto c = context(Board{});
  c.parameters = {};
  c.firmware.clear();
  auto preparation = guide::inspectTask(task, c, board);
  require(!preparation.success &&
              !preparation.device_conditions.contains("trajectory-configured"),
          "zero trajectory cannot supply dynamic excitation");
  board.config.trajectory_velocity_turns_s = .2f;
  board.config.trajectory_accel_turns_s2 = 1;
  preparation = guide::inspectTask(task, c, board);
  require(preparation.success &&
              preparation.device_conditions.contains("trajectory-configured"),
          "actual positive velocity and acceleration configure trajectory");
  board.config.inertia_kg_m2 = .001f;
  board.config.friction_positive_nm = .02f;
  board.config.friction_negative_nm = .03f;
  board.config.friction_blend_turns_s = .04f;
  board.config.inductance_feedforward_enabled = 1;
  board.config.back_emf_feedforward_enabled = 0;
  const auto movement =
      guide::inspectTask(*builtIn.task("position.small-move"), c, board);
  const QJsonObject expected{{"trajectory_velocity_turns_s", .2},
                             {"trajectory_accel_turns_s2", 1},
                             {"inertia_kg_m2", .001},
                             {"friction_positive_nm", .02},
                             {"friction_negative_nm", .03},
                             {"friction_blend_turns_s", .04},
                             {"inductance_feedforward_enabled", 1},
                             {"back_emf_feedforward_enabled", 0}};
  for (auto it = expected.begin(); it != expected.end(); ++it) {
    const auto value = movement.context.parameters.value(it.key());
    require(movement.success && value.isDouble() &&
                float(value.toDouble()) == float(it.value().toDouble()),
            qPrintable(
                QString("small-move preflight must capture %1").arg(it.key())));
  }
  ConfigurationBoard positionBoard;
  positionBoard.config.position_ki = 1;
  positionBoard.config.position_integral_limit_nm = .1f;
  for (const auto& id : {"position.hold", "position.small-move"}) {
    const auto inspected =
        guide::inspectTask(*builtIn.task(id), c, positionBoard);
    const auto parameters = inspected.context.parameters;
    require(
        inspected.success &&
            parameters["position_integral_limit_nm"].isDouble() &&
            float(parameters["position_integral_limit_nm"].toDouble()) == .1f &&
            float(parameters["position_ki"].toDouble()) == 1,
        qPrintable(QString("%1 preflight must capture effective integral limit")
                       .arg(id)));
  }
  c = preparation.context;
  guide_fixture::approveExecution(c);
  for (const bool increase : {true, false}) {
    QTemporaryDir directory;
    auto request = guide::makeExecutionRequest(
        *builtIn.task("algorithm.recover"), c, directory.path() + "/run",
        {{"values",
          QJsonObject{{"velocity_limit_turns_s", increase ? 1.0 : .5},
                      {"trajectory_velocity_turns_s", increase ? .8 : .2}}}},
        guide::ExecutionOrigin::Cli);
    request.confirmed = true;
    board.calls.clear();
    std::atomic_bool cancel{false};
    const auto result = guide::run(request, board, cancel);
    require(result.success,
            "cross-field RAM writes use real ConfigSet constraints");
    int hard = -1, trajectory = -1;
    for (int i = 0; i < board.calls.size(); ++i) {
      if (board.calls[i].startsWith("set velocity_limit_turns_s ")) hard = i;
      if (board.calls[i].startsWith("set trajectory_velocity_turns_s "))
        trajectory = i;
    }
    require(hard >= 0 && trajectory >= 0 &&
                (increase ? hard < trajectory : trajectory < hard),
            "raise hard limit first, lower hard limit after trajectory");
    c = guide::inspectTask(task, c, board).context;
  }
}
void incompatibleHandturnBudget() {
  guide::Catalog catalog;
  require(catalog.loadBuiltIn(), "budget catalog");
  Board board;
  const auto c = context(board);
  QTemporaryDir directory;
  auto request = guide::makeExecutionRequest(
      *catalog.task("encoder.handturn"), c, directory.path() + "/run",
      {{"handturn_s", 15}}, guide::ExecutionOrigin::Cli);
  request.max_duration_s = 15;
  std::atomic_bool cancel{false};
  const auto result = guide::run(request, board, cancel);
  require(!result.success && board.calls.isEmpty() &&
              !QFileInfo::exists(request.directory),
          "incompatible sampling >= total budget rejected before attempt or "
          "transport");
}
void publicSessionPreservesRawChecks() {
  auto catalog = leafCatalog("link.identify");
  const auto* task = catalog.task("link.identify");
  Board board;
  auto c = context(board);
  auto approval = c.approvals.value("power.entry").toObject();
  approval["max_interval_s"] = .001;
  approval["max_dropped_samples"] = 0;
  approval["events"] = QJsonArray{"begin", "end"};
  c.approvals["link.identify.result"] = approval;
  QTemporaryDir directory;
  guide::Session session(catalog);
  QString error;
  require(session.create(directory.path(), c, &error), "raw session");
  for (const auto status :
       {QString("pending"), QString("fail"), QString("legacy")}) {
    const auto id = session.startAttempt(task->id, {}, &error);
    auto request = guide::makeExecutionRequest(
        *task, c, session.attemptDirectory(id) + "/run", {},
        guide::ExecutionOrigin::Cli);
    std::atomic_bool cancel{false};
    const auto result = guide::run(request, board, cancel);
    require(result.success, "real identify executor fixture");
    const auto path = request.directory + "/result.json";
    auto raw = bench::loadJson(path);
    if (status == "legacy") {
      auto profile = raw["profile"].toObject();
      auto trial = profile["trial"].toObject();
      trial.remove("strict_execution");
      profile["trial"] = trial;
      raw["profile"] = profile;
    } else {
      raw["result"] = status;
      raw["checks"] = QJsonArray{
          QJsonObject{{"name", "external_file_fixture"}, {"status", status}}};
    }
    bench::writeJson(path, raw);
    require(guide::attachExecution(session, *task, id, result, &error),
            "attach external raw file");
    auto text = session.attempts().last().evidence.last();
    text.verdict = "pass";
    text.observed_out_of_limit = false;
    text.source = "imported";
    text.original_source = "device";
    text.provenance = "external-file-fixture";
    text.actual_interval_s = .001;
    text.dropped_samples = 0;
    text.events = {"begin", "end"};
    require(session.appendEvidence(text, &error),
            "direct public Session manual text");
    require(
        session.evaluate(task->id).state ==
            (status == "fail" ? guide::State::Fail
                              : guide::State::PendingEvidence),
        "direct public Session cannot elevate pending/fail/legacy raw checks");
    require(bench::loadJson(path) == raw,
            "evidence never rewrites original raw checks");
  }
  const auto id = session.startAttempt(task->id, {}, &error);
  auto request = guide::makeExecutionRequest(
      *task, c, session.attemptDirectory(id) + "/run", {},
      guide::ExecutionOrigin::Cli);
  std::atomic_bool cancel{false};
  const auto result = guide::run(request, board, cancel);
  require(guide::attachExecution(session, *task, id, result, &error),
          "observed failure fixture");
  const auto originalPath = session.attemptDirectory(id) + "/run/result.json";
  const auto original = bench::loadJson(originalPath);
  for (const auto& field : {"build_revision", "build_type"}) {
    auto changed = original;
    auto info = changed["info"].toObject();
    info[field] = field == QString("build_revision") ? "unknown" : "Release";
    changed["info"] = info;
    bench::writeJson(originalPath, changed);
    require(session.evaluateMeasurement(task->id, task->measurements.first().id)
                    .state == guide::State::PendingEvidence,
            "raw automatic evidence must match captured firmware identity");
  }
  bench::writeJson(originalPath, original);
  require(session.evaluateMeasurement(task->id, task->measurements.first().id)
                  .state == guide::State::Pass,
          "actual captured firmware preserves valid automatic evidence");
  auto record = session.attempts().last().evidence.last();
  record.observed_out_of_limit = true;
  record.verdict = "fail";
  require(session.appendEvidence(record, &error), "observed fail append");
  record.observed_out_of_limit = false;
  record.verdict = "pass";
  require(session.appendEvidence(record, &error) &&
              session.evaluate(task->id).state == guide::State::Fail,
          "observed failure requires new attempt, not replacement text");
}
class CancellationBoard : public Board {
 public:
  bool completeBeforeStop = false;
  bool changeOnCancel = false;
  int calibrationFailure = 0;
  CancellationBoard() { parameters["phase_resistance_ohm"] = .1; }
  bench::Row exchange(const QString& command, int timeout) override {
    if (command == "cal r") {
      calls << command;
      state = "calibration";
      calibrationFailure = 0;
      return {{"ok", true}};
    }
    if (command == "stop") {
      calls << command;
      if (state == "calibration") {
        if (completeBeforeStop) {
          // 在 stop 处理前完成，复现状态采样与命令执行之间的竞态。
          state = "idle";
          parameters["phase_resistance_ohm"] = .2;
        } else {
          calibrationFailure = 2;
          if (changeOnCancel) parameters["phase_resistance_ohm"] = .2;
        }
      }
      state = "idle";
      return {{"ok", true}};
    }
    auto row = Board::exchange(command, timeout);
    if (command == "status") {
      row["pwm"] = state == "calibration";
      row["armed"] = state == "calibration";
      row["cal_failure"] = calibrationFailure;
    }
    return row;
  }
};
void calibrationCancellationEvidence() {
  auto catalog = leafCatalog("algorithm.cal-cancel");
  const auto* task = catalog.task("algorithm.cal-cancel");
  for (const int outcome : {0, 1, 2}) {
    CancellationBoard board;
    board.completeBeforeStop = outcome == 1;
    board.changeOnCancel = outcome == 2;
    auto c = context(board);
    const auto preparation = guide::inspectTask(*task, c, board);
    require(preparation.success, "cancellation preflight");
    c = preparation.context;
    c.approvals["algorithm.cal-cancel.result"] =
        c.approvals.value("protection.entry");
    QTemporaryDir directory;
    guide::Session session(catalog);
    QString error;
    require(session.create(directory.path(), c, &error),
            "cancellation session");
    session.setReadback(preparation.readback);
    QStringList manual;
    for (const auto& value : task->prepare["manual"].toArray())
      manual << value.toString();
    session.confirmPreparation(task->id, manual, preparation.device_conditions);
    const auto attempt = session.startAttempt(task->id, {}, &error);
    require(!attempt.isEmpty(), qPrintable(error));
    auto request = guide::makeExecutionRequest(
        *task, c, session.attemptDirectory(attempt) + "/run", {},
        guide::ExecutionOrigin::Cli);
    request.confirmed = true;
    std::atomic_bool cancel{false};
    const auto result = guide::run(request, board, cancel);
    require(result.stop_confirmed && !result.output_unknown &&
                guide::attachExecution(session, *task, attempt, result, &error),
            "cancellation fixture executes and confirms shutdown");
    const auto path = request.directory + "/result.json";
    const auto raw = bench::loadJson(path);
    const auto boundary = raw["metrics"].toObject()["cal_cancel"].toObject();
    require(boundary["cal_failure"] == (outcome == 1 ? 0 : 2) &&
                float(boundary["resistance_before_ohm"].toDouble()) == .1f &&
                float(boundary["resistance_after_ohm"].toDouble()) ==
                    (outcome == 0 ? .1f : .2f),
            "cancellation result preserves actual reason and RAM readbacks");
    if (outcome == 1) {
      require(result.success && raw["result"] == "pending" &&
                  session.evaluate(task->id).state ==
                      guide::State::PendingEvidence &&
                  !session.conclusion("algorithm").complete,
              "normal completion before stop must remain inconclusive");
      continue;
    }
    if (outcome == 2) {
      require(!result.success && raw["result"] == "fail" &&
                  session.evaluate(task->id).state == guide::State::Fail &&
                  !session.conclusion("algorithm").complete,
              "confirmed cancellation that changes resistance must fail");
      continue;
    }
    require(result.success && raw["result"] == "pass" &&
                session.evaluate(task->id).state == guide::State::Pass &&
                session.conclusion("algorithm").complete,
            "actual cancellation with unchanged resistance passes");
    auto legacy = raw;
    QJsonArray checks;
    for (const auto& value : raw["checks"].toArray()) {
      const auto check = value.toObject();
      if (check["name"] != "cal_cancel_reason" &&
          check["name"] != "cal_cancel_original_resistance")
        checks.append(check);
    }
    legacy["checks"] = checks;
    auto metrics = legacy["metrics"].toObject();
    metrics.remove("cal_cancel");
    legacy["metrics"] = metrics;
    bench::writeJson(path, legacy);
    const auto installed = bench::loadJson(path);
    require(installed == legacy && installed["checks"] != raw["checks"],
            "legacy shutdown-only fixture replaces the original result");
    require(session.evaluate(task->id).state == guide::State::PendingEvidence &&
                !session.conclusion("algorithm").complete,
            "legacy shutdown-only result cannot prove cancellation");
    bench::writeJson(path, raw);
    require(session.evaluate(task->id).state == guide::State::Pass,
            "restoring original verified cancellation preserves its evidence");
  }
}
void currentDirectionEvidence() {
  auto catalog = leafCatalog("current.step", true);
  const auto* task = catalog.task("current.step");
  Board board;
  board.parameters["pwm_hz"] = 20000;
  board.parameters["phase_resistance_ohm"] = .1;
  board.parameters["phase_inductance_h"] = .001;
  board.parameters["direction"] = 1;
  board.parameters["electrical_offset_rad"] = .25;
  board.parameters["iq_slew_a_s"] = 1;
  auto c = context(board);
  auto low_limit = c;
  low_limit.parameters["current_limit_a"] = .05;
  bool exceeded = false;
  try {
    guide::makeExecutionRequest(*task, low_limit, {}, {{"amps", .10}},
                                guide::ExecutionOrigin::Gui, "positive");
  } catch (const std::exception& e) {
    exceeded = QString::fromUtf8(e.what()).contains("0.05");
  }
  require(exceeded, "reject requested step above the current readback before creating an attempt");
  board.parameters["gain_a"] = .01;
  board.parameters["gain_b"] = .02;
  board.parameters["resistance_feedforward_enabled"] = 0;
  board.parameters["deadtime_comp_v"] = .01;
  board.parameters["deadtime_blend_a"] = .1;
  board.parameters["min_duty"] = .02;
  board.parameters["cogging_enabled"] = 1;
  board.parameters["cogging_scale_a"] = .05;
  const auto inspected = guide::inspectTask(*task, c, board);
  const auto sampling = inspected.context.parameters;
  require(
      inspected.success && sampling["gain_a"].isDouble() &&
          sampling["gain_b"].isDouble() &&
          float(sampling["gain_a"].toDouble()) == .01f &&
          float(sampling["gain_b"].toDouble()) == .02f &&
          sampling["resistance_feedforward_enabled"].isDouble() &&
          sampling["resistance_feedforward_enabled"].toDouble() == 0 &&
          sampling["deadtime_comp_v"].isDouble() &&
          sampling["deadtime_blend_a"].isDouble() &&
          float(sampling["deadtime_comp_v"].toDouble()) == .01f &&
          float(sampling["deadtime_blend_a"].toDouble()) == .1f,
      "current-step preflight must capture effective gains, feedforward and "
      "deadtime compensation parameters");
  require(
      inspected.success && float(sampling["min_duty"].toDouble()) == .02f &&
          sampling["cogging_enabled"].toInt() == 1 &&
          float(sampling["cogging_scale_a"].toDouble()) == .05f,
      "current-step preflight must capture the PWM limit and cogging settings");
  c = inspected.context;
  guide_fixture::approveExecution(c);
  c.parameters["pwm_hz"] = 20000;
  auto qualified = c.approvals.value("power.entry").toObject();
  qualified["max_interval_s"] = .01;
  qualified["max_dropped_samples"] = 0;
  qualified["events"] = QJsonArray{"edge"};
  c.approvals["current.step.result"] = qualified;
  QTemporaryDir directory;
  guide::Session session(catalog);
  QString error;
  require(session.create(directory.path(), c, &error), "direction session");
  const auto append = [&](const QString& measurement, double amps,
                          double hold = 2) {
    const auto p = guide::inspectTask(*task, c, board);
    require(p.success, "direction preflight");
    require(session.updateContext(p.context, &error), "direction readback");
    c = p.context;
    session.setReadback(p.readback);
    QStringList manual;
    for (const auto& v : task->prepare["manual"].toArray())
      manual << v.toString();
    session.confirmPreparation(task->id, manual, p.device_conditions);
    const auto id = session.startAttempt(task->id, measurement, &error);
    require(!id.isEmpty(), qPrintable(error));
    const auto run = session.attemptDirectory(id) + "/run";
    QDir().mkpath(run);
    const auto file = run + "/result.json";
    const QString label = amps > 0 ? "iq_positive" : "iq_negative";
    bench::writeJson(
        file,
        {{"stage", "trial"},
         {"source", "device"},
         {"result", "pass"},
         {"info", p.readback["info"]},
         {"trace_actions",
          QJsonObject{
              {label,
               QJsonObject{{"command", "iq " + QString::number(amps)},
                           {"hold_s", hold},
                           {"sample_gaps", 0},
                           {"event_coverage", QJsonObject{{"edge", true}}}}}}},
         {"profile",
          QJsonObject{{"trial", QJsonObject{{"action", "iq-step"},
                                            {"strict_execution", true},
                                            {"execution_limits_checked", true},
                                            {"amps", amps},
                                            {"hold_s", hold},
                                            {"timeout_s", 5}}}}},
         {"metrics", QJsonObject{{label, QJsonObject{{"iq_error_a", 0}}}}},
         {"runtime_parameters", c.parameters},
         {"checks", QJsonArray{QJsonObject{{"name", label + "_tracking"},
                                           {"status", "pass"}}}}});
    guide::ExecutionResult r;
    r.success = true;
    r.stop_confirmed = true;
    r.source = "device";
    const auto trace = run + "/trace.csv";
    bench::writeCsv(trace, {QJsonObject{{"label", label}, {"tick", 0}},
                            QJsonObject{{"label", label}, {"tick", 1}}});
    r.board_uid = c.uid;
    r.parameters = c.parameters;
    r.artifacts = {file, trace};
    r.execution["last_status"] = QJsonObject{
        {"state", "idle"}, {"pwm", 0}, {"armed", 0}, {"zero_active", 0}};
    require(guide::attachExecution(session, *task, id, r, &error),
            qPrintable(error));
    return id;
  };
  const auto baseline = append(task->measurements.first().id, .1);
  require(session.evaluate(task->id).state != guide::State::Pass &&
              !session.conclusion("current").complete,
          "one current sign must not complete current mode");
  append("negative", .1);
  require(session.evaluateMeasurement(task->id, "negative").state !=
              guide::State::Pass,
          "positive raw result must not satisfy negative measurement");
  append("negative", -.1);
  require(session.evaluate(task->id).state == guide::State::Pass,
          "two separate signs complete step task");
  const auto calibrated = session.context();
  for (const auto& key :
       {"phase_resistance_ohm", "phase_inductance_h", "direction",
        "electrical_offset_rad", "iq_slew_a_s", "gain_a", "gain_b",
        "resistance_feedforward_enabled", "deadtime_comp_v", "deadtime_blend_a",
        "min_duty", "cogging_enabled", "cogging_scale_a"}) {
    auto changed = calibrated;
    if (key == QString("resistance_feedforward_enabled") ||
        key == QString("cogging_enabled"))
      changed.parameters[key] = 1 - calibrated.parameters[key].toInt();
    else
      changed.parameters[key] = key == QString("direction")
                                    ? -calibrated.parameters[key].toDouble()
                                    : calibrated.parameters[key].toDouble() * 2;
    require(session.updateContext(changed, &error), "update calibrated value");
    require(
        session.evaluateMeasurement(task->id, "positive").state !=
                guide::State::Pass &&
            session.evaluateMeasurement(task->id, "negative").state !=
                guide::State::Pass &&
            !session.conclusion("current").complete,
        qPrintable(
            QString("changed %1 must invalidate both current-step directions")
                .arg(key)));
    require(session.updateContext(calibrated, &error) &&
                session.evaluate(task->id).state == guide::State::Pass,
            "restoring verified calibration preserves the original evidence");
  }
  for (const auto& key : {"gain_a", "gain_b"}) {
    auto reversed = calibrated;
    reversed.parameters[key] = -calibrated.parameters[key].toDouble();
    require(session.updateContext(reversed, &error) &&
                session.evaluateMeasurement(task->id, "positive").state !=
                    guide::State::Pass &&
                session.evaluateMeasurement(task->id, "negative").state !=
                    guide::State::Pass,
            "reversed current-sampling gain must invalidate both directions");
    require(session.updateContext(calibrated, &error) &&
                session.evaluate(task->id).state == guide::State::Pass,
            "restoring verified gains preserves the original evidence");
  }
  auto approval = c.approvals["power.entry"].toObject();
  approval["comparison_parameter_keys"] = QJsonArray{"current_bandwidth_hz"};
  c.approvals["algorithm.compare.result"] = approval;
  board.parameters["current_bandwidth_hz"] = 200;
  auto candidate = append("positive", .1);
  const auto pair = session.startAttempt("algorithm.compare", "result", &error);
  guide::EvidenceRecord record;
  record.task_id = "algorithm.compare";
  record.measurement_id = "result";
  record.attempt_id = pair;
  record.context = session.context();
  record.utc = QDateTime::currentDateTimeUtc();
  record.source = "imported";
  record.original_source = "device";
  record.provenance = "external-current-analysis-fixture";
  record.verdict = "pass";
  record.stop_confirmed = true;
  record.approval_key = "algorithm.compare.result";
  record.approval_source = approval["source"].toString();
  record.approval_version = approval["version"].toString();
  const auto analysis = session.attemptDirectory(pair) + "/comparison.json";
  bench::writeJson(analysis, {{"source", "external-test-analysis"}});
  record.attachments = {analysis};
  record.related_attempts = {baseline, candidate};
  require(session.appendEvidence(record, &error) &&
              session.evaluate("algorithm.compare").state == guide::State::Pass,
          "matched current excitation permits approved bandwidth comparison");
  for (const auto& input : {QJsonObject{{"amps", .2}, {"hold_s", 2}},
                            QJsonObject{{"amps", -.1}, {"hold_s", 2}},
                            QJsonObject{{"amps", .1}, {"hold_s", 3}}}) {
    const auto amps = input["amps"].toDouble();
    candidate = append(amps > 0 ? "positive" : "negative", amps,
                       input["hold_s"].toDouble());
    require(session.evaluateMeasurement(task->id,
                                        amps > 0 ? "positive" : "negative")
                    .state == guide::State::Pass,
            "each candidate remains a valid independent current experiment");
    record.related_attempts = {baseline, candidate};
    require(session.appendEvidence(record, &error) &&
                session.evaluate("algorithm.compare").state ==
                    guide::State::PendingEvidence,
            "different amplitude/direction/duration is not same excitation");
  }
  candidate = append("positive", .1);
  const auto resultPath =
      session.attemptDirectory(candidate) + "/run/result.json";
  auto raw = bench::loadJson(resultPath);
  auto profile = raw["profile"].toObject();
  auto trial = profile["trial"].toObject();
  trial["timeout_s"] = 20;
  profile["trial"] = trial;
  raw["profile"] = profile;
  bench::writeJson(resultPath, raw);
  record.related_attempts = {baseline, candidate};
  require(session.appendEvidence(record, &error) &&
              session.evaluate("algorithm.compare").state == guide::State::Pass,
          "host timeout budgets do not alter matched excitation");
  auto actions = raw["trace_actions"].toObject();
  auto action = actions["iq_positive"].toObject();
  action["command"] = "iq 0.2";
  actions["iq_positive"] = action;
  raw["trace_actions"] = actions;
  bench::writeJson(resultPath, raw);
  require(session.appendEvidence(record, &error) &&
              session.evaluate("algorithm.compare").state ==
                  guide::State::PendingEvidence,
          "actual trace commands must match even when trial options match");
}
void savedConfigurationVerification() {
  auto catalog = leafCatalog("config.save");
  const auto* task = catalog.task("config.save");
  ConfigurationBoard board;
  auto c = context(Board{});
  c.parameters = {};
  c.firmware.clear();
  c.approvals["config.save.result"] = c.approvals.value("power.entry");
  const auto preparation = guide::inspectTask(*task, c, board);
  require(preparation.success, "save readonly preflight");
  c = preparation.context;
  QTemporaryDir directory;
  guide::Session session(catalog);
  QString error;
  require(session.create(directory.path(), c, &error), "save session");
  session.setReadback(preparation.readback);
  QStringList manual;
  for (const auto& item : task->prepare["manual"].toArray())
    manual << item.toString();
  session.confirmPreparation(task->id, manual, preparation.device_conditions);
  const auto attempt = session.startAttempt(task->id, {}, &error);
  require(!attempt.isEmpty(), "save explicit start");
  auto request = guide::makeExecutionRequest(
      *task, c, session.attemptDirectory(attempt) + "/run", {},
      guide::ExecutionOrigin::Gui);
  request.confirmed = true;
  std::atomic_bool cancel{false};
  const auto execution = guide::run(request, board, cancel);
  require(
      execution.success && board.calls.count("save") == 1 &&
          guide::attachExecution(session, *task, attempt, execution, &error),
      "one save with true full snapshot and pending raw result");
  require(session.evaluate(task->id).state == guide::State::PendingEvidence,
          "save ok alone is pending");
  const auto raw = bench::loadJson(request.directory + "/result.json");
  require(!guide::makeSaveVerificationRequest(session, attempt, false, &error),
          "no pre-reboot confirmation");
  const auto verifyRequest =
      guide::makeSaveVerificationRequest(session, attempt, true, &error);
  require(verifyRequest.has_value(), qPrintable(error));
  const auto sessionBefore =
      bench::loadJson(directory.path() + "/session.json");
  const auto evidenceBefore =
      bench::loadJson(session.attemptDirectory(attempt) + "/evidence.json");
  board.calls.clear();
  auto result = guide::verifySavedConfiguration(*verifyRequest, board);
  require(result.success && result.matched && result.differences.isEmpty(),
          "complete reboot readback matches");
  require(
      bench::loadJson(directory.path() + "/session.json") == sessionBefore &&
          bench::loadJson(session.attemptDirectory(attempt) +
                          "/evidence.json") == evidenceBefore,
      "background read does not mutate Session files");
  for (const auto& call : board.calls)
    require(call == "info" || call == "status" || call.startsWith("get ") ||
                call == "cfg snapshot" || call.startsWith("cfg read "),
            "save verification is strictly read only");
  require(guide::attachSaveVerification(session, result, &error),
          qPrintable(error));
  const auto saveEvaluation = session.evaluate(task->id);
  require(saveEvaluation.state == guide::State::Pass,
          qPrintable("UI verification: " +
                     saveEvaluation.missing_evidence.join(";")));
  for (int change = 0; change < 4; ++change) {
    if (change == 0) board.config.iq_slew_a_s = 3;
    if (change == 1) board.config.encoder_correction[255] = 12;
    if (change == 2) board.config.cogging[0] = 4;
    if (change == 3) board.config.position_kp = 2;
    result = guide::verifySavedConfiguration(*verifyRequest, board);
    require(result.success && !result.matched &&
                !result.differences.isEmpty() &&
                guide::attachSaveVerification(session, result, &error) &&
                session.evaluate(task->id).state == guide::State::Fail,
            "any scalar or either table mismatch fails full verification");
    board.config.position_kp = 1;
    board.config.iq_slew_a_s = 0;
    board.config.encoder_correction[255] = -17;
    board.config.cogging[0] = -27000;
  }
  board.corrupt = true;
  result = guide::verifySavedConfiguration(*verifyRequest, board);
  require(!result.success &&
              guide::attachSaveVerification(session, result, &error) &&
              session.evaluate(task->id).state == guide::State::PendingEvidence,
          "corrupt readback remains pending, never pass");
  board.corrupt = false;
  for (int boundary = 0; boundary < 3; ++boundary) {
    if (boundary == 0) board.uid = "ffeeddccbbaa998877665544";
    if (boundary == 1) board.revision = "other-build";
    if (boundary == 2) board.pwm = true;
    require(!guide::verifySavedConfiguration(*verifyRequest, board).success,
            "UID firmware bridge mismatch blocks verification");
    board.uid = c.uid;
    board.revision = "fixture-build";
    board.pwm = false;
  }
  result = guide::verifySavedConfiguration(*verifyRequest, board);
  require(guide::attachSaveVerification(session, result, &error) &&
              session.evaluate(task->id).state == guide::State::Pass &&
              bench::loadJson(request.directory + "/result.json") == raw,
          "fresh re-verification appends evidence without altering pending raw "
          "result");
  auto altered = session.context();
  altered.parameters["position_kp"] = 2;
  require(session.updateContext(altered, &error) &&
              session.evaluate(task->id).state != guide::State::Pass,
          "saved-state evidence must invalidate after current RAM changes");
  require(session.updateContext(c, &error), "restore tracked RAM context");
  guide::Session reopened(catalog);
  require(reopened.load(directory.path(), &error) &&
              reopened.evaluate(task->id).state == guide::State::Pass,
          "save full verification survives reload");
  c.supply["source"] = "changed";
  require(session.updateContext(c, &error) &&
              !guide::attachSaveVerification(session, result, &error),
          "stale background result cannot attach to changed UI Session");
}
void compensationDurationComparison() {
  auto root = resource("tasks.json");
  QJsonArray selected;
  for (const auto& value : root["tasks"].toArray()) {
    auto task = value.toObject();
    if (!QStringList{"algorithm.deadtime", "algorithm.cogging-comparison",
                     "algorithm.compare"}
             .contains(task["id"].toString()))
      continue;
    task["requires"] = QJsonArray{};
    task["requires_any"] = QJsonArray{};
    if (task["id"] == "algorithm.compare") {
      auto evidence = task["evidence"].toObject();
      evidence["comparison_tasks"] =
          QJsonArray{"algorithm.deadtime", "algorithm.cogging-comparison"};
      task["evidence"] = evidence;
    }
    selected << task;
  }
  root["tasks"] = selected;
  guide::Catalog catalog;
  require(
      catalog.load(resource("guide.json"), resource("components.json"), root),
      "compensation paired-task catalog");
  for (const auto& taskId :
       {"algorithm.deadtime", "algorithm.cogging-comparison"}) {
    const auto* task = catalog.task(taskId);
    ConfigurationBoard board;
    board.config.deadtime_comp_v = .01f;
    board.config.deadtime_blend_a = .1f;
    board.config.cogging_enabled = 1;
    board.config.cogging_scale_a = .01f;
    auto c = context(Board{});
    auto approval = c.approvals["protection.entry"].toObject();
    approval["max_interval_s"] = 3;
    approval["max_dropped_samples"] = 0;
    approval["events"] = QJsonArray{"begin", "end"};
    for (const auto& id :
         {"algorithm.deadtime", "algorithm.cogging-comparison"}) {
      const auto* related = catalog.task(id);
      c.approvals
          [related->criteria["result"].toObject()["approval_key"].toString()] =
          approval;
      const auto prepared = guide::inspectTask(*related, c, board);
      require(prepared.success,
              "collect common compensation parameter readbacks");
      c = prepared.context;
    }
    auto comparisonApproval = approval;
    comparisonApproval["comparison_parameter_keys"] =
        QJsonArray{"current_bandwidth_hz"};
    c.approvals["algorithm.compare.result"] = comparisonApproval;
    QTemporaryDir directory;
    guide::Session session(catalog);
    QString error;
    require(session.create(directory.path(), c, &error),
            "compensation comparison session");
    const auto append = [&](const guide::Task& leaf, int bandwidth,
                            const QJsonObject& overrides) {
      board.config.current_bandwidth_hz = bandwidth;
      const auto prepared = guide::inspectTask(leaf, session.context(), board);
      require(prepared.success, "compensation comparison preflight");
      auto actual = prepared.context;
      guide_fixture::approveExecution(actual);
      require(session.updateContext(actual, &error), "compensation readback");
      session.setReadback(prepared.readback);
      QStringList manual;
      for (const auto& value : leaf.prepare["manual"].toArray())
        manual << value.toString();
      session.confirmPreparation(leaf.id, manual, prepared.device_conditions);
      const auto attempt = session.startAttempt(leaf.id, {}, &error);
      require(!attempt.isEmpty(), qPrintable(error));
      auto options = overrides;
      options["comparison_speed_turns_s"] = .1;
      options["stop_timeout_s"] = 1;
      const auto request = guide::makeExecutionRequest(
          leaf, actual, session.attemptDirectory(attempt) + "/run", options,
          guide::ExecutionOrigin::Cli);
      const double duration = request.options["comparison_s"].toDouble();
      require(
          duration ==
              (overrides.isEmpty() ? 2 : overrides["comparison_s"].toDouble()),
          "public compensation request records the effective default or "
          "explicit duration");
      QDir().mkpath(request.directory);
      // 文件夹具重放合法状态采样结果，不为补偿路径伪造 trace_actions 兜底。
      bench::Rows rows;
      QJsonObject actions;
      for (const bool on : {false, true}) {
        for (const int sign : {1, -1}) {
          const auto label = request.options["key"].toString() +
                             (on ? "_on_" : "_off_") +
                             (sign > 0 ? "forward" : "reverse");
          const int first = int(rows.size());
          const double started = actions.size() * duration;
          for (const double time : {started, started + duration})
            rows << QJsonObject{{"label", label},
                                {"tick", time * 20000},
                                {"state", "position"},
                                {"pwm", 1},
                                {"fresh", 1},
                                {"velocity", sign * .1},
                                {"iq", 0}};
          actions[label] = QJsonObject{
              {"source", "status_poll"},
              {"complete", true},
              {"first_index", first},
              {"last_index", first + 1},
              {"samples", 2},
              {"duration_s", duration},
              {"window_start_s", started},
              {"window_end_s", started + duration},
              {"sample_gaps", 0},
              {"event_coverage", QJsonObject{{"begin", true}, {"end", true}}}};
        }
      }
      auto trial = request.options;
      trial["action"] = "compensation";
      trial["strict_execution"] = true;
      trial["execution_limits_checked"] = true;
      const auto resultPath = request.directory + "/result.json";
      const auto statusPath = request.directory + "/status.csv";
      bench::writeJson(
          resultPath,
          {{"stage", "trial"},
           {"source", "device"},
           {"result", "pass"},
           {"info", prepared.readback["info"]},
           {"profile", QJsonObject{{"trial", trial}}},
           {"runtime_parameters", actual.parameters},
           {"status_actions", actions},
           {"checks",
            QJsonArray{QJsonObject{{"name", "compensation_motion_valid"},
                                   {"status", "pass"}},
                       QJsonObject{{"name", "compensation_pwm_off"},
                                   {"status", "pass"}}}}});
      bench::writeCsv(statusPath, rows);
      guide::ExecutionResult observed;
      observed.success = true;
      observed.stop_confirmed = true;
      observed.source = "device";
      observed.board_uid = actual.uid;
      observed.parameters = actual.parameters;
      observed.artifacts = {resultPath, statusPath};
      observed.execution["last_status"] = board.exchange("status", 500);
      require(
          guide::attachExecution(session, leaf, attempt, observed, &error) &&
              session.evaluate(leaf.id).state == guide::State::Pass,
          "each compensation result is valid independent status-only evidence");
      return attempt;
    };
    const auto baseline = append(*task, 100, {});
    const auto matching = append(*task, 200, {{"comparison_s", 2}});
    const auto pair =
        session.startAttempt("algorithm.compare", "result", &error);
    require(!pair.isEmpty(), "compensation comparison attempt");
    guide::EvidenceRecord record;
    record.task_id = "algorithm.compare";
    record.measurement_id = "result";
    record.attempt_id = pair;
    record.context = session.context();
    record.utc = QDateTime::currentDateTimeUtc();
    record.source = "imported";
    record.original_source = "device";
    record.provenance = "external-compensation-analysis-fixture";
    record.verdict = "pass";
    record.stop_confirmed = true;
    record.approval_key = "algorithm.compare.result";
    record.approval_source = comparisonApproval["source"].toString();
    record.approval_version = comparisonApproval["version"].toString();
    const auto analysis = session.attemptDirectory(pair) + "/comparison.json";
    bench::writeJson(analysis, {{"source", "external-test-analysis"}});
    record.attachments = {analysis};
    record.related_attempts = {baseline, matching};
    require(
        session.appendEvidence(record, &error) &&
            session.evaluate("algorithm.compare").state == guide::State::Pass,
        "default and explicit two-second compensation have matching "
        "excitation");
    const auto shorter = append(*task, 200, {{"comparison_s", 1}});
    record.related_attempts = {baseline, shorter};
    require(session.appendEvidence(record, &error) &&
                session.evaluate("algorithm.compare").state ==
                    guide::State::PendingEvidence,
            "different compensation durations must not qualify as matching "
            "excitation");
    const auto otherId = taskId == QString("algorithm.deadtime")
                             ? "algorithm.cogging-comparison"
                             : "algorithm.deadtime";
    const auto mixed =
        append(*catalog.task(otherId), 200, {{"comparison_s", 2}});
    record.related_attempts = {baseline, mixed};
    require(session.appendEvidence(record, &error) &&
                session.evaluate("algorithm.compare").state ==
                    guide::State::PendingEvidence,
            "different fixed compensation keys must not qualify as the same "
            "action");
  }
}
void comparisonExecution() {
  auto root = resource("tasks.json");
  QJsonArray selected;
  for (const auto& value : root["tasks"].toArray()) {
    auto task = value.toObject();
    if (task["id"] != "config.position-params" &&
        task["id"] != "algorithm.compare")
      continue;
    task["requires"] = QJsonArray{};
    if (task["id"] == "algorithm.compare") {
      auto evidence = task["evidence"].toObject();
      evidence["comparison_tasks"] = QJsonArray{"config.position-params"};
      task["evidence"] = evidence;
    }
    selected << task;
  }
  root["tasks"] = selected;
  guide::Catalog catalog;
  require(
      catalog.load(resource("guide.json"), resource("components.json"), root),
      "public paired-leaf catalog fixture");
  Board board;
  auto c = context(board);
  auto approval = c.approvals["power.entry"].toObject();
  approval["comparison_parameter_keys"] = QJsonArray{"current_bandwidth_hz"};
  c.approvals["algorithm.compare.result"] = approval;
  QTemporaryDir directory;
  guide::Session session(catalog);
  QString error;
  require(session.create(directory.path(), c, &error), "comparison session");
  const auto* leaf = catalog.task("config.position-params");
  QStringList related;
  for (const auto bandwidth : {100, 200}) {
    board.parameters["current_bandwidth_hz"] = bandwidth;
    const auto preparation =
        guide::inspectTask(*leaf, session.context(), board);
    require(preparation.success &&
                session.updateContext(preparation.context, &error),
            "comparison current parameters");
    session.setReadback(preparation.readback);
    QStringList manual;
    for (const auto& key : leaf->prepare["manual"].toArray())
      manual << key.toString();
    session.confirmPreparation(leaf->id, manual, preparation.device_conditions);
    const auto attempt = session.startAttempt(leaf->id, {}, &error);
    require(!attempt.isEmpty(), "paired real leaf starts once");
    auto request = guide::makeExecutionRequest(
        *leaf, session.context(), session.attemptDirectory(attempt) + "/run",
        {{"values", QJsonObject{{"position_kp", 1}}}},
        guide::ExecutionOrigin::Gui);
    request.confirmed = true;
    std::atomic_bool cancel{false};
    const auto result = guide::run(request, board, cancel);
    require(result.success &&
                guide::attachExecution(session, *leaf, attempt, result, &error),
            "paired actual executor and evidence");
    related << attempt;
  }
  const auto* comparison = catalog.task("algorithm.compare");
  const auto attempt = session.startAttempt(comparison->id, "result", &error);
  guide::EvidenceRecord record;
  record.task_id = comparison->id;
  record.measurement_id = "result";
  record.attempt_id = attempt;
  record.context = session.context();
  record.utc = QDateTime::currentDateTimeUtc();
  record.source = "imported";
  record.original_source = "device";
  record.provenance = "external-test-analysis-file";
  record.verdict = "pass";
  record.stop_confirmed = true;
  record.approval_key = "algorithm.compare.result";
  record.approval_source = approval["source"].toString();
  record.approval_version = approval["version"].toString();
  record.related_attempts = related;
  const auto path = session.attemptDirectory(attempt) + "/comparison.json";
  bench::writeJson(path, {{"baseline", related[0]}, {"candidate", related[1]}});
  record.attachments = {path};
  require(session.appendEvidence(record, &error), "paired references append");
  require(session.attempts()
                      .last()
                      .evidence[0]
                      .parameter_diff["current_bandwidth_hz"]
                      .toObject()["baseline"] == 100 &&
              session.attempts()
                      .last()
                      .evidence[0]
                      .parameter_diff["current_bandwidth_hz"]
                      .toObject()["candidate"] == 200 &&
              session.evaluate(comparison->id).state == guide::State::Pass,
          "same-condition baseline/candidate actual parameter diff and leaf "
          "artifacts");
  const auto baselinePath =
      session.attemptDirectory(related[0]) + "/run/result.json";
  const auto candidatePath =
      session.attemptDirectory(related[1]) + "/run/result.json";
  auto baselineRaw = bench::loadJson(baselinePath);
  auto candidateRaw = bench::loadJson(candidatePath);
  auto baselineRuntime = baselineRaw["runtime_parameters"].toObject();
  auto candidateRuntime = candidateRaw["runtime_parameters"].toObject();
  baselineRuntime["iq_slew_a_s"] = 1;
  candidateRuntime["iq_slew_a_s"] = 2;
  baselineRaw["runtime_parameters"] = baselineRuntime;
  candidateRaw["runtime_parameters"] = candidateRuntime;
  bench::writeJson(baselinePath, baselineRaw);
  bench::writeJson(candidatePath, candidateRaw);
  require(session.appendEvidence(record, &error) &&
              session.evaluate(comparison->id).state ==
                  guide::State::PendingEvidence &&
              session.attempts().last().evidence.last().parameter_diff.contains(
                  "iq_slew_a_s"),
          "runtime-only nonresearch differences must be recorded and reject "
          "comparison");
  candidateRuntime["iq_slew_a_s"] = 1;
  candidateRaw["runtime_parameters"] = candidateRuntime;
  bench::writeJson(candidatePath, candidateRaw);
  require(
      session.appendEvidence(record, &error) &&
          session.evaluate(comparison->id).state == guide::State::Pass,
      "matching runtime parameters permit the approved research difference");
  for (const bool missing : {true, false}) {
    auto incomplete = candidateRuntime;
    if (missing)
      incomplete.remove("iq_slew_a_s");
    else
      incomplete["iq_slew_a_s"] = QJsonValue::Null;
    candidateRaw["runtime_parameters"] = incomplete;
    bench::writeJson(candidatePath, candidateRaw);
    require(session.appendEvidence(record, &error) &&
                session.evaluate(comparison->id).state ==
                    guide::State::PendingEvidence,
            "missing or null captured runtime parameters cannot qualify "
            "comparison");
  }
  candidateRaw["runtime_parameters"] = candidateRuntime;
  bench::writeJson(candidatePath, candidateRaw);
  record.related_attempts = {related[0], related[0]};
  require(session.appendEvidence(record, &error) &&
              session.evaluate(comparison->id).state ==
                  guide::State::PendingEvidence,
          "duplicate pair remains pending, not a comparison");
}
void pendingArtifactsAndSampling() {
  auto catalog = leafCatalog("link.identify");
  Board board;
  auto c = context(board);
  const auto* task = catalog.task("link.identify");
  auto approval = c.approvals["power.entry"].toObject();
  approval["max_interval_s"] = .001;
  approval["max_dropped_samples"] = 0;
  approval["events"] = QJsonArray{"begin", "end"};
  c.approvals["link.identify.result"] = approval;
  QTemporaryDir directory;
  guide::Session session(catalog);
  QString error;
  require(session.create(directory.path(), c, &error), "pending session");
  const auto attempt = session.startAttempt(task->id, {}, &error);
  auto request = guide::makeExecutionRequest(
      *task, c, session.attemptDirectory(attempt) + "/run", {},
      guide::ExecutionOrigin::Cli);
  std::atomic_bool cancel{false};
  const auto result = guide::run(request, board, cancel);
  require(result.success, "identify executor success");
  const auto rawPath = request.directory + "/result.json";
  const auto original = bench::loadJson(rawPath);
  require(guide::attachExecution(session, *task, attempt, result, &error),
          "attach real identify");
  require(
      session.evaluate(task->id).state == guide::State::Pass &&
          !session.attempts().last().evidence[0].actual_interval_s &&
          session.attempts().last().evidence[0].events.isEmpty(),
      "successful identity must pass without fabricated sampling or events");
  require(bench::loadJson(rawPath) == original,
          "attach never rewrites original results");
  // 外部文件夹具代表已采集的录波，不伪造自有模块方法返回值。
  const auto next = session.startAttempt(task->id, {}, &error);
  const auto run = session.attemptDirectory(next) + "/run";
  require(QDir().mkpath(run), "external artifact fixture");
  guide::ExecutionResult observed;
  observed.success = true;
  observed.source = "device";
  observed.board_uid = c.uid;
  observed.stop_confirmed = true;
  observed.execution["last_status"] = board.exchange("status", 500);
  observed.parameters = c.parameters;
  auto raw = original;
  raw["trace_actions"] = QJsonObject{
      {"capture", QJsonObject{{"sample_gaps", 0},
                              {"event_coverage",
                               QJsonObject{{"begin", true}, {"end", true}}}}}};
  bench::writeJson(run + "/result.json", raw);
  bench::writeCsv(run + "/trace.csv", {{{"label", "capture"}, {"tick", 0}},
                                       {{"label", "capture"}, {"tick", 1}}});
  observed.artifacts = {run + "/result.json", run + "/trace.csv"};
  require(guide::attachExecution(session, *task, next, observed, &error),
          "actual file sampling attach");
  require(session.attempts().last().evidence[0].actual_interval_s == .001 &&
              session.attempts().last().evidence[0].dropped_samples == 0 &&
              session.evaluateMeasurement(task->id, "result").state ==
                  guide::State::Pass,
          "real CSV maximum interval and observed metadata permit pass");
  const auto legacyAttempt = session.startAttempt(task->id, {}, &error);
  const auto legacyRun = session.attemptDirectory(legacyAttempt) + "/run";
  require(QDir().mkpath(legacyRun), "legacy external result fixture");
  auto legacy = raw;
  auto profile = legacy["profile"].toObject();
  auto trial = profile["trial"].toObject();
  trial.remove("strict_execution");
  profile["trial"] = trial;
  legacy["profile"] = profile;
  bench::writeJson(legacyRun + "/result.json", legacy);
  bench::writeCsv(legacyRun + "/trace.csv",
                  {{{"label", "capture"}, {"tick", 0}},
                   {{"label", "capture"}, {"tick", 1}}});
  observed.artifacts = {legacyRun + "/result.json", legacyRun + "/trace.csv"};
  require(
      guide::attachExecution(session, *task, legacyAttempt, observed, &error),
      "legacy evidence can be retained pending");
  require(session.attempts().last().evidence[0].verdict == "pending",
          "legacy expert result cannot be upgraded to catalog hardware pass");
  // 保存应答即便有 pass 字样，仍不能满足人工重启后的全量读回。
  auto saveCatalog = leafCatalog("config.save");
  const auto* saveTask = saveCatalog.task("config.save");
  auto saveContext = c;
  saveContext.approvals["config.save.result"] = approval;
  guide::Session saveSession(saveCatalog);
  require(saveSession.create(directory.path() + "/save", saveContext, &error),
          "save session");
  const auto savePreparation =
      guide::inspectTask(*saveTask, saveContext, board);
  require(saveSession.updateContext(savePreparation.context, &error),
          "save real readback context");
  saveSession.setReadback(savePreparation.readback);
  QStringList saveManual;
  for (const auto& key : saveTask->prepare["manual"].toArray())
    saveManual << key.toString();
  saveSession.confirmPreparation(saveTask->id, saveManual,
                                 savePreparation.device_conditions);
  const auto saveAttempt = saveSession.startAttempt(saveTask->id, {}, &error);
  require(!saveAttempt.isEmpty(), "authorized save fixture start");
  const auto saveRun = saveSession.attemptDirectory(saveAttempt) + "/run";
  require(QDir().mkpath(saveRun), "save external fixture");
  bench::writeJson(saveRun + "/result.json", original);
  observed.artifacts = {saveRun + "/result.json"};
  require(guide::attachExecution(saveSession, *saveTask, saveAttempt, observed,
                                 &error),
          "save response attach");
  require(saveSession.attempts().last().evidence[0].verdict == "pending" &&
              saveSession.evaluate(saveTask->id).state ==
                  guide::State::PendingEvidence,
          "save-ok never reboot verification");
  const auto foreignAttempt = session.startAttempt(task->id, {}, &error);
  require(
      !guide::attachExecution(session, *task, foreignAttempt, result, &error) &&
          session.attempts().last().terminal,
      "foreign run rejects evidence but preserves terminal first");
}
}  // namespace
int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  try {
    if (argc == 2) {
      const QString name = app.arguments()[1];
      if (name == "--parameters")
        parameterExecution(false);
      else if (name == "--raw-checks")
        publicSessionPreservesRawChecks();
      else if (name == "--fault-stop")
        faultStoppedSession();
      else if (name == "--save")
        savedConfigurationVerification();
      else if (name == "--trajectory")
        trajectoryAndParameterOrder();
      else if (name == "--cal-cancel")
        calibrationCancellationEvidence();
      else if (name == "--comparison-duration")
        compensationDurationComparison();
      else if (name == "--budget")
        incompatibleHandturnBudget();
      else if (name == "--inspection")
        inspectAndContext();
      else if (name == "--status-evidence")
        statusCaptureEvidence();
      else if (name == "--firmware")
        firmwareChangedAfterInspection();
      else if (name == "--limits")
        executionLimits();
      else if (name == "--readonly")
        readOnlyExecutionBoundary();
      else
        bench::fail("unknown workflow test case");
      return 0;
    }
    inspectAndContext();
    statusCaptureEvidence();
    requestMapping();
    firmwareChangedAfterInspection();
    readOnlyExecutionBoundary();
    executionLimits();
    parameterExecution(false);
    parameterExecution(true);
    pendingArtifactsAndSampling();
    faultStoppedSession();
    trajectoryAndParameterOrder();
    calibrationCancellationEvidence();
    incompatibleHandturnBudget();
    publicSessionPreservesRawChecks();
    currentDirectionEvidence();
    savedConfigurationVerification();
    compensationDurationComparison();
    comparisonExecution();
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
  }
}
