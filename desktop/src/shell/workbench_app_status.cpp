/** @file workbench_app_status.cpp
 *  @brief 实现 WorkbenchApp 的状态栏汇总、GUI 代理转发与设备回读视图刷新。
 */

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTimer>
#include <QVariantMap>
#include <algorithm>
#include <utility>

#include "device/status_readback.hpp"
#include "hardware_guide/guide_calibration_view_model.hpp"
#include "hardware_guide/guide_firmware_identity.hpp"
#include "shell/workbench_app.hpp"
#include "shell/workbench_app_internal.hpp"
#include "tone/tone_controller.hpp"
#include "wave/wave_view_model.hpp"

using namespace Qt::StringLiterals;
using shell_detail::ColorsFor;
using shell_detail::IsReadOnlyProxyCommand;
using shell_detail::kActionNames;
using shell_detail::kActions;
using shell_detail::kFieldNames;

void WorkbenchApp::updateButtons() {
  const auto source = currentSource();
  const bool serial = source == SerialSession::Source::Serial;
  const bool can = source == SerialSession::Source::Can;
  const bool real = serial || can;
  const bool connected = session_.connected();
  const bool job_active = worker_ != nullptr || spin_active_;
  if (tone_controller_) {
    tone_controller_->setExternalBlocked(job_active || proxy_command_active_ ||
                                         outputUnknown());
  }
  const bool tone_owns_link = tone_output_locked_ && connected;
  const bool session_busy = session_.busy();
  const QString port_name = currentPortValue();
  const QString link_label =
      can      ? u"CAN #%1"_s.arg(can_node_)
      : serial ? (port_name.isEmpty() ? u"串口"_s : u"串口 %1"_s.arg(port_name))
               : u"模拟"_s;
  const bool spin_ext_busy =
      worker_ != nullptr || session_busy ||
      (spin_active_ && spin_controller_.phase() != guide::SpinPhase::Running &&
       spin_controller_.phase() != guide::SpinPhase::Stopping);
  const bool routine_read_or_write =
      status_refresh_active_ || ram_read_active_ ||
      parameter_operation_ != ParameterOperation::None;
  guide_.setDeviceState(
      linkAvailable(), !real, job_active || session_busy || tone_owns_link,
      outputUnknown(), spin_ext_busy || tone_owns_link, link_label,
      routine_read_or_write, calibrationOutputUnknown());

  source_enabled_ = !job_active && !tone_holds_link_;
  can_read_ram_ = connected && !job_active && !tone_owns_link &&
                  !session_.busy() && !outputUnknown() &&
                  !info_reply_.value(u"board_uid"_s).toString().isEmpty();
  updateDeviceSummary();

  port_enabled_ = !job_active && !connected;
  can_scan_ports_ = !job_active && !connected && !port_scan_in_flight_;
  can_connect_serial_ =
      !job_active && !tone_holds_link_ && (connected || !port_name.isEmpty());
  connect_button_text_ = linkAvailable() ? u"断开"_s : u"连接"_s;

  can_controls_enabled_ = !job_active && !connected;
  can_scan_can_ = !job_active && !connected && !can_scan_in_flight_;
  can_connect_can_ =
      !job_active && !tone_holds_link_ && (connected || hasCanTarget());
  can_telemetry_enabled_ =
      !job_active && !tone_owns_link && can && connected && !session_.busy();
  can_refresh_ = !job_active && connected && !session_.busy();

  showSelectedAction();
  if (wave_) wave_->setLiveAvailable(false);
  updateBannerConnection();
  emit stateChanged();
}

void WorkbenchApp::updateBannerConnection() {
  const auto source = currentSource();
  const bool can = source == SerialSession::Source::Can;
  const bool serial = source == SerialSession::Source::Serial;
  const bool connected = linkAvailable();
  const bool job_active =
      (worker_ && !ram_read_active_) ||
      (spin_active_ && parameter_operation_ == ParameterOperation::None);
  const auto& theme = theme_manager_.theme();
  const QColor ok_dot = theme.statusSuccessInk();
  const QColor muted_dot = theme.panelMuted(QColor("#76746b"));

  if (job_active) {
    banner_connection_text_ = spinRunning() ? (can      ? u"试转占用 CAN"_s
                                               : serial ? u"试转占用串口"_s
                                                        : u"模拟试转"_s)
                                            : (can      ? u"调试任务占用 CAN"_s
                                               : serial ? u"调试任务占用串口"_s
                                                        : u"模拟调试"_s);
    banner_connection_dot_color_ = ok_dot;
    return;
  }
  if (current_tab_ == WaveTab) {
    banner_connection_text_ = u"录波回放"_s;
    banner_connection_dot_color_ = muted_dot;
    return;
  }
  if (can) {
    const QString mode_label =
        can_mode_index_ == 0 ? u"CAN FD"_s : u"CAN 2.0"_s;
    banner_connection_text_ =
        connected ? u"%1 已连接 · #%2"_s.arg(mode_label).arg(can_node_)
                  : u"CAN 未连接"_s;
    banner_connection_dot_color_ = connected ? ok_dot : muted_dot;
  } else if (serial) {
    banner_connection_text_ = connected ? u"串口已连接"_s : u"串口未连接"_s;
    banner_connection_dot_color_ = connected ? ok_dot : muted_dot;
  } else {
    banner_connection_text_ = u"模拟"_s;
    banner_connection_dot_color_ = ok_dot;
  }
}

device::GuiProxyStatus WorkbenchApp::proxyStatus() const {
  device::GuiProxyStatus st;
  const auto src = session_.source();
  if (src != SerialSession::Source::Serial &&
      src != SerialSession::Source::Can) {
    st.transport = u"none"_s;
    st.busy_reason =
        u"GUI 当前处于模拟模式，--via-gui 仅支持复用真实串口或 CAN 连接。"_s;
    return st;
  }
  const bool is_can = src == SerialSession::Source::Can;
  const auto target_label = [&]() -> QString {
    const QString live = session_.targetDisplayName();
    if (!live.isEmpty()) return live;
    const auto current = currentTarget();
    return is_can ? current.can.displayName() : current.port;
  };
  if (spin_active_) {
    st.connected = true;
    st.is_can = is_can;
    st.transport = is_can ? u"can"_s : u"serial"_s;
    st.target = target_label();
    st.can_node = is_can ? currentCanEndpoint().node : 0;
    st.board_uid = device_uid_;
    st.busy = true;
    st.busy_reason = u"GUI 正在执行电机试转，请等待试转停止后再发命令。"_s;
    return st;
  }
  if (worker_ != nullptr) {
    st.connected = true;
    st.is_can = is_can;
    st.transport = is_can ? u"can"_s : u"serial"_s;
    st.target = target_label();
    st.can_node = is_can ? currentCanEndpoint().node : 0;
    st.board_uid = device_uid_;
    st.busy = true;
    st.busy_reason = u"GUI 正在执行调试任务，请等待任务完成后再发命令。"_s;
    return st;
  }
  if (!session_.connected()) {
    st.transport = u"none"_s;
    st.busy_reason = u"GUI 当前未连接实板设备。"_s;
    return st;
  }
  st.connected = true;
  st.is_can = is_can;
  st.transport = is_can ? u"can"_s : u"serial"_s;
  st.target = session_.targetDisplayName();
  st.can_node = session_.canNode();
  st.board_uid = device_uid_;
  if (tone_output_locked_) {
    st.busy = true;
    st.busy_reason = u"电机音频正在输出或等待静音核对。"_s;
  } else if (proxy_command_active_) {
    st.busy = true;
    st.busy_reason = u"GUI 代理正在处理上一条命令。"_s;
  } else if (session_.busy()) {
    st.busy = true;
    st.busy_reason = u"GUI 正在刷新设备状态。"_s;
  }
  return st;
}

void WorkbenchApp::executeProxyCommand(const QString& command, int timeoutMs,
                                       device::GuiProxyReplyCallback done) {
  proxy_refresh_timer_.stop();
  const auto st = proxyStatus();
  if (!st.connected || st.busy) {
    if (done) done(false, {}, st.busy_reason);
    return;
  }
  if (proxy_command_active_) {
    if (done) done(false, {}, u"GUI 代理正在处理上一条命令。"_s);
    return;
  }
  proxy_command_active_ = true;
  proxy_command_mutates_ = !IsReadOnlyProxyCommand(command);
  proxy_pending_reply_ = std::move(done);
  if (!session_.sendRawCommand(command, timeoutMs)) {
    auto failed = std::exchange(proxy_pending_reply_, {});
    proxy_command_active_ = false;
    proxy_command_mutates_ = false;
    if (failed) failed(false, {}, u"当前连接状态或命令格式不允许透传。"_s);
  }
}

void WorkbenchApp::triggerProxyEmergencyStopAsync(
    std::function<void(bool ok, const QString& error)> done) {
  if (!done) return;
  if (!worker_) {
    if (spin_active_) {
      const auto src = session_.source();
      if (src != SerialSession::Source::Serial &&
          src != SerialSession::Source::Can) {
        done(false, u"GUI 当前处于模拟模式，无法对实板发送急停。"_s);
        return;
      }
      spin_controller_.requestEmergencyStopAsync(
          [this, done = std::move(done)](bool sent, const QString& err) {
            if (sent) {
              proxy_state_dirty_ = true;
              spin_ram_synced_ = false;
            }
            done(sent, err);
          });
      return;
    }
    QString err;
    const bool ok = triggerProxyEmergencyStop(&err);
    done(ok, err);
    return;
  }
  const auto src = session_.source();
  if (src != SerialSession::Source::Serial &&
      src != SerialSession::Source::Can) {
    done(false, u"GUI 当前处于模拟模式，无法对实板发送急停。"_s);
    return;
  }
  if (!worker_emergency_stop_) {
    cancelWorker();
    done(false, u"任务线程未确认急停写出，请立即物理断电检查。"_s);
    return;
  }
  auto estop = worker_emergency_stop_;
  estop->beginRequest();
  auto elapsed = std::make_shared<QElapsedTimer>();
  elapsed->start();
  auto* poll = new QTimer(this);
  connect(poll, &QTimer::timeout, this,
          [this, poll, estop, elapsed, done = std::move(done)] {
            if (closing_) {
              poll->stop();
              poll->deleteLater();
              done(false, u"工作台已关闭，请立即物理断电检查。"_s);
              return;
            }
            const auto result = estop->pollResult();
            if (!worker_ || result.has_value() || elapsed->elapsed() >= 1000) {
              poll->stop();
              poll->deleteLater();
              const bool sent = result.value_or(false);
              cancelWorker();
              done(sent,
                   sent ? QString{}
                        : u"任务线程未确认急停写出，请立即物理断电检查。"_s);
            }
          });
  poll->start(5);
}

bool WorkbenchApp::triggerProxyEmergencyStop(QString* error) {
  const auto src = session_.source();
  if (src != SerialSession::Source::Serial &&
      src != SerialSession::Source::Can) {
    if (error) {
      *error = u"GUI 当前处于模拟模式，无法对实板发送急停。"_s;
    }
    return false;
  }
  if (spin_active_) {
    const bool sent = spin_controller_.requestEmergencyStopSync(error);
    if (sent) {
      proxy_state_dirty_ = true;
      spin_ram_synced_ = false;
    }
    return sent;
  }
  if (worker_) {
    const bool sent =
        worker_emergency_stop_ && worker_emergency_stop_->request();
    cancelWorker();
    if (!sent && error) {
      *error = u"任务线程未确认急停写出，请立即物理断电检查。"_s;
    }
    return sent;
  }
  if (!session_.connected()) {
    if (error) *error = u"GUI 当前未连接实板，无法发送急停。"_s;
    return false;
  }
  if (tone_controller_ && tone_output_locked_) {
    tone_controller_->externalStop();
  }
  if (!session_.sendEmergencyStop()) {
    if (error) *error = u"急停命令发送失败，请立即物理断电检查。"_s;
    return false;
  }
  proxy_state_dirty_ = true;
  spin_ram_synced_ = false;
  proxy_refresh_timer_.start(300);
  return true;
}

void WorkbenchApp::resetDisplay() {
  close_after_tone_ = false;
  if (tone_controller_) tone_controller_->deviceChanged();
  tone_parameters_pending_ = false;
  if (auto* calibration = guide_.calibrationViewModel()) {
    calibration->setSnapshot({});
    calibration->setSavedSnapshot({});
    calibration->showMessage({});
  }
  spin_ram_synced_ = false;
  device_uid_.clear();
  proxy_refresh_timer_.stop();
  proxy_state_dirty_ = false;
  // 连接身份失效时才清空已确认的设备数据。
  info_reply_ = {};
  status_reply_ = {};
  status_raw_reply_ = {};
  readiness_replies_ = {};
  device_readback_pending_ = false;
  can_telemetry_checked_ = false;
  if (status_dialog_open_ && raw_readback_open_) {
    raw_readback_text_.clear();
    emit rawReadbackChanged();
  }
  ram_detail_snapshot_.clear();
  ram_detail_text_.clear();
  guide_.setDeviceReadback({}, {}, {});
  updateDeviceSummary();
  paintFaultState();
  summary_metrics_.fill(u"—"_s);
  field_values_.fill(u"—"_s);
  rebuildBoardFields();
  for (int row = 0; row < static_cast<int>(kActions.size()); ++row) {
    readiness_statuses_[row] = u"待查询"_s;
    reasons_[row].clear();
    readiness_tones_[row] = ReadinessTone::Unknown;
  }
  rebuildReadinessRows();
  showSelectedAction();
  emit stateChanged();
}

void WorkbenchApp::setReadiness(int row, const QString& text,
                                const QString& reason, ReadinessTone tone) {
  if (row < 0 || row >= static_cast<int>(kActions.size())) return;
  if (readiness_statuses_[row] == text && reasons_[row] == reason &&
      readiness_tones_[row] == tone) {
    return;
  }
  readiness_statuses_[row] = text;
  reasons_[row] = reason;
  readiness_tones_[row] = tone;
  rebuildReadinessRows();
  if (row == selected_readiness_row_) {
    showSelectedAction();
  }
}

void WorkbenchApp::rebuildReadinessRows() {
  const auto& theme = theme_manager_.theme();
  const QColor surface = theme.surface();
  QVariantList rows;
  rows.reserve(static_cast<int>(kActions.size()));
  for (int row = 0; row < static_cast<int>(kActions.size()); ++row) {
    const auto& colors = ColorsFor(static_cast<int>(readiness_tones_[row]));
    const QColor ink = theme.semanticInk(colors.ink, surface);
    const QColor dot_bg = theme.semanticBackground(colors.dot, surface);
    const QColor dot_ink = theme.semanticInk(colors.ink, dot_bg, 3.0);
    rows.append(QVariantMap{
        {u"name"_s, QString::fromUtf16(kActionNames[row])},
        {u"status"_s, readiness_statuses_[row]},
        {u"ink"_s, ink},
        {u"dotBg"_s, dot_bg},
        {u"dotInk"_s, dot_ink},
    });
  }
  readiness_rows_ = std::move(rows);
}

void WorkbenchApp::rebuildBoardFields() {
  QVariantList fields;
  fields.reserve(static_cast<int>(kFieldNames.size()));
  for (int i = 0; i < static_cast<int>(kFieldNames.size()); ++i) {
    fields.append(QVariantMap{
        {u"label"_s, QString::fromUtf16(kFieldNames[i])},
        {u"value"_s, field_values_[i]},
    });
  }
  board_fields_ = std::move(fields);
}

void WorkbenchApp::showSelectedAction() {
  const int row = selected_readiness_row_;
  if (row < 0 || row >= static_cast<int>(kActions.size())) return;
  const auto& theme = theme_manager_.theme();
  selected_action_title_ = QString::fromUtf16(kActionNames[row]);
  selected_action_title_color_ =
      theme.semanticInk(ColorsFor(static_cast<int>(readiness_tones_[row])).ink,
                        theme.detailBackground());
  selected_action_text_ =
      reasons_[row].isEmpty() ? u"等待就绪查询。"_s : reasons_[row];
  const auto reply =
      readiness_replies_.value(QString::fromLatin1(kActions[row])).toObject();
  can_navigate_selected_action_ =
      !worker_ && !spin_active_ && !session_.busy() && reply[u"ok"_s].toBool();
}

void WorkbenchApp::showInfo(const QJsonObject& object) {
  const auto uid = object.value(u"board_uid"_s).toString();
  const bool identified = object.value(u"ok"_s).toBool() && !uid.isEmpty();
  if (identified) {
    if (!device_uid_.isEmpty() && uid != device_uid_) resetDisplay();
    device_uid_ = uid;
  }
  if (session_.refreshing()) readiness_replies_ = {};
  info_reply_ = object;
  if (!identified) info_reply_.remove(u"board_uid"_s);
  const auto build = guide::firmwareIdentity(object);
  field_values_[4] =
      u"%1 · 协议 v%2"_s.arg(build.isEmpty() ? u"未返回构建身份"_s : build,
                             object.value(u"fw"_s).toVariant().toString());
  rebuildBoardFields();
  updateDeviceSummary();
  queueDeviceReadback();
  emit stateChanged();
}

void WorkbenchApp::showStatus(const QJsonObject& reply) {
  auto object = reply;
  const auto reported_state = reply.value(u"state"_s).toString();
  const bool has_fault_readback = device::hasConfirmedProtection(reply);
  const auto off = [&](const QString& key) {
    return reply.value(key) == 0 || reply.value(key) == false;
  };
  if (currentTarget().isReal() && has_fault_readback &&
      (reported_state == u"idle"_s || reported_state == u"fault"_s) &&
      off(u"pwm"_s) && off(u"armed"_s) && off(u"zero_active"_s) &&
      unconfirmed_calibrations_.remove(
          info_reply_.value(u"board_uid"_s).toString())) {
    updateFeedback();
  }
  // 字段不全时仍发布新故障，并保留尚未完整核实的上一笔故障。
  if (!has_fault_readback) {
    for (const auto& key : {u"board_fault"_s, u"fault"_s}) {
      if (!device::statusFlagSet(reply.value(key)) &&
          device::statusFlagSet(status_reply_.value(key))) {
        object.insert(key, status_reply_.value(key));
      }
    }
    if (status_reply_.value(u"state"_s) == u"fault"_s) {
      object.insert(u"state"_s, u"fault"_s);
    }
    // 不完整的状态仍可提供故障证据，但不能据此解锁停机操作。
    object.remove(u"pwm"_s);
    object.remove(u"armed"_s);
  }
  const auto state = object.value(u"state"_s).toString();
  const auto pwm =
      !object.contains(u"pwm"_s) || !object.contains(u"armed"_s)
          ? u"桥状态未读"_s
      : device::statusFlagSet(object.value(u"pwm"_s))
          ? u"PWM 已启用"_s
          : (device::statusFlagSet(object.value(u"armed"_s)) ? u"PWM 待启用"_s
                                                             : u"PWM 关闭"_s);
  field_values_[0] = pwm;
  field_values_[1] = device::statusFlagSet(object.value(u"fresh"_s))
                         ? u"采样有效"_s
                         : u"样本过期"_s;
  field_values_[2] = u"%1 / %2"_s.arg(
      device::statusFlagSet(object.value(u"encoder_valid"_s)) ? u"编码器有效"_s
                                                              : u"编码器异常"_s,
      device::statusFlagSet(object.value(u"position_valid"_s)) ? u"位置有效"_s
                                                               : u"位置无效"_s);
  const auto currents = object.value(u"current_valid"_s).toArray();
  QStringList phases;
  for (const auto& current : currents) {
    phases.append(device::statusFlagSet(current) ? u"有效"_s : u"无效"_s);
  }
  // 旧固件不返回逐相有效位，不能据此判定三相电流异常。
  field_values_[3] =
      phases.isEmpty() ? u"旧固件未提供"_s : phases.join(u" / "_s);
  rebuildBoardFields();

  summary_metrics_[1] = device::axisStateNames().value(state, state);
  const auto hz = object.value(u"pwm_hz"_s);
  summary_metrics_[2] =
      hz.isDouble() ? u"%1 kHz"_s.arg(hz.toDouble() / 1000, 0, 'g', 6) : u"—"_s;
  // 板级故障优先于轴故障显示。
  summary_metrics_[3] =
      device::statusFlagSet(object.value(u"board_fault"_s)) ? u"板级故障"_s
      : state == u"fault"_s || device::statusFlagSet(object.value(u"fault"_s))
          ? u"轴故障"_s
          : (has_fault_readback ? u"无故障"_s : u"故障未读"_s);

  status_reply_ = object;
  status_raw_reply_ = reply;
  if (device::reportsFault(object)) {
    // 后续就绪查询可能超时，故障状态收到后立即显示。
    guide_.setDeviceReadback(info_reply_, status_reply_, readiness_replies_);
  }
  can_telemetry_checked_ =
      device::statusFlagSet(object.value(u"can_telemetry"_s));
  paintFaultState();
  updateDeviceSummary();
  queueDeviceReadback();
  emit stateChanged();
}

void WorkbenchApp::showCanTelemetry(const QJsonObject& object) {
  if (!object.value(u"ok"_s).toBool()) {
    can_telemetry_checked_ =
        device::statusFlagSet(status_reply_.value(u"can_telemetry"_s));
    showFeedback(u"当前固件不支持 CAN 周期状态开关。"_s);
    return;
  }
  const bool enabled = device::statusFlagSet(object.value(u"can_periodic"_s));
  can_telemetry_checked_ = enabled;
  if (!status_reply_.isEmpty()) {
    status_reply_.insert(u"can_telemetry"_s, enabled ? 1 : 0);
    status_raw_reply_.insert(u"can_telemetry"_s, enabled ? 1 : 0);
    queueDeviceReadback();
  }
  emit stateChanged();
}

void WorkbenchApp::paintFaultState() {
  const auto& theme = theme_manager_.theme();
  summary_protection_fault_ = device::reportsFault(status_reply_);
  summary_protection_color_ =
      summary_protection_fault_
          ? theme.semanticInk(QColor("#a13a32"), theme.summaryBackground())
          : theme.summaryText();
}

void WorkbenchApp::updateRawDeviceReadback() {
  if (info_reply_.isEmpty() && status_reply_.isEmpty() &&
      readiness_replies_.isEmpty()) {
    raw_readback_text_.clear();
    emit rawReadbackChanged();
    return;
  }
  const QJsonObject data{{u"info"_s, info_reply_},
                         {u"status"_s, status_raw_reply_},
                         {u"ready"_s, readiness_replies_}};
  raw_readback_text_ = QString::fromUtf8(QJsonDocument(data).toJson());
  emit rawReadbackChanged();
}

void WorkbenchApp::publishDeviceReadback() {
  guide_.setDeviceReadback(info_reply_, status_reply_, readiness_replies_);
  if (status_dialog_open_ && raw_readback_open_) {
    updateRawDeviceReadback();
  }
}

void WorkbenchApp::queueDeviceReadback() {
  // 查询期间操作已锁定。解锁之前一次性发布快照，避免面板处理每条应答。
  if (session_.busy()) {
    device_readback_pending_ = true;
  } else {
    publishDeviceReadback();
  }
}

void WorkbenchApp::showReadiness(const QString& action,
                                 const QJsonObject& object) {
  if (action == u"impedance"_s || action == u"tone"_s ||
      action == u"encoder_refine"_s) {
    readiness_replies_.insert(action, object);
    queueDeviceReadback();
    return;
  }
  for (int row = 0; row < static_cast<int>(kActions.size()); ++row) {
    if (action != QString::fromLatin1(kActions[row])) continue;
    readiness_replies_.insert(action, object);
    // 七个动作都到齐后再统计，避免刷新过程中显示半截计数。
    const bool all_seven_present =
        std::all_of(kActions.begin(), kActions.end(), [this](const char* key) {
          return readiness_replies_.contains(QString::fromLatin1(key));
        });
    if (all_seven_present) {
      int ready = 0;
      for (const char* key : kActions) {
        if (readiness_replies_.value(QString::fromLatin1(key))
                .toObject()
                .value(u"ready"_s)
                .toBool()) {
          ++ready;
        }
      }
      summary_metrics_[0] = u"%1 / %2"_s.arg(ready).arg(kActions.size());
    }
    queueDeviceReadback();
    if (!object.value(u"ok"_s).toBool()) {
      // ok=false 表示固件拒绝 ready 查询，不是动作未就绪。
      setReadiness(row, u"不支持"_s, u"固件未提供 ready 查询。"_s,
                   ReadinessTone::Unknown);
    } else if (object.value(u"ready"_s).toBool()) {
      setReadiness(row, u"已就绪"_s, u"固件就绪检查通过"_s,
                   ReadinessTone::Ready);
    } else {
      const auto reason = object.value(u"reason"_s).toString();
      const auto hint = hints_.value(reason).toString();
      setReadiness(row, u"待处理"_s,
                   hint.isEmpty() ? reason : reason + u" · "_s + hint,
                   ReadinessTone::Pending);
    }
    emit stateChanged();
    return;
  }
}
