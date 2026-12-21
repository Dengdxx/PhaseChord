/** @file workbench_app.cpp
 *  @brief 实现工作台顶层应用逻辑、设备连接管理、后台调试调度与 GUI 代理。
 */

#include "shell/workbench_app.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMetaObject>
#include <QPointer>
#include <QSaveFile>
#include <QSerialPortInfo>
#include <QStandardPaths>
#include <QThread>
#include <QThreadPool>
#include <QTime>
#include <QVariantMap>
#include <algorithm>
#include <utility>

#include "appearance/appearance.hpp"
#include "commissioning/commissioning.hpp"
#include "device/status_readback.hpp"
#include "hardware_guide/guide_calibration_view_model.hpp"
#include "hardware_guide/guide_firmware_identity.hpp"
#include "hardware_guide/guide_saved_configuration.hpp"
#include "hardware_guide/guide_spin_view_model.hpp"
#include "motor_profile/motor_profile_view_model.hpp"
#include "tone/tone_controller.hpp"
#include "tone/tone_view_model.hpp"
#include "wave/wave_view_model.hpp"

using namespace Qt::StringLiterals;

namespace {

struct ReadinessColors {
  QColor ink;
  QColor dot;
};

const ReadinessColors& ColorsFor(int tone_index) {
  static const std::array<ReadinessColors, 3> colors{{
      {QColor("#66645c"), QColor("#f2f0e8")},
      {QColor("#3e5632"), QColor("#ecf1e6")},
      {QColor("#86572d"), QColor("#f7efe2")},
  }};
  return colors[static_cast<std::size_t>(std::clamp(tone_index, 0, 2))];
}

// 协议动作名和界面标签按同一下标配对，顺序决定就绪表的行号。
constexpr std::array<const char*, 7> kActions{
    "current", "position", "r", "l", "commutation", "encoder", "cogging"};
constexpr std::array<const char16_t*, 7> kActionNames{
    u"电流闭环", u"位置闭环",   u"相电阻标定",  u"相电感标定",
    u"换相标定", u"编码器修正", u"齿槽力矩标定"};
constexpr std::array<const char*, 7> kActionTasks{
    "current.step",
    "position.hold",
    "cal.r",
    "cal.l",
    "cal.commutation",
    "cal.encoder-basic",
    "algorithm.cogging-calibration"};
constexpr std::array<const char16_t*, 5> kFieldNames{
    u"PWM 输出", u"快环样本", u"编码器与位置", u"相电流 A / B / C",
    u"固件版本"};

// 按命令字判定是否为只读查询；其余均视为可能改写设备状态。
bool IsReadOnlyProxyCommand(const QString& command) {
  const auto words = command.simplified().split(u' ', Qt::SkipEmptyParts);
  if (words.isEmpty()) return false;
  const QString first = words.first().toLower();
  if (first == u"help"_s || first == u"status"_s || first == u"info"_s ||
      first == u"ping"_s || first == u"get"_s || first == u"ready"_s ||
      first == u"motion"_s || first == u"table"_s) {
    return true;
  }
  if (words.size() >= 2) {
    const QString second = words.at(1).toLower();
    if ((first == u"cal"_s && second == u"status"_s) ||
        (first == u"timing"_s && second == u"status"_s) ||
        (first == u"crash"_s && second == u"status"_s) ||
        (first == u"history"_s &&
         (second == u"status"_s || second == u"read"_s)) ||
        (first == u"telemetry"_s && second == u"status"_s) ||
        (first == u"cfg"_s &&
         (second == u"snapshot"_s || second == u"defaults"_s ||
          second == u"read"_s)) ||
        (first == u"trace"_s && second == u"get"_s)) {
      return true;
    }
  }
  return false;
}

int SourceToIndex(SerialSession::Source source) {
  switch (source) {
    case SerialSession::Source::Serial:
      return 0;
    case SerialSession::Source::Can:
      return 1;
    case SerialSession::Source::Calibrated:
      return 2;
  }
  return 0;
}

SerialSession::Source IndexToSource(int index) {
  if (index == 1) return SerialSession::Source::Can;
  if (index == 2) return SerialSession::Source::Calibrated;
  return SerialSession::Source::Serial;
}

}  // namespace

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

  selectSource();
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
  auto result = std::make_shared<commissioning::CalibrationReadback>();
  auto cancel = std::make_shared<std::atomic_bool>(false);
  cancel_ = cancel;
  const auto emergency = std::make_shared<bench::EmergencyStopRequest>();
  worker_emergency_stop_ = emergency;
  auto* worker = QThread::create(
      [this, target, action, expected, result, cancel, emergency] {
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
              });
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
