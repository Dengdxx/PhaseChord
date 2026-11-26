/** @file guide_commands_test.cpp
 *  @brief 通过真实目录 CLI/Session/执行器与外部设备验证单项准入。
 */
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <atomic>
#include <cstdio>

#include "../hardware_guide/guide_approval_fixture.hpp"
#include "../hardware_guide/guide_configuration_fixture.hpp"
#include "cli/cli.hpp"
#include "hardware_guide/guide_workflow.hpp"

namespace {
void require(bool condition, const char* message) {
  if (!condition) bench::fail(message);
}
QString encoded(const QJsonObject& object) {
  return QString::fromUtf8(
      QJsonDocument(object).toJson(QJsonDocument::Compact));
}
QString encoded(const QJsonArray& array) {
  return QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact));
}
class Board : public bench::Console {
 public:
  QStringList calls;
  QString uid = "00112233445566778899aabb";
  QString revision = "manual-test-build";
  QString state = "idle";
  bench::Row parameters{
      {"bus_voltage_v", 24},
      {"current_limit_a", 2},
      {"trip_current_a", 4},
      {"pole_pairs", 7},
      {"calibration_voltage_v", 1},
      {"calibration_current_a", 1},
      {"calibration_resistance_target_a", 0},
      {"calibration_resistance_max_beta_ratio", double(float(.15))},
      {"calibration_settle_s", double(float(.1))},
      {"calibration_speed_turns_s", .5},
      {"torque_constant_nm_per_a", double(float(.1))},
      {"torque_limit_nm", double(float(.1))},
      {"velocity_limit_turns_s", .5},
      {"position_kp", 1},
      {"pwm_hz", 20000}};
  void open(const QString&) override { calls << "open"; }
  bench::Row exchange(const QString& command, int) override {
    calls << command;
    if (command == "info") {
      bench::Row info{{"ok", true}, {"board_uid", uid}, {"fw", 4}};
      if (!revision.isEmpty()) info["build_revision"] = revision;
      return info;
    }
    if (command == "status")
      return {{"ok", true},
              {"state", state},
              {"pwm", 0},
              {"armed", 0},
              {"zero_active", 0},
              {"fresh", true},
              {"config_error", false},
              {"fault", 0},
              {"board_fault", 0}};
    if (command.startsWith("get "))
      return {{"ok", true}, {"value", parameters[command.mid(4)]}};
    if (command.startsWith("ready "))
      return {{"ok", true}, {"ready", true}, {"reason", "ready"}};
    bench::fail("unexpected side effect: " + command);
  }
};
guide::Context context(const guide::Catalog& catalog, const Board& board,
                       bool simulation) {
  guide::Context c;
  c.simulation = simulation;
  c.board_id = "external-test-board";
  c.uid = board.uid;
  c.firmware = "manual-test-build";
  c.pcb_revision = "engineering-test-only";
  c.assembly = {{"motor", "external-fixture"}};
  c.supply = {{"source", "external-fixture"}};
  c.mechanical = {{"fixture", "external-test-only"}};
  c.parameters = board.parameters;
  // 仅演练/外部假设备测试条件，不是实板阈值或测点验收。
  QJsonObject approval{{"approved", true},
                       {"source", "external-test-fixture"},
                       {"version", "test-v1"},
                       {"evidence", QJsonArray{"fixture-approval"}},
                       {"minimum", 0},
                       {"maximum", 2},
                       {"max_interval_s", .001},
                       {"max_dropped_samples", 0},
                       {"events", QJsonArray{"begin", "end"}}};
  for (const auto& task : catalog.tasks()) {
    for (const auto& criterion : task.criteria)
      c.approvals[criterion.toObject()["approval_key"].toString()] = approval;
    for (const auto& key : task.prepare["approval"].toArray())
      c.approvals[key.toString()] = approval;
  }
  auto pcb = approval;
  pcb["pcb_uuid"] = catalog.pcb()["pcb_uuid"];
  pcb["pcb_revision"] = c.pcb_revision;
  c.approvals["pcb.verification"] = pcb;
  guide_fixture::approveExecution(c);
  return c;
}
void offlineAndRejections(const guide::Catalog& catalog) {
  QTemporaryDir directory;
  const auto current = QDir::currentPath();
  require(QDir::setCurrent(directory.path()), "offline cwd");
  Board board;
  require(bench::runCli({"task", "plan", "pwm.single-duty"}, board) == 0 &&
              board.calls.isEmpty(),
          "plan requires no port/out/session and performs no IO");
  require(QDir(directory.path())
              .entryList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot)
              .isEmpty(),
          "default plan creates no files");
  require(QDir::setCurrent(current), "restore cwd");
  const auto sessionPath = directory.path() + "/session";
  auto c = context(catalog, board, false);
  c.approvals = {};
  require(bench::runCli({"task", "create", "--session", sessionPath,
                         "--context", encoded(guide::contextJson(c))},
                        board) == 0,
          "create explicit real session");
  const auto before = bench::loadJson(sessionPath + "/session.json");
  auto different = guide::contextJson(c);
  different["firmware"] = "different-build";
  require(bench::runCli({"task", "plan", "pwm.single-duty", "--session",
                         sessionPath, "--context", encoded(different)},
                        board) == 0,
          "plan can display proposed context without mutation");
  require(bench::loadJson(sessionPath + "/session.json") == before &&
              board.calls.isEmpty(),
          "plan session/context remains read-only");
  require(bench::runCli({"task", "plan", "pwm.single-duty", "--session",
                         sessionPath, "--port", "external-fixture"},
                        board) == 0,
          "explicit plan port preflight");
  for (const auto& call : board.calls)
    require(call == "open" || call == "info" || call == "status" ||
                call.startsWith("get ") || call.startsWith("ready "),
            "preflight only read commands");
  board.calls.clear();
  require(bench::runCli({"task", "run", "pwm.single-duty", "--session",
                         sessionPath, "--port", "external-fixture"},
                        board) == 2 &&
              board.calls.isEmpty(),
          "independent confirmation required before transport");
  require(
      bench::runCli({"task", "run", "pwm.single-duty", "--session", sessionPath,
                     "--port", "external-fixture", "--confirm"},
                    board) == 1,
      "ready device cannot bypass catalog dependencies, approvals or manual "
      "preparation");
  require(bench::loadJson(sessionPath + "/session.json")["attempts"]
              .toArray()
              .isEmpty(),
          "denied run creates no attempt");
  require(
      bench::runCli({"task", "run", "pwm.single-duty", "--session", sessionPath,
                     "--approval-source", "expert", "--confirm"},
                    board) == 2,
      "expert approval-source incompatible with directory command");
  require(bench::runCli({"task", "run", "pwm.single-duty", "--session",
                         sessionPath, "--simulate", "--confirm"},
                        board) == 2,
          "cannot simulate real session in place");
  // 原始中断受控 attempt 通过公开小目录夹具持久化；CLI 用内置真目录重新加载。
  auto root = bench::loadJson(":/guide-data/tasks.json");
  auto source = root["tasks"].toArray();
  QJsonArray selected;
  for (const auto& value : source) {
    auto task = value.toObject();
    if (task["id"] != "pwm.single-duty") continue;
    task["requires"] = QJsonArray{};
    selected << task;
  }
  root["tasks"] = selected;
  guide::Catalog interruptedCatalog;
  require(interruptedCatalog.load(
              bench::loadJson(":/guide-data/guide.json"),
              bench::loadJson(":/guide-data/components.json"), root),
          "public interrupted catalog fixture");
  c = context(catalog, board, false);
  const auto unknownPath = directory.path() + "/unknown";
  guide::Session interrupted(interruptedCatalog);
  QString error;
  require(interrupted.create(unknownPath, c, &error), "interrupted session");
  const auto* task = interruptedCatalog.task("pwm.single-duty");
  const auto preparation = guide::inspectTask(*task, c, board);
  interrupted.setReadback(preparation.readback);
  QStringList manual;
  for (const auto& key : task->prepare["manual"].toArray())
    manual << key.toString();
  interrupted.confirmPreparation(task->id, manual,
                                 preparation.device_conditions);
  require(!interrupted.startAttempt(task->id, {}, &error).isEmpty(),
          "persist controlled start without terminal");
  board.calls.clear();
  require(
      bench::runCli({"task", "run", "pwm.single-duty", "--session", unknownPath,
                     "--port", "external-fixture", "--confirm", "--manual",
                     encoded(task->prepare["manual"].toArray())},
                    board) == 1,
      "unknown refuses new action despite fresh port");
  require(bench::runCli({"task", "recover", "--session", unknownPath, "--port",
                         "external-fixture"},
                        board) == 0,
          "recover only fresh readback by default");
  guide::Session stillUnknown(catalog);
  require(stillUnknown.load(unknownPath, &error) &&
              stillUnknown.evaluate(task->id).state == guide::State::Unknown,
          "no auto recovery without human selection");
  board.parameters["position_kp"] = 2;
  board.revision = "new-fixture-build";
  board.state = "fault";
  require(bench::runCli({"task", "recover", "--session", unknownPath, "--port",
                         "external-fixture", "--acknowledge"},
                        board) == 0,
          "manual recovery accepts actual changes even fault is confirmed off");
  guide::Session recovered(catalog);
  require(
      recovered.load(unknownPath, &error) &&
          recovered.context().parameters["position_kp"] == 2 &&
          recovered.context().firmware == board.revision &&
          !recovered.attempts().last().terminal &&
          recovered.attempts().last().context.parameters["position_kp"] == 1,
      "CLI recovery preserves old attempt and adopts real observed values");
  require(!recovered.evaluate(task->id).action_permitted,
          "fault recovery does not permit output or clear");
  for (const auto& call : board.calls)
    require(call == "open" || call == "info" || call == "status" ||
                call.startsWith("get ") || call.startsWith("ready "),
            "unknown/recovery never clear or resend");
}
void cliSavedConfiguration(const guide::Catalog& builtIn) {
  auto root = bench::loadJson(":/guide-data/tasks.json");
  QJsonArray selected;
  for (const auto& value : root["tasks"].toArray()) {
    auto task = value.toObject();
    if (task["id"] != "config.save") continue;
    task["requires"] = QJsonArray{};
    task["requires_any"] = QJsonArray{};
    selected << task;
  }
  root["tasks"] = selected;
  guide::Catalog catalog;
  require(catalog.load(bench::loadJson(":/guide-data/guide.json"),
                       bench::loadJson(":/guide-data/components.json"), root),
          "CLI save leaf fixture");
  ConfigurationBoard board;
  auto c = context(builtIn, Board{}, false);
  c.parameters = {};
  c.firmware.clear();
  const auto* task = catalog.task("config.save");
  const auto preparation = guide::inspectTask(*task, c, board);
  require(preparation.success, "CLI save actual preflight");
  c = preparation.context;
  guide_fixture::approveExecution(c);
  QTemporaryDir directory;
  guide::Session session(catalog);
  QString error;
  require(session.create(directory.path(), c, &error), "CLI save create");
  session.setReadback(preparation.readback);
  QStringList manual;
  for (const auto& value : task->prepare["manual"].toArray())
    manual << value.toString();
  session.confirmPreparation(task->id, manual, preparation.device_conditions);
  const auto id = session.startAttempt(task->id, {}, &error);
  require(!id.isEmpty(), "CLI save start");
  auto request = guide::makeExecutionRequest(
      *task, c, session.attemptDirectory(id) + "/run", {},
      guide::ExecutionOrigin::Cli);
  request.confirmed = true;
  std::atomic_bool cancel{false};
  const auto execution = guide::run(request, board, cancel);
  require(execution.success &&
              guide::attachExecution(session, *task, id, execution, &error),
          "CLI save execution");
  const auto original = bench::loadJson(request.directory + "/result.json");
  board.calls.clear();
  QStringList command{"task",           "verify-save",     "--session",
                      directory.path(), "--attempt",       id,
                      "--port",         "external-fixture"};
  require(bench::runCli(command, board) == 2 && board.calls.isEmpty(),
          "CLI verify requires explicit AFTER reboot confirmation before "
          "opening port");
  command << "--confirm-reboot";
  require(bench::runCli(command, board) == 0,
          "CLI true full readback verification");
  guide::Session after(builtIn);
  require(after.load(directory.path(), &error) &&
              after.evaluateMeasurement(task->id, "result").state ==
                  guide::State::Pass,
          "CLI attaches complete verification through real Session");
  board.config.encoder_correction[255] = 4;
  require(bench::runCli(command, board) == 1, "CLI table mismatch fails");
  board.config.encoder_correction[255] = -17;
  board.corrupt = true;
  require(bench::runCli(command, board) == 1,
          "CLI corrupted full readback pending");
  board.corrupt = false;
  for (const auto& call : board.calls)
    require(call == "open" || call == "info" || call == "status" ||
                call.startsWith("get ") || call == "cfg snapshot" ||
                call.startsWith("cfg read "),
            "CLI verify never saves restarts clears or moves");
  require(bench::loadJson(request.directory + "/result.json") == original,
          "CLI original pending result immutable");
}
void manualSimulationAndRetest(const guide::Catalog& catalog) {
  QTemporaryDir directory;
  Board board;
  auto c = context(catalog, board, true);
  const auto path = directory.path() + "/simulation";
  const auto attachment = directory.path() + "/external.csv";
  bench::writeCsv(attachment, {{{"t_s", 0}, {"reading", 1}}});
  require(bench::runCli({"task", "create", "--session", path, "--context",
                         encoded(guide::contextJson(c))},
                        board) == 0,
          "explicit simulation session");
  for (const auto& id : {"board.unpowered", "power.first-dcbus"}) {
    const auto* task = catalog.task(id);
    for (const auto& measurement : task->measurements) {
      const QJsonObject record{{"source", "simulation"},
                               {"verdict", "pass"},
                               {"instrument", "external-fixture"},
                               {"probe", "external-fixture"},
                               {"point", measurement.scene},
                               {"reference", "external-fixture"},
                               {"reading", 1},
                               {"unit", measurement.unit},
                               {"stop_confirmed", true},
                               {"attachments", QJsonArray{attachment}}};
      require(bench::runCli({"task", "record", task->id, measurement.id,
                             "--session", path, "--record", encoded(record)},
                            board) == 0,
              "manual record each simulation prerequisite");
    }
  }
  QString error;
  guide::Session ready(catalog);
  require(ready.load(path, &error) &&
              ready.evaluate("power.first-dcbus").state == guide::State::Pass,
          "all simulation readings pass only simulation evidence");
  require(!ready.conclusion("current").hardware_pass,
          "simulation is never hardware pass");
  const auto manual =
      encoded(catalog.task("link.identify")->prepare["manual"].toArray());
  require(bench::runCli({"task", "run", "link.identify", "--session", path,
                         "--simulate", "--confirm", "--manual", manual},
                        board) == 0,
          "single simulate executes and attaches pending result");
  guide::Session after(catalog);
  require(after.load(path, &error), "reload simulation run");
  const auto attempt = after.attempts().last();
  require(
      attempt.task_id == "link.identify" && attempt.terminal &&
          attempt.execution.success &&
          QFileInfo(after.attemptDirectory(attempt.id) + "/run/result.json")
              .isFile() &&
          after.evaluate("link.identify").state ==
              guide::State::PendingEvidence,
      "success/pending remain distinct with run directory and real terminal");
  require(bench::runCli({"task",
                         "record",
                         "link.identify",
                         "result",
                         "--session",
                         path,
                         "--attempt",
                         attempt.id,
                         "--source",
                         "simulation",
                         "--verdict",
                         "pass",
                         "--stop-confirmed",
                         "--attachment",
                         attachment,
                         "--interval-s",
                         "0.001",
                         "--dropped-samples",
                         "0",
                         "--events",
                         encoded(QJsonArray{"begin", "end"})},
                        board) == 2,
          "manual pass cannot upgrade pending software-only automatic checks "
          "or save verification");
  c.parameters["position_kp"] = 2;
  require(bench::runCli({"task", "run", "link.identify", "--session", path,
                         "--context", encoded(guide::contextJson(c)),
                         "--simulate", "--confirm", "--manual", manual},
                        board) == 0,
          "append candidate simulation without overwriting baseline");
  guide::Session candidate(catalog);
  require(candidate.load(path, &error), "reload candidate");
  const auto candidateId = candidate.attempts().last().id;
  require(
      bench::runCli({"task", "record", "algorithm.compare", "result",
                     "--session", path, "--source", "simulation", "--verdict",
                     "pass", "--stop-confirmed", "--attachment", attachment,
                     "--related", encoded(QJsonArray{attempt.id, candidateId})},
                    board) == 0,
      "CLI explicit ordered baseline/candidate references");
  guide::Session paired(catalog);
  require(paired.load(path, &error) &&
              paired.attempts().last().evidence[0].related_attempts ==
                  QStringList{attempt.id, candidateId} &&
              paired.attempts()
                      .last()
                      .evidence[0]
                      .parameter_diff["position_kp"]
                      .toObject()["baseline"] == 1 &&
              paired.attempts()
                      .last()
                      .evidence[0]
                      .parameter_diff["position_kp"]
                      .toObject()["candidate"] == 2 &&
              paired.evaluate("algorithm.compare").state != guide::State::Pass,
          "pair links actual diff but pending/wrong leaf cannot be promoted");
  const auto count = paired.attempts().size();
  require(bench::runCli({"task", "record", "board.unpowered", "result",
                         "--session", path, "--source", "simulation",
                         "--verdict", "fail", "--attachment", attachment},
                        board) == 0,
          "retest appends latest failure");
  guide::Session retried(catalog);
  require(retried.load(path, &error) &&
              retried.attempts().size() == count + 1 &&
              retried.evaluate("board.unpowered").state == guide::State::Fail,
          "latest retest failure cannot be hidden by original pass");
  require(board.calls.isEmpty(),
          "simulation and manual recording never touch device");
}
}  // namespace
int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  try {
    guide::Catalog catalog;
    require(catalog.loadBuiltIn(), "real built-in catalog");
    if (argc == 2) {
      const QString name = app.arguments()[1];
      if (name == "--save")
        cliSavedConfiguration(catalog);
      else if (name == "--recovery")
        offlineAndRejections(catalog);
      else
        bench::fail("unknown guide CLI test case");
      return 0;
    }
    offlineAndRejections(catalog);
    cliSavedConfiguration(catalog);
    manualSimulationAndRetest(catalog);
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
  }
}
