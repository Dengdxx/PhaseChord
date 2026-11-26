/** @file hardware_guide_recovery_test.cpp
 *  @brief 通过主窗口公开控件验证恢复后的调试可用性，不连接真实板卡。
 */
#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QLineEdit>
#include <QTemporaryDir>
#include <cstdio>
#include <cstdlib>

// 主窗口尚未独立成可链接模块；复用实际实现并重命名入口，不增加生产测试接口。
#define main phasechord_application_entry
#include "../../src/main.cpp"
#undef main

namespace {
void RequireRecovery(bool value, const char* message) {
  if (!value) {
    std::fprintf(stderr, "%s\n", message);
    std::exit(1);
  }
}
QJsonObject ResourceRecovery(const QString& name) {
  QFile file(":/guide-data/" + name);
  RequireRecovery(file.open(QIODevice::ReadOnly), "open recovery catalog");
  return QJsonDocument::fromJson(file.readAll()).object();
}
}  // namespace
int main(int argc, char** argv) {
  QApplication app(argc, argv);
  QTemporaryDir root;
  QSettings settings(root.path() + "/settings.ini", QSettings::IniFormat);
  Workbench window(SerialSession::Source::Calibrated, settings);
  window.session().refresh();
  QElapsedTimer timer;
  timer.start();
  do {
    app.processEvents();
  } while (window.session().busy() && timer.elapsed() < 2000);
  RequireRecovery(!window.session().busy(),
                  "initial simulated diagnosis completes");
  auto* panel = window.findChild<CommissioningPanel*>();
  auto* page = window.findChild<HardwareGuidePage*>();
  RequireRecovery(panel && page,
                  "actual workbench contains both public modules");
  panel->findChild<QLineEdit*>("commissioningAssembly")
      ->setText("recovery-test");
  panel->findChild<QLineEdit*>("commissioningDirectory")->setText(root.path());
  auto* start = panel->findChild<QPushButton*>("primary");
  RequireRecovery(start && start->isEnabled(),
                  "commissioning initially available");

  guide::Context context;
  context.simulation = true;
  context.board_id = "external-recovery-fixture";
  context.uid = "00112233445566778899aabb";
  context.firmware = "manual-recovery-fixture";
  context.pcb_revision = "fixture-pcb";
  context.assembly = {{"motor", "fixture"}};
  context.supply = {{"source", "fixture"}};
  context.mechanical = {{"fixture", "phases-open"}};
  for (const auto& key : QStringList{
           "bus_voltage_v", "current_limit_a", "trip_current_a", "pole_pairs",
           "calibration_voltage_v", "calibration_current_a",
           "calibration_resistance_target_a",
           "calibration_resistance_max_beta_ratio", "calibration_settle_s",
           "calibration_speed_turns_s", "torque_constant_nm_per_a",
           "torque_limit_nm", "velocity_limit_turns_s", "position_kp"})
    context.parameters[key] = 1;
  context.parameters["bus_voltage_v"] = 24;
  context.parameters["current_limit_a"] = 2;
  context.parameters["trip_current_a"] = 4;
  context.parameters["pwm_hz"] = 20000;
  const QJsonObject approval{{"approved", true},
                             {"source", "external-fixture"},
                             {"version", "test-only"},
                             {"evidence", QJsonArray{"fixture"}}};
  context.approvals = {{"power.entry", approval},
                       {"protection.entry", approval}};
  auto data = ResourceRecovery("tasks.json");
  QJsonArray tasks;
  for (const auto& value : data["tasks"].toArray()) {
    auto task = value.toObject();
    if (task["id"] != "pwm.single-duty") continue;
    // 夹具只构造已发生的中断，不伪造板卡前置或发送输出命令。
    task["requires"] = QJsonArray{};
    tasks.append(task);
  }
  data["tasks"] = tasks;
  guide::Catalog catalog;
  RequireRecovery(catalog.load(ResourceRecovery("guide.json"),
                               ResourceRecovery("components.json"), data),
                  "load interrupted execution fixture");
  guide::Session session(catalog);
  QString error;
  const auto directory = root.path() + "/session";
  RequireRecovery(session.create(directory, context, &error),
                  "create interrupted session");
  session.setReadback({{"uid", context.uid},
                       {"firmware", context.firmware},
                       {"parameters", context.parameters},
                       {"state", "idle"},
                       {"pwm", 0},
                       {"armed", 0},
                       {"zero_active", 0},
                       {"healthy", true},
                       {"ready", true},
                       {"source", "simulation"}});
  QStringList manual;
  for (const auto& value :
       catalog.task("pwm.single-duty")->prepare["manual"].toArray())
    manual << value.toString();
  session.confirmPreparation(
      "pwm.single-duty", manual,
      {"identity", "parameters", "ready", "stopped", "healthy"});
  const auto attempt = session.startAttempt("pwm.single-duty", {}, &error);
  RequireRecovery(!attempt.isEmpty(), "plan interrupted PWM attempt");
  guide::ExecutionRecord interrupted;
  interrupted.output_unknown = true;
  RequireRecovery(session.finishAttempt(attempt, interrupted, &error),
                  "persist unknown output");
  RequireRecovery(page->openSession(directory, &error),
                  "open actual unknown execution in GUI");
  window.showHardwareGuide(false);
  RequireRecovery(!start->isEnabled(), "unknown output disables commissioning");
  guide::Session alternative(catalog);
  const auto alternativeDirectory = root.path() + "/same-board-alternative";
  RequireRecovery(alternative.create(alternativeDirectory, context, &error),
                  "create a separate session for the same device");
  RequireRecovery(
      !page->openSession(alternativeDirectory, &error),
      "switching sessions must not discard the active recovery lock");
  const auto replacementDirectory = root.path() + "/same-board-new";
  RequireRecovery(
      !page->createSession(replacementDirectory, context, &error) &&
          !QFile::exists(replacementDirectory + "/session.json"),
      "creating a session must not discard the active recovery lock");
  RequireRecovery(
      page->session()->outputUnknown() &&
          page->session()->attempts().last().id == attempt &&
          !start->isEnabled(),
      "rejected replacement preserves unknown history and arbitration");
  RequireRecovery(page->selectTask("board.unpowered"),
                  "select read-only recovery");
  RequireRecovery(page->requestPreparation(true, &error),
                  "request actual workbench preparation");
  auto* recover = page->findChild<QPushButton*>("guideRecover");
  RequireRecovery(recover, "public recovery control exists");
  timer.restart();
  do {
    app.processEvents();
  } while (!recover->isEnabled() && timer.elapsed() < 2000);
  RequireRecovery(recover->isEnabled(),
                  "actual workbench preparation completes");
  RequireRecovery(page->acknowledgeRecovery(&error),
                  error.toUtf8().constData());
  RequireRecovery(page->session()->attempts().last().execution.output_unknown &&
                      page->session()->evaluate("pwm.single-duty").state ==
                          guide::State::Unknown,
                  "recovery preserves the unknown historical verdict");
  RequireRecovery(
      start->isEnabled(),
      "successful recovery must restore commissioning without rerunning PWM");
  window.findChild<QTabBar*>("pageNav")->setCurrentIndex(0);
  RequireRecovery(start->isEnabled(),
                  "returning to diagnosis retains recovered controls");
  RequireRecovery(page->createSession(replacementDirectory, context, &error) &&
                      page->openSession(alternativeDirectory, &error),
                  "explicit recovery permits deliberate session replacement");
  return 0;
}
