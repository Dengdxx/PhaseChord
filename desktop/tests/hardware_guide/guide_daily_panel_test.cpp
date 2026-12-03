/** @file guide_daily_panel_test.cpp
 *  @brief 验证日常面板的离线浏览、单项确认、读回限流和真实会话准入。
 */
#include "hardware_guide/guide_daily_panel.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QFile>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTabBar>
#include <QTemporaryDir>
#include <cstdio>
#include <stdexcept>

#include "hardware_guide/guide_session.hpp"

namespace {
void Require(bool ok, const char* text) {
  if (!ok) throw std::runtime_error(text);
}
template <typename Widget>
Widget* Find(QWidget& panel, const char* name) {
  auto* found = panel.findChild<Widget*>(QString::fromLatin1(name));
  Require(found != nullptr, name);
  return found;
}
QJsonObject Resource(const char* name) {
  QFile file(QString(":/guide-data/") + name);
  Require(file.open(QIODevice::ReadOnly), name);
  return QJsonDocument::fromJson(file.readAll()).object();
}
guide::Catalog CurrentFixture() {
  guide::Catalog catalog;
  Require(catalog.loadBuiltIn(), "built-in tasks");
  auto doc = Resource("tasks.json");
  auto tasks = doc["tasks"].toArray();
  // 此用例只验证单项交接；外部台架与完整依赖在会话及执行器测试中覆盖。
  for (int i = 0; i < tasks.size(); ++i) {
    auto t = tasks[i].toObject();
    if (t["id"] != "current.step") continue;
    t["requires"] = QJsonArray{};
    t["requires_any"] = QJsonArray{};
    auto prep = t["prepare"].toObject();
    prep["approval"] = QJsonArray{};
    t["prepare"] = prep;
    auto criteria = t["criteria"].toObject();
    for (const auto& key : criteria.keys()) {
      auto criterion = criteria[key].toObject();
      criterion.remove("software_approval_key");
      criteria[key] = criterion;
    }
    t["criteria"] = criteria;
    tasks[i] = t;
  }
  doc["tasks"] = tasks;
  Require(
      catalog.load(Resource("guide.json"), Resource("components.json"), doc),
      "fixture task catalog");
  return catalog;
}
}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  try {
    const auto catalog = CurrentFixture();
    GuideDailyPanel panel(catalog);
    auto* steps = Find<QTabBar>(panel, "dailySteps");
    auto* execute = Find<QPushButton>(panel, "dailyExecute");
    auto* prepare = Find<QPushButton>(panel, "dailyPrepare");
    auto* manual = Find<QCheckBox>(panel, "dailyManualConfirmation");
    auto* confirm = Find<QCheckBox>(panel, "dailyExecutionConfirmation");
    int waves = 0;
    QObject::connect(&panel, &GuideDailyPanel::waveRequested, [&] { ++waves; });
    Find<QPushButton>(panel, "dailyWave")->click();
    Require(waves == 1 && !prepare->isEnabled() && !execute->isEnabled(),
            "offline browsing");
    Require(Find<QLabel>(panel, "dailyStageTitle")->text() == u"等待连接设备",
            "disconnected stage must prompt connecting device");
    for (const auto* lbl : panel.findChildren<QLabel*>()) {
      Require(lbl->text() != u"台架要求" && lbl->text() != u"接线" &&
                  lbl->text() != u"夹具",
              "removed bench setup requirement chrome must not appear");
    }
    auto* boardSide = Find<QPushButton>(panel, "dailyBoardSide");
    Require(boardSide->text() == u"正面" && !boardSide->isChecked(),
            "PCB view must default to front side");
    boardSide->click();
    Require(boardSide->text() == u"反面" && boardSide->isChecked(),
            "clicking PCB side toggle must switch to back side");
    boardSide->click();
    Require(boardSide->text() == u"正面" && !boardSide->isChecked(),
            "clicking PCB side toggle again must switch back to front side");
    auto* display = Find<QLabel>(panel, "dailyTargetValue");
    panel.setState(nullptr, true, true, false, false, {}, {});
    int spinRequests = 0;
    QObject::connect(&panel, &GuideDailyPanel::spinRequested,
                     [&](bool position) {
                       if (!position) ++spinRequests;
                     });
    execute->click();
    Require(display->text() == u"+0.10 A" &&
                execute->text() == u"打开电流试转" && !execute->isHidden() &&
                execute->isEnabled() && spinRequests == 1 &&
                !panel.findChild<QPushButton*>("dailySessionLink"),
            "ordinary tuning opens the spin panel without intake or starting "
            "the motor");
    panel.setState(nullptr, true, false, false, false, {}, {});
    Require(display->text() == u"— A" &&
                Find<QLineEdit>(panel, "dailyOption-amps")->text().isEmpty(),
            "hardware target must be entered independently");
    QString routed;
    QObject::connect(&panel, &GuideDailyPanel::taskRequested,
                     [&](const QString& id, const QString&) { routed = id; });
    const QJsonObject reason{{"ready", false}, {"reason", "phase_resistance"}};
    panel.setState(nullptr, true, true, false, false, {},
                   {{"readiness", QJsonObject{{"current", reason}}}});
    Find<QPushButton>(panel, "dailyResolve")->click();
    Require(routed == "cal.r" && !execute->isEnabled(),
            "actionable device blocker before session");
    Find<QPushButton>(panel, "dailyGoalPosition")->click();
    Require(steps->count() == 6, "position stages with unverified current");
    steps->setCurrentIndex(5);
    Find<QPushButton>(panel, "dailyOpenVerify")->click();
    Require(!execute->isEnabled(), "verification without save");
    Find<QPushButton>(panel, "dailyGoalCurrent")->click();
    steps->setCurrentIndex(1);

    QTemporaryDir directory;
    guide::Session session(catalog);
    guide::Context ctx;
    ctx.simulation = true;
    ctx.board_id = "panel";
    ctx.uid = "00112233445566778899aabb";
    ctx.firmware = "test";
    ctx.parameters = {{"current_limit_a", .05}};
    QString error;
    Require(session.create(directory.path(), ctx, &error), qPrintable(error));
    QJsonObject rb{{"uid", ctx.uid},
                   {"firmware", ctx.firmware},
                   {"parameters", ctx.parameters},
                   {"state", "idle"},
                   {"pwm", 0},
                   {"armed", 0},
                   {"zero_active", 0},
                   {"healthy", true},
                   {"ready", true}};
    panel.setState(&session, true, true, false, false, {}, rb);
    steps->setCurrentIndex(1);
    QString target, measure;
    int requests = 0;
    QJsonObject sent;
    QObject::connect(
        &panel, &GuideDailyPanel::prepareRequested,
        [&](const QString& id, const QString& mid, bool checked) {
          Require(checked && id == "current.step" && mid == "negative",
                  "preparation selection");
          session.setReadback(rb);
          const auto plan = catalog.task(id)->prepare;
          session.confirmPreparation(id,
                                     plan["manual"].toVariant().toStringList(),
                                     plan["device"].toVariant().toStringList());
          panel.setState(&session, true, true, false, false, id, rb);
        });
    QObject::connect(&panel, &GuideDailyPanel::executeRequested,
                     [&](const QString& id, const QString& mid,
                         const QJsonObject& options, bool checked) {
                       Require(checked, "one-shot permission");
                       ++requests;
                       target = id;
                       measure = mid;
                       sent = options;
                     });
    manual->setChecked(true);
    prepare->click();
    Require(session.evaluate("current.step").action_permitted,
            "fixture prepared with real session");
    Find<QLineEdit>(panel, "dailyOption-timeout")->setText("2");
    Find<QLineEdit>(panel, "dailyOption-max_iq_error_a")->setText(".01");
    Find<QLineEdit>(panel, "dailyOption-max_id_a")->setText(".02");
    auto* amplitude = Find<QLineEdit>(panel, "dailyOption-amps");
    amplitude->setText(".1");
    Require(!confirm->isEnabled() && !execute->isEnabled(),
            "current limit gates request");
    amplitude->setText(".04");
    Require(confirm->isEnabled() && !execute->isEnabled(),
            "requires fresh confirmation");
    confirm->setChecked(true);
    amplitude->setText(".03");
    Require(!execute->isEnabled(), "editing withdraws confirmation");
    confirm->setChecked(true);
    execute->click();
    Require(requests == 1 && target == "current.step" &&
                measure == "negative" && sent["amps"] == -.03 &&
                sent["timeout_s"] == 2 && sent["trace_decimation"] == 16 &&
                !execute->isEnabled(),
            "explicit negative signed request with execution settings");
    Require(session.attempts().isEmpty(),
            "presentation never starts attempts or creates a pass");
    steps->setCurrentIndex(0);
    Require(!confirm->isEnabled() && !manual->isChecked(),
            "direction change invalidates preparation");
    panel.setState(&session, true, true, false, true, {}, rb);
    Require(!prepare->isEnabled() && !execute->isEnabled(),
            "unknown locks output");
  } catch (const std::exception& failure) {
    std::fprintf(stderr, "%s\n", failure.what());
    return 1;
  }
  return 0;
}
