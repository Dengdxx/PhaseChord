/** @file guide_calibration_view_model.cpp
 *  @brief 实现电机校准向导页面的状态计算、256 点表更新与 6 项标定 RAM
 * 参数管理。
 */

#include "hardware_guide/guide_calibration_view_model.hpp"

#include <QJsonArray>
#include <QTime>
#include <QVariantMap>
#include <algorithm>
#include <array>
#include <cmath>

#include "appearance/appearance.hpp"
#include "cli/cli.hpp"
#include "device/status_readback.hpp"
#include "hardware_guide/guide_saved_configuration.hpp"

using namespace Qt::StringLiterals;

namespace {

struct CalibrationItemSpec {
  const char* task;
  const char* action;
  const char16_t* group;
  const char16_t* title;
  const char16_t* description;
  const char16_t* setup;
};

constexpr std::array<CalibrationItemSpec, 4> kCalibrationItems{{
    {"sense.zero", "zero", u"电流采样", u"三相电流校零",
     u"测量三相零电流时的 ADC 偏置。", u"保持关桥，确认三相实际电流均为零。"},
    {"cal.rl", "rl", u"电机电气参数", u"相电阻与相电感",
     u"先用两档电压和稳态电流辨识相电阻，再用电流瞬态和刚测得的相电阻估算"
     u"相电感。两步连续执行，相电阻失败时不再测相电感。",
     u"固定电机轴，核对台架的限压、限流和独立断电条件。"},
    {"cal.sweep", "sweep", u"编码器与换相", u"换相与编码器",
     u"正反向扫转，确定编码器方向和换相电角度偏置；勾选误差表时，同一次扫转"
     u"还会生成 256 点角度校正表。",
     u"核对极对数，卸除外载，确认转轴可低负载自由转动，正反两个方向均有整"
     u"圈以上行程。"},
    {"algorithm.cogging-calibration", "cogging", u"齿槽补偿", u"齿槽标定",
     u"正反向变速闭环扫转，在 256 个机械位置学习抵消齿槽力矩所需的电流。",
     u"先验证电流闭环和位置保持，卸除周期性外负载并留出双向多圈转动行程。"},
}};

struct CalParamSpec {
  const char* key;
  const char16_t* label;
  const char16_t* unit;
  double min_val;
  double max_val;
  double step;
  int decimals;
  double default_val;
};

constexpr std::array<CalParamSpec, 6> kCalParamSpecs{{
    {"calibration_voltage_v", u"校准电压上限", u"V", 0.0, 60.0, 0.05, 3, 0.6},
    {"calibration_current_a", u"校准电流上限", u"A", 0.0, 30.0, 0.05, 3, 0.5},
    {"calibration_resistance_target_a", u"测阻目标电流", u"A", 0.0, 30.0, 0.05,
     3, 0.0},
    {"calibration_resistance_max_beta_ratio", u"测阻正交电流比上限", u"", 0.0,
     5.0, 0.05, 3, 0.0},
    {"calibration_settle_s", u"校准稳定等待", u"s", 0.01, 10.0, 0.05, 3, 0.1},
    {"calibration_speed_turns_s", u"校准扫转转速", u"rev/s", 0.01, 10.0, 0.05,
     3, 0.2},
}};

int TaskIndex(const QString& task) {
  if (task == u"sense.zero"_s) return 0;
  if (task == u"cal.r"_s || task == u"cal.l"_s || task == u"cal.rl"_s) {
    return 1;
  }
  if (task == u"cal.commutation"_s || task == u"cal.encoder-basic"_s ||
      task == u"cal.encoder"_s || task == u"cal.encoder-refine"_s ||
      task == u"cal.sweep"_s) {
    return 2;
  }
  if (task == u"algorithm.cogging-calibration"_s) return 3;
  return -1;
}

QString FormatNumber(const QJsonObject& params, const QString& key,
                     double scale = 1.0) {
  return params[key].isDouble()
             ? QString::number(params[key].toDouble() * scale, 'g', 6)
             : u"—"_s;
}

QString SummaryForItem(int index, const QJsonObject& params) {
  if (params.isEmpty()) return u"未读回"_s;
  switch (index) {
    case 0:
      return params[u"current_zero_valid_mask"_s].toInt() == 7 ? u"三相有效"_s
                                                               : u"待校零"_s;
    case 1: {
      const bool has_r = params[u"phase_resistance_ohm"_s].toDouble() > 0;
      const bool has_l = params[u"phase_inductance_h"_s].toDouble() > 0;
      if (has_r && has_l) {
        return FormatNumber(params, u"phase_resistance_ohm"_s) + u" Ω · "_s +
               FormatNumber(params, u"phase_inductance_h"_s, 1000.0) + u" mH"_s;
      }
      return has_r ? u"R 已标定 · L 待标定"_s : u"待标定"_s;
    }
    case 2:
      if (!params[u"commutation_calibrated"_s].toInt()) return u"待标定"_s;
      return params[u"encoder_correction_enabled"_s].toInt()
                 ? u"换相有效 · 误差表启用"_s
                 : u"换相有效 · 误差表未启用"_s;
    default:
      return params[u"cogging_enabled"_s].toInt() ? u"补偿已启用"_s
                                                  : u"补偿未启用"_s;
  }
}

QString DotToneForItem(int index, bool available, const QJsonObject& params) {
  if (!available || params.isEmpty()) return u"idle"_s;
  if (index == 0) {
    const int mask = params[u"current_zero_valid_mask"_s].toInt();
    return mask == 7 ? u"done"_s : (mask > 0 ? u"partial"_s : u"idle"_s);
  }
  if (index == 1) {
    const bool has_r = params[u"phase_resistance_ohm"_s].toDouble() > 0;
    const bool has_l = params[u"phase_inductance_h"_s].toDouble() > 0;
    return (has_r && has_l) ? u"done"_s : (has_r ? u"partial"_s : u"idle"_s);
  }
  if (index == 2) {
    if (!params[u"commutation_calibrated"_s].toInt()) return u"idle"_s;
    return params[u"encoder_correction_enabled"_s].toInt() ? u"done"_s
                                                           : u"partial"_s;
  }
  return params[u"cogging_enabled"_s].toInt() ? u"done"_s : u"idle"_s;
}

}  // namespace

GuideCalibrationViewModel::GuideCalibrationViewModel(QObject* parent)
    : QObject(parent), write_feedback_timer_(new QTimer(this)) {
  const AppearanceTheme default_theme;
  curve_line_color_ = default_theme.semanticInk(default_theme.accent(),
                                                default_theme.surface());

  for (const auto& spec : kCalParamSpecs) {
    const QString key = QString::fromLatin1(spec.key);
    param_specs_.append(QVariantMap{
        {u"key"_s, key},
        {u"label"_s, QString::fromUtf16(spec.label)},
        {u"unit"_s, QString::fromUtf16(spec.unit)},
        {u"minVal"_s, spec.min_val},
        {u"maxVal"_s, spec.max_val},
        {u"step"_s, spec.step},
        {u"decimals"_s, spec.decimals},
        {u"defaultVal"_s, spec.default_val},
    });
    param_baseline_.insert(key, spec.default_val);
    param_draft_.insert(key, spec.default_val);
  }

  write_feedback_timer_->setSingleShot(true);
  connect(write_feedback_timer_, &QTimer::timeout, this, [this] {
    syncParamsDialogState(false);
    emit stateChanged();
  });

  refresh();
}

void GuideCalibrationViewModel::setEncoderTableChecked(bool checked) {
  if (encoder_table_checked_ == checked) return;
  encoder_table_checked_ = checked;
  refresh();
}

void GuideCalibrationViewModel::setParamsDialogOpen(bool open) {
  if (params_dialog_open_ == open) return;
  params_dialog_open_ = open;
  syncParamsDialogState(open);
  emit stateChanged();
}

void GuideCalibrationViewModel::selectItem(int index) {
  if (index < 0 || index >= static_cast<int>(kCalibrationItems.size())) return;
  if (index_ == index) return;
  index_ = index;
  feedback_text_ =
      last_readbacks_.value(QString::fromLatin1(kCalibrationItems[index].task));
  refresh();
}

void GuideCalibrationViewModel::requestReadRam() { emit readRequested(); }

void GuideCalibrationViewModel::requestClearFault() {
  emit clearFaultRequested(
      device_[u"info"_s].toObject()[u"board_uid"_s].toString());
}

void GuideCalibrationViewModel::requestCancel() { emit cancelRequested(); }

void GuideCalibrationViewModel::requestRunCalibration() {
  const auto& item = kCalibrationItems[index_];
  pending_expected_ = snapshot_;
  pending_task_ = index_ == 2 ? (encoder_table_checked_ ? u"cal.encoder-basic"_s
                                                        : u"cal.commutation"_s)
                              : QString::fromLatin1(item.task);
  pending_action_ =
      index_ == 2 ? (encoder_table_checked_ ? u"encoder"_s : u"commutation"_s)
                  : QString::fromLatin1(item.action);
  pending_confirm_kind_ = u"run"_s;
  pending_confirm_title_ = QString::fromUtf16(item.title);
  pending_confirm_message_ = QString::fromUtf16(item.setup);
  if (!effect_text_.isEmpty()) {
    pending_confirm_message_ += u"\n\n"_s + effect_text_;
  }
  emit stateChanged();
}

void GuideCalibrationViewModel::requestRunEncoderRefine() {
  pending_expected_ = snapshot_;
  pending_task_ = u"cal.encoder-refine"_s;
  pending_action_ = u"encoder_refine"_s;
  pending_confirm_kind_ = u"run"_s;
  pending_confirm_title_ = u"编码器高阶滑行精修"_s;
  pending_confirm_message_ =
      u"正反向闭环拉速后关桥自由滑行，提取并抵消 5×–16× "
      u"无源编码器高阶误差，保留原有换相偏置与方向，并停用旧齿槽补偿。"_s
      u"\n\n请卸除外载，确认转轴可低负载自由高速旋转并留足滑行空间。"_s;
  emit stateChanged();
}

void GuideCalibrationViewModel::requestSaveToFlash() {
  pending_expected_ = snapshot_;
  pending_task_ = u"config.save"_s;
  pending_action_ = u"save"_s;
  pending_confirm_kind_ = u"save"_s;
  pending_confirm_title_ = u"保存到 Flash"_s;
  pending_confirm_message_ =
      u"将当前 RAM 的全部参数和两张补偿表保存到 Flash。"_s;
  emit stateChanged();
}

void GuideCalibrationViewModel::requestVerifyFlash() {
  pending_expected_ = saved_;
  pending_task_ = u"verify"_s;
  pending_action_ = u"verify"_s;
  pending_confirm_kind_ = u"verify"_s;
  pending_confirm_title_ = u"重启读回核对"_s;
  pending_confirm_message_ = pending_expected_[u"source"_s] == u"simulation"_s
                                 ? u"模拟重启并核对保存的配置？"_s
                                 : u"已人工重启并重新连接这块板卡？"_s;
  emit stateChanged();
}

void GuideCalibrationViewModel::confirmPendingAction() {
  if (pending_confirm_kind_.isEmpty()) return;
  const QString task = pending_task_;
  const QString action = pending_action_;
  const QJsonObject expected = pending_expected_;
  cancelPendingAction();
  emit actionRequested(task, action, expected);
}

void GuideCalibrationViewModel::cancelPendingAction() {
  if (pending_confirm_kind_.isEmpty()) return;
  pending_confirm_kind_.clear();
  pending_confirm_title_.clear();
  pending_confirm_message_.clear();
  pending_task_.clear();
  pending_action_.clear();
  pending_expected_ = {};
  emit stateChanged();
}

void GuideCalibrationViewModel::openParametersDialog() {
  const bool fresh = hasFreshSnapshot();
  for (const auto& spec : kCalParamSpecs) {
    const QString key = QString::fromLatin1(spec.key);
    const auto v = parameters_.value(key);
    const double base = fresh && v.isDouble() && std::isfinite(v.toDouble())
                            ? v.toDouble()
                            : spec.default_val;
    param_baseline_.insert(key, base);
    param_draft_.insert(key, base);
  }
  params_dialog_open_ = true;
  syncParamsDialogState(true);
  emit stateChanged();
}

void GuideCalibrationViewModel::closeParametersDialog() {
  setParamsDialogOpen(false);
}

double GuideCalibrationViewModel::paramDraftValue(const QString& key) const {
  const auto it = param_draft_.constFind(key);
  if (it != param_draft_.constEnd()) return it->toDouble();
  return 0.0;
}

void GuideCalibrationViewModel::setParamDraftValue(const QString& key,
                                                   double value) {
  if (!std::isfinite(value)) return;
  if (bench::sameRamValue(param_draft_.value(key).toDouble(), value) &&
      !write_pending_ && !write_confirmed_ && write_error_.isEmpty()) {
    return;
  }
  clearWriteFeedback();
  param_draft_.insert(key, value);
  syncParamsDialogState(false);
  emit stateChanged();
}

void GuideCalibrationViewModel::resetParametersToDefault() {
  if (!canEditParams()) return;
  clearWriteFeedback();
  for (const auto& spec : kCalParamSpecs) {
    param_draft_.insert(QString::fromLatin1(spec.key), spec.default_val);
  }
  syncParamsDialogState(true);
  emit stateChanged();
}

void GuideCalibrationViewModel::applyParametersToRam() {
  if (!canEditParams()) return;
  const QJsonObject diff = dirtyParamValues();
  if (!diff.isEmpty()) emit writeParametersRequested(diff);
}

bool GuideCalibrationViewModel::selectTask(const QString& task) {
  const int index = TaskIndex(task);
  if (index < 0) return false;
  if (index == 2 && task == u"cal.commutation"_s) {
    encoder_table_checked_ = false;
  } else if (index == 2 &&
             (task == u"cal.encoder-basic"_s || task == u"cal.encoder"_s)) {
    encoder_table_checked_ = true;
  }
  index_ = index;
  feedback_text_ =
      last_readbacks_.value(QString::fromLatin1(kCalibrationItems[index].task));
  refresh();
  return true;
}

bool GuideCalibrationViewModel::hasFreshSnapshot() const {
  const QString uid = device_[u"info"_s].toObject()[u"board_uid"_s].toString();
  return available_ && !uid.isEmpty() && snapshot_[u"board_uid"_s] == uid;
}

void GuideCalibrationViewModel::setAppearance(const AppearanceTheme& theme) {
  const QColor ink = theme.semanticInk(theme.accent(), theme.surface());
  if (curve_line_color_ == ink) return;
  curve_line_color_ = ink;
  emit stateChanged();
}

void GuideCalibrationViewModel::setSnapshot(const QJsonObject& snapshot,
                                            const QString& completed_task) {
  const bool same_device =
      snapshot.isEmpty() || (snapshot_uid_ == snapshot[u"board_uid"_s] &&
                             snapshot_source_ == snapshot[u"source"_s]);
  const QJsonObject pending = same_device ? dirtyParamValues() : QJsonObject{};
  const QJsonObject previous = same_device ? parameters_ : QJsonObject{};
  if (!same_device) {
    last_readbacks_.clear();
    clearWriteFeedback();
  }
  if (!snapshot.isEmpty()) {
    snapshot_uid_ = snapshot[u"board_uid"_s];
    snapshot_source_ = snapshot[u"source"_s];
  }
  snapshot_ = snapshot;
  parameters_ = snapshot[u"source"_s] == u"simulation"_s
                    ? snapshot[u"parameters"_s].toObject()
                    : guide::configurationParameters(snapshot);

  const int completed_idx = TaskIndex(completed_task);
  if (completed_idx >= 0 && !snapshot.isEmpty()) {
    QString change = SummaryForItem(completed_idx, parameters_);
    if (!previous.isEmpty() &&
        SummaryForItem(completed_idx, previous) != change) {
      change = SummaryForItem(completed_idx, previous) + u" → "_s + change;
    }
    const QString key =
        QString::fromLatin1(kCalibrationItems[completed_idx].task);
    last_readbacks_[key] =
        QTime::currentTime().toString(u"HH:mm:ss"_s) + u" 已读回 · "_s + change;
    if (completed_idx == index_) {
      feedback_text_ = last_readbacks_[key];
    }
  }

  const bool dialog_open = params_dialog_open_;
  if (dialog_open && hasFreshSnapshot()) {
    syncBaselineFromSnapshot();
    for (auto it = param_baseline_.constBegin();
         it != param_baseline_.constEnd(); ++it) {
      if (!pending.contains(it.key())) {
        param_draft_.insert(it.key(), it.value());
      }
    }
  }
  refresh();
  if (dialog_open && hasFreshSnapshot()) {
    syncParamsDialogState(true);
    emit stateChanged();
  }
}

void GuideCalibrationViewModel::setSavedSnapshot(const QJsonObject& snapshot) {
  if (snapshot == saved_) return;
  saved_ = snapshot;
  refresh();
}

void GuideCalibrationViewModel::setState(const QJsonObject& device,
                                         bool available, bool busy,
                                         bool unknown,
                                         bool status_or_local_write) {
  if (available == available_ && busy == busy_ && unknown == unknown_ &&
      device == device_ && status_or_local_write == quiet_operation_) {
    return;
  }
  const bool was_fresh = hasFreshSnapshot();
  const QJsonObject info = device[u"info"_s].toObject();
  const QString new_uid = info.value(u"board_uid"_s).toString();
  const QString old_uid =
      snapshot_uid_.isString()
          ? snapshot_uid_.toString()
          : device_[u"info"_s].toObject().value(u"board_uid"_s).toString();
  const bool readback_reset = info.isEmpty() &&
                              device[u"status"_s].toObject().isEmpty() &&
                              device[u"readiness"_s].toObject().isEmpty();
  const bool source_changed =
      available_ &&
      (!available || readback_reset ||
       (!old_uid.isEmpty() && !new_uid.isEmpty() && old_uid != new_uid));
  if (source_changed) {
    clearWriteFeedback();
    last_readbacks_.clear();
    if (snapshot_[u"board_uid"_s] != new_uid || !available) {
      snapshot_uid_ = {};
      snapshot_source_ = {};
    }
    if (!pending_confirm_kind_.isEmpty()) {
      pending_confirm_kind_.clear();
      pending_confirm_title_.clear();
      pending_confirm_message_.clear();
      pending_task_.clear();
      pending_action_.clear();
      pending_expected_ = {};
    }
  }
  device_ = device;
  available_ = available;
  busy_ = busy;
  unknown_ = unknown;
  quiet_operation_ = status_or_local_write;
  if (was_fresh == hasFreshSnapshot()) {
    refreshState(source_changed);
  } else {
    refresh();
  }
  if (source_changed) {
    param_draft_ = param_baseline_;
    syncParamsDialogState(true);
    emit stateChanged();
  }
}

void GuideCalibrationViewModel::setExecuting(bool executing) {
  if (executing == executing_) return;
  executing_ = executing;
  refreshState();
}

void GuideCalibrationViewModel::showMessage(const QString& message) {
  if (feedback_text_ == message) return;
  feedback_text_ = message;
  emit stateChanged();
}

void GuideCalibrationViewModel::setParameterWritePending() {
  clearWriteFeedback();
  write_pending_ = true;
  write_feedback_timer_->start(250);
  syncParamsDialogState(false);
  emit stateChanged();
}

void GuideCalibrationViewModel::notifyParameterWriteFailed(
    const QString& summary, bool verification_uncertain) {
  clearWriteFeedback();
  write_error_ = summary;
  write_uncertain_ = verification_uncertain;
  syncParamsDialogState(false);
  feedback_text_ = summary;
  emit stateChanged();
}

void GuideCalibrationViewModel::notifyParametersWritten(
    const QJsonObject& parameters, const QString& summary) {
  for (auto it = parameters.constBegin(); it != parameters.constEnd(); ++it) {
    parameters_.insert(it.key(), it.value());
    param_baseline_.insert(it.key(), it.value());
    param_draft_.insert(it.key(), it.value());
  }
  const bool confirm_write = write_pending_;
  clearWriteFeedback();
  write_confirmed_ = confirm_write;
  write_confirmed_summary_ = confirm_write ? summary : QString{};
  refresh();
  syncParamsDialogState(true);
  emit stateChanged();
}

bool GuideCalibrationViewModel::isDeviceIdle() const {
  const QJsonObject status = device_[u"status"_s].toObject();
  const auto off = [&](const QString& k) {
    return status[k] == 0 || status[k] == false;
  };
  return hasFreshSnapshot() && device::hasConfirmedProtection(status) &&
         status[u"state"_s] == u"idle"_s && off(u"pwm"_s) && off(u"armed"_s) &&
         off(u"zero_active"_s) && off(u"fault"_s) && off(u"board_fault"_s);
}

bool GuideCalibrationViewModel::canEditParams() const {
  return !busy_ && !write_pending_ && !unknown_ && isDeviceIdle();
}

bool GuideCalibrationViewModel::statusFaulted() const {
  return available_ && device::reportsFault(device_[u"status"_s].toObject());
}

void GuideCalibrationViewModel::clearWriteFeedback() {
  write_feedback_timer_->stop();
  write_pending_ = false;
  write_confirmed_ = false;
  write_uncertain_ = false;
  write_confirmed_summary_.clear();
  if (!write_error_.isEmpty() && feedback_text_ == write_error_) {
    feedback_text_.clear();
  }
  write_error_.clear();
}

void GuideCalibrationViewModel::syncBaselineFromSnapshot() {
  const bool fresh = hasFreshSnapshot();
  if (!fresh && params_dialog_open_) return;
  for (const auto& spec : kCalParamSpecs) {
    const QString key = QString::fromLatin1(spec.key);
    const auto v = parameters_.value(key);
    const double base = fresh && v.isDouble() && std::isfinite(v.toDouble())
                            ? v.toDouble()
                            : spec.default_val;
    param_baseline_.insert(key, base);
    if (!params_dialog_open_) {
      param_draft_.insert(key, base);
    }
  }
}

QJsonObject GuideCalibrationViewModel::dirtyParamValues() const {
  QJsonObject diff;
  for (const auto& spec : kCalParamSpecs) {
    const QString key = QString::fromLatin1(spec.key);
    const double draft = param_draft_.value(key).toDouble(spec.default_val);
    const double base = param_baseline_.value(key).toDouble(spec.default_val);
    if (!bench::sameRamValue(draft, base)) diff.insert(key, draft);
  }
  return diff;
}

void GuideCalibrationViewModel::syncParamsDialogState(bool emit_values) {
  const bool fresh = hasFreshSnapshot();
  const bool editable = canEditParams();
  const bool dirty = fresh && !dirtyParamValues().isEmpty();

  params_editable_ = editable;
  params_apply_enabled_ = editable && dirty;
  params_sync_text_ = unknown_          ? u"输出状态未知"_s
                      : statusFaulted() ? u"设备故障"_s
                      : write_pending_ && !write_feedback_timer_->isActive()
                          ? u"写入中…"_s
                      : !write_error_.isEmpty()
                          ? (write_uncertain_ ? u"读回未确认"_s : u"写入失败"_s)
                      : dirty            ? u"待写入 RAM"_s
                      : write_confirmed_ ? u"已写入 RAM"_s
                      : fresh            ? u"RAM 已读回"_s
                                         : u"未读回"_s;
  params_note_text_ =
      write_error_.isEmpty()
          ? u"关桥空闲时可写入 RAM 标定限值与扫转速度；不自动写入 Flash。"_s
          : write_error_;
  params_sync_attention_ = dirty || !write_error_.isEmpty();
  params_sync_tooltip_ =
      write_confirmed_ ? write_confirmed_summary_ : QString{};

  if (emit_values) {
    emit paramValuesChanged();
  }
}

void GuideCalibrationViewModel::refresh() {
  const QJsonObject p = hasFreshSnapshot() ? parameters_ : QJsonObject{};
  const auto& item = kCalibrationItems[index_];
  const bool enc_enabled = encoder_table_checked_;

  item_title_ = QString::fromUtf16(item.title);
  description_text_ = QString::fromUtf16(item.description);
  setup_text_ = QString::fromUtf16(item.setup);
  effect_text_ =
      index_ == 1 ? u"将依次执行相电阻（cal r）和相电感（cal l）。"_s
      : index_ == 2
          ? (enc_enabled
                 ? u"更新方向与换相偏置，启用新的编码器误差表，并停用旧齿槽补偿。"_s
                 : u"更新方向与换相偏置，停用旧编码器误差表和齿槽补偿。"_s)
          : QString{};

  items_model_.clear();
  for (int i = 0; i < static_cast<int>(kCalibrationItems.size()); ++i) {
    const bool show_group =
        i == 0 || QString::fromUtf16(kCalibrationItems[i - 1].group) !=
                      QString::fromUtf16(kCalibrationItems[i].group);
    items_model_.append(QVariantMap{
        {u"index"_s, i},
        {u"task"_s, QString::fromLatin1(kCalibrationItems[i].task)},
        {u"action"_s, QString::fromLatin1(kCalibrationItems[i].action)},
        {u"group"_s, QString::fromUtf16(kCalibrationItems[i].group)},
        {u"showGroupHeader"_s, show_group},
        {u"title"_s, QString::fromUtf16(kCalibrationItems[i].title)},
        {u"summary"_s, SummaryForItem(i, p)},
        {u"dotTone"_s, DotToneForItem(i, available_, p)},
    });
  }

  metrics_.clear();
  auto append_metric = [&](const QString& name, const QString& key,
                           const QString& unit = {}, double factor = 1.0,
                           bool valid = true) {
    const QString val =
        valid && p.contains(key)
            ? (FormatNumber(p, key, factor) + u" "_s + unit).trimmed()
            : u"—"_s;
    metrics_.append(QVariantMap{{u"name"_s, name}, {u"value"_s, val}});
  };

  const bool comm = p[u"commutation_calibrated"_s].toInt() != 0;
  if (index_ == 0) {
    const int mask = p[u"current_zero_valid_mask"_s].toInt();
    for (int i = 0; i < 3; ++i) {
      append_metric(QString(QChar('A' + i)) + u" 相零偏"_s,
                    u"offset_"_s + QString(QChar('a' + i)), u"counts"_s, 1.0,
                    (mask & (1 << i)) != 0);
    }
  } else if (index_ == 1) {
    append_metric(u"相电阻 R"_s, u"phase_resistance_ohm"_s, u"Ω"_s, 1.0,
                  p[u"phase_resistance_ohm"_s].toDouble() > 0);
    append_metric(u"相电感 L"_s, u"phase_inductance_h"_s, u"mH"_s, 1000.0,
                  p[u"phase_inductance_h"_s].toDouble() > 0);
    append_metric(u"校准电流上限"_s, u"calibration_current_a"_s, u"A"_s);
  } else if (index_ == 2) {
    append_metric(u"编码器方向"_s, u"direction"_s, {}, 1.0, comm);
    append_metric(u"换相偏置"_s, u"electrical_offset_rad"_s, u"rad"_s, 1.0,
                  comm);
    append_metric(u"校正满幅"_s, u"encoder_correction_scale_turns"_s, u"°"_s,
                  360.0, p[u"encoder_correction_enabled"_s].toInt() != 0);
  } else {
    append_metric(u"补偿满幅"_s, u"cogging_scale_a"_s, u"mA"_s, 1000.0,
                  p[u"cogging_enabled"_s].toInt() != 0);
    append_metric(u"运行限流"_s, u"current_limit_a"_s, u"A"_s);
    append_metric(u"转矩常数 Kt"_s, u"torque_constant_nm_per_a"_s, u"N·m/A"_s);
  }

  const bool enc = index_ == 2;
  const QString table_key = enc ? u"encoder_correction"_s : u"cogging"_s;
  const QJsonArray arr = snapshot_[u"tables"_s].toObject()[table_key].toArray();
  curve_nodes_.clear();
  curve_nodes_.reserve(arr.size());
  for (const auto& v : arr) {
    curve_nodes_.append(v.toInt());
  }
  curve_scale_ = enc ? p[u"encoder_correction_scale_turns"_s].toDouble() * 360.0
                     : p[u"cogging_scale_a"_s].toDouble() * 1000.0;
  curve_encoder_ = enc;
  show_curve_ = (enc || index_ == 3) &&
                p[table_key + u"_enabled"_s].toInt() != 0 &&
                curve_nodes_.size() == 256;
  show_curve_empty_ = (enc || index_ == 3) && !show_curve_;
  curve_scale_max_text_ = QString::number(curve_scale_, 'g', 3);
  curve_scale_min_text_ = QString::number(-curve_scale_, 'g', 3);

  refreshState();
}

void GuideCalibrationViewModel::refreshState(bool emit_param_values) {
  const QString uid = device_[u"info"_s].toObject()[u"board_uid"_s].toString();
  const bool fresh = hasFreshSnapshot();
  const auto& item = kCalibrationItems[index_];
  const QJsonObject status = device_[u"status"_s].toObject();
  const auto off = [&](const QString& k) {
    return status[k] == 0 || status[k] == false;
  };
  const bool latched = statusFaulted();

  fault_strip_visible_ = latched;
  if (latched) {
    fault_text_ =
        u"设备故障已锁存　"_s + bench::faultDescriptions(status).join(u" · "_s);
    can_clear_fault_ =
        !uid.isEmpty() &&
        (status[u"state"_s] == u"fault"_s || status[u"state"_s] == u"idle"_s) &&
        device::hasConfirmedProtection(status) && !busy_ && !unknown_ &&
        off(u"pwm"_s) && off(u"armed"_s) && off(u"zero_active"_s);
  } else {
    fault_text_.clear();
    can_clear_fault_ = false;
  }

  const bool idle = isDeviceIdle();
  const QString ready_action =
      index_ == 1
          ? u"r"_s
          : (index_ == 2
                 ? (encoder_table_checked_ ? u"encoder"_s : u"commutation"_s)
                 : QString::fromLatin1(item.action));
  const QJsonObject reply =
      device_[u"readiness"_s].toObject()[ready_action].toObject();
  const bool device_ready =
      idle &&
      (index_ == 0 || (reply[u"ok"_s] == true && reply[u"ready"_s] == true));

  ready_text_ = unknown_                                  ? u"输出未知"_s
                : !available_                             ? u"未连接"_s
                : latched                                 ? u"故障锁存"_s
                : !device::hasConfirmedProtection(status) ? u"状态未知"_s
                : busy_ && !quiet_operation_              ? u"设备忙"_s
                : !fresh                                  ? u"等待读取 RAM"_s
                : device_ready ? u"设备就绪"_s
                               : u"未就绪 "_s + reply[u"reason"_s].toString();

  const bool enabled = !busy_ && !unknown_;
  can_start_calibration_ = enabled && device_ready;
  const QJsonObject refine_reply =
      device_[u"readiness"_s].toObject()[u"encoder_refine"_s].toObject();
  const bool refine_ready =
      idle && refine_reply[u"ok"_s] == true && refine_reply[u"ready"_s] == true;
  can_start_encoder_refine_ = enabled && fresh && refine_ready;
  encoder_refine_ready_text_ =
      refine_reply.isEmpty()
          ? u"当前固件未报告高阶精修就绪状态"_s
          : (refine_ready
                 ? u"高阶滑行精修就绪"_s
                 : u"未就绪 "_s + refine_reply[u"reason"_s].toString());
  can_open_params_ = enabled && available_;
  can_read_ram_ = enabled && available_ && !uid.isEmpty() && !latched;

  const bool equal = fresh && saved_[u"board_uid"_s] == uid &&
                     saved_[u"parameters"_s] == snapshot_[u"parameters"_s] &&
                     saved_[u"tables"_s] == snapshot_[u"tables"_s];
  storage_text_ = !fresh  ? u"等待读取 RAM"_s
                  : equal ? u"当前 RAM 与保存快照一致"_s
                  : !last_readbacks_.isEmpty()
                      ? u"标定结果已读回 RAM，可保存整份配置。"_s
                      : u"保存整份 RAM 配置，包含两张补偿表。"_s;
  can_save_flash_ = enabled && idle && !equal;
  verify_visible_ = !uid.isEmpty() && saved_[u"board_uid"_s] == uid;
  can_verify_flash_ = enabled && idle;

  syncBaselineFromSnapshot();
  syncParamsDialogState(emit_param_values || !params_dialog_open_);
  emit stateChanged();
}
