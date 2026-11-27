/** @file hardware_guide_confirmation_test.cpp
 *  @brief 通过公开页面和外部模拟证据验证独立确认确实传入共用执行器。
 */
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <atomic>
#include <cstdio>

#include "cli/cli.hpp"
#include "guide_configuration_fixture.hpp"
#include "hardware_guide/hardware_guide_page.hpp"

namespace {
void require(bool ok, const char* text) {
  if (!ok) bench::fail(text);
}
}  // namespace
int main(int argc, char** argv) {
  QApplication app(argc, argv);
  try {
    guide::Catalog catalog;
    require(catalog.loadBuiltIn(), "confirmation catalog");
    ConfigurationBoard board;
    guide::Context initial;
    initial.board_id = "confirmation-fixture";
    initial.pcb_revision = "PCB1_1";
    initial.assembly = {{"motor", "simulation-only"},
                        {"encoder", "simulation-only"}};
    initial.supply = {{"fixture", "simulation-only"}};
    initial.mechanical = {{"fixture", "simulation-only"}};
    const auto inspected = guide::inspectTask(guide::Task{}, initial, board);
    require(inspected.success, "external fixture readback");
    auto context = inspected.context;
    context.simulation = true;
    QTemporaryDir directory;
    const auto attachment = directory.path() + "/model-evidence.json";
    bench::writeJson(attachment, {{"source", "simulation"}});
    const QJsonObject approval{{"approved", true},
                               {"source", "simulation"},
                               {"version", "fixture-v1"},
                               {"evidence", QJsonArray{attachment}},
                               {"minimum", 0},
                               {"maximum", 100},
                               {"max_interval_s", 1},
                               {"max_dropped_samples", 0},
                               {"events", QJsonArray{"edge"}},
                               {"pcb_revision", context.pcb_revision},
                               {"pcb_uuid", catalog.pcb()["pcb_uuid"]}};
    for (const auto& task : catalog.tasks()) {
      for (const auto& key : task.prepare["approval"].toArray())
        context.approvals[key.toString()] = approval;
      for (const auto& m : task.measurements)
        context.approvals
            [task.criteria[m.criterion].toObject()["approval_key"].toString()] =
            approval;
    }
    guide::Session session(catalog);
    QString error;
    require(session.create(directory.path(), context, &error),
            "confirmation session");
    // 外部模型文件只用于模拟会话的前置，绝不作为实板通过证据。
    for (const auto& id :
         {"board.unpowered", "power.first-dcbus", "link.identify"}) {
      const auto* task = catalog.task(id);
      const auto attempt = session.startAttempt(id, {}, &error);
      require(!attempt.isEmpty(), "model prerequisite start");
      guide::ExecutionRecord terminal;
      terminal.success = true;
      terminal.stop_confirmed = true;
      terminal.boundary = {
          {"state", "idle"}, {"pwm", 0}, {"armed", 0}, {"zero_active", 0}};
      if (!task->action.isEmpty()) {
        const auto run = session.attemptDirectory(attempt) + "/run";
        QDir().mkpath(run);
        const auto path = run + "/result.json";
        bench::writeJson(
            path,
            {{"stage", "trial"},
             {"source", "simulation"},
             {"result", "pass"},
             {"profile",
              QJsonObject{
                  {"trial", QJsonObject{{"strict_execution", true},
                                        {"action", task->action["trial"]}}}}},
             {"checks", QJsonArray{QJsonObject{{"name", "model-flow"},
                                               {"status", "pass"}}}}});
        terminal.artifacts = {path};
      }
      require(session.finishAttempt(attempt, terminal, &error),
              "model prerequisite terminal");
      for (const auto& m : task->measurements) {
        guide::EvidenceRecord r;
        r.task_id = id;
        r.measurement_id = m.id;
        r.attempt_id = attempt;
        r.utc = QDateTime::currentDateTimeUtc();
        r.source = "simulation";
        r.context = context;
        r.reading = 1;
        r.unit = m.unit;
        r.approval_key =
            task->criteria[m.criterion].toObject()["approval_key"].toString();
        r.approval_source = "simulation";
        r.approval_version = "fixture-v1";
        r.attachments = {attachment};
        r.actual_interval_s = .001;
        r.dropped_samples = 0;
        r.events = {"edge"};
        r.stop_confirmed = true;
        r.verdict = "pass";
        require(session.appendEvidence(r, &error),
                "model prerequisite evidence");
      }
      require(session.evaluate(id).state == guide::State::Pass,
              qPrintable(error));
    }
    HardwareGuidePage page;
    require(page.openSession(directory.path(), &error),
            "open model GUI session");
    page.setConnection(true, true);
    require(page.selectTask("config.bench-params"),
            "select GUI parameter leaf");
    QObject::connect(
        &page, &HardwareGuidePage::preparationRequested, &page,
        [&](const guide::Task& task, const guide::Context& current) {
          auto model = inspected;
          model.context = current;
          model.readback["source"] = "simulation";
          page.applyPreparation(task.id, model);
        });
    int sent = 0;
    QJsonObject last_values;
    QObject::connect(
        &page, &HardwareGuidePage::executionRequested, &page,
        [&](const guide::ExecutionRequest& request, const QString& attempt) {
          ++sent;
          last_values = request.options.value("values").toObject();
          require(request.confirmed, "GUI dropped independent confirmation");
          std::atomic_bool cancel{false};
          const auto result = guide::simulate(request, cancel);
          require(result.success && result.stop_confirmed &&
                      result.source == "simulation",
                  "GUI request rejected by common executor");
          require(page.completeExecution(attempt, result, &error),
                  qPrintable(error));
        });
    require(page.requestPreparation(true, &error), qPrintable(error));
    require(
        page.requestExecution(
            {{"values", QJsonObject{{"current_limit_a",
                                     context.parameters["current_limit_a"]}}}},
            true, &error),
        qPrintable(error));
    require(
        sent == 1 && !page.session()->conclusion("acceptance").hardware_pass,
        "GUI must emit one task and never upgrade simulation to hardware");
    auto* purpose = page.findChild<QComboBox*>("guidePurpose");
    purpose->setCurrentIndex(purpose->findData("swap"));
    require(
        page.selectTask("config.bench-params") &&
            page.requestPreparation(true, &error) &&
            page.session()->evaluate("config.bench-params").action_permitted,
        "simulation has otherwise valid preparation for a new parameter task");
    const auto beforeSwap = page.session()->attempts().size();
    require(
        !page.requestExecution(
            {{"values", QJsonObject{{"current_limit_a",
                                     context.parameters["current_limit_a"]}}}},
            true, &error) &&
            page.session()->attempts().size() == beforeSwap && sent == 1 &&
            !page.findChild<QPushButton*>("guideExecute")->isEnabled(),
        "simulation swap admission blocks before creating any attempt");
    purpose->setCurrentIndex(purpose->findData("bringup"));
    for (const auto& taskId : {"algorithm.rate", "algorithm.deadtime"}) {
      require(page.selectTask(taskId), "select CLI-only task");
      require(page.requestPreparation(true, &error),
              "prepare CLI-only task readback");
      const auto attempts = page.session()->attempts().size();
      error.clear();
      require(
          !page.requestExecution({}, true, &error) && error.contains("CLI") &&
              page.session()->attempts().size() == attempts &&
              !page.session()->outputUnknown(),
          "CLI-only GUI actions must be rejected before creating an attempt");
      require(!page.findChild<QPushButton*>("guideExecute")->isEnabled() &&
                  page.findChild<QLabel*>("guideEvaluation")
                      ->text()
                      .contains("CLI"),
              "CLI-only task controls stay disabled with an explicit CLI hint");
    }
    auto* position_kp = page.findChild<QLineEdit*>("guideRam-position_kp");
    auto* current_limit = page.findChild<QLineEdit*>("guideRam-current_limit_a");
    auto* action_confirm =
        page.findChild<QCheckBox*>("guideActionConfirmation");
    auto* execute_btn = page.findChild<QPushButton*>("guideExecute");
    require(position_kp && current_limit && action_confirm && execute_btn,
            "missing RAM parameter or confirmation controls");
    require(page.selectTask("config.position-params"),
            "select position parameter task");
    position_kp->setText("2.5");
    require(page.selectTask("config.bench-params") &&
                !position_kp->isEnabled() && position_kp->text() == "2.5" &&
                current_limit->isEnabled(),
            "switching back to bench params must disable position draft while retaining text");
    current_limit->setText(
        QString::number(context.parameters["current_limit_a"].toDouble()));
    require(page.requestPreparation(true, &error), qPrintable(error));
    action_confirm->setChecked(true);
    require(execute_btn->isEnabled(),
            "execute button must be enabled after bench parameter preparation");
    execute_btn->click();
    require(sent == 2 && last_values.contains("current_limit_a") &&
                !last_values.contains("position_kp"),
            "parameter execution must exclude disabled drafts from other tasks");
    require(page.selectTask("config.position-params") &&
                position_kp->text() == "2.5",
            "position parameter draft must remain intact after bench execution");
    return 0;
  } catch (const std::exception& failure) {
    std::fprintf(stderr, "%s\n", failure.what());
    return 1;
  }
}
