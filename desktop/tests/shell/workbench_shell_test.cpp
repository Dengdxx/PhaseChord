/** @file workbench_shell_test.cpp
 *  @brief 用模拟板卡验证工作台外壳的流程：输出时锁页、保存前先处理新值、
 *         关窗前先停机，以及故障和重启核对的提示。
 */
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QSettings>
#include <QTemporaryDir>

#include "../common/test_support.hpp"
#include "hardware_guide/guide_calibration_view_model.hpp"
#include "hardware_guide/guide_spin_view_model.hpp"
#include "shell/workbench_app.hpp"

using namespace Qt::StringLiterals;

namespace {
using test_support::Require;
using test_support::WaitUntil;

QStringList ActionIds(const QVariantList& actions) {
  QStringList ids;
  for (const auto& action : actions) ids << action.toMap()[u"id"_s].toString();
  return ids;
}

void AwaitIdle(WorkbenchApp& workbench) {
  Require(WaitUntil([&] {
            return workbench.sourceEnabled() && !workbench.session().busy();
          }),
          "simulated board must become idle");
}

void StartSpin(WorkbenchApp& workbench) {
  auto* spin = workbench.guide()->spin();
  workbench.selectTab(WorkbenchApp::SpinTab);
  spin->setMode(0);
  // 默认定时 5 s 自动停；这里要一直输出到测试主动停止。
  spin->setDurationMode(GuideSpinViewModel::ContinuousDuration);
  spin->setConfirmChecked(true);
  Require(spin->canStart(), "simulated open-loop spin must be startable");
  spin->requestStart();
  Require(WaitUntil([&] { return workbench.navLocked(); }),
          "running spin must lock navigation");
}

void CheckOutputLocksPages(WorkbenchApp& workbench) {
  StartSpin(workbench);
  Require(workbench.outputText() == u"试转输出中"_s &&
              workbench.outputTone() == u"hot"_s,
          "top bar must say which page is driving the bridge");
  workbench.selectTab(WorkbenchApp::WaveTab);
  Require(workbench.currentTab() == WorkbenchApp::SpinTab &&
              workbench.noticeText().contains(u"试转正在输出"_s) &&
              ActionIds(workbench.noticeActions()).first() == u"stop"_s,
          "a held page switch must explain itself and offer to stop");
  workbench.runShellAction(u"stop"_s);
  Require(WaitUntil([&] { return !workbench.navLocked(); }),
          "stopping from the notice must release navigation");
  AwaitIdle(workbench);
  Require(workbench.outputText() == u"已关桥"_s,
          "stop must confirm bridge off");
  workbench.selectTab(WorkbenchApp::WaveTab);
  Require(workbench.currentTab() == WorkbenchApp::WaveTab,
          "pages must be free again after the stop");
}

void CheckCloseStopsFirst(WorkbenchApp& workbench) {
  int close_requests = 0;
  QObject counter;
  QObject::connect(&workbench, &WorkbenchApp::closeWindowRequested, &counter,
                   [&] { ++close_requests; });
  StartSpin(workbench);
  Require(!workbench.canCloseWindow() && workbench.closeStage() == u"output"_s,
          "closing during output must ask first");
  workbench.dismissClose();
  Require(workbench.closeStage().isEmpty() && workbench.navLocked(),
          "dismissing the question must keep the output running");
  Require(!workbench.canCloseWindow(), "closing again must ask again");
  workbench.confirmClose();
  Require(close_requests == 0, "the window must not close before the stop");
  Require(WaitUntil([&] { return close_requests == 1; }),
          "a confirmed stop must continue closing");
  Require(!workbench.navLocked() && workbench.outputText() == u"已关桥"_s,
          "the window may only close with the bridge off");
  AwaitIdle(workbench);
}

void CheckSaveFlow(WorkbenchApp& workbench) {
  auto* spin = workbench.guide()->spin();
  auto* calibration = workbench.guide()->calibration();
  workbench.requestReadRam();
  Require(WaitUntil([&] {
            return calibration->flashState() !=
                   GuideCalibrationViewModel::FlashState::Unread;
          }),
          "reading RAM must establish the Flash comparison");
  AwaitIdle(workbench);

  // 第一次保存建立记录，之后才能逐项比较。
  workbench.runShellAction(u"save"_s);
  Require(workbench.saveStage() == u"confirm"_s, "save must ask first");
  workbench.confirmSave();
  AwaitIdle(workbench);
  Require(workbench.saveStage().isEmpty() &&
              workbench.flashAction()[u"id"_s] == u"verify"_s,
          "a finished save must lead to the restart check");

  // 只改界面上的新值时，保存先问这些新值要不要写入。
  const auto key = u"current_limit_a"_s;
  const double before = spin->paramDraftValue(key);
  spin->setParamDraftValue(key, before + 0.5);
  workbench.runShellAction(u"save"_s);
  Require(
      workbench.saveStage() == u"drafts"_s && workbench.saveDraftCount() == 1,
      "unwritten values must be settled before saving");
  workbench.dropDrafts();
  Require(
      workbench.saveStage().isEmpty() && spin->paramDraftValue(key) == before,
      "dropping the only change must leave nothing to save");

  spin->setParamDraftValue(key, before + 0.5);
  workbench.runShellAction(u"save"_s);
  workbench.writeDrafts();
  Require(WaitUntil([&] { return workbench.saveStage() == u"confirm"_s; }),
          "written values must bring up the save confirmation");
  AwaitIdle(workbench);
  Require(workbench.saveChanges().size() == 1 &&
              calibration->flashState() ==
                  GuideCalibrationViewModel::FlashState::Changed,
          "the confirmation must list exactly what changed");
  workbench.dismissSave();

  // 改动只在 RAM 里时关窗要问；“直接关闭”只对这一次关窗有效。
  Require(!workbench.canCloseWindow() && workbench.closeStage() == u"unsaved"_s,
          "unsaved RAM changes must be mentioned before closing");
  workbench.confirmClose();
  workbench.requestReadRam();
  Require(!workbench.canCloseWindow() && workbench.closeStage().isEmpty(),
          "reading the board must hold the window open");
  AwaitIdle(workbench);
  Require(!workbench.canCloseWindow() && workbench.closeStage() == u"unsaved"_s,
          "a blocked close must not silently discard later changes");
  // 选“先保存”就回到同一个保存确认。
  workbench.saveBeforeClose();
  Require(
      workbench.closeStage().isEmpty() && workbench.saveStage() == u"confirm"_s,
      "saving from the close question must reuse the save confirmation");
  workbench.confirmSave();
  AwaitIdle(workbench);
  Require(calibration->flashState() ==
                  GuideCalibrationViewModel::FlashState::Same &&
              workbench.session().simulatedSavedSnapshot() ==
                  workbench.session().simulatedSnapshot(),
          "confirmed save must store the changed RAM");
}

void CheckFaultNotice(WorkbenchApp& workbench) {
  workbench.selectTab(WorkbenchApp::DeviceTab);
  workbench.emergencyStop();
  Require(WaitUntil([&] { return workbench.noticeTitle() == u"故障锁存"_s; }),
          "emergency stop must latch a visible fault");
  AwaitIdle(workbench);
  Require(workbench.noticeTone() == u"danger"_s &&
              workbench.protectionText() == u"故障锁存"_s &&
              ActionIds(workbench.noticeActions()) ==
                  QStringList{u"fault-guide"_s, u"clear-fault"_s},
          "a latched fault must offer the checklist and an explicit clear");
  workbench.runShellAction(u"fault-guide"_s);
  Require(workbench.currentTab() == WorkbenchApp::DiagnoseTab,
          "the fault checklist must open on the diagnose page");
  workbench.runShellAction(u"clear-fault"_s);
  Require(WaitUntil([&] { return workbench.noticeTone().isEmpty(); }),
          "clearing the fault must close the notice");
  AwaitIdle(workbench);
}
}  // namespace

int main(int argc, char** argv) {
  QGuiApplication app(argc, argv);
  QTemporaryDir directory;
  QSettings settings(directory.filePath(u"settings.ini"_s),
                     QSettings::IniFormat);
  WorkbenchApp workbench(SerialSession::Source::Calibrated, settings,
                         directory.filePath(u"motor-profiles.json"_s));
  workbench.session().refresh();
  AwaitIdle(workbench);
  CheckOutputLocksPages(workbench);
  CheckCloseStopsFirst(workbench);
  CheckFaultNotice(workbench);
  CheckSaveFlow(workbench);
  return 0;
}
