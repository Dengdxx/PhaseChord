/** @file workbench_app.cpp
 *  @brief 实现工作台顶层应用逻辑、设备连接管理、后台调试调度与 GUI 代理。
 */

#include "shell/workbench_app.hpp"

#include <QFile>
#include <QJsonDocument>
#include <QMetaObject>
#include <QStandardPaths>
#include <QThread>
#include <QTime>
#include <QTimer>
#include <algorithm>
#include <utility>

#include "appearance/appearance.hpp"
#include "device/status_readback.hpp"
#include "hardware_guide/guide_calibration_view_model.hpp"
#include "hardware_guide/guide_spin_view_model.hpp"
#include "motor_profile/motor_profile_view_model.hpp"
#include "shell/workbench_app_internal.hpp"
#include "tone/tone_controller.hpp"
#include "tone/tone_view_model.hpp"
#include "wave/wave_view_model.hpp"

using namespace Qt::StringLiterals;
using shell_detail::kActions;
using shell_detail::kActionTasks;
using shell_detail::SourceToIndex;

WorkbenchApp::WorkbenchApp(SerialSession::Source initial, QSettings& settings,
                           QString motor_profiles_path, QObject* parent)
    : QObject(parent),
      settings_(settings),
      motor_profiles_path_(motor_profiles_path.isEmpty()
                               ? QStandardPaths::writableLocation(
                                     QStandardPaths::AppLocalDataLocation) +
                                     u"/motor-profiles.json"_s
                               : std::move(motor_profiles_path)),
      source_index_(SourceToIndex(initial)),
      refresh_button_text_(u"只读刷新"_s),
      connect_button_text_(u"连接"_s),
      read_ram_button_text_(u"读取 RAM 参数"_s) {
  theme_manager_.setTheme(AppearanceTheme(loadAppearance(settings_)));
  ThemeManager::setGlobalInstance(&theme_manager_);

  // 就绪阻塞原因到中文提示的映射；查不到时退回固件返回的原始 reason。
  QFile hints_file(u":/ready-hints.zh.json"_s);
  if (hints_file.open(QIODevice::ReadOnly)) {
    hints_ = QJsonDocument::fromJson(hints_file.readAll()).object();
  }

  summary_metrics_.fill(u"—"_s);
  field_values_.fill(u"—"_s);
  readiness_statuses_.fill(u"待查询"_s);
  readiness_tones_.fill(ReadinessTone::Unknown);
  guide_.setAppearance(theme_manager_.theme());
  rebuildReadinessRows();
  rebuildBoardFields();

  initGuideConnections();
  initSpinConnections();
  initDeviceConnections();
  selectSource();
}

void WorkbenchApp::initGuideConnections() {
  auto can_start_spin_op = [this](bool allow_when_unknown = false) {
    return !worker_ && !tone_output_locked_ && !session_.busy() &&
           (allow_when_unknown || !outputUnknown());
  };

  connect(&guide_, &HardwareGuideViewModel::statusDetailsRequested, this,
          [this] { setStatusDialogOpen(true); });
  connect(&guide_, &HardwareGuideViewModel::cancelRequested, this,
          &WorkbenchApp::cancelWorker);

  if (auto* calibration = guide_.calibrationViewModel()) {
    connect(
        calibration, &GuideCalibrationViewModel::readRequested, this,
        [this, calibration] {
          if (!currentTarget().isReal()) {
            calibration->setSnapshot(session_.simulatedSnapshot());
            calibration->setSavedSnapshot(session_.simulatedSavedSnapshot());
          } else if (status_reply_[u"state"_s] != u"fault"_s &&
                     !device::statusFlagSet(status_reply_[u"fault"_s]) &&
                     !device::statusFlagSet(status_reply_[u"board_fault"_s])) {
            readRam({});
          }
        });
    connect(calibration, &GuideCalibrationViewModel::writeParametersRequested,
            this, [this](const QJsonObject& values) {
              writeParameters(values, ParameterOperation::CalibrationWrite);
            });
    connect(calibration, &GuideCalibrationViewModel::actionRequested, this,
            [this, calibration](const QString& task, const QString& action,
                                const QJsonObject& expected) {
              if (worker_ || spin_active_ || tone_output_locked_ ||
                  proxy_command_active_ || session_.busy() ||
                  !session_.connected() || outputUnknown() ||
                  expected[u"board_uid"_s] != info_reply_[u"board_uid"_s]) {
                return;
              }
              const auto target = currentTarget();
              if (target.isReal()) {
                if (expected[u"source"_s] != u"simulation"_s) {
                  startCalibration(target, task, action, expected);
                }
                return;
              }
              if (expected[u"source"_s] != u"simulation"_s) return;
              if (task == u"verify"_s) {
                const bool matched = session_.rebootSimulatedConfiguration();
                calibration->showMessage(
                    matched ? u"模拟重启后，全部标量与两张 256 点表一致。"_s
                            : u"未找到模拟保存快照。"_s);
              } else {
                session_.applySimulatedAction(task, {});
                if (task == u"config.save"_s) {
                  calibration->showMessage(u"整份配置已保存到模拟 Flash。"_s);
                }
              }
              calibration->setSnapshot(session_.simulatedSnapshot(), task);
              calibration->setSavedSnapshot(session_.simulatedSavedSnapshot());
              refresh();
            });
    connect(calibration, &GuideCalibrationViewModel::clearFaultRequested, this,
            [this, can_start_spin_op](const QString& uid) {
              if (uid.isEmpty() || uid != info_reply_[u"board_uid"_s] ||
                  !session_.connected() || spin_active_ ||
                  !can_start_spin_op(false)) {
                return;
              }
              showFeedback({});
              spin_target_ = currentTarget();
              spin_controller_.clearFault(makeSpinConsoleFactory(spin_target_),
                                          uid);
            });
  }

}

void WorkbenchApp::initSpinConnections() {
  auto can_start_spin_op = [this](bool allow_when_unknown = false) {
    return !worker_ && !tone_output_locked_ && !session_.busy() &&
           (allow_when_unknown || !outputUnknown());
  };
  connect(
      &spin_controller_, &guide::SpinController::activeChanged, this,
      [this](bool active) {
        if (active) {
          spin_active_ = true;
          // 借出连接前先保留试转上下文，避免短暂断连清除同设备读回标记。
          guide_.setSpinBusy(true);
          if (spin_target_.isReal() && session_.connected()) {
            spin_real_owned_ = true;
            session_.close();
          }
          updateButtons();
          return;
        }
        spin_active_ = false;
        const bool owned = spin_real_owned_;
        const bool read_ram = std::exchange(spin_read_ram_after_end_, false);
        parameter_operation_ = ParameterOperation::None;
        const bool reopened = owned && !closing_ && reopenSession(spin_target_);
        spin_real_owned_ = false;
        guide_.setSpinBusy(false);
        if (reopened && read_ram &&
            !info_reply_.value(u"board_uid"_s).toString().isEmpty()) {
          readRam({});
        } else if (reopened) {
          refresh();
        }
        updateButtons();
      });
  connect(&spin_controller_, &guide::SpinController::phaseChanged, this,
          [this](guide::SpinPhase phase, const QString& detail) {
            if (!currentTarget().isReal() && phase == guide::SpinPhase::Fault) {
              session_.setSimulatedEmergencyStop(true);
              QTimer::singleShot(0, this, [this] {
                if (!currentTarget().isReal()) refresh();
              });
            }
            if (auto* spin = guide_.spinViewModel()) {
              spin->setSpinPhase(phase, detail);
            }
            updateButtons();
          });
  connect(&spin_controller_, &guide::SpinController::telemetryBatchUpdated,
          this, [this](const QList<guide::SpinTelemetry>& samples) {
            if (auto* spin = guide_.spinViewModel()) {
              spin->appendTelemetryBatch(samples);
            }
          });
  connect(&spin_controller_, &guide::SpinController::parametersLoaded, this,
          [this](const QJsonObject& params) {
            if (auto* spin = guide_.spinViewModel()) {
              spin->applyLoadedParameters(params);
            }
          });
  connect(&spin_controller_, &guide::SpinController::parameterDeviceChanged,
          this, [this] { resetDisplay(); });
  connect(&spin_controller_, &guide::SpinController::parametersWritten, this,
          [this](const QJsonObject& values, const QString& summary) {
            const bool from_calibration =
                parameter_operation_ == ParameterOperation::CalibrationWrite;
            if (!currentTarget().isReal()) {
              session_.applySimulatedParameters(values);
              guide_.calibrationViewModel()->setSnapshot(
                  session_.simulatedSnapshot());
            } else {
              spin_read_ram_after_end_ = from_calibration;
              guide_.calibrationViewModel()->setSnapshot({});
            }
            if (from_calibration) {
              guide_.calibrationViewModel()->notifyParametersWritten(values,
                                                                     summary);
              guide_.spinViewModel()->applyLoadedParameters(values);
            } else {
              guide_.spinViewModel()->notifyParametersWritten(values, summary);
            }
            if (!currentTarget().isReal()) refresh();
            showFeedback({});
          });
  connect(&spin_controller_, &guide::SpinController::parameterWriteFailed, this,
          [this](const QString& message, bool uncertain) {
            if (uncertain) guide_.calibrationViewModel()->setSnapshot({});
            if (parameter_operation_ == ParameterOperation::CalibrationWrite) {
              guide_.calibrationViewModel()->notifyParameterWriteFailed(
                  message, uncertain);
            } else {
              guide_.spinViewModel()->notifyParameterWriteFailed(message,
                                                                 uncertain);
            }
          });
  connect(&spin_controller_, &guide::SpinController::operationFailed, this,
          [this](const QString& msg) {
            if (parameterWriteActive()) return;
            spin_read_ram_after_end_ = false;
            if (auto* spin = guide_.spinViewModel()) spin->showMessage(msg);
            if (auto* calibration = guide_.calibrationViewModel()) {
              if ((guide_.activeSection() == 0 && !guide_.detailVisible()) ||
                  calibration->paramsDialogOpen()) {
                calibration->showMessage(msg);
              }
            }
            showFeedback(msg);
          });
  connect(&spin_controller_, &guide::SpinController::faultCleared, this,
          [this](const QString& message, const QJsonObject& ram) {
            if (!currentTarget().isReal()) {
              session_.setSimulatedEmergencyStop(false);
              refresh();
            }
            if (auto* calibration = guide_.calibrationViewModel()) {
              if (!ram.isEmpty()) calibration->setSnapshot(ram);
              calibration->showMessage(message);
            }
            showFeedback({});
          });
  connect(&spin_controller_, &guide::SpinController::eventLogged, this,
          [this] { showFeedback({}); });
  connect(&spin_controller_, &guide::SpinController::positionReferenceSet, this,
          [this](const QString& message) {
            if (!currentTarget().isReal()) {
              session_.setSimulatedPositionReferenceValid(true);
              refresh();
            }
            if (auto* spin = guide_.spinViewModel()) spin->showMessage(message);
            showFeedback(message);
          });
  connect(
      &spin_controller_, &guide::SpinController::flashSaved, this,
      [this](const QString& message, const QJsonObject& saved) {
        if (!currentTarget().isReal()) {
          session_.applySimulatedAction(u"config.save"_s, {});
          if (auto* calibration = guide_.calibrationViewModel()) {
            calibration->setSnapshot(session_.simulatedSnapshot());
            calibration->setSavedSnapshot(session_.simulatedSavedSnapshot());
          }
          refresh();
        } else if (!saved.isEmpty()) {
          const auto uid = saved.value(u"board_uid"_s).toString();
          if (!uid.isEmpty()) recordCalibrationSave(uid, saved);
          if (auto* calibration = guide_.calibrationViewModel()) {
            calibration->setSnapshot(saved);
          }
        }
        if (auto* spin = guide_.spinViewModel()) spin->showMessage(message);
        showFeedback({});
      });

  if (auto* spin = guide_.spinViewModel()) {
    const QVariant saved_rate = settings_.value(u"spin/stream_rate_hz"_s);
    bool rate_ok = false;
    const int parsed_rate = saved_rate.toInt(&rate_ok);
    if (rate_ok && parsed_rate >= 1 && parsed_rate <= 500) {
      spin->setStreamRateHz(parsed_rate);
    }
    spin_controller_.setStreamRateHz(spin->streamRateHz());
    connect(spin, &GuideSpinViewModel::streamRateHzChanged, this,
            [this](int hz) {
              settings_.setValue(u"spin/stream_rate_hz"_s, hz);
              spin_controller_.setStreamRateHz(hz);
            });
    connect(spin, &GuideSpinViewModel::startSpinRequested, this,
            [this, can_start_spin_op](const guide::SpinTarget& target) {
              if (!session_.connected() || !can_start_spin_op(false)) return;
              showFeedback({});
              spin_target_ = currentTarget();
              spin_controller_.setSimulatedMode(
                  !spin_target_.isReal(),
                  spin_target_.source == SerialSession::Source::Calibrated);
              spin_controller_.startSpin(target,
                                         makeSpinConsoleFactory(spin_target_));
            });
    connect(spin, &GuideSpinViewModel::targetUpdated, this,
            [this](const guide::SpinTarget& target) {
              spin_controller_.updateTarget(target);
            });
    connect(spin, &GuideSpinViewModel::relativeMoveRequested, this,
            [this](double turns) { spin_controller_.sendRelativeMove(turns); });
    connect(spin, &GuideSpinViewModel::setPositionReferenceRequested, this,
            [this, can_start_spin_op](double turns) {
              if (!session_.connected() || !can_start_spin_op(false)) return;
              showFeedback({});
              spin_target_ = currentTarget();
              spin_controller_.setSimulatedMode(
                  !spin_target_.isReal(),
                  spin_target_.source == SerialSession::Source::Calibrated);
              spin_controller_.setPositionReference(
                  makeSpinConsoleFactory(spin_target_), turns, device_uid_);
            });
    connect(spin, &GuideSpinViewModel::simulationDisturbanceRequested, this,
            [this](double torque_nm) {
              spin_controller_.triggerSimulationDisturbance(torque_nm);
            });
    connect(spin, &GuideSpinViewModel::stopSpinRequested, this,
            [this] { spin_controller_.stopSpin(); });
    connect(spin, &GuideSpinViewModel::emergencyStopRequested, this, [this] {
      if (spin_active_) {
        spin_controller_.emergencyStop();
        return;
      }
      if (worker_ || (!session_.connected() && currentTarget().isReal())) {
        return;
      }
      spin_target_ = currentTarget();
      spin_controller_.setSimulatedMode(
          !spin_target_.isReal(),
          spin_target_.source == SerialSession::Source::Calibrated);
      spin_controller_.emergencyStop(makeSpinConsoleFactory(spin_target_));
    });
    connect(spin, &GuideSpinViewModel::clearFaultRequested, this,
            [this, can_start_spin_op] {
              if (!session_.connected() || !can_start_spin_op(true)) return;
              showFeedback({});
              spin_target_ = currentTarget();
              spin_controller_.clearFault(makeSpinConsoleFactory(spin_target_));
            });
    connect(spin, &GuideSpinViewModel::reprobeRequested, this,
            [this, can_start_spin_op] {
              if (!session_.connected() || !can_start_spin_op(true)) return;
              showFeedback({});
              spin_target_ = currentTarget();
              spin_controller_.reprobe(makeSpinConsoleFactory(spin_target_));
            });
    connect(spin, &GuideSpinViewModel::readParametersRequested, this,
            [this, can_start_spin_op] {
              if (!session_.connected() || !can_start_spin_op(false)) return;
              readSpinParameters();
            });
    connect(spin, &GuideSpinViewModel::writeParametersRequested, this,
            [this](const QJsonObject& values) {
              writeParameters(values, ParameterOperation::SpinWrite);
            });
    connect(spin, &GuideSpinViewModel::saveToFlashRequested, this,
            [this, can_start_spin_op] {
              if (!session_.connected() || !can_start_spin_op(false)) return;
              showFeedback({});
              spin_target_ = currentTarget();
              spin_controller_.setSimulatedMode(
                  !spin_target_.isReal(),
                  spin_target_.source == SerialSession::Source::Calibrated);
              spin_controller_.saveToFlash(
                  makeSpinConsoleFactory(spin_target_),
                  spin_target_.isReal()
                      ? info_reply_.value(u"board_uid"_s).toString()
                      : QString{});
            });
  }

  connect(
      &guide_, &HardwareGuideViewModel::spinSectionEntered, this,
      [this, can_start_spin_op] {
        if (!currentTarget().isReal()) {
          const auto p =
              session_.simulatedSnapshot().value(u"parameters"_s).toObject();
          spin_controller_.setSimulatedParameters(p);
          if (auto* spin = guide_.spinViewModel()) {
            spin->applyLoadedParameters(p);
          }
        } else if (session_.connected() && can_start_spin_op(false) &&
                   !spin_active_ && !spin_ram_synced_) {
          spin_ram_synced_ = true;
          readSpinParameters();
        }
      });

}

void WorkbenchApp::initDeviceConnections() {
  connect(&session_, &SerialSession::reply, this,
          [this](const QString& action, const QJsonObject& reply) {
            if (action == u"info"_s) {
              showInfo(reply);
            } else if (action == u"status"_s) {
              showStatus(reply);
            } else if (action.startsWith(u"telemetry "_s)) {
              showCanTelemetry(reply);
            } else {
              showReadiness(action, reply);
            }
          });

  proxy_refresh_timer_.setSingleShot(true);
  proxy_refresh_timer_.setInterval(300);
  connect(&proxy_refresh_timer_, &QTimer::timeout, this, [this] {
    if (!proxy_state_dirty_ || worker_ || spin_active_ ||
        proxy_command_active_ || !session_.connected() || session_.busy()) {
      return;
    }
    proxy_state_dirty_ = false;
    refresh();
  });

  connect(&session_, &SerialSession::rawCommandFinished, this,
          [this](bool ok, const QJsonObject& reply, const QString& error) {
            auto done = std::exchange(proxy_pending_reply_, {});
            const bool mutates = proxy_command_mutates_;
            proxy_command_active_ = false;
            proxy_command_mutates_ = false;
            if (ok && mutates) {
              proxy_state_dirty_ = true;
              spin_ram_synced_ = false;
              if (auto* calibration = guide_.calibrationViewModel()) {
                calibration->setSnapshot({});
              }
            }
            updateButtons();
            if (done) done(ok, reply, error);
            if (proxy_state_dirty_ && !proxy_pending_reply_) {
              proxy_refresh_timer_.start(300);
            }
          });

  read_progress_timer_.setSingleShot(true);
  connect(&read_progress_timer_, &QTimer::timeout, this, [this] {
    if (ram_read_active_) {
      read_ram_button_text_ = u"读取中…"_s;
      read_ram_button_tooltip_ = u"正在读取 RAM 参数…"_s;
    } else {
      refresh_button_text_ = u"刷新中…"_s;
      refresh_button_tooltip_ = u"正在查询板卡状态…"_s;
    }
    emit stateChanged();
  });

  connect(&session_, &SerialSession::busyChanged, this, [this](bool busy) {
    if (busy) {
      status_refresh_active_ = session_.refreshing();
      if (status_refresh_active_) read_progress_timer_.start(250);
    } else {
      const bool refreshed = std::exchange(status_refresh_active_, false);
      if (std::exchange(device_readback_pending_, false) &&
          session_.connected()) {
        publishDeviceReadback();
      }
      if (refreshed) {
        read_progress_timer_.stop();
        refresh_button_text_ = u"只读刷新"_s;
        refresh_button_tooltip_.clear();
      }
      if (refreshed && session_.connected()) {
        refresh_button_tooltip_ = u"状态更新于 %1"_s.arg(
            QTime::currentTime().toString(u"HH:mm:ss"_s));
        if (!currentTarget().isReal()) {
          if (auto* calibration = guide_.calibrationViewModel()) {
            calibration->setSnapshot(session_.simulatedSnapshot());
            calibration->setSavedSnapshot(session_.simulatedSavedSnapshot());
          }
          const auto p =
              session_.simulatedSnapshot().value(u"parameters"_s).toObject();
          spin_controller_.setSimulatedParameters(p);
          if (auto* spin = guide_.spinViewModel()) {
            spin->applyLoadedParameters(p);
          }
        }
        if (current_tab_ == ToneTab) tone_parameters_pending_ = true;
      }
      if (tone_parameters_pending_ && current_tab_ == ToneTab) {
        QTimer::singleShot(0, this, [this] { refreshToneParameters(); });
      }
    }
    updateButtons();
  });

  connect(&session_, &SerialSession::disconnected, this,
          [this](const QString& reason) {
            resetDisplay();
            updateButtons();
            if (auto* calibration = guide_.calibrationViewModel()) {
              calibration->showMessage(reason);
            }
            showFeedback(reason);
          });

  // 音频状态随会话监听，即使没有打开音频页，也能识别板卡已有的输出。
  tone_controller_ = new ToneController(&session_, this);
  connect(tone_controller_, &ToneController::changed, this, [this] {
    const auto audio = tone_controller_->snapshot();
    const bool hold_link = audio.localOutputLocked && !audio.unknown;
    if (tone_output_locked_ == audio.outputLocked &&
        tone_holds_link_ == hold_link) {
      return;
    }
    tone_output_locked_ = audio.outputLocked;
    tone_holds_link_ = hold_link;
    updateButtons();
    if (!tone_output_locked_ && close_after_tone_ && session_.connected()) {
      QTimer::singleShot(0, this, [this] {
        if (std::exchange(close_after_tone_, false) && !tone_output_locked_ &&
            session_.connected()) {
          emit closeWindowRequested();
        }
      });
    }
  });
}

WorkbenchApp::~WorkbenchApp() {
  closing_ = true;
  ++port_scan_gen_;
  ++can_scan_gen_;
  proxy_refresh_timer_.stop();
  gui_proxy_.reset();
  if (worker_) {
    cancel_->store(true);
    worker_->wait();
  }
  // 会话关闭可能发出 busyChanged，先停止回调以免读取已销毁的界面状态。
  QObject::disconnect(&session_, nullptr, this, nullptr);
  delete tone_;
  tone_ = nullptr;
  delete tone_controller_;
  tone_controller_ = nullptr;
  delete wave_;
  wave_ = nullptr;
  delete motor_profiles_;
  motor_profiles_ = nullptr;
  delete appearance_editor_;
  appearance_editor_ = nullptr;
  if (ThemeManager::globalInstance() == &theme_manager_) {
    ThemeManager::setGlobalInstance(nullptr);
  }
}

QStringList WorkbenchApp::tabLabels() const {
  return {u"设备调试"_s, u"电机音频"_s, u"波形分析"_s, u"电机档案"_s,
          u"外观"_s};
}

QStringList WorkbenchApp::sourceOptions() const {
  return {u"串口"_s, u"CAN"_s, u"模拟"_s};
}

QStringList WorkbenchApp::canModeOptions() const {
  return {u"CAN FD 1M/5M"_s, u"CAN 2.0 1M"_s};
}

void WorkbenchApp::setStatusDialogOpen(bool open) {
  if (status_dialog_open_ == open) {
    return;
  }
  status_dialog_open_ = open;
  if (open && raw_readback_open_) {
    updateRawDeviceReadback();
  }
  emit stateChanged();
}

void WorkbenchApp::setSelectedReadinessRow(int row) {
  if (row < 0 || row >= static_cast<int>(kActions.size()) ||
      selected_readiness_row_ == row) {
    return;
  }
  selected_readiness_row_ = row;
  showSelectedAction();
  emit stateChanged();
}

void WorkbenchApp::navigateSelectedAction() {
  if (worker_ || spin_active_ || session_.busy()) {
    return;
  }
  const int row = selected_readiness_row_;
  if (row < 0 || row >= static_cast<int>(kActions.size())) {
    return;
  }
  const auto reply =
      readiness_replies_.value(QString::fromLatin1(kActions[row])).toObject();
  if (reply[u"ready"_s].toBool()) {
    if (guide_.openTaskFromStatus(QString::fromLatin1(kActionTasks[row]))) {
      completeSelectTab(DeviceTab);
      setStatusDialogOpen(false);
    }
  } else {
    guide_.navigateReason(reply[u"reason"_s].toString());
    completeSelectTab(DeviceTab);
    setStatusDialogOpen(false);
  }
}

void WorkbenchApp::setRawReadbackOpen(bool open) {
  if (raw_readback_open_ == open) {
    return;
  }
  raw_readback_open_ = open;
  if (open && status_dialog_open_) {
    updateRawDeviceReadback();
  }
  emit stateChanged();
}

void WorkbenchApp::requestReadRam() { readRam({}); }

void WorkbenchApp::exportRamBackupUrl(const QUrl& url) {
  const QString path = url.isLocalFile() ? url.toLocalFile() : url.toString();
  exportRamBackupPath(path);
}

void WorkbenchApp::exportRamBackupPath(const QString& path) {
  if (!path.isEmpty()) {
    readRam(path);
  }
}

void WorkbenchApp::openBoardMap() {
  if (guide_.openTaskFromStatus(u"power.first-dcbus"_s, u"vcc"_s)) {
    completeSelectTab(DeviceTab);
    setStatusDialogOpen(false);
  }
}

void WorkbenchApp::selectTab(int index) {
  if (index < 0 || index > AppearanceTab || index == current_tab_ || worker_ ||
      spin_active_) {
    return;
  }
  if (current_tab_ == MotorsTab && motor_profiles_) {
    if (!motor_profiles_->requestLeave(
            [this, index] { completeSelectTab(index); })) {
      return;
    }
  }
  completeSelectTab(index);
}

void WorkbenchApp::completeSelectTab(int index) {
  if (index == MotorsTab) {
    ensureMotorProfilePage();
  } else if (index == WaveTab) {
    ensureWavePage();
  } else if (index == AppearanceTab) {
    ensureAppearancePage();
  } else if (index == ToneTab) {
    ensureTonePage();
  }
  current_tab_ = index;
  if (tone_) {
    tone_->setActive(index == ToneTab);
  }
  if (wave_) {
    wave_->setActive(index == WaveTab);
  }
  // 首次进入波形页才加载内置演示；showWaves 已打开记录时 waves_loaded_ 为
  // true，不会覆盖。
  if (index == WaveTab && wave_ && !waves_loaded_) {
    waves_loaded_ = wave_->openDemo();
  }
  if (index == DeviceTab && status_reply_.isEmpty() && session_.connected()) {
    refresh();
  }
  if (index == ToneTab) {
    refreshToneParameters();
  }
  updateBannerConnection();
  emit stateChanged();
}

void WorkbenchApp::ensureTonePage() {
  if (tone_) {
    return;
  }
  tone_ = new ToneViewModel(tone_controller_, this);
  tone_->setActive(current_tab_ == ToneTab);
  connect(tone_, &ToneViewModel::recoveryRequested, this, [this] {
    if (outputUnknown()) {
      selectTab(DeviceTab);
      refresh();
    } else {
      tone_controller_->reconcile();
    }
  });
  connect(tone_, &ToneViewModel::emergencyStopRequested, tone_controller_,
          &ToneController::emergencyStop);
  emit pagesChanged();
  updateButtons();
}

void WorkbenchApp::ensureWavePage() {
  if (wave_) {
    return;
  }
  wave_ = new WaveViewModel(&settings_, this);
  wave_->setAppearance(theme_manager_.theme());
  wave_->setLiveAvailable(false);
  wave_->setActive(current_tab_ == WaveTab);
  emit pagesChanged();
}

void WorkbenchApp::ensureMotorProfilePage() {
  if (motor_profiles_) {
    return;
  }
  motor_profiles_ = new MotorProfileViewModel(motor_profiles_path_, this);
  emit pagesChanged();
}

void WorkbenchApp::ensureAppearancePage() {
  if (appearance_editor_) {
    return;
  }
  appearance_editor_ = new AppearanceEditorModel(
      theme_manager_.theme().overrides(),
      [this](const AppearanceOverrides& overrides) {
        if (!saveAppearance(settings_, overrides)) {
          return false;
        }
        const AppearanceTheme theme(overrides);
        if (theme.overrides() == theme_manager_.theme().overrides()) {
          return true;
        }
        theme_manager_.setTheme(theme);
        if (wave_) {
          wave_->setAppearance(theme);
        }
        guide_.setAppearance(theme);
        rebuildReadinessRows();
        showSelectedAction();
        paintFaultState();
        updateButtons();
        return true;
      },
      this);
  emit pagesChanged();
}

void WorkbenchApp::refreshToneParameters(bool force) {
  if (current_tab_ != ToneTab || !tone_controller_ || !session_.connected() ||
      tone_output_locked_ || worker_ || spin_active_) {
    return;
  }
  if (session_.source() == SerialSession::Source::Calibrated) {
    tone_parameters_pending_ = false;
    tone_controller_->updateDevice(
        {}, {}, {},
        session_.simulatedSnapshot().value(u"parameters"_s).toObject());
    return;
  }
  if (!force && !tone_parameters_pending_ &&
      tone_controller_->snapshot().parametersKnown) {
    return;
  }
  tone_parameters_pending_ = session_.busy();
  if (!tone_parameters_pending_ && session_.supportsTone()) {
    session_.refreshToneStatus(true);
  }
}

void WorkbenchApp::selectSourceIndex(int index) {
  const int clamped = std::clamp(index, 0, 2);
  if (source_index_ == clamped) {
    return;
  }
  source_index_ = clamped;
  selectSource();
}

void WorkbenchApp::selectPortIndex(int index) {
  if (index < 0 || index >= port_values_.size() || port_index_ == index) {
    return;
  }
  port_index_ = index;
  updateButtons();
}

void WorkbenchApp::selectCustomPort(const QString& label, const QString& path) {
  const int existing = port_values_.indexOf(path);
  if (existing >= 0) {
    port_labels_[existing] = label.isEmpty() ? path : label;
    port_index_ = existing;
  } else {
    if (port_values_.size() == 1 && port_values_.first().isEmpty()) {
      port_values_.clear();
      port_labels_.clear();
    }
    port_values_.append(path);
    port_labels_.append(label.isEmpty() ? path : label);
    port_index_ = static_cast<int>(port_values_.size()) - 1;
  }
  updateButtons();
}

void WorkbenchApp::selectCanBackendIndex(int index) {
  if (index < 0 || index >= can_backend_values_.size() ||
      can_backend_index_ == index) {
    return;
  }
  can_backend_index_ = index;
  scanCanChannels();
}

void WorkbenchApp::selectCanChannelIndex(int index) {
  if (index < 0 || index >= can_channel_labels_.size()) {
    return;
  }
  can_channel_index_ = index;
  can_channel_text_ = can_channel_labels_.at(index);
  updateButtons();
}

void WorkbenchApp::setCanChannelText(const QString& text) {
  if (can_channel_text_ == text) {
    return;
  }
  can_channel_text_ = text;
  if (can_channel_index_ >= 0 &&
      can_channel_index_ < can_channel_labels_.size() &&
      can_channel_labels_.at(can_channel_index_) != text) {
    can_channel_index_ = can_channel_labels_.indexOf(text);
  }
  updateButtons();
}

void WorkbenchApp::setCanNode(int node) {
  const int clamped = std::clamp(node, 1, 127);
  if (can_node_ == clamped) {
    return;
  }
  can_node_ = clamped;
  updateButtons();
}

void WorkbenchApp::selectCanModeIndex(int index) {
  const int clamped = std::clamp(index, 0, 1);
  if (can_mode_index_ == clamped) {
    return;
  }
  can_mode_index_ = clamped;
  updateButtons();
}

void WorkbenchApp::toggleSerialConnection() {
  spin_ram_synced_ = false;
  if (session_.connected()) {
    session_.close();
    resetDisplay();
    showFeedback({});
  } else {
    resetDisplay();
    if (session_.open(currentPortValue())) {
      showFeedback({});
      refresh();
    }
  }
  updateButtons();
}

void WorkbenchApp::toggleCanConnection() {
  spin_ram_synced_ = false;
  if (session_.connected()) {
    session_.close();
    resetDisplay();
    showFeedback({});
  } else {
    resetDisplay();
    if (session_.openCan(currentCanEndpoint())) {
      showFeedback({});
      refresh();
    }
  }
  updateButtons();
}

void WorkbenchApp::setCanTelemetry(bool enabled) {
  if (!worker_ && !spin_active_ && session_.connected() && !session_.busy()) {
    session_.setCanTelemetry(enabled);
  } else {
    emit stateChanged();
  }
}

void WorkbenchApp::requestRefresh() {
  showFeedback({});
  if (current_tab_ == ToneTab && currentTarget().isReal() &&
      session_.supportsTone()) {
    if (tone_output_locked_) {
      tone_controller_->reconcile();
    } else {
      refreshToneParameters(true);
    }
  } else {
    refresh();
  }
}

bool WorkbenchApp::canCloseWindow() {
  if (worker_ || spin_active_) {
    if (worker_) cancelWorker();
    if (spin_active_) spin_controller_.stopSpin();
    showFeedback(u"正在等待本次调试或试转收尾，请等结果返回后再关闭工作台。"_s);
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
      if (current_tab_ != MotorsTab) {
        completeSelectTab(MotorsTab);
      }
      emit stateChanged();
      return false;
    }
  }
  if (worker_ || spin_active_) {
    return false;
  }
  if (tone_output_locked_ && session_.connected()) {
    close_after_tone_ = true;
    if (tone_controller_->snapshot().canStop) {
      tone_controller_->stop();
    } else {
      tone_controller_->reconcile();
    }
    return false;
  }
  closing_ = true;
  return true;
}

bool WorkbenchApp::startGuiProxy(const QString& serverName) {
  if (gui_proxy_ && gui_proxy_->isListening()) {
    if (serverName.isEmpty() || gui_proxy_->serverName() == serverName) {
      return true;
    }
    gui_proxy_.reset();
  }
  device::GuiProxyBackend backend;
  backend.status = [this] { return proxyStatus(); };
  backend.exchange = [this](const QString& command, int timeoutMs,
                            device::GuiProxyReplyCallback done) {
    executeProxyCommand(command, timeoutMs, std::move(done));
  };
  backend.emergencyStop = [this](QString* error) {
    return triggerProxyEmergencyStop(error);
  };
  backend.emergencyStopAsync =
      [this](std::function<void(bool ok, const QString& error)> done) {
        triggerProxyEmergencyStopAsync(std::move(done));
      };
  backend.exportScope = [this](const QString& path) -> QJsonObject {
    const auto res = guide_.spinViewModel()->exportScopeCsv(path);
    if (!res.ok) {
      return {{u"ok"_s, false}, {u"error"_s, res.error}};
    }
    return {{u"ok"_s, true},
            {u"path"_s, res.path},
            {u"label"_s, res.label},
            {u"samples"_s, res.samples},
            {u"duration_s"_s, res.durationSec},
            {u"sample_rate_hz"_s, res.sampleRateHz},
            {u"frozen"_s, res.frozen}};
  };
  auto server = std::make_unique<device::GuiProxyServer>(std::move(backend));
  if (!server->start(serverName)) {
    showFeedback(
        u"默认 GUI 代理端点已被另一实例占用，--via-gui 不会连接到当前窗口。"_s);
    return false;
  }
  gui_proxy_ = std::move(server);
  return true;
}

QString WorkbenchApp::guiProxyServerName() const {
  return gui_proxy_ ? gui_proxy_->serverName() : QString{};
}

bool WorkbenchApp::showWaves(const QString& baseline,
                             const QString& candidate) {
  ensureWavePage();
  const bool loaded =
      baseline.isEmpty() ? wave_->openDemo() : wave_->openBaseline(baseline);
  // 切换页签会同步触发回调，先标记已尝试加载，避免回调覆盖指定录波或其错误提示。
  waves_loaded_ = true;
  completeSelectTab(WaveTab);
  return loaded && (candidate.isEmpty() || wave_->openCandidate(candidate));
}

bool WorkbenchApp::showHardwareGuide(bool screenshot) {
  completeSelectTab(DeviceTab);
  updateButtons();
  return !screenshot || guide_.showFinalFrame();
}

void WorkbenchApp::showMotorProfiles() { selectTab(MotorsTab); }

void WorkbenchApp::showAppearance() { selectTab(AppearanceTab); }

void WorkbenchApp::showTone() { selectTab(ToneTab); }

