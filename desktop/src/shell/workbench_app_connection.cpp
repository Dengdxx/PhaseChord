/** @file workbench_app_connection.cpp
 *  @brief 实现 WorkbenchApp 的连接扫描、目标构建、参数读写与后台调试任务。
 */

#include <QCoreApplication>
#include <QJsonDocument>
#include <QMetaObject>
#include <QPointer>
#include <QSaveFile>
#include <QSerialPortInfo>
#include <QThread>
#include <QThreadPool>
#include <algorithm>
#include <utility>

#include "commissioning/commissioning.hpp"
#include "device/status_readback.hpp"
#include "hardware_guide/guide_calibration_view_model.hpp"
#include "hardware_guide/guide_firmware_identity.hpp"
#include "hardware_guide/guide_saved_configuration.hpp"
#include "hardware_guide/guide_spin_view_model.hpp"
#include "shell/workbench_app.hpp"
#include "shell/workbench_app_internal.hpp"
#include "tone/tone_controller.hpp"

using namespace Qt::StringLiterals;
using shell_detail::IndexToSource;

void WorkbenchApp::ensureCanBackendsLoaded() {
  if (can_backends_loaded_) return;
  can_backends_loaded_ = true;
  can_backend_labels_.clear();
  can_backend_values_.clear();
  const auto backends = device::availableCanBackends();
  for (const auto& backend : backends) {
    can_backend_labels_.append(backend);
    can_backend_values_.append(backend);
  }
  if (can_backend_values_.isEmpty()) {
    can_backend_labels_.append(u"未检测到 CAN 插件"_s);
    can_backend_values_.append(QString{});
    can_backend_index_ = 0;
  } else {
    const int pcan = can_backend_values_.indexOf(u"peakcan"_s);
    can_backend_index_ = pcan >= 0 ? pcan : 0;
  }
}

void WorkbenchApp::applyScannedPorts(
    quint64 gen, const QList<QPair<QString, QString>>& found) {
  if (closing_ || gen != port_scan_gen_) return;
  port_scan_in_flight_ = false;
  if (session_.connected()) {
    updateButtons();
    return;
  }
  const QString current = currentPortValue();
  const QString injected =
      (!current.isEmpty() && current != port_scan_selected_) ? current
                                                             : QString{};
  const QString target = !injected.isEmpty() ? injected : port_scan_selected_;
  port_labels_.clear();
  port_values_.clear();
  for (const auto& entry : found) {
    port_values_.append(entry.first);
    port_labels_.append(entry.second);
  }
  if (!injected.isEmpty() && !port_values_.contains(injected)) {
    port_values_.append(injected);
    port_labels_.append(injected);
  }
  if (port_values_.isEmpty()) {
    port_values_.append(QString{});
    port_labels_.append(u"未检测到串口"_s);
  }
  const int index = port_values_.indexOf(target);
  port_index_ = index >= 0 ? index : 0;
  updateButtons();
}

void WorkbenchApp::scanPorts() {
  // 异步枚举本机串口，避免 SetupAPI/虚拟串口驱动枚举阻塞首帧显示。
  port_scan_selected_ = currentPortValue();
  const quint64 gen = ++port_scan_gen_;
  port_scan_in_flight_ = true;
  if (port_values_.isEmpty()) {
    port_values_.append(QString{});
    port_labels_.append(u"正在扫描串口…"_s);
    port_index_ = 0;
  }
  updateButtons();
  const QPointer<WorkbenchApp> self(this);
  QThreadPool::globalInstance()->start([self, gen] {
    const auto ports = QSerialPortInfo::availablePorts();
    QList<QPair<QString, QString>> found;
    found.reserve(ports.size());
    for (const auto& port : ports) {
      const QString description = port.description();
      found.append({port.portName(),
                    description.isEmpty()
                        ? port.portName()
                        : u"%1 · %2"_s.arg(port.portName(), description)});
    }
    if (auto* app = QCoreApplication::instance()) {
      QMetaObject::invokeMethod(
          app,
          [self, gen, found = std::move(found)] {
            if (self) self->applyScannedPorts(gen, found);
          },
          Qt::QueuedConnection);
    }
  });
}

void WorkbenchApp::applyScannedCanChannels(
    quint64 gen, const QList<device::CanChannelInfo>& channels) {
  if (closing_ || gen != can_scan_gen_) return;
  can_scan_in_flight_ = false;
  if (session_.connected()) {
    updateButtons();
    return;
  }
  const QString current = currentCanChannel();
  const QString injected = (!current.isEmpty() && current != can_scan_selected_)
                               ? current
                               : QString{};
  const QString target = !injected.isEmpty() ? injected : can_scan_selected_;
  can_channel_labels_.clear();
  can_channel_values_.clear();
  for (const auto& ch : channels) {
    can_channel_labels_.append(
        ch.description.isEmpty()
            ? ch.channel
            : u"%1 · %2"_s.arg(ch.channel, ch.description));
    can_channel_values_.append(ch.channel);
  }
  if (!target.isEmpty()) {
    const int idx = can_channel_values_.indexOf(target);
    if (idx >= 0) {
      can_channel_index_ = idx;
      can_channel_text_ = can_channel_labels_.at(idx);
    } else {
      can_channel_index_ = -1;
      can_channel_text_ = target;
    }
  } else {
    can_channel_index_ = -1;
    can_channel_text_.clear();
  }
  updateButtons();
}

void WorkbenchApp::scanCanChannels() {
  ensureCanBackendsLoaded();
  const QString backend = currentCanBackend();
  can_scan_selected_ = currentCanChannel();
  const quint64 gen = ++can_scan_gen_;
  if (backend.isEmpty()) {
    applyScannedCanChannels(gen, {});
    return;
  }
  can_scan_in_flight_ = true;
  updateButtons();
  const QPointer<WorkbenchApp> self(this);
  QThreadPool::globalInstance()->start([self, gen, backend] {
    const auto channels = device::availableCanChannels(backend);
    if (auto* app = QCoreApplication::instance()) {
      QMetaObject::invokeMethod(
          app,
          [self, gen, channels] {
            if (self) self->applyScannedCanChannels(gen, channels);
          },
          Qt::QueuedConnection);
    }
  });
}

QString WorkbenchApp::currentPortValue() const {
  return port_values_.value(port_index_);
}

QString WorkbenchApp::currentCanBackend() const {
  return can_backend_values_.value(can_backend_index_);
}

QString WorkbenchApp::currentCanChannel() const {
  if (can_channel_index_ >= 0 &&
      can_channel_index_ < can_channel_labels_.size() &&
      can_channel_text_ == can_channel_labels_.at(can_channel_index_)) {
    const QString data = can_channel_values_.value(can_channel_index_);
    if (!data.isEmpty()) {
      return data;
    }
  }
  return can_channel_text_.trimmed();
}

device::CanEndpoint WorkbenchApp::currentCanEndpoint() const {
  const bool fd = can_mode_index_ == 0;
  return {currentCanBackend(),
          currentCanChannel(),
          can_node_,
          fd ? device::kDefaultCanArbitrationBitrate
             : device::kDefaultCanClassicBitrate,
          fd ? device::kDefaultCanDataBitrate : 0,
          fd};
}

SerialSession::Source WorkbenchApp::currentSource() const {
  return IndexToSource(source_index_);
}

WorkbenchApp::ConnectionTarget WorkbenchApp::currentTarget() const {
  return {currentSource(), currentPortValue(), currentCanEndpoint()};
}

void WorkbenchApp::openTarget(bench::Console& console,
                              const ConnectionTarget& target) {
  if (target.source == SerialSession::Source::Can) {
    console.openCan(target.can);
  } else {
    console.open(target.port);
  }
}

guide::SpinController::ConsoleFactory WorkbenchApp::makeSpinConsoleFactory(
    const ConnectionTarget& target) {
  if (!target.isReal()) return {};
  return [target] {
    auto console = std::make_unique<bench::Console>();
    openTarget(*console, target);
    return console;
  };
}

bool WorkbenchApp::reopenSession(const ConnectionTarget& target) {
  if (target.source == SerialSession::Source::Can) {
    return session_.openCan(target.can);
  }
  if (target.source == SerialSession::Source::Serial) {
    return session_.open(target.port);
  }
  return true;
}

void WorkbenchApp::selectSource() {
  const auto source = currentSource();
  spin_ram_synced_ = false;
  spin_controller_.setSimulatedMode(source == SerialSession::Source::Calibrated,
                                    true);
  session_.select(source);
  resetDisplay();
  showFeedback({});
  if (source == SerialSession::Source::Serial) {
    scanPorts();
  } else if (source == SerialSession::Source::Can) {
    scanCanChannels();
  } else {
    refresh();
  }
  updateButtons();
}

void WorkbenchApp::refresh() {
  if (worker_ || spin_active_ || !session_.connected() || session_.busy()) {
    return;
  }
  session_.refresh();
}

bool WorkbenchApp::parameterWriteActive() const {
  return parameter_operation_ == ParameterOperation::SpinWrite ||
         parameter_operation_ == ParameterOperation::CalibrationWrite;
}

void WorkbenchApp::readSpinParameters() {
  spin_target_ = currentTarget();
  if (spin_target_.isReal() && device_uid_.isEmpty()) {
    spin_ram_synced_ = false;
    guide_.spinViewModel()->showMessage(
        u"请先刷新设备状态，核对板卡 UID 后再读取 RAM。"_s);
    return;
  }
  parameter_operation_ = ParameterOperation::Read;
  spin_controller_.readParameters(makeSpinConsoleFactory(spin_target_),
                                  guide::spinManagedParameterKeys(),
                                  device_uid_);
  if (!spin_active_) parameter_operation_ = ParameterOperation::None;
}

void WorkbenchApp::writeParameters(const QJsonObject& values,
                                   ParameterOperation origin) {
  if (values.isEmpty() || !session_.connected() || worker_ || spin_active_ ||
      tone_output_locked_ || session_.busy() || outputUnknown()) {
    return;
  }
  parameter_operation_ = origin;
  if (origin == ParameterOperation::CalibrationWrite) {
    guide_.calibrationViewModel()->setParameterWritePending();
  } else {
    guide_.spinViewModel()->setParameterWritePending();
  }
  spin_target_ = currentTarget();
  if (spin_target_.isReal() && device_uid_.isEmpty()) {
    const auto message = u"请先刷新设备状态，核对板卡 UID 后再写入 RAM。"_s;
    if (origin == ParameterOperation::CalibrationWrite) {
      guide_.calibrationViewModel()->notifyParameterWriteFailed(message, false);
    } else {
      guide_.spinViewModel()->notifyParameterWriteFailed(message, false);
    }
  } else {
    spin_controller_.writeParameters(makeSpinConsoleFactory(spin_target_),
                                     values, device_uid_);
  }
  if (!spin_active_) parameter_operation_ = ParameterOperation::None;
}

bool WorkbenchApp::linkAvailable() const {
  return session_.connected() || spin_real_owned_ || worker_owns_link_;
}

bool WorkbenchApp::spinRunning() const {
  const auto phase = spin_controller_.phase();
  return spin_active_ && (phase == guide::SpinPhase::Running ||
                          phase == guide::SpinPhase::Stopping);
}

void WorkbenchApp::showFeedback(const QString& message) {
  feedback_message_ = message;
  updateFeedback();
}

void WorkbenchApp::updateFeedback() {
  QStringList messages;
  for (const auto& entry : unconfirmed_calibrations_) {
    messages << entry.warning;
  }
  messages.sort();
  if (!feedback_message_.isEmpty()) messages << feedback_message_;
  feedback_text_ = messages.join(u"\n"_s);
  emit stateChanged();
}

void WorkbenchApp::updateDeviceSummary() {
  const auto uid = info_reply_.value(u"board_uid"_s).toString();
  const auto firmware = guide::firmwareIdentity(info_reply_);
  QStringList fields;
  fields << (linkAvailable() ? u"已连接"_s : u"未连接"_s)
         << (uid.isEmpty() ? u"板卡未识别"_s
                           : u"G431 · %1"_s.arg(uid.right(6)));
  if (outputUnknown()) {
    fields << u"输出未知 · 待人工恢复"_s;
  } else if (spinRunning()) {
    fields << u"试转进行中"_s;
  } else if (!status_reply_.isEmpty()) {
    fields << device::axisStateNames().value(
                  status_reply_.value(u"state"_s).toString(),
                  status_reply_.value(u"state"_s).toString())
           << (status_reply_.value(u"pwm"_s).toInt(-1) == 0 &&
                       status_reply_.value(u"armed"_s).toInt(-1) == 0
                   ? u"已关桥"_s
                   : field_values_[0]);
  } else {
    fields << u"输出未读"_s;
  }
  fields << (status_reply_.isEmpty()
                 ? u"故障未读"_s
                 : (summary_metrics_[3] == u"无故障"_s ? u"无固件故障"_s
                                                       : summary_metrics_[3]));
  device_summary_text_ = fields.join(u"　"_s);
  const auto& theme = theme_manager_.theme();
  device_link_dot_color_ =
      outputUnknown() ? theme.statusDangerInk()
                      : (uid.isEmpty() ? theme.panelMuted(QColor("#76746b"))
                                       : theme.statusSuccessInk());
  device_summary_tooltip_ = uid.isEmpty()
                                ? u"尚未读取板卡 UID 与固件版本"_s
                                : u"UID: %1 · 固件: %2"_s.arg(uid, firmware);
}

bool WorkbenchApp::calibrationOutputUnknown() const {
  if (unconfirmed_calibrations_.isEmpty()) return false;
  const auto target = currentTarget();
  if (!target.isReal()) return false;
  if (!device_uid_.isEmpty()) {
    return unconfirmed_calibrations_.contains(device_uid_);
  }
  for (const auto& entry : unconfirmed_calibrations_) {
    if (target.source == entry.target.source &&
        target.linkIdentity() == entry.target.linkIdentity()) {
      return true;
    }
  }
  return false;
}

bool WorkbenchApp::outputUnknown() const {
  return calibrationOutputUnknown() ||
         spin_controller_.phase() == guide::SpinPhase::Uncertain;
}

QString WorkbenchApp::calibrationSaveKey(const QString& uid) const {
  return u"calibration/saved/"_s + uid;
}

void WorkbenchApp::recordCalibrationSave(const QString& uid,
                                         const QJsonObject& saved) {
  if (saved.isEmpty()) {
    settings_.remove(calibrationSaveKey(uid));
  } else {
    settings_.setValue(calibrationSaveKey(uid),
                       QJsonDocument(saved).toJson(QJsonDocument::Compact));
  }
  guide_.calibrationViewModel()->setSavedSnapshot(saved);
}

void WorkbenchApp::startCalibration(const ConnectionTarget& target,
                                    const QString& task, const QString& action,
                                    const QJsonObject& expected) {
  auto* panel = guide_.calibrationViewModel();
  const double targetVelBwHz = panel->targetVelocityBandwidthHz();
  auto result = std::make_shared<commissioning::CalibrationReadback>();
  auto cancel = std::make_shared<std::atomic_bool>(false);
  cancel_ = cancel;
  const auto emergency = std::make_shared<bench::EmergencyStopRequest>();
  worker_emergency_stop_ = emergency;
  auto* worker = QThread::create([this, target, action, expected, targetVelBwHz,
                                  result, cancel, emergency] {
    try {
      bench::Console console(emergency);
      openTarget(console, target);
      *result = commissioning::runCalibration(
          action, expected, console, *cancel,
          [this, cancel](const QJsonObject& state) {
            QMetaObject::invokeMethod(
                this,
                [this, cancel, state] {
                  if (cancel_ == cancel) guide_.updateProgress(state);
                },
                Qt::QueuedConnection);
          },
          targetVelBwHz);
    } catch (const std::exception& error) {
      result->message = QString::fromUtf8(error.what());
    }
  });
  worker->setParent(this);
  worker_ = worker;
  worker_owns_link_ = true;
  panel->setExecuting(true);
  updateButtons();
  session_.close();
  connect(
      worker, &QThread::finished, this,
      [this, worker, panel, task, target, expected, result] {
        cancel_.reset();
        worker_emergency_stop_.reset();
        worker->deleteLater();
        if (result->save_sent) {
          recordCalibrationSave(expected[u"board_uid"_s].toString(),
                                result->saved);
        }
        const bool connected = !result->output_unknown && reopenSession(target);
        if (!connected || result->ram_may_have_changed ||
            !result->ram.isEmpty()) {
          if (result->success && !result->metrics.isEmpty()) {
            panel->setIdentificationMetrics(task, result->metrics);
          }
          panel->setSnapshot(connected ? result->ram : QJsonObject{},
                             result->success ? task : QString{});
        }
        if (connected && !result->ram.isEmpty()) {
          if (auto* spin = guide_.spinViewModel()) {
            spin->applyLoadedParameters(
                guide::configurationParameters(result->ram));
          }
        }
        if (!connected) resetDisplay();
        if (result->output_unknown) {
          const auto uid = expected[u"board_uid"_s].toString();
          unconfirmed_calibrations_.insert(
              uid,
              {target, u"板卡 %1 · %2"_s.arg(uid.right(6), result->message)});
          updateFeedback();
        }
        if (!result->success || task == u"verify"_s ||
            task == u"config.save"_s) {
          panel->showMessage(result->message);
        }
        worker_owns_link_ = false;
        worker_ = nullptr;
        panel->setExecuting(false);
        if (connected) refresh();
        updateButtons();
      });
  worker->start();
}

void WorkbenchApp::readRam(const QString& path) {
  if (outputUnknown() || tone_output_locked_ || worker_ || spin_active_ ||
      !session_.connected() || session_.busy()) {
    return;
  }
  const QString uid = info_reply_.value(u"board_uid"_s).toString();
  if (uid.isEmpty()) return;
  const auto target = currentTarget();
  const bool real = target.isReal();
  const auto snapshot = std::make_shared<QJsonObject>(
      real ? QJsonObject{} : session_.simulatedSnapshot());
  const auto message = std::make_shared<QString>();
  const auto cancel = std::make_shared<std::atomic_bool>(false);
  cancel_ = cancel;
  const auto emergency = std::make_shared<bench::EmergencyStopRequest>();
  worker_emergency_stop_ = emergency;
  auto* worker = QThread::create(
      [target, real, uid, path, snapshot, message, cancel, emergency] {
        try {
          if (real) {
            bench::Console console(emergency);
            console.setCancelFlag(cancel);
            openTarget(console, target);
            const auto state = console.exchange("status");
            if (state["ok"] != true || state["state"] != "idle") {
              bench::fail(u"请先确认设备空闲。"_s);
            }
            for (const auto* flag : {"pwm", "armed", "zero_active"}) {
              if (state[flag] != 0 && state[flag] != false) {
                bench::fail(u"读取配置前须确认关桥且校零结束。"_s);
              }
            }
            *snapshot = bench::readConfigurationSnapshot(console, uid, {});
          }
          if (cancel->load()) {
            *message = u"配置读取已取消。"_s;
            return;
          }
          if (!path.isEmpty()) {
            QSaveFile file(path);
            const QByteArray data = QJsonDocument(*snapshot).toJson();
            if (!file.open(QIODevice::WriteOnly) ||
                file.write(data) != data.size() || !file.commit()) {
              *message = file.errorString();
            }
          }
        } catch (const std::exception& error) {
          *message = QString::fromUtf8(error.what());
        }
      });
  worker->setParent(this);
  worker_ = worker;
  worker_owns_link_ = real;
  ram_read_active_ = true;
  read_progress_timer_.start(250);
  updateButtons();
  if (real) session_.close();
  connect(
      worker, &QThread::finished, this,
      [this, worker, target, real, uid, snapshot, message] {
        cancel_.reset();
        worker_emergency_stop_.reset();
        worker->deleteLater();
        const bool reopened = !real || reopenSession(target);
        if (!reopened) resetDisplay();
        if (reopened && !snapshot->isEmpty()) {
          const auto parameters =
              real ? guide::configurationParameters(*snapshot)
                   : snapshot->value(u"parameters"_s).toObject();
          spin_ram_synced_ = true;
          if (auto* spin = guide_.spinViewModel()) {
            spin->applyLoadedParameters(parameters);
          }
          if (real && tone_controller_) {
            tone_controller_->updateDevice(
                info_reply_, status_reply_,
                readiness_replies_.value(u"tone"_s).toObject(), parameters);
          }
        }
        if (auto* calibration = guide_.calibrationViewModel()) {
          if (reopened && !snapshot->isEmpty()) {
            calibration->setSnapshot(*snapshot);
            if (real) {
              calibration->setSavedSnapshot(
                  QJsonDocument::fromJson(
                      settings_.value(calibrationSaveKey(uid)).toByteArray())
                      .object());
            }
          }
          if (!message->isEmpty()) calibration->showMessage(*message);
        }
        worker_owns_link_ = false;
        read_progress_timer_.stop();
        read_ram_button_text_ = u"读取 RAM 参数"_s;
        read_ram_button_tooltip_.clear();
        ram_read_active_ = false;
        worker_ = nullptr;
        refresh();
        if (!snapshot->isEmpty() && reopened) {
          ram_detail_snapshot_ =
              QString::fromUtf8(QJsonDocument(*snapshot).toJson());
        }
        if (!message->isEmpty() || !ram_detail_snapshot_.isEmpty()) {
          QString text = ram_detail_snapshot_;
          if (!message->isEmpty()) {
            text = text.isEmpty() ? *message : *message + u"\n\n"_s + text;
          }
          ram_detail_text_ = text;
        }
        updateButtons();
      });
  worker->start();
}

void WorkbenchApp::cancelWorker() {
  if (cancel_) {
    cancel_->store(true);
  }
}
