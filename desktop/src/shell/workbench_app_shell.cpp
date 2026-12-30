/** @file workbench_app_shell.cpp
 *  @brief 实现工作台外壳：主导航、顶栏读数、提示条，以及跨页面共用的急停、
 *         恢复、保存和关闭流程。
 *
 *  各页面只管自己的内容。谁在输出、能不能换页、出事后怎么恢复，都从这里取
 *  同一份结论，避免每页各写一套提示。
 */

#include <QVariantMap>
#include <algorithm>
#include <array>
#include <utility>

#include "cli/cli.hpp"
#include "device/status_readback.hpp"
#include "hardware_guide/guide_calibration_view_model.hpp"
#include "hardware_guide/guide_library_view_model.hpp"
#include "hardware_guide/guide_spin_view_model.hpp"
#include "shell/workbench_app.hpp"
#include "shell/workbench_app_internal.hpp"
#include "tone/tone_controller.hpp"

using namespace Qt::StringLiterals;
using shell_detail::kActions;

namespace {

using FlashState = GuideCalibrationViewModel::FlashState;

// 设备页要求做完的标定步骤下标：校零、相电阻电感、换相、参数辨识。
constexpr std::array<int, 4> kRequiredSteps{0, 1, 3, 4};
// 故障排查页中与故障锁存、无法连接对应的症状下标，见 navigation.json。
constexpr int kFaultSymptom = 4;

QVariantMap Action(const QString& id, const QString& label, bool enabled = true,
                   bool primary = false) {
  return {{u"id"_s, id},
          {u"label"_s, label},
          {u"enabled"_s, enabled},
          {u"primary"_s, primary}};
}

QString GoTo(int tab) { return u"go:%1"_s.arg(tab); }

QString GoToStep(int index) { return u"step:%1"_s.arg(index); }

bool IsOff(const QJsonObject& status, const QString& key) {
  return status[key] == 0 || status[key] == false;
}

}  // namespace

// ── 主导航 ──────────────────────────────────────────────────────────────────

QStringList WorkbenchApp::tabLabels() const {
  return {u"设备"_s, u"标定"_s, u"试转"_s, u"音频"_s,
          u"排查"_s, u"波形"_s, u"档案"_s, u"外观"_s};
}

int WorkbenchApp::guideTab() const {
  switch (guide_.activeSection()) {
    case 0:
      return CalibrationTab;
    case 1:
      return SpinTab;
    default:
      return DiagnoseTab;
  }
}

WorkbenchApp::OutputOwner WorkbenchApp::outputOwner() const {
  if (spinRunning()) return OutputOwner::Spin;
  if (worker_ && !ram_read_active_ && worker_action_ != u"config.save"_s &&
      worker_action_ != u"verify"_s) {
    return OutputOwner::Calibration;
  }
  // 板卡断开后既停不了声也核对不了状态，由“输出状态未知”接管，不再占着输出。
  return tone_output_locked_ && session_.connected() ? OutputOwner::Tone
                                                     : OutputOwner::None;
}

bool WorkbenchApp::navLocked() const {
  const auto owner = outputOwner();
  return owner == OutputOwner::Spin || owner == OutputOwner::Calibration;
}

bool WorkbenchApp::heldByOutput(int target) {
  if (!navLocked() || target == currentTab()) return false;
  const bool spin = outputOwner() == OutputOwner::Spin;
  setNote(u"%1正在输出，其他页面先锁定，停下来就恢复。"_s.arg(spin ? u"试转"_s
                                                                   : u"标定"_s),
          spin ? u"停止试转"_s : u"取消标定"_s, u"stop"_s);
  return true;
}

void WorkbenchApp::selectTab(int index) {
  if (index < 0 || index > AppearanceTab || index == currentTab() ||
      heldByOutput(index)) {
    return;
  }
  if (currentTab() == MotorsTab && motor_profiles_ &&
      !motor_profiles_->requestLeave(
          [this, index] { completeSelectTab(index); })) {
    return;
  }
  completeSelectTab(index);
}

void WorkbenchApp::openGuide() {
  if (guide_open_) return;
  guide_open_ = true;
  if (tone_) tone_->setActive(false);
  if (wave_) wave_->setActive(false);
}

void WorkbenchApp::handleGuideStateChanged() {
  const auto* calibration = guide_.calibration();
  // 已经没有要保存的内容时收起对话框，不让用户确认一次空保存。
  if (save_open_ && saveDraftCount() == 0 &&
      calibration->flashState() == FlashState::Same) {
    save_open_ = false;
  }
  if (calibration->saveReviewOpen()) close_stage_.clear();
  emit stateChanged();
}

// ── 顶栏读数 ────────────────────────────────────────────────────────────────

QString WorkbenchApp::connectionName() const {
  const auto target = currentTarget();
  if (target.source == SerialSession::Source::Can) {
    return u"CAN 节点 %1"_s.arg(can_node_);
  }
  if (target.source == SerialSession::Source::Serial) {
    return target.port.isEmpty() ? u"串口"_s : target.port;
  }
  return u"模拟板卡"_s;
}

QString WorkbenchApp::linkText() const {
  if (!linkAvailable()) {
    return anyOutputUnknown() ? connectionName() + u" 已断线"_s : u"未连接"_s;
  }
  if (device_uid_.isEmpty()) return u"正在读取…"_s;
  return connectionName();
}

QString WorkbenchApp::linkTone() const {
  if (linkAvailable()) return device_uid_.isEmpty() ? QString{} : u"ok"_s;
  return anyOutputUnknown() ? u"danger"_s : QString{};
}

QString WorkbenchApp::linkFirmware() const {
  const auto version = info_reply_.value(u"fw"_s);
  return linkAvailable() && version.isDouble() ? u"fw %1"_s.arg(version.toInt())
                                               : QString{};
}

bool WorkbenchApp::readingsVisible() const {
  return linkAvailable() || anyOutputUnknown();
}

QString WorkbenchApp::outputText() const {
  if (anyOutputUnknown()) return u"未知"_s;
  switch (outputOwner()) {
    case OutputOwner::Spin:
      return spin_controller_.phase() == guide::SpinPhase::Stopping
                 ? u"正在关桥"_s
                 : u"试转输出中"_s;
    case OutputOwner::Calibration:
      return guide_.calibration()->cancelling() ? u"正在关桥"_s
                                                : u"标定输出中"_s;
    case OutputOwner::Tone:
      return u"音频输出中"_s;
    case OutputOwner::None:
      break;
  }
  if (!status_reply_.contains(u"pwm"_s) ||
      !status_reply_.contains(u"armed"_s)) {
    return u"未读回"_s;
  }
  return IsOff(status_reply_, u"pwm"_s) && IsOff(status_reply_, u"armed"_s)
             ? u"已关桥"_s
             : u"其他客户端输出中"_s;
}

QString WorkbenchApp::outputTone() const {
  if (anyOutputUnknown()) return u"danger"_s;
  if (outputOwner() != OutputOwner::None) return u"hot"_s;
  const QString text = outputText();
  return text == u"已关桥"_s   ? u"ok"_s
         : text == u"未读回"_s ? QString{}
                               : u"hot"_s;
}

QString WorkbenchApp::busVoltageText() const {
  const QString volts = guide_.spin()->paramRamText(u"bus_voltage_v"_s);
  return linkAvailable() && volts != u"—"_s ? volts + u" V"_s : u"—"_s;
}

bool WorkbenchApp::faultLatched() const {
  return linkAvailable() && device::reportsFault(status_reply_);
}

QString WorkbenchApp::protectionText() const {
  if (anyOutputUnknown()) return u"未知"_s;
  if (faultLatched()) return u"故障锁存"_s;
  return device::hasConfirmedProtection(status_reply_) ? u"正常"_s
                                                       : u"未读回"_s;
}

QString WorkbenchApp::protectionTone() const {
  if (anyOutputUnknown() || faultLatched()) return u"danger"_s;
  return device::hasConfirmedProtection(status_reply_) ? u"ok"_s : QString{};
}

QString WorkbenchApp::flashText() const {
  if (!linkAvailable() || anyOutputUnknown()) return {};
  if (worker_action_ == u"config.save"_s) return u"正在保存，不要断电"_s;
  const auto* calibration = guide_.calibration();
  switch (calibration->flashState()) {
    case FlashState::Unread:
      return u"RAM 还没读回"_s;
    case FlashState::Unrecorded:
      return u"没有保存记录"_s;
    case FlashState::Changed:
      return u"%1 项改动只在 RAM"_s.arg(calibration->pendingChanges().size());
    case FlashState::Same:
      break;
  }
  return verify_pending_.contains(device_uid_) ? u"已存 Flash，等重启核对"_s
                                               : u"RAM 与上次保存一致"_s;
}

QString WorkbenchApp::flashTone() const {
  if (worker_action_ == u"config.save"_s) return u"warn"_s;
  const auto state = guide_.calibration()->flashState();
  return state == FlashState::Changed || (state == FlashState::Same &&
                                          verify_pending_.contains(device_uid_))
             ? u"warn"_s
             : QString{};
}

QVariantMap WorkbenchApp::flashAction() const {
  if (!linkAvailable() || anyOutputUnknown() || worker_ || faultLatched()) {
    return {};
  }
  const auto* calibration = guide_.calibration();
  switch (calibration->flashState()) {
    case FlashState::Unread:
      return Action(u"read-ram"_s, u"读取"_s, can_read_ram_);
    case FlashState::Unrecorded:
    case FlashState::Changed:
      return Action(u"save"_s, u"保存到 Flash"_s, calibration->canSaveFlash());
    case FlashState::Same:
      break;
  }
  return verify_pending_.contains(device_uid_)
             ? Action(u"verify"_s, u"去核对"_s, !navLocked())
             : QVariantMap{};
}

// ── 提示条 ──────────────────────────────────────────────────────────────────

QString WorkbenchApp::noticeTone() const {
  if (anyOutputUnknown() || faultLatched()) return u"danger"_s;
  return feedback_text_.isEmpty() ? QString{} : u"note"_s;
}

QString WorkbenchApp::noticeTitle() const {
  if (anyOutputUnknown()) return u"输出状态未知"_s;
  return faultLatched() ? u"故障锁存"_s : QString{};
}

QString WorkbenchApp::noticeText() const {
  if (anyOutputUnknown()) {
    QString cause = calibrationOutputUnknown() ? feedback_text_
                    : outputUnknown() ? guide_.spin()->bannerText()
                                      : tone_controller_->snapshot().message;
    if (!cause.isEmpty() && !cause.endsWith(u'。')) cause += u'。';
    if (linkAvailable()) {
      return cause +
             u"电机可能还在出力。先切断板卡电源；如果断不了，读取一次状态。"_s;
    }
    return powered_off_
               ? u"板卡已断电。重新上电后再连接，工作台只做只读核对，不会继续刚才的动作。"_s
               : cause + u"先切断板卡电源，不要靠近转轴。"_s;
  }
  if (faultLatched()) {
    const auto causes = bench::faultDescriptions(status_reply_);
    const bool off = device::hasConfirmedProtection(status_reply_) &&
                     IsOff(status_reply_, u"pwm"_s) &&
                     IsOff(status_reply_, u"armed"_s);
    const QString bridge = off ? u"已确认关桥。查清原因后再清除。"_s
                               : u"还没有确认关桥，先不要靠近转轴。"_s;
    const QString text =
        causes.isEmpty() ? bridge : causes.join(u"，"_s) + u"。"_s + bridge;
    // 清除失败等操作结果仍要能看到，不能被故障说明盖掉。
    return text + feedback_text_;
  }
  return feedback_text_;
}

QVariantList WorkbenchApp::noticeActions() const {
  if (anyOutputUnknown()) {
    if (linkAvailable()) {
      return {Action(u"probe"_s, spin_active_ ? u"正在读取…"_s : u"读取状态"_s,
                     !worker_ && !spin_active_ && !session_.busy())};
    }
    return {powered_off_
                ? Action(u"reconnect"_s, u"重新连接 "_s + connectionName(),
                         !worker_ && !spin_active_)
                : Action(u"powered-off"_s, u"板卡已断电"_s)};
  }
  if (faultLatched()) {
    return {Action(u"fault-guide"_s, u"看排查步骤"_s, !navLocked()),
            Action(u"clear-fault"_s, u"清除故障"_s,
                   guide_.calibration()->canClearFault())};
  }
  if (feedback_text_.isEmpty()) return {};
  QVariantList actions;
  if (!note_action_id_.isEmpty()) {
    actions.append(Action(note_action_id_, note_action_label_));
  }
  actions.append(Action(u"dismiss"_s, u"知道了"_s));
  return actions;
}

void WorkbenchApp::setNote(const QString& text, const QString& action_label,
                           const QString& action_id) {
  note_action_label_ = action_label;
  note_action_id_ = action_id;
  feedback_message_ = text;
  updateFeedback();
}

void WorkbenchApp::runShellAction(const QString& id) {
  if (id.startsWith(u"go:"_s)) {
    selectTab(id.sliced(3).toInt());
  } else if (id.startsWith(u"step:"_s)) {
    if (heldByOutput(CalibrationTab)) return;
    guide_.calibration()->selectItem(id.sliced(5).toInt());
    selectTab(CalibrationTab);
  } else if (id == u"verify"_s || id == u"save-step"_s) {
    if (heldByOutput(CalibrationTab)) return;
    guide_.calibration()->selectTailStep(
        id == u"verify"_s ? GuideCalibrationViewModel::VerifyStep
                          : GuideCalibrationViewModel::SaveStep);
    selectTab(CalibrationTab);
  } else if (id == u"save"_s) {
    openSaveDialog();
  } else if (id == u"read-ram"_s) {
    requestReadRam();
  } else if (id == u"stop"_s) {
    stopOutput();
  } else if (id == u"dismiss"_s) {
    setNote({});
  } else if (id == u"clear-fault"_s) {
    guide_.calibration()->requestClearFault();
  } else if (id == u"fault-guide"_s) {
    if (heldByOutput(DiagnoseTab)) return;
    guide_.library()->selectSymptom(kFaultSymptom);
    selectTab(DiagnoseTab);
  } else if (id == u"connect-guide"_s) {
    if (heldByOutput(DiagnoseTab)) return;
    guide_.library()->selectSymptom(0);
    selectTab(DiagnoseTab);
  } else if (id == u"powered-off"_s) {
    powered_off_ = true;
    emit stateChanged();
  } else if (id == u"probe"_s) {
    if (spin_controller_.phase() == guide::SpinPhase::Uncertain) {
      emit guide_.spin()->reprobeRequested();
    } else if (toneUnknown()) {
      tone_controller_->reconcile();
    } else {
      refresh();
    }
  } else if (id == u"reconnect"_s) {
    if (currentTarget().source == SerialSession::Source::Can) {
      toggleCanConnection();
    } else {
      toggleSerialConnection();
    }
    // 试转和音频留下的“输出未知”只有重新读到关桥状态才能解除，连上后立即核对。
    if (session_.connected() &&
        (spin_controller_.phase() == guide::SpinPhase::Uncertain ||
         toneUnknown())) {
      QTimer::singleShot(0, this, [this] { runShellAction(u"probe"_s); });
    }
  }
}

// ── 急停与停止 ──────────────────────────────────────────────────────────────

bool WorkbenchApp::canEmergencyStop() const {
  return linkAvailable() || !currentTarget().isReal();
}

void WorkbenchApp::emergencyStop() {
  if (!canEmergencyStop()) return;
  setNote({});
  if (worker_) {
    triggerProxyEmergencyStopAsync([this](bool sent, const QString& error) {
      if (!sent) setNote(error);
    });
    return;
  }
  if (spin_active_) {
    spin_controller_.emergencyStop();
    return;
  }
  if (tone_output_locked_) {
    tone_controller_->emergencyStop();
    return;
  }
  if (!session_.connected() && currentTarget().isReal()) return;
  spin_target_ = currentTarget();
  spin_controller_.setSimulatedMode(
      !spin_target_.isReal(),
      spin_target_.source == SerialSession::Source::Calibrated);
  spin_controller_.emergencyStop(makeSpinConsoleFactory(spin_target_));
}

void WorkbenchApp::stopOutput() {
  setNote({});
  switch (outputOwner()) {
    case OutputOwner::Spin:
      spin_controller_.stopSpin();
      break;
    case OutputOwner::Calibration:
      guide_.calibration()->requestCancel();
      break;
    case OutputOwner::Tone:
      if (tone_controller_->snapshot().canStop) {
        tone_controller_->stop();
      } else {
        tone_controller_->reconcile();
      }
      break;
    case OutputOwner::None:
      break;
  }
}

// ── 保存到 Flash ────────────────────────────────────────────────────────────

void WorkbenchApp::openSaveDialog() {
  save_open_ = true;
  emit stateChanged();
}

int WorkbenchApp::saveDraftCount() const {
  return static_cast<int>(guide_.spin()->allDirtyValues().size() +
                          guide_.calibration()->dirtyParamValues().size());
}

QString WorkbenchApp::saveStage() const {
  if (!save_open_ && !guide_.calibration()->saveReviewOpen()) return {};
  return saveDraftCount() > 0 ? u"drafts"_s : u"confirm"_s;
}

QStringList WorkbenchApp::saveChanges() const {
  return guide_.calibration()->pendingChanges();
}

bool WorkbenchApp::canConfirmSave() const {
  return guide_.calibration()->canSaveFlash();
}

bool WorkbenchApp::canWriteDrafts() const {
  return guide_.spin()->canEditRam();
}

void WorkbenchApp::dismissSave() {
  save_open_ = false;
  guide_.calibration()->cancelSaveToFlash();
  emit stateChanged();
}

void WorkbenchApp::dropDrafts() {
  guide_.spin()->dropParamDrafts();
  guide_.calibration()->dropParamDrafts();
}

void WorkbenchApp::writeDrafts() {
  // 两页的新值分开写：每次写入都要按来源页反馈读回结果。
  const auto calibration = guide_.calibration()->dirtyParamValues();
  if (!calibration.isEmpty()) {
    writeParameters(calibration, ParameterOperation::CalibrationWrite);
    return;
  }
  writeParameters(guide_.spin()->allDirtyValues(),
                  ParameterOperation::SpinWrite);
}

void WorkbenchApp::confirmSave() {
  save_open_ = false;
  guide_.calibration()->requestSaveToFlash();
  guide_.calibration()->confirmSaveToFlash();
}

// ── 关闭窗口 ────────────────────────────────────────────────────────────────

QString WorkbenchApp::closeTitle() const {
  if (close_stage_ == u"unsaved"_s) {
    return u"有 %1 项改动还没存"_s.arg(saveChanges().size());
  }
  switch (outputOwner()) {
    case OutputOwner::Spin:
      return u"试转还在输出"_s;
    case OutputOwner::Calibration:
      return u"标定还在输出"_s;
    case OutputOwner::Tone:
      return u"音频还在输出"_s;
    case OutputOwner::None:
      break;
  }
  return u"输出已经停下"_s;
}

QString WorkbenchApp::closeText() const {
  if (close_stage_ == u"unsaved"_s) {
    return u"这些改动只在 RAM 里，板卡一断电就丢。"_s;
  }
  return u"要先停机并确认关桥，才能关闭工作台。"_s;
}

bool WorkbenchApp::canCloseWindow() {
  // “直接关闭”只对这一次有效；这次没关成，下次仍要提醒未保存的改动。
  const bool discard = std::exchange(discard_unsaved_, false);
  if (outputOwner() != OutputOwner::None) {
    close_stage_ = u"output"_s;
    emit stateChanged();
    return false;
  }
  if (worker_ || spin_active_) {
    showFeedback(u"正在读写设备，读完再关闭工作台。"_s);
    return false;
  }
  if (motor_profiles_) {
    if (motor_profiles_->hasModalOperation()) {
      return false;
    }
    if (!motor_profiles_->requestLeave([this] {
          QMetaObject::invokeMethod(this, &WorkbenchApp::closeWindowRequested,
                                    Qt::QueuedConnection);
        })) {
      if (currentTab() != MotorsTab) {
        completeSelectTab(MotorsTab);
      }
      emit stateChanged();
      return false;
    }
  }
  if (!discard && session_.connected() &&
      guide_.calibration()->flashState() == FlashState::Changed) {
    close_stage_ = u"unsaved"_s;
    emit stateChanged();
    return false;
  }
  closing_ = true;
  return true;
}

void WorkbenchApp::dismissClose() {
  close_stage_.clear();
  close_after_stop_ = false;
  emit stateChanged();
}

void WorkbenchApp::confirmClose() {
  const bool output = close_stage_ == u"output"_s;
  close_stage_.clear();
  if (output) {
    close_after_stop_ = true;
    stopOutput();
    finishPendingClose();
  } else {
    discard_unsaved_ = true;
    emit closeWindowRequested();
  }
  emit stateChanged();
}

void WorkbenchApp::saveBeforeClose() {
  close_stage_.clear();
  openSaveDialog();
}

void WorkbenchApp::finishPendingClose() {
  if (!close_after_stop_ || worker_ || spin_active_ ||
      outputOwner() == OutputOwner::Tone) {
    return;
  }
  close_after_stop_ = false;
  // 停机没有得到确认时必须留在窗口里处理，不能顺势关闭。
  if (anyOutputUnknown() || !linkAvailable()) return;
  QTimer::singleShot(0, this, &WorkbenchApp::closeWindowRequested);
}

// ── 设备页 ──────────────────────────────────────────────────────────────────

QString WorkbenchApp::linkDetailText() const {
  const auto target = currentTarget();
  if (target.source == SerialSession::Source::Can) {
    return canModeOptions().value(can_mode_index_) +
           u" · 节点 %1"_s.arg(can_node_);
  }
  return target.isReal() ? u"串口 "_s + target.port : u"模拟，不接硬件"_s;
}

QVariantMap WorkbenchApp::calibrationStep(int index) const {
  return guide_.calibration()->itemsModel().value(index).toMap();
}

QVariantMap WorkbenchApp::nextStep() const {
  const auto step = [](const QString& title, const QString& text,
                       const QVariantMap& primary,
                       const QVariantMap& secondary = {}) {
    return QVariantMap{{u"title"_s, title},
                       {u"text"_s, text},
                       {u"primary"_s, primary},
                       {u"secondary"_s, secondary}};
  };
  if (anyOutputUnknown()) {
    return step(linkAvailable() ? u"先处理上面的提示"_s
                                : u"连接断了，先处理上面的提示"_s,
                u"输出状态确认之前，标定、试转和音频都不能开始。"_s, {});
  }
  if (!linkAvailable()) {
    return step(u"还没有连接板卡"_s,
                u"选好来源再连接。没有板卡也能看波形、电机档案和排查步骤。"_s,
                Action(u"connect-guide"_s, u"连不上？看排查步骤"_s),
                Action(GoTo(WaveTab), u"打开历史录波"_s));
  }
  if (device_uid_.isEmpty()) {
    return step(u"正在读取板卡"_s,
                u"依次读取身份、状态和就绪条件，全程不会转动电机。"_s, {});
  }
  if (faultLatched()) {
    return step(u"先处理故障"_s, u"排除诱因后，在页面顶部清除故障。"_s,
                Action(u"fault-guide"_s, u"看排查步骤"_s, true, true));
  }
  const auto* calibration = guide_.calibration();
  const auto flash = calibration->flashState();
  if (flash == FlashState::Unread) {
    return step(u"读取一次 RAM"_s,
                u"读回标定结果和参数，才能判断下一步。只读，不会转动电机。"_s,
                Action(u"read-ram"_s, u"读取 RAM"_s, can_read_ram_, true));
  }
  const auto done = [this](int index) {
    const QString tone = calibrationStep(index)[u"dotTone"_s].toString();
    return tone == u"done"_s || tone == u"stale"_s;
  };
  const auto name = [this](int index) {
    return u"标定第 %1 步：%2"_s.arg(index + 1).arg(
        calibrationStep(index)[u"title"_s].toString());
  };
  // 手工填过 Kt 的板卡已经能跑外环，只差辨识才会得到的转动惯量。
  const bool has_kt = guide_.spin()
                          ->currentTarget()
                          .parameters[u"torque_constant_nm_per_a"_s]
                          .toDouble() > 0;
  for (const int index : kRequiredSteps) {
    if (done(index)) continue;
    return step(u"做"_s + name(index),
                index != 4 ? u"闭环控制要用这一步的结果。"_s
                : has_kt   ? u"还缺转动惯量 J，推算速度环增益要用它。"_s
                           : u"还缺力矩常数 Kt，串联、单环和阻抗都要用它。"_s,
                Action(GoToStep(index), u"去标定"_s, true, true),
                Action(GoTo(SpinTab), index != 4 ? u"先用开环模式试转"_s
                                      : has_kt   ? u"先试转"_s
                                                 : u"先用电流模式试转"_s));
  }
  for (const int index : {5, 6}) {
    if (calibrationStep(index)[u"dotTone"_s] != u"invalidated"_s) continue;
    return step(u"重跑"_s + name(index),
                u"上游重跑过，这一步的旧结果已经停用。"_s,
                Action(GoToStep(index), u"去重跑"_s, true, true));
  }
  if (flash == FlashState::Changed || flash == FlashState::Unrecorded) {
    return step(flash == FlashState::Changed
                    ? u"把 %1 项改动存进 Flash"_s.arg(
                          calibration->pendingChanges().size())
                    : u"把当前配置存进 Flash"_s,
                flash == FlashState::Changed
                    ? u"现在只在 RAM 里，板卡一断电就丢。"_s
                    : u"这台电脑还没有它的保存记录，存一次才能逐项核对。"_s,
                Action(u"save"_s, u"保存到 Flash"_s,
                       calibration->canSaveFlash(), true));
  }
  if (verify_pending_.contains(device_uid_)) {
    return step(u"断电重启，核对一次 Flash"_s, u"核对通过，才算真的存住了。"_s,
                Action(u"verify"_s, u"去核对"_s, true, true),
                Action(GoTo(SpinTab), u"先试转"_s));
  }
  if (!spin_ran_) {
    return step(u"试转一次"_s,
                u"标定齐了，也存好了。先用小目标确认方向和跟踪。"_s,
                Action(GoTo(SpinTab), u"去试转"_s, true, true));
  }
  return step(u"可以继续调参了"_s, u"标定齐全，RAM 与上次保存一致。"_s,
              Action(GoTo(SpinTab), u"去试转"_s, true, true),
              Action(GoTo(WaveTab), u"看波形"_s));
}

QVariantList WorkbenchApp::stages() const {
  if (!linkAvailable() || device_uid_.isEmpty()) return {};
  const auto* calibration = guide_.calibration();
  const auto flash = calibration->flashState();
  int done = 0;
  int missing = -1;
  for (const int index : kRequiredSteps) {
    const QString tone = calibrationStep(index)[u"dotTone"_s].toString();
    if (tone == u"done"_s || tone == u"stale"_s) {
      ++done;
    } else if (missing < 0) {
      missing = index;
    }
  }
  const bool pending = verify_pending_.contains(device_uid_);
  const auto stage = [](const QString& name, const QString& state, bool ok,
                        const QString& action) {
    return QVariantMap{{u"name"_s, name},
                       {u"state"_s, state},
                       {u"ok"_s, ok},
                       {u"action"_s, action}};
  };
  const QString save_state =
      flash == FlashState::Unread       ? u"等待读回"_s
      : flash == FlashState::Unrecorded ? u"没有保存记录"_s
      : flash == FlashState::Changed
          ? u"%1 项待保存"_s.arg(calibration->pendingChanges().size())
      : pending ? u"等重启核对"_s
                : u"已同步"_s;
  return {stage(u"1. 连接"_s, u"已连接"_s, true, GoTo(DeviceTab)),
          stage(u"2. 标定"_s,
                flash == FlashState::Unread ? u"等待读回"_s
                                            : u"%1 / 4 个必做步骤"_s.arg(done),
                flash != FlashState::Unread && missing < 0,
                GoToStep(missing < 0 ? 5 : missing)),
          stage(u"3. 保存并核对"_s, save_state,
                flash == FlashState::Same && !pending,
                flash == FlashState::Same ? u"verify"_s : u"save-step"_s),
          stage(u"4. 试转调参"_s, spin_ran_ ? u"试转过"_s : u"还没转过"_s,
                spin_ran_, GoTo(SpinTab))};
}

void WorkbenchApp::navigateReadiness(int row) {
  if (row < 0 || row >= static_cast<int>(kActions.size()) ||
      heldByOutput(CalibrationTab)) {
    return;
  }
  setSelectedReadinessRow(row);
  navigateSelectedAction();
}
