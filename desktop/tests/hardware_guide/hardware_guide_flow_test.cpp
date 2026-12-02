/** @file hardware_guide_flow_test.cpp
 *  @brief 通过公开页面操作和外部会话文件验证入口、追加记录与安全准入。
 */
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <cstdio>
#include <cstdlib>

#include "cli/cli.hpp"
#include "hardware_guide/hardware_guide_page.hpp"
using namespace Qt::StringLiterals;
namespace {
void Require(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", message);
    std::exit(1);
  }
}
template <typename T>
T* Find(HardwareGuidePage& page, const QString& name) {
  auto* widget = page.findChild<T*>(name);
  Require(widget, "missing public operation widget");
  return widget;
}
void WriteJson(const QString& path, const QJsonObject& value) {
  QFile file(path);
  Require(file.open(QIODevice::WriteOnly),
          "cannot write external session fixture");
  Require(file.write(QJsonDocument(value).toJson()) > 0,
          "cannot persist fixture");
}
QJsonObject ReadJson(const QString& path) {
  QFile file(path);
  Require(file.open(QIODevice::ReadOnly), "cannot read session artifact");
  return QJsonDocument::fromJson(file.readAll()).object();
}
// 只注入外部串口，不替换目录、会话、准备或执行器的内部方法。
class ReadOnlyBoard : public bench::Console {
 public:
  QStringList commands;
  QString uid = u"00112233445566778899aabb"_s;
  void open(const QString&) override { commands.append(u"open"_s); }
  bench::Row exchange(const QString& command, int) override {
    commands.append(command);
    if (command == u"info"_s)
      return {{u"ok"_s, true},
              {u"board_uid"_s, uid},
              {u"fw"_s, 4},
              {u"tick_hz"_s, 170000000}};
    if (command == u"status"_s)
      return {
          {u"ok"_s, true}, {u"state"_s, u"idle"_s}, {u"pwm"_s, 0},
          {u"armed"_s, 0}, {u"zero_active"_s, 0},   {u"fresh"_s, true},
          {u"fault"_s, 0}, {u"board_fault"_s, 0},   {u"config_error"_s, false}};
    if (command.startsWith(u"get "_s))
      return {{u"ok"_s, true}, {u"value"_s, 1.0}};
    if (command.startsWith(u"ready "_s))
      return {{u"ok"_s, true}, {u"ready"_s, true}, {u"reason"_s, u"ready"_s}};
    bench::fail(u"unexpected non-readonly command: "_s + command);
  }
};
int RedContactPixels(QWidget* view) {
  QImage image(view->size(), QImage::Format_ARGB32);
  image.fill(Qt::transparent);
  view->render(&image);
  int count = 0;
  for (int y = 0; y < image.height(); ++y)
    for (int x = 0; x < image.width(); ++x)
      count += image.pixelColor(x, y) == QColor("#b93e36");
  return count;
}
}  // namespace
int main(int argc, char** argv) {
  QApplication app(argc, argv);
  HardwareGuidePage page;
  page.resize(1100, 650);
  page.show();
  app.processEvents();
  auto* verify_save = Find<QPushButton>(page, u"guideVerifySave"_s);
  auto* confirm_reboot = Find<QCheckBox>(page, u"guideRebootConfirmed"_s);
  Require(!verify_save->isEnabled() && !confirm_reboot->isChecked(),
          "saved configuration verification must require a session and human "
          "reboot");
  auto* scope = Find<QButtonGroup>(page, u"guideScope"_s);
  auto* purpose = Find<QComboBox>(page, u"guidePurpose"_s);
  auto* tasks = Find<QTreeWidget>(page, u"guideTasks"_s);
  auto* sections = Find<QButtonGroup>(page, u"guideSections"_s);
  Require(sections->buttons().size() == 6 && sections->checkedId() == 0 &&
              page.session() == nullptr,
          "daily tasks must open without creating a session");
  sections->button(1)->click();
  app.processEvents();
  Require(Find<QWidget>(page, u"guideSpinPanel"_s)->isVisibleTo(&page),
          "motor spin tab must reveal the embedded spin panel");
  auto countTasks = [](QWidget* library) {
    auto* groups = library->findChild<QListWidget*>();
    auto* tree = library->findChild<QTreeWidget*>();
    int count = 0;
    for (int i = 0; i < groups->count(); ++i) {
      groups->setCurrentRow(i);
      count += tree->topLevelItemCount();
    }
    return count;
  };
  sections->button(3)->click();
  Require(countTasks(Find<QWidget>(page, u"guideAcceptance"_s)) == 15,
          "board electrical acceptance must include the 15 marked tasks");
  sections->button(4)->click();
  scope->button(1)->click();
  Require(countTasks(Find<QWidget>(page, u"guideSpecial"_s)) == 22,
          "all algorithm tasks must remain accessible");
  scope->button(2)->click();
  Require(countTasks(Find<QWidget>(page, u"guideSpecial"_s)) ==
              page.catalog().tasks().size(),
          "the full catalog must be browsable without a session");
  Require(page.selectTask(u"current.step"_s),
          "cannot select current-only path");
  const auto alternatives = Find<QLabel>(page, u"guidePreparation"_s)->text();
  Require(
      alternatives.contains(u"至少一项"_s) &&
          alternatives.contains(u"cal.commutation"_s) &&
          alternatives.contains(u"cal.encoder-basic"_s),
      "current path must display commutation-or-basic-encoder alternatives");
  Require(page.selectTask(u"cal.encoder-basic"_s),
          "basic encoder calibration must be accessible separately from "
          "precision acceptance");
  Require(page.selectTask(u"power.first-dcbus"_s),
          "cannot select first power publicly");
  Require(Find<QComboBox>(page, u"guideMeasurements"_s)->count() == 13,
          "first power must retain all 13 measurements");
  Require(page.selectMeasurement(u"vcc"_s) && page.showFinalFrame(),
          "cannot select legacy precise power measurement");
  Require(RedContactPixels(Find<QWidget>(page, u"guideDetail"_s)) > 0,
          "legacy precise contact must still render");
  for (const auto& id : {u"dcbus"_s, u"5v"_s, u"vgs-supply"_s}) {
    Require(page.selectMeasurement(id) && page.showFinalFrame(),
            "cannot select engineering power region");
    Require(Find<QLabel>(page, u"guideProbeDetails"_s)
                ->text()
                .contains(u"无可靠 contact"_s),
            "candidate contact limitation missing");
    Require(RedContactPixels(Find<QWidget>(page, u"guideDetail"_s)) == 0,
            "candidate region rendered a false precise probe");
  }
  Require(page.selectMeasurement(u"vgs-high-a"_s),
          "missing floating Vgs measurement");
  Require(
      Find<QLabel>(page, u"guideInstructions"_s)->text().contains(u"差分"_s) &&
          Find<QLabel>(page, u"guideProbeDetails"_s)
              ->text()
              .contains(u"未齐全"_s),
      "floating probe and missing mapping limits must be explicit");
  QTemporaryDir root;
  Require(root.isValid(), "temporary directory unavailable");
  guide::Context context;
  context.board_id = u"manual-board-A"_s;
  context.pcb_revision = u"unverified-engineering"_s;
  context.firmware = u"manual-build"_s;
  context.assembly = {{u"motor"_s, u"manual-motor-A"_s},
                      {u"encoder"_s, u"manual-encoder-A"_s}};
  context.supply = {{u"configuration"_s, u"manual, no approved range"_s}};
  context.mechanical = {{u"fixture"_s, u"manual-fixture"_s}};
  QString error;
  const auto directory = root.path() + u"/hardware"_s;
  Require(page.createSession(directory, context, &error),
          "public create failed");
  Require(!page.createSession(directory, context, &error),
          "create overwrote an existing session");
  Require(page.selectTask(u"power.first-dcbus"_s) &&
              page.selectMeasurement(u"dcbus"_s),
          "power selection lost after create");
  // 真正操作公开输入控件；没有批准范围，即使操作者填写 pass 仍是 pending。
  Find<QLineEdit>(page, u"guideRecord-reading"_s)->setText(u"24"_s);
  Find<QLineEdit>(page, u"guideRecord-unit"_s)->setText(u"V"_s);
  Find<QLineEdit>(page, u"guideRecord-instrument"_s)
      ->setText(u"DMM manual identity/range"_s);
  Find<QLineEdit>(page, u"guideRecord-probe"_s)
      ->setText(u"isolated manual leads"_s);
  Find<QLineEdit>(page, u"guideRecord-point"_s)
      ->setText(u"C1 area, contact unverified"_s);
  Find<QLineEdit>(page, u"guideRecord-reference"_s)->setText(u"PGND manual"_s);
  Find<QComboBox>(page, u"guideVerdict"_s)->setCurrentIndex(1);
  Find<QCheckBox>(page, u"guideStopConfirmed"_s)->setChecked(true);
  Find<QPushButton>(page, u"guideRecord"_s)->click();
  Require(page.session()->attempts().size() == 1,
          "record button did not append an attempt");
  Require(page.session()
                  ->evaluateMeasurement(u"power.first-dcbus"_s, u"dcbus"_s)
                  .state == guide::State::PendingEvidence,
          "missing approved threshold must remain pending");
  Require(!page.session()->evaluate(u"pwm.single-duty"_s).action_permitted,
          "single rail must not release PWM");
  guide::EvidenceRecord record;
  record.reading = 5;
  record.unit = u"V"_s;
  record.verdict = u"pending"_s;
  const bool second_recorded =
      page.selectMeasurement(u"5v"_s) && page.recordMeasurement(record, &error);
  Require(second_recorded,
          qPrintable(u"public second measurement record failed: "_s + error));
  record.reading = 0;
  record.observed_out_of_limit = true;
  record.verdict = u"fail"_s;
  Require(page.selectMeasurement(u"dcbus"_s) &&
              page.recordMeasurement(record, &error),
          "public single item retest failed");
  Require(page.session()->attempts().size() == 3 &&
              page.session()->attempts()[1].measurement_id == u"5v"_s &&
              page.session()
                      ->evaluateMeasurement(u"power.first-dcbus"_s, u"dcbus"_s)
                      .state == guide::State::Fail,
          "single retest lost other measurement history or hid latest failure");
  const auto first = page.session()->attempts().first().id;
  Require(ReadJson(page.session()->attemptDirectory(first) +
                   u"/evidence.json"_s)[u"records"_s]
                  .toArray()
                  .size() == 1,
          "retest overwrote original sidecar");
  int execution_requests = 0, preparation_requests = 0,
      save_verification_requests = 0;
  QObject::connect(&page, &HardwareGuidePage::saveVerificationRequested, &page,
                   [&](const auto&) { ++save_verification_requests; });
  QObject::connect(&page, &HardwareGuidePage::executionRequested, &page,
                   [&](const auto&, const auto&) { ++execution_requests; });
  QObject::connect(&page, &HardwareGuidePage::preparationRequested, &page,
                   [&](const auto&, const auto&) { ++preparation_requests; });
  page.setConnection(true, false);
  Require(
      !page.requestSaveVerification({}, false, &error) &&
          !page.requestSaveVerification(u"config.save/000001"_s, true,
                                        &error) &&
          save_verification_requests == 0,
      "missing save snapshot or human reboot must emit zero readback requests");
  Require(page.selectTask(u"pwm.single-duty"_s),
          "public controlled task selection failed");
  Require(!page.requestExecution({}, true, &error) && execution_requests == 0 &&
              page.session()->attempts().size() == 3,
          "unprepared controlled request must emit zero actions and create no "
          "attempt");
  Require(!page.requestPreparation(false, &error) && preparation_requests == 0,
          "unchecked preparation emitted a request");
  auto forged = page.session()->context();
  forged.approvals = {{u"power.entry"_s, QJsonObject{{u"approved"_s, true}}}};
  Require(!page.updateSessionContext(forged, &error),
          "manual context editor manufactured approval");
  QFile example(u":/guide-data/approval.example.json"_s);
  Require(example.open(QIODevice::ReadOnly), "missing empty approval example");
  QFile approval_file(root.path() + u"/approval.json"_s);
  Require(approval_file.open(QIODevice::WriteOnly),
          "cannot create approval fixture");
  approval_file.write(example.readAll());
  approval_file.close();
  Require(page.loadApprovalFile(approval_file.fileName(), &error) &&
              !page.session()->evaluate(u"pwm.single-duty"_s).action_permitted,
          "empty approval file must remain blocked");
  const auto previous_approvals = page.session()->context().approvals;
  const auto simulated_approval_path =
      root.path() + u"/simulation-approval.json"_s;
  WriteJson(simulated_approval_path,
            {{u"approvals"_s,
              QJsonObject{
                  {u"power.entry"_s,
                   QJsonObject{{u"approved"_s, true},
                               {u"source"_s, u"simulation"_s},
                               {u"version"_s, u"test-v1"_s},
                               {u"evidence"_s, QJsonArray{u"fixture"_s}}}}}}});
  Require(!page.loadApprovalFile(simulated_approval_path, &error) &&
              page.session()->context().approvals == previous_approvals,
          "GUI must reject simulation approvals for a real session");

  Require(page.openSession(directory, &error) &&
              page.session()->attempts().size() == 3,
          "reopen lost append-only history");
  Require(!page.acknowledgeRecovery(&error),
          "recovery accepted without new connection readback");
  sections->button(2)->click();
  Find<QLineEdit>(page, u"guideSignalSearch"_s)->setText(u"Q7"_s);
  Require(tasks->currentItem() && tasks->currentItem()->data(
                                      0, Qt::UserRole + 1) == u"vgs-high-a"_s,
          "signal search must find the actual measurement");
  tasks->itemActivated(tasks->currentItem(), 0);
  Require(page.selectedTask() == u"power.first-dcbus"_s &&
              page.selectedMeasurement() == u"vgs-high-a"_s,
          "opening search result must bind the same measurement");
  page.navigateReason(u"phase_resistance"_s);
  Require(sections->checkedId() == 2 && page.selectedTask() == u"cal.r"_s,
          "fault reason did not navigate to resistance task");
  purpose->setCurrentIndex(purpose->findData(u"swap"_s));
  Require(
      page.selectTask(u"link.identify"_s) && page.selectTask(u"sense.zero"_s) &&
          page.selectTask(u"fault.inject-adc"_s),
      "swap entry must expose affected prerequisites for deliberate retest");
  Require(page.selectTask(u"cal.r"_s) &&
              !page.requestExecution({}, true, &error) &&
              execution_requests == 0 &&
              Find<QLabel>(page, u"guideEvaluation"_s)
                  ->text()
                  .contains(u"实板验收"_s),
          "swap must require real accepted board evidence");
  sections->button(5)->click();
  Require(page.session()->attempts().size() == 3,
          "resume entry erased history");
  // 外部持久化的未知状态：打开不自动继续，未核对无法动作。
  const auto path = directory + u"/session.json"_s;
  auto external = ReadJson(path);
  external[u"output_unknown"_s] = true;
  WriteJson(path, external);
  Require(page.openSession(directory, &error) &&
              page.session()->evaluate(u"pwm.single-duty"_s).state ==
                  guide::State::Unknown,
          "open did not restore persisted unknown state");
  Require(!page.acknowledgeRecovery(&error),
          "unknown restored without readback");
  purpose->setCurrentIndex(purpose->findData(u"bringup"_s));
  Require(page.selectTask(u"board.unpowered"_s),
          "cannot select readonly recovery task");
  ReadOnlyBoard board;
  QObject::connect(
      &page, &HardwareGuidePage::preparationRequested, &page,
      [&](const guide::Task& task, const guide::Context& current) {
        board.open(u"external-fixture-new-connection"_s);
        const auto inspected = guide::inspectTask(task, current, board);
        Require(inspected.success,
                "real inspectTask rejected readonly external fixture");
        page.applyPreparation(task.id, inspected);
      });
  page.setConnection(true, false);
  Require(page.requestPreparation(true, &error),
          "new connection readonly preparation failed");
  Require(
      page.session()->evaluate(u"pwm.single-duty"_s).state ==
          guide::State::Unknown,
      "readonly reconnect auto-cleared unknown before human acknowledgement");
  Require(page.acknowledgeRecovery(&error) && execution_requests == 0,
          "fresh readonly recovery failed or emitted a motor action");
  Require(page.session()->evaluate(u"pwm.single-duty"_s).state !=
                  guide::State::Unknown &&
              page.session()->attempts().size() == 3,
          "recovery rewrote measurement history");
  Require(page.openSession(directory, &error) &&
              page.session()->evaluate(u"pwm.single-duty"_s).state !=
                  guide::State::Unknown,
          "human recovery was not persisted");
  Require(page.selectTask(u"board.unpowered"_s),
          "cannot select source isolation task");
  record = {};
  record.source = u"simulation"_s;
  record.verdict = u"pass"_s;
  Require(page.recordMeasurement(record, &error) &&
              page.session()
                      ->evaluateMeasurement(u"board.unpowered"_s, u"result"_s)
                      .state == guide::State::PendingEvidence,
          "simulation evidence satisfied a real hardware measurement");
  HardwareGuidePage simulation;
  auto sim_context = context;
  sim_context.simulation = true;
  Require(simulation.createSession(root.path() + u"/simulation"_s, sim_context,
                                   &error),
          "simulation create failed");
  Require(simulation.selectTask(u"board.unpowered"_s),
          "simulation task selection failed");
  record = {};
  record.verdict = u"pass"_s;
  record.source = u"simulation"_s;
  Require(simulation.recordMeasurement(record, &error),
          "simulation recording failed");
  Require(!simulation.session()->conclusion(u"acceptance"_s).hardware_pass,
          "simulation became real hardware acceptance");
  simulation.setConnection(true, false);
  Require(!simulation.requestPreparation(true, &error),
          "simulation used a hardware connection");
  simulation.setAnimationsEnabled(false);
  std::puts(
      "public GUI flow: scopes, measurements, pending, retest, history, "
      "unknown, source isolation, signal/reason/swap passed");
  return 0;
}
