/** @file guide_calibration_view_model.cpp
 *  @brief 实现电机校准向导页面的 3 工装阶段 × 7
 *  步防耦合状态机、256 点表曲线与 6 项标定 RAM 参数管理。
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
#include "commissioning/parameter_identification.hpp"
#include "device/status_readback.hpp"
#include "hardware_guide/guide_saved_configuration.hpp"
#include "hardware_guide/guide_spin_view_model_impl.hpp"

using namespace Qt::StringLiterals;

namespace {

struct CalibrationItemSpec {
  const char* task;
  const char* action;
  const char16_t* group;
  const char16_t* fixture_label;
  const char* fixture_tone;
  const char16_t* owner_label;
  bool optional_step;
  const char16_t* title;
  const char16_t* description;
  const char16_t* setup;
  const char16_t* doing;
  const char16_t* isolation;
  const char16_t* invalidation;
};

constexpr std::array<CalibrationItemSpec, 7> kCalibrationItems{{
    {"sense.zero", "zero", u"关桥静态", u"不用工装", "neutral", u"固件内置",
     false, u"三相电流校零",
     u"在关桥零电流下测 A、B、C 三相的 ADC "
     u"零偏，作为后面所有电流测量的基准。",
     u"轴静止，三相实际电流为零", u"正在关桥测量，轴不会动",
     u"PWM 全关，不启用任何补偿。", u"第 2、3、5 步建议复测。"},
    {"cal.rl", "rl", u"锁轴电气", u"锁紧轴", "lock", u"固件内置", false,
     u"相电阻与相电感",
     u"先用两档电压的稳态电流差算相电阻，再用电流瞬态算相电感。电阻失败时不再"
     u"测电感。",
     u"电机轴已锁紧，晃动小于 4 码（0.088°），可随时断电",
     u"正在锁轴通电，轴不应转动", u"开环 αβ 脉冲，不走电流环和死区补偿。",
     u"第 3、5 步建议复测。"},
    {"cal.deadtime", "deadtime", u"锁轴电气", u"锁紧轴", "lock",
     u"上位机，可选", true, u"死区电压辨识",
     u"和第 2 步共用一次锁轴。正反双向扫小电流，拟合过零处的电压台阶，得出死区"
     u"补偿。",
     u"轴仍然锁紧，刚测完相电阻", u"正在锁轴扫小电流，轴不应转动",
     u"临时把死区补偿清零，失败或取消时自动恢复。", u"第 5 步建议复测。"},
    {"cal.sweep", "sweep", u"松轴旋转", u"松开锁轴，卸下外载", "spin",
     u"固件内置", false, u"换相与低阶编码器",
     u"正反向慢速扫转，确定编码器方向和换相偏置，同时生成保留 1×–4× "
     u"谐波的角度校正表。",
     u"已松开锁轴并卸除外载，极对数核对过，正反方向都能转一圈以上",
     u"正在开环扫转，轴会转动",
     u"开环电压矢量拖动，旁路旧编码器表、齿槽表和前馈。",
     u"第 6、7 步失效，第 5 步建议复测。"},
    {"cal.identify", "identify", u"松轴旋转", u"松开锁轴，卸下外载", "spin",
     u"上位机，500 Hz 推流", false, u"电磁与机械参数辨识",
     u"用正反 Iq 脉冲拉速，再零电流滑行，一次测出 "
     u"Kt、正反向摩擦和转动惯量 J，并算出速度环初值。",
     u"轴空载自由旋转，没有重力或恒定外载", u"正在加速和滑行，轴会快速转动",
     u"临时关闭齿槽补偿，旁路摩擦和惯量前馈。", u"不影响角度表和齿槽表。"},
    {"cal.encoder-refine", "encoder_refine", u"松轴旋转", u"松开锁轴，卸下外载",
     "spin", u"固件内置，推荐", false, u"编码器高阶滑行精修",
     u"正反向拉速后关桥滑行，按原始码过格的耗时，在第 4 步的基础上补上 5× "
     u"以上的高阶误差。",
     u"轴空载，留足双向滑行减速空间", u"正在拉速后关桥滑行，轴会快速转动",
     u"测量窗口完全关桥，零电流、零前馈。", u"第 7 步失效。"},
    {"algorithm.cogging-calibration", "cogging", u"松轴旋转",
     u"松开锁轴，卸下外载", "spin", u"固件内置，推荐", false, u"齿槽力矩标定",
     u"正反向闭环扫转，在 256 个机械位置学习抵消齿槽力矩的补偿电流。",
     u"已卸除周期性负载，双向都有多圈行程", u"正在闭环扫转，轴会转动",
     u"关闭旧齿槽表并清零前馈，正反均值抵消摩擦。",
     u"这是最后一步标定，没有下游。"},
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
  if (task == u"cal.deadtime"_s) return 2;
  if (task == u"cal.commutation"_s || task == u"cal.encoder-basic"_s ||
      task == u"cal.encoder"_s || task == u"cal.sweep"_s) {
    return 3;
  }
  if (task == u"cal.identify"_s || task == u"cal.identify-no-loop"_s) return 4;
  if (task == u"cal.encoder-refine"_s) return 5;
  if (task == u"algorithm.cogging-calibration"_s) return 6;
  return -1;
}

int JumpIndexForReason(const QString& reason) {
  if (reason == u"current_zero"_s) return 0;
  if (reason == u"phase_resistance"_s || reason == u"phase_inductance"_s) {
    return 1;
  }
  if (reason == u"commutation"_s) return 3;
  if (reason == u"torque_constant"_s || reason == u"velocity_kp"_s ||
      reason == u"position_kp"_s) {
    return 4;
  }
  return -1;
}

QString FormatNumber(const QJsonObject& params, const QString& key,
                     double scale = 1.0, int precision = 6) {
  return params[key].isDouble()
             ? QString::number(params[key].toDouble() * scale, 'g', precision)
             : u"—"_s;
}

bool SoftTravelEnabled(const QJsonObject& p) {
  return p[u"soft_min_turns"_s].toDouble() < p[u"soft_max_turns"_s].toDouble();
}

bool RamDoneForItem(int index, const QJsonObject& p, bool refined_in_session) {
  if (p.isEmpty()) return false;
  switch (index) {
    case 0:
      return p[u"current_zero_valid_mask"_s].toInt() == 7;
    case 1:
      return p[u"phase_resistance_ohm"_s].toDouble() > 0.0 &&
             p[u"phase_inductance_h"_s].toDouble() > 0.0;
    case 2:
      return p[u"deadtime_comp_v"_s].toDouble() > 0.0;
    case 3:
      return p[u"commutation_calibrated"_s].toInt() != 0;
    case 4:
      return p[u"torque_constant_nm_per_a"_s].toDouble() > 0.0 &&
             p[u"inertia_kg_m2"_s].toDouble() > 0.0;
    case 5:
      return refined_in_session &&
             p[u"encoder_correction_enabled"_s].toInt() != 0;
    case 6:
      return p[u"cogging_enabled"_s].toInt() != 0;
    default:
      return false;
  }
}

QString SummaryForItem(int index, const QJsonObject& params,
                       const QString& flow_state, bool refined_in_session) {
  if (params.isEmpty()) return u"未读回"_s;
  if (flow_state == u"skipped"_s) {
    return u"已跳过"_s;
  }
  if (flow_state == u"invalidated"_s) return u"已失效"_s;
  switch (index) {
    case 0:
      return params[u"current_zero_valid_mask"_s].toInt() == 7 ? u"三相有效"_s
                                                               : u"待标定"_s;
    case 1: {
      const bool has_r = params[u"phase_resistance_ohm"_s].toDouble() > 0;
      const bool has_l = params[u"phase_inductance_h"_s].toDouble() > 0;
      if (has_r && has_l) {
        return FormatNumber(params, u"phase_resistance_ohm"_s) + u" Ω · "_s +
               FormatNumber(params, u"phase_inductance_h"_s, 1000.0) + u" mH"_s;
      }
      return has_r ? u"R 已测 · L 待测"_s : u"待标定"_s;
    }
    case 2:
      return params[u"deadtime_comp_v"_s].toDouble() > 0
                 ? FormatNumber(params, u"deadtime_comp_v"_s, 1.0, 3) + u" V"_s
                 : u"可选"_s;
    case 3:
      if (!params[u"commutation_calibrated"_s].toInt()) return u"待标定"_s;
      return params[u"encoder_correction_enabled"_s].toInt()
                 ? (refined_in_session ? u"256 点精修表"_s : u"1–4× 表"_s)
                 : u"无表"_s;
    case 4:
      return params[u"torque_constant_nm_per_a"_s].toDouble() > 0
                 ? u"Kt "_s + FormatNumber(
                                  params, u"torque_constant_nm_per_a"_s, 1.0, 4)
                 : u"待标定"_s;
    case 5:
      return refined_in_session ? u"256 点已精修"_s : u"待精修"_s;
    default:
      return params[u"cogging_enabled"_s].toInt()
                 ? u"±"_s +
                       FormatNumber(params, u"cogging_scale_a"_s, 1000.0, 3) +
                       u" mA"_s
                 : u"未启用"_s;
  }
}

QString DotToneForItem(int index, bool available, const QJsonObject& params,
                       const QString& flow_state, bool refined_in_session) {
  if (!available || params.isEmpty()) return u"idle"_s;
  if (flow_state == u"invalidated"_s) return u"invalidated"_s;
  if (flow_state == u"stale"_s) return u"stale"_s;
  if (flow_state == u"skipped"_s) return u"skipped"_s;
  if (flow_state == u"done"_s ||
      RamDoneForItem(index, params, refined_in_session)) {
    return u"done"_s;
  }
  if (index == 1 && params[u"phase_resistance_ohm"_s].toDouble() > 0) {
    return u"partial"_s;
  }
  if (index == 3 && params[u"commutation_calibrated"_s].toInt() != 0 &&
      !params[u"encoder_correction_enabled"_s].toInt()) {
    return u"partial"_s;
  }
  return u"idle"_s;
}

constexpr double kTwoPi = 6.28318530717958647692;
constexpr int kEncoderTableSize = 256;

// 固件步骤 4 仅重构 1–4× 谐波，步骤 6 做 256
// 点非参数精修。重连时无独立标量标志， 直接对已启用的 256 点表归一化后做 5–40×
// DFT 检测，兼容 v7（±127）与 v8（±32767）。
bool HasHighOrderEncoderHarmonics(const QJsonObject& snapshot,
                                  const QJsonObject& params) {
  if (params[u"encoder_correction_enabled"_s].toInt() == 0 ||
      !(params[u"encoder_correction_scale_turns"_s].toDouble() > 0.0)) {
    return false;
  }
  const QJsonArray arr =
      snapshot[u"tables"_s].toObject()[u"encoder_correction"_s].toArray();
  if (arr.size() != kEncoderTableSize) return false;
  const int ver = snapshot[u"config_version"_s].toInt();
  const double full_scale = (ver > 0 && ver < 8) ? 127.0 : 32767.0;
  std::array<double, kEncoderTableSize> samples{};
  for (int i = 0; i < kEncoderTableSize; ++i) {
    samples[i] = arr[i].toDouble() / full_scale;
  }
  double max_high = 0.0;
  double high_sq = 0.0;
  for (int k = 5; k <= 40; ++k) {
    double c = 0.0;
    double s = 0.0;
    for (int i = 0; i < kEncoderTableSize; ++i) {
      const double angle = kTwoPi * k * i / kEncoderTableSize;
      c += samples[i] * std::cos(angle);
      s += samples[i] * std::sin(angle);
    }
    const double amp = (2.0 / kEncoderTableSize) * std::hypot(c, s);
    max_high = std::max(max_high, amp);
    high_sq += amp * amp;
  }
  return max_high >= (0.5 / 127.0) || std::sqrt(high_sq) >= (0.8 / 127.0);
}

/** 每一步实际读取的标定限值。 */
QStringList LimitKeysForStep(int index) {
  switch (index) {
    case 1:
      return {u"calibration_voltage_v"_s, u"calibration_current_a"_s,
              u"calibration_settle_s"_s, u"calibration_resistance_target_a"_s,
              u"calibration_resistance_max_beta_ratio"_s};
    case 2:
      return {u"calibration_voltage_v"_s, u"calibration_current_a"_s};
    case 3:
      return {u"calibration_voltage_v"_s, u"calibration_current_a"_s,
              u"calibration_speed_turns_s"_s};
    case 5:
      return {u"calibration_current_a"_s};
    case 6:
      return {u"calibration_current_a"_s, u"calibration_speed_turns_s"_s};
    default:
      return {};
  }
}

}  // namespace

GuideCalibrationViewModel::GuideCalibrationViewModel(QObject* parent)
    : QObject(parent), write_feedback_timer_(new QTimer(this)) {
  const AppearanceTheme default_theme;
  curve_line_color_ = default_theme.semanticInk(default_theme.accent(),
                                                default_theme.surface());
  resetFlowTracking();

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
    syncParamsState(false);
    emit stateChanged();
  });

  refresh();
}

void GuideCalibrationViewModel::resetFlowTracking() {
  step_flow_states_.fill(QString{});
  step_flow_reasons_.fill(QString{});
  encoder_refined_in_session_ = false;
  encoder_table_has_high_order_ = false;
  id_metrics_.clear();
}

void GuideCalibrationViewModel::applyCompletionPropagation(
    int completed_idx, bool prev_encoder_refined) {
  if (completed_idx < 0 || completed_idx >= kStepCount) return;
  step_flow_states_[completed_idx] = u"done"_s;
  step_flow_reasons_[completed_idx].clear();

  const bool refined = isEncoderRefined();
  auto mark_stale = [&](int idx, const QString& reason) {
    if (step_flow_states_[idx] == u"done"_s ||
        RamDoneForItem(idx, parameters_, refined)) {
      step_flow_states_[idx] = u"stale"_s;
      step_flow_reasons_[idx] = reason;
    }
  };
  auto mark_invalid = [&](int idx, const QString& reason) {
    if (step_flow_states_[idx] == u"done"_s ||
        step_flow_states_[idx] == u"stale"_s ||
        (idx == 5 && prev_encoder_refined) ||
        (idx == 6 && parameters_[u"cogging_enabled"_s].toInt() != 0)) {
      step_flow_states_[idx] = u"invalidated"_s;
      step_flow_reasons_[idx] = reason;
    }
  };

  switch (completed_idx) {
    case 0:
      mark_stale(1, u"第 1 步重跑过，建议复测。"_s);
      mark_stale(2, u"第 1 步重跑过，建议复测。"_s);
      mark_stale(4, u"第 1 步重跑过，建议复测。"_s);
      break;
    case 1:
      mark_stale(2, u"第 2 步重跑过，建议复测。"_s);
      mark_stale(4, u"第 2 步重跑过，建议复测。"_s);
      break;
    case 2:
      mark_stale(4, u"死区补偿变了，建议复测 Kt。"_s);
      break;
    case 3:
      mark_invalid(5, u"第 4 步重跑过，原来的精修结果已被覆盖。"_s);
      mark_invalid(6, u"第 4 步重跑过，旧齿槽表已停用。"_s);
      encoder_refined_in_session_ = false;
      mark_stale(4, u"换相偏置变了，建议复测 Kt 和摩擦。"_s);
      break;
    case 4:
      // 重跑 Kt / 摩擦 / J 不影响角度表或按电流（A）存储的齿槽表。
      break;
    case 5:
      encoder_refined_in_session_ = true;
      mark_invalid(6, u"第 6 步更新了角度表，旧齿槽表已停用。"_s);
      break;
    case 6:
      break;
  }
}

void GuideCalibrationViewModel::setEncoderTableChecked(bool checked) {
  if (encoder_table_checked_ == checked) return;
  encoder_table_checked_ = checked;
  refresh();
}

void GuideCalibrationViewModel::setApplyLoopInitChecked(bool checked) {
  apply_loop_init_user_edited_ = true;
  if (apply_loop_init_checked_ == checked) return;
  apply_loop_init_checked_ = checked;
  emit stateChanged();
}

void GuideCalibrationViewModel::setTargetVelocityBandwidthHz(double bw_hz) {
  if (!std::isfinite(bw_hz)) return;
  const double clamped = std::clamp(bw_hz, 3.0, 80.0);
  target_velocity_bw_user_edited_ = true;
  if (std::abs(target_velocity_bw_hz_ - clamped) < 1e-6) return;
  target_velocity_bw_hz_ = clamped;
  emit stateChanged();
}

void GuideCalibrationViewModel::selectItem(int index) {
  if (index < 0 || index >= kStepCount) return;
  if (index_ == index && tail_step_ == NoTail) return;
  index_ = index;
  tail_step_ = NoTail;
  setup_confirmed_ = false;
  feedback_text_ =
      last_readbacks_.value(QString::fromLatin1(kCalibrationItems[index].task));
  refresh();
}

void GuideCalibrationViewModel::selectTailStep(int step) {
  if (step != SaveStep && step != VerifyStep) return;
  if (tail_step_ == step) return;
  tail_step_ = step;
  setup_confirmed_ = false;
  emit stateChanged();
}

void GuideCalibrationViewModel::setSetupConfirmed(bool confirmed) {
  if (setup_confirmed_ == confirmed) return;
  setup_confirmed_ = confirmed;
  emit stateChanged();
}

QVariantList GuideCalibrationViewModel::tailItems() const {
  const auto state = flashState();
  const bool same = state == FlashState::Same;
  const QString save = state == FlashState::Unread       ? u"等待读回"_s
                       : state == FlashState::Unrecorded ? u"没有记录"_s
                       : same ? u"没有改动"_s
                              : u"%1 项待保存"_s.arg(pendingChanges().size());
  const bool warn = state == FlashState::Changed;
  return {QVariantMap{{u"step"_s, static_cast<int>(SaveStep)},
                      {u"mark"_s, u"存"_s},
                      {u"title"_s, u"保存到 Flash"_s},
                      {u"summary"_s, save},
                      {u"done"_s, same},
                      {u"warn"_s, warn}},
          QVariantMap{
              {u"step"_s, static_cast<int>(VerifyStep)},
              {u"mark"_s, u"核"_s},
              {u"title"_s, u"重启读回核对"_s},
              {u"summary"_s, verify_pending_ ? u"等重启核对"_s : u"不用核对"_s},
              {u"done"_s, same && !verify_pending_},
              {u"warn"_s, verify_pending_}}};
}

QVariantList GuideCalibrationViewModel::stepLimits() const {
  QVariantList limits;
  if (tail_step_ != NoTail) return limits;
  const auto keys = LimitKeysForStep(index_);
  for (const auto& spec : param_specs_) {
    const auto entry = spec.toMap();
    if (keys.contains(entry[u"key"_s].toString())) limits.append(entry);
  }
  return limits;
}

bool GuideCalibrationViewModel::stepLimitsDirty() const {
  const auto dirty = dirtyParamValues();
  const auto keys = LimitKeysForStep(index_);
  return std::any_of(keys.cbegin(), keys.cend(),
                     [&dirty](const auto& key) { return dirty.contains(key); });
}

void GuideCalibrationViewModel::selectLimit(const QString& key) {
  if (tail_step_ == NoTail && LimitKeysForStep(index_).contains(key)) return;
  for (int i = 0; i < kStepCount; ++i) {
    if (LimitKeysForStep(i).contains(key)) {
      selectItem(i);
      return;
    }
  }
}

void GuideCalibrationViewModel::setVerifyPending(bool pending) {
  if (verify_pending_ == pending) return;
  verify_pending_ = pending;
  emit stateChanged();
}

void GuideCalibrationViewModel::skipCurrentStep() {
  if (busy_ || index_ != 2) return;
  step_flow_states_[2] = u"skipped"_s;
  step_flow_reasons_[2] = u"已跳过，沿用 RAM 里现有的死区补偿。"_s;
  index_ = 3;
  setup_confirmed_ = false;
  feedback_text_ = last_readbacks_.value(
      QString::fromLatin1(kCalibrationItems[index_].task));
  refresh();
}

void GuideCalibrationViewModel::requestReadRam() { emit readRequested(); }

void GuideCalibrationViewModel::requestClearFault() {
  emit clearFaultRequested(
      device_[u"info"_s].toObject()[u"board_uid"_s].toString());
}

void GuideCalibrationViewModel::requestCancel() {
  if (!executing_ || cancelling_) return;
  cancelling_ = true;
  emit stateChanged();
  emit cancelRequested();
}

void GuideCalibrationViewModel::requestRunCalibration() {
  if (tail_step_ != NoTail || !can_start_calibration_ || !setup_confirmed_ ||
      stepLimitsDirty()) {
    return;
  }
  QString task = QString::fromLatin1(kCalibrationItems[index_].task);
  QString action = QString::fromLatin1(kCalibrationItems[index_].action);
  if (index_ == 3) {
    task =
        encoder_table_checked_ ? u"cal.encoder-basic"_s : u"cal.commutation"_s;
    action = encoder_table_checked_ ? u"encoder"_s : u"commutation"_s;
  } else if (index_ == 4 && !apply_loop_init_checked_) {
    task = u"cal.identify-no-loop"_s;
    action = u"identify_no_loop"_s;
  }
  // 每次执行都要重新确认现场，避免松轴、锁轴条件变了还沿用上次的勾选。
  setup_confirmed_ = false;
  emit stateChanged();
  emit actionRequested(task, action, snapshot_);
}

void GuideCalibrationViewModel::requestVerifyFlash() {
  if (!verify_visible_ || !can_verify_flash_ || !setup_confirmed_) return;
  setup_confirmed_ = false;
  emit stateChanged();
  emit actionRequested(u"verify"_s, u"verify"_s, saved_);
}

void GuideCalibrationViewModel::requestSaveToFlash() {
  if (!can_save_flash_) return;
  save_review_open_ = true;
  emit stateChanged();
}

void GuideCalibrationViewModel::confirmSaveToFlash() {
  if (!save_review_open_ || !can_save_flash_) return;
  save_review_open_ = false;
  emit stateChanged();
  emit actionRequested(u"config.save"_s, u"save"_s, snapshot_);
}

void GuideCalibrationViewModel::cancelSaveToFlash() {
  if (!save_review_open_) return;
  save_review_open_ = false;
  emit stateChanged();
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
  syncParamsState(false);
  emit stateChanged();
}

void GuideCalibrationViewModel::resetParametersToDefault() {
  if (!canEditParams()) return;
  clearWriteFeedback();
  const auto keys = LimitKeysForStep(index_);
  for (const auto& spec : kCalParamSpecs) {
    const QString key = QString::fromLatin1(spec.key);
    if (keys.contains(key)) param_draft_.insert(key, spec.default_val);
  }
  syncParamsState(true);
  emit stateChanged();
}

void GuideCalibrationViewModel::applyParametersToRam() {
  if (!canEditParams()) return;
  const QJsonObject diff = dirtyParamValues();
  if (diff.isEmpty()) return;
  // 写完后开始按钮会出现在同一位置，重新确认现场才能防止连点直接启动。
  setSetupConfirmed(false);
  emit writeParametersRequested(diff);
}

void GuideCalibrationViewModel::dropParamDrafts() {
  clearWriteFeedback();
  param_draft_ = param_baseline_;
  syncParamsState(true);
  emit stateChanged();
}

bool GuideCalibrationViewModel::selectTask(const QString& task) {
  const int index = TaskIndex(task);
  if (index < 0) return false;
  if (index == 3 && task == u"cal.commutation"_s) {
    encoder_table_checked_ = false;
  } else if (index == 3 &&
             (task == u"cal.encoder-basic"_s || task == u"cal.encoder"_s)) {
    encoder_table_checked_ = true;
  }
  if (index_ != index) setup_confirmed_ = false;
  index_ = index;
  tail_step_ = NoTail;
  feedback_text_ =
      last_readbacks_.value(QString::fromLatin1(kCalibrationItems[index].task));
  refresh();
  return true;
}

bool GuideCalibrationViewModel::hasFreshSnapshot() const {
  const QString uid = device_[u"info"_s].toObject()[u"board_uid"_s].toString();
  return available_ && !uid.isEmpty() && snapshot_[u"board_uid"_s] == uid;
}

GuideCalibrationViewModel::FlashState GuideCalibrationViewModel::flashState()
    const {
  if (!hasFreshSnapshot()) return FlashState::Unread;
  if (saved_[u"board_uid"_s] != snapshot_[u"board_uid"_s]) {
    return FlashState::Unrecorded;
  }
  return saved_[u"parameters"_s] == snapshot_[u"parameters"_s] &&
                 saved_[u"tables"_s] == snapshot_[u"tables"_s]
             ? FlashState::Same
             : FlashState::Changed;
}

QStringList GuideCalibrationViewModel::pendingChanges() const {
  if (flashState() != FlashState::Changed) return {};
  const QJsonObject before = saved_[u"source"_s] == u"simulation"_s
                                 ? saved_[u"parameters"_s].toObject()
                                 : guide::configurationParameters(saved_);
  const auto text = [](const QJsonValue& value) {
    return value.isDouble() ? QString::number(value.toDouble(), 'g', 6)
                            : value.toVariant().toString();
  };
  QStringList changes;
  for (auto it = parameters_.constBegin(); it != parameters_.constEnd(); ++it) {
    if (before[it.key()] == it.value()) continue;
    changes << u"%1　%2 → %3"_s.arg(it.key(), text(before[it.key()]),
                                    text(it.value()));
  }
  const QJsonObject old_tables = saved_[u"tables"_s].toObject();
  const QJsonObject new_tables = snapshot_[u"tables"_s].toObject();
  if (old_tables[u"encoder_correction"_s] !=
      new_tables[u"encoder_correction"_s]) {
    changes << u"编码器误差表　256 点已更新"_s;
  }
  if (old_tables[u"cogging"_s] != new_tables[u"cogging"_s]) {
    changes << u"齿槽补偿表　256 点已更新"_s;
  }
  return changes;
}

void GuideCalibrationViewModel::setAppearance(const AppearanceTheme& theme) {
  const QColor ink = theme.semanticInk(theme.accent(), theme.surface());
  if (curve_line_color_ == ink) return;
  curve_line_color_ = ink;
  emit stateChanged();
}

void GuideCalibrationViewModel::setIdentificationMetrics(
    const QString& task, const QJsonObject& metrics) {
  const int idx = TaskIndex(task);
  if (idx < 0 || metrics.isEmpty()) return;
  id_metrics_.insert(QString::fromLatin1(kCalibrationItems[idx].task), metrics);
}

void GuideCalibrationViewModel::setSnapshot(const QJsonObject& snapshot,
                                            const QString& completed_task) {
  const bool same_device =
      snapshot.isEmpty() || (snapshot_uid_ == snapshot[u"board_uid"_s] &&
                             snapshot_source_ == snapshot[u"source"_s]);
  const QJsonObject previous = same_device ? parameters_ : QJsonObject{};
  if (!same_device) {
    last_readbacks_.clear();
    resetFlowTracking();
    clearWriteFeedback();
    param_draft_ = param_baseline_;
    target_velocity_bw_user_edited_ = false;
    apply_loop_init_user_edited_ = false;
  }
  const bool prev_refined = same_device ? isEncoderRefined() : false;
  if (!snapshot.isEmpty()) {
    snapshot_uid_ = snapshot[u"board_uid"_s];
    snapshot_source_ = snapshot[u"source"_s];
  }
  snapshot_ = snapshot;
  parameters_ = snapshot[u"source"_s] == u"simulation"_s
                    ? snapshot[u"parameters"_s].toObject()
                    : guide::configurationParameters(snapshot);
  encoder_table_has_high_order_ =
      HasHighOrderEncoderHarmonics(snapshot_, parameters_);

  recommended_velocity_bw_hz_ = commissioning::recommendedVelocityBandwidthHz(
      parameters_[u"current_bandwidth_hz"_s].toDouble(),
      parameters_[u"pll_filter_hz"_s].toDouble());
  if (!target_velocity_bw_user_edited_) {
    target_velocity_bw_hz_ = recommended_velocity_bw_hz_;
  }
  if (!apply_loop_init_user_edited_ && !snapshot.isEmpty()) {
    apply_loop_init_checked_ =
        !(parameters_[u"velocity_kp"_s].toDouble() > 0.0);
  }

  const int completed_idx = TaskIndex(completed_task);
  if (completed_idx >= 0 && !snapshot.isEmpty()) {
    applyCompletionPropagation(completed_idx, prev_refined);
    const bool current_refined = isEncoderRefined();
    QString change =
        SummaryForItem(completed_idx, parameters_,
                       step_flow_states_[completed_idx], current_refined);
    if (!previous.isEmpty() &&
        SummaryForItem(completed_idx, previous, {}, prev_refined) != change) {
      change = SummaryForItem(completed_idx, previous, {}, prev_refined) +
               u" → "_s + change;
    }
    const QString key =
        QString::fromLatin1(kCalibrationItems[completed_idx].task);
    last_readbacks_[key] =
        QTime::currentTime().toString(u"HH:mm:ss"_s) + u" 已读回 · "_s + change;
    if (completed_idx == index_) {
      feedback_text_ = last_readbacks_[key];
    }
  }

  refresh();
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
    resetFlowTracking();
    if (snapshot_[u"board_uid"_s] != new_uid || !available) {
      snapshot_uid_ = {};
      snapshot_source_ = {};
    }
    save_review_open_ = false;
    setup_confirmed_ = false;
  }
  device_ = device;
  available_ = available;
  busy_ = busy;
  unknown_ = unknown;
  quiet_operation_ = status_or_local_write;
  if (source_changed) param_draft_ = param_baseline_;
  if (was_fresh == hasFreshSnapshot()) {
    refreshState();
  } else {
    refresh();
  }
}

void GuideCalibrationViewModel::setExecuting(bool executing) {
  if (executing == executing_) return;
  executing_ = executing;
  cancelling_ = false;
  progress_ = -1.0;
  refreshState();
}

void GuideCalibrationViewModel::setProgress(double ratio) {
  if (progress_ == ratio) return;
  progress_ = ratio;
  emit stateChanged();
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
  syncParamsState(false);
  emit stateChanged();
}

void GuideCalibrationViewModel::notifyParameterWriteFailed(
    const QString& summary, bool verification_uncertain) {
  clearWriteFeedback();
  write_error_ = summary;
  write_uncertain_ = verification_uncertain;
  syncParamsState(false);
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
  syncParamsState(true);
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
  if (!hasFreshSnapshot()) return;
  for (const auto& spec : kCalParamSpecs) {
    const QString key = QString::fromLatin1(spec.key);
    const auto v = parameters_.value(key);
    const double base = v.isDouble() && std::isfinite(v.toDouble())
                            ? v.toDouble()
                            : spec.default_val;
    // 用户改过的新值要保留到写入或放弃，读回只更新没动过的项。
    const bool edited =
        !bench::sameRamValue(param_draft_.value(key).toDouble(),
                             param_baseline_.value(key).toDouble());
    param_baseline_.insert(key, base);
    if (!edited) param_draft_.insert(key, base);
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

void GuideCalibrationViewModel::syncParamsState(bool emit_values) {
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
  owner_label_ = QString::fromUtf16(item.owner_label);
  description_text_ = QString::fromUtf16(item.description);
  setup_text_ = QString::fromUtf16(item.setup);
  doing_text_ = QString::fromUtf16(item.doing);
  isolation_text_ = QString::fromUtf16(item.isolation);
  invalidation_text_ = QString::fromUtf16(item.invalidation);
  effect_text_ = index_ == 3 && !enc_enabled
                     ? u"不生成校正表时，现有的角度校正表和高阶精修也会停用。"_s
                     : QString{};

  const bool refined = isEncoderRefined();
  items_model_.clear();
  for (int i = 0; i < kStepCount; ++i) {
    const bool show_group =
        i == 0 || QString::fromUtf16(kCalibrationItems[i - 1].group) !=
                      QString::fromUtf16(kCalibrationItems[i].group);
    items_model_.append(QVariantMap{
        {u"index"_s, i},
        {u"stepNum"_s, i + 1},
        {u"task"_s, QString::fromLatin1(kCalibrationItems[i].task)},
        {u"action"_s, QString::fromLatin1(kCalibrationItems[i].action)},
        {u"group"_s, QString::fromUtf16(kCalibrationItems[i].group)},
        {u"fixtureLabel"_s,
         QString::fromUtf16(kCalibrationItems[i].fixture_label)},
        {u"fixtureTone"_s,
         QString::fromLatin1(kCalibrationItems[i].fixture_tone)},
        {u"showGroupHeader"_s, show_group},
        {u"title"_s, QString::fromUtf16(kCalibrationItems[i].title)},
        {u"summary"_s, SummaryForItem(i, p, step_flow_states_[i], refined)},
        {u"dotTone"_s,
         DotToneForItem(i, available_, p, step_flow_states_[i], refined)},
    });
  }

  metrics_.clear();
  diag_note_text_.clear();
  auto append_metric = [&](const QString& name, const QString& val) {
    metrics_.append(QVariantMap{{u"name"_s, name}, {u"value"_s, val}});
  };
  auto append_param = [&](const QString& name, const QString& key,
                          const QString& unit = {}, double factor = 1.0,
                          bool valid = true, int precision = 6) {
    const QString val =
        valid && p.contains(key)
            ? (FormatNumber(p, key, factor, precision) + u" "_s + unit)
                  .trimmed()
            : u"—"_s;
    append_metric(name, val);
  };

  const bool comm = p[u"commutation_calibrated"_s].toInt() != 0;
  if (index_ == 0) {
    const int mask = p[u"current_zero_valid_mask"_s].toInt();
    for (int i = 0; i < 3; ++i) {
      append_param(QString(QChar('A' + i)) + u" 相零偏"_s,
                   u"offset_"_s + QString(QChar('a' + i)), u"counts"_s, 1.0,
                   (mask & (1 << i)) != 0);
    }
  } else if (index_ == 1) {
    append_param(u"相电阻 R"_s, u"phase_resistance_ohm"_s, u"Ω"_s, 1.0,
                 p[u"phase_resistance_ohm"_s].toDouble() > 0);
    append_param(u"相电感 L"_s, u"phase_inductance_h"_s, u"mH"_s, 1000.0,
                 p[u"phase_inductance_h"_s].toDouble() > 0);
    append_param(u"校准电流上限"_s, u"calibration_current_a"_s, u"A"_s);
  } else if (index_ == 2) {
    append_param(u"deadtime_comp_v"_s, u"deadtime_comp_v"_s, u"V"_s, 1.0, true,
                 4);
    const double vmax = p[u"deadtime_ns"_s].toDouble(200.0) * 1e-9 *
                        p[u"pwm_hz"_s].toDouble(20000.0) *
                        p[u"bus_voltage_v"_s].toDouble(0.0);
    append_metric(u"硬件理论上限"_s,
                  vmax > 0 ? QString::number(vmax, 'f', 4) + u" V"_s : u"—"_s);
    append_param(u"deadtime_blend_a"_s, u"deadtime_blend_a"_s, u"A"_s, 1.0,
                 true, 3);
    const auto m = id_metrics_.value(u"cal.deadtime"_s);
    if (!m.isEmpty()) {
      diag_note_text_ =
          u"最近拟合：R_eff = %1 Ω · R² = %2 · RMS = %3 mV · %4 档"_s
              .arg(m[u"r_eff_ohm"_s].toDouble(), 0, 'f', 3)
              .arg(m[u"r2"_s].toDouble(), 0, 'f', 4)
              .arg(m[u"rms_v"_s].toDouble() * 1000.0, 0, 'f', 2)
              .arg(m[u"points"_s].toInt());
      if (m.contains(u"current_offset_a"_s)) {
        const double offset_ma = m[u"current_offset_a"_s].toDouble() * 1000.0;
        const QString sign = offset_ma >= 0.0 ? u"+"_s : QString{};
        diag_note_text_ +=
            u" · 零偏 %1%2 mA"_s.arg(sign).arg(offset_ma, 0, 'f', 1);
      }
    }
  } else if (index_ == 3) {
    append_param(u"编码器方向"_s, u"direction"_s, {}, 1.0, comm);
    append_param(u"换相偏置"_s, u"electrical_offset_rad"_s, u"rad"_s, 1.0,
                 comm);
    append_param(u"校正满幅"_s, u"encoder_correction_scale_turns"_s, u"°"_s,
                 360.0, p[u"encoder_correction_enabled"_s].toInt() != 0);
  } else if (index_ == 4) {
    append_param(u"转矩常数 Kt"_s, u"torque_constant_nm_per_a"_s, u"N·m/A"_s,
                 1.0, p[u"torque_constant_nm_per_a"_s].toDouble() > 0, 4);
    const double fp = p[u"friction_positive_nm"_s].toDouble();
    const double fn = p[u"friction_negative_nm"_s].toDouble();
    append_metric(u"正 / 反库仑摩擦"_s,
                  (fp > 0 || fn > 0)
                      ? u"%1 / %2 mN·m"_s.arg(fp * 1000.0, 0, 'f', 2)
                            .arg(fn * 1000.0, 0, 'f', 2)
                      : u"—"_s);
    append_param(u"转动惯量 J"_s, u"inertia_kg_m2"_s, u"µkg·m²"_s, 1e6,
                 p[u"inertia_kg_m2"_s].toDouble() > 0, 4);
    const double visc = p[u"viscous_nm_s_per_turn"_s].toDouble();
    append_metric(
        u"粘性阻尼"_s,
        visc > 0 ? u"%1 mN·m/(t/s)"_s.arg(visc * 1000.0, 0, 'f', 3) : u"—"_s);
    const double vkp = p[u"velocity_kp"_s].toDouble();
    const double vki = p[u"velocity_ki"_s].toDouble();
    append_metric(u"速度环 Kp / Ki"_s,
                  vkp > 0 ? u"%1 / %2"_s.arg(vkp, 0, 'g', 4).arg(vki, 0, 'g', 4)
                          : u"—"_s);
    const auto m = id_metrics_.value(u"cal.identify"_s);
    if (!m.isEmpty()) {
      diag_note_text_ =
          u"最近拟合：Kt R² = %1（%2 点）· 粘性阻尼 = %3 mN·m/(t/s) · 摩擦过渡 = %4 r/s · 惯量窗 = %5"_s
              .arg(m[u"kt_r2"_s].toDouble(), 0, 'f', 4)
              .arg(m[u"kt_samples"_s].toInt())
              .arg(m[u"viscous_nm_s_per_turn"_s].toDouble() * 1000.0, 0, 'f', 4)
              .arg(m[u"suggested_friction_blend_turns_s"_s].toDouble(
                       p[u"friction_blend_turns_s"_s].toDouble(0.1)),
                   0, 'f', 3)
              .arg(m[u"mech_windows"_s].toInt());
      if (m.contains(u"target_velocity_bw_hz"_s) &&
          m[u"target_velocity_bw_hz"_s].toDouble() > 0.0) {
        diag_note_text_ += u" · 目标带宽 %1 Hz"_s.arg(
            m[u"target_velocity_bw_hz"_s].toDouble(), 0, 'f', 1);
      }
    }
  } else if (index_ == 5) {
    append_metric(u"精修状态"_s, refined ? u"256 点已精修"_s : u"待精修"_s);
    append_param(u"保留方向"_s, u"direction"_s, {}, 1.0, comm);
    append_param(u"误差表满幅"_s, u"encoder_correction_scale_turns"_s, u"°"_s,
                 360.0, p[u"encoder_correction_enabled"_s].toInt() != 0);
  } else {
    append_param(u"补偿满幅"_s, u"cogging_scale_a"_s, u"mA"_s, 1000.0,
                 p[u"cogging_enabled"_s].toInt() != 0);
    append_metric(
        u"索引坐标系"_s,
        refined ? u"256 点精修"_s
                : (p[u"encoder_correction_enabled"_s].toInt() ? u"1–4× 校正"_s
                                                              : u"原始角度"_s));
    append_param(u"运行限流"_s, u"current_limit_a"_s, u"A"_s);
  }

  const bool is_enc_step = index_ == 3 || index_ == 5;
  const bool is_curve_step = is_enc_step || index_ == 6;
  const QString table_key =
      is_enc_step ? u"encoder_correction"_s : u"cogging"_s;
  const QJsonArray arr = snapshot_[u"tables"_s].toObject()[table_key].toArray();
  curve_nodes_.clear();
  curve_nodes_.reserve(arr.size());
  for (const auto& v : arr) {
    curve_nodes_.append(v.toInt());
  }
  const int snap_ver = snapshot_[u"config_version"_s].toInt();
  curve_full_scale_ =
      (is_enc_step && snap_ver > 0 && snap_ver < 8) ? 127.0 : 32767.0;
  curve_scale_ = is_enc_step
                     ? p[u"encoder_correction_scale_turns"_s].toDouble() * 360.0
                     : p[u"cogging_scale_a"_s].toDouble() * 1000.0;
  curve_encoder_ = is_enc_step;
  show_curve_ = is_curve_step && p[table_key + u"_enabled"_s].toInt() != 0 &&
                curve_nodes_.size() == 256;
  show_curve_empty_ = is_curve_step && !show_curve_;
  curve_scale_max_text_ = QString::number(curve_scale_, 'g', 3);
  curve_scale_min_text_ = QString::number(-curve_scale_, 'g', 3);

  refreshState();
}

void GuideCalibrationViewModel::refreshState() {
  const QString uid = device_[u"info"_s].toObject()[u"board_uid"_s].toString();
  const bool fresh = hasFreshSnapshot();
  const QJsonObject p = fresh ? parameters_ : QJsonObject{};
  const QJsonObject status = device_[u"status"_s].toObject();
  const auto off = [&](const QString& k) {
    return status[k] == 0 || status[k] == false;
  };
  const bool latched = statusFaulted();

  fault_strip_visible_ = latched;
  if (latched) {
    can_clear_fault_ =
        !uid.isEmpty() &&
        (status[u"state"_s] == u"fault"_s || status[u"state"_s] == u"idle"_s) &&
        device::hasConfirmedProtection(status) && !busy_ && !unknown_ &&
        off(u"pwm"_s) && off(u"armed"_s) && off(u"zero_active"_s);
  } else {
    can_clear_fault_ = false;
  }

  const bool idle = isDeviceIdle();
  const auto readiness = device_[u"readiness"_s].toObject();
  bool device_ready = false;
  QString block_reason;
  int jump_idx = -1;

  if (idle) {
    if (index_ == 0) {
      device_ready = true;
    } else if (index_ == 1) {
      const auto reply = readiness[u"r"_s].toObject();
      device_ready = reply[u"ok"_s] == true && reply[u"ready"_s] == true;
      if (!device_ready) block_reason = reply[u"reason"_s].toString();
    } else if (index_ == 2) {
      // 步骤 3 死区辨识：锁轴前提 = zero + R + L + 无软行程。
      if (SoftTravelEnabled(p)) {
        block_reason = u"soft_travel"_s;
      } else if ((p[u"current_zero_valid_mask"_s].toInt() & 3) != 3) {
        block_reason = u"current_zero"_s;
      } else if (!(p[u"phase_resistance_ohm"_s].toDouble() > 0)) {
        block_reason = u"phase_resistance"_s;
      } else if (!(p[u"phase_inductance_h"_s].toDouble() > 0)) {
        block_reason = u"phase_inductance"_s;
      } else if (!(p[u"bus_voltage_v"_s].toDouble() > 0)) {
        block_reason = u"bus_voltage"_s;
      } else if (!(p[u"current_limit_a"_s].toDouble() > 0)) {
        block_reason = u"current_limit"_s;
      } else {
        device_ready = true;
      }
    } else if (index_ == 3) {
      const QString act =
          encoder_table_checked_ ? u"encoder"_s : u"commutation"_s;
      const auto reply = readiness[act].toObject();
      device_ready = reply[u"ok"_s] == true && reply[u"ready"_s] == true;
      if (!device_ready) block_reason = reply[u"reason"_s].toString();
    } else if (index_ == 4) {
      // 步骤 5 走电流环（start current），明确不要求 Kt > 0 或速度环增益。
      const auto reply = readiness[u"current"_s].toObject();
      if (SoftTravelEnabled(p)) {
        block_reason = u"soft_travel"_s;
      } else if (reply[u"ok"_s] == true && reply[u"ready"_s] == true) {
        device_ready = true;
      } else {
        block_reason = reply[u"reason"_s].toString();
      }
    } else if (index_ == 5) {
      const auto reply = readiness[u"encoder_refine"_s].toObject();
      device_ready = reply[u"ok"_s] == true && reply[u"ready"_s] == true;
      if (!device_ready) {
        block_reason = reply.isEmpty() ? u"firmware_no_encoder_refine"_s
                                       : reply[u"reason"_s].toString();
      }
    } else {
      const auto reply = readiness[u"cogging"_s].toObject();
      device_ready = reply[u"ok"_s] == true && reply[u"ready"_s] == true;
      if (!device_ready) block_reason = reply[u"reason"_s].toString();
    }
    jump_idx = JumpIndexForReason(block_reason);
  }

  const bool refined = isEncoderRefined();
  const QString flow_st = step_flow_states_[index_];
  const bool done_now =
      flow_st == u"done"_s || RamDoneForItem(index_, p, refined);

  ready_text_ = executing_                                ? u"执行中"_s
                : unknown_                                ? u"输出未知"_s
                : !available_                             ? u"未连接"_s
                : latched                                 ? u"故障锁存"_s
                : !device::hasConfirmedProtection(status) ? u"状态未知"_s
                : busy_ && !quiet_operation_              ? u"设备忙"_s
                : !fresh                                  ? u"等待读取 RAM"_s
                : flow_st == u"invalidated"_s             ? u"已失效"_s
                : flow_st == u"stale"_s                   ? u"建议复测"_s
                : flow_st == u"skipped"_s                 ? u"已跳过"_s
                : done_now                                ? u"已完成"_s
                : device_ready                            ? u"可以开始"_s
                                                          : u"还差条件"_s;
  ready_tone_ = flow_st == u"invalidated"_s  ? u"danger"_s
                : flow_st == u"stale"_s      ? u"warn"_s
                : (done_now || device_ready) ? u"ok"_s
                                             : u"neutral"_s;

  // 操作框上方的说明，以及补前置条件的唯一去处
  prereq_jump_index_ = -1;
  prereq_jump_label_.clear();
  if (flow_st == u"invalidated"_s) {
    status_banner_tone_ = u"danger"_s;
    status_banner_text_ = step_flow_reasons_[index_];
  } else if (flow_st == u"stale"_s) {
    status_banner_tone_ = u"warn"_s;
    status_banner_text_ = step_flow_reasons_[index_];
  } else if (fresh && idle && !device_ready && !block_reason.isEmpty()) {
    status_banner_tone_ = u"warn"_s;
    if (jump_idx >= 0 && jump_idx != index_) {
      prereq_jump_index_ = jump_idx;
      prereq_jump_label_ = u"去第 %1 步"_s.arg(jump_idx + 1);
      status_banner_text_ =
          u"先做第 %1 步：%2。"_s.arg(jump_idx + 1)
              .arg(QString::fromUtf16(kCalibrationItems[jump_idx].title));
    } else {
      status_banner_text_ =
          block_reason == u"firmware_no_encoder_refine"_s
              ? u"当前固件不支持高阶精修，升级后才能做。"_s
              : guide::spin_vm_detail::ReadinessMessage(block_reason);
    }
  } else if (index_ == 6 && device_ready && !refined) {
    status_banner_tone_ = u"info"_s;
    status_banner_text_ =
        u"建议先做第 6 步。之后再精修编码器，这张齿槽表会被停用。"_s;
  } else {
    status_banner_tone_.clear();
    status_banner_text_.clear();
  }

  const bool enabled = !busy_ && !unknown_;
  can_start_calibration_ = enabled && device_ready;
  start_button_text_ =
      (flow_st == u"done"_s || flow_st == u"stale"_s)
          ? u"重跑本步"_s
          : ((index_ == 2 || index_ == 4) ? u"开始辨识"_s : u"开始标定"_s);
  can_skip_step_ = enabled && index_ == 2 && idle;
  if (index_ + 1 < kStepCount && (done_now || flow_st == u"skipped"_s)) {
    next_step_index_ = index_ + 1;
    next_step_label_ = u"下一步：%1"_s.arg(
        QString::fromUtf16(kCalibrationItems[index_ + 1].title));
  } else {
    next_step_index_ = -1;
    next_step_label_.clear();
  }

  const QJsonObject refine_reply = readiness[u"encoder_refine"_s].toObject();
  const bool refine_ready =
      idle && refine_reply[u"ok"_s] == true && refine_reply[u"ready"_s] == true;
  can_start_encoder_refine_ = enabled && fresh && refine_ready;
  encoder_refine_ready_text_ =
      refine_reply.isEmpty()
          ? u"当前固件未报告高阶精修就绪状态"_s
          : (refine_ready
                 ? u"高阶滑行精修就绪"_s
                 : u"未就绪 "_s + refine_reply[u"reason"_s].toString());
  can_read_ram_ = enabled && available_ && !uid.isEmpty() && !latched;

  const bool equal = flashState() == FlashState::Same;
  storage_text_ =
      !fresh  ? u"先读取 RAM，才能判断有没有改动。"_s
      : equal ? u"RAM 与上次保存一致，没有要保存的改动。"_s
      : flashState() == FlashState::Unrecorded
          ? u"这台电脑没有这块板卡的保存记录。保存后才能逐项核对。"_s
          : u"%1 项改动只在 RAM 里，断电就丢。"_s.arg(pendingChanges().size());
  can_save_flash_ = enabled && idle && !equal;
  verify_visible_ = !uid.isEmpty() && saved_[u"board_uid"_s] == uid;
  can_verify_flash_ = enabled && idle;

  syncBaselineFromSnapshot();
  syncParamsState(true);
  emit stateChanged();
}
