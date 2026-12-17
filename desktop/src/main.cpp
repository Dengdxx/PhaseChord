/** @file main.cpp
 *  @brief PhaseChord 工作台入口与页面集成。
 */

#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QColor>
#include <QComboBox>
#include <QCommandLineParser>
#include <QDateTime>
#include <QDialog>
#include <QFile>
#include <QFileDialog>
#include <QFont>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMetaObject>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
#include <QSaveFile>
#include <QScreen>
#include <QScrollArea>
#include <QSerialPortInfo>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTabBar>
#include <QTableWidget>
#include <QThread>
#include <QThreadPool>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>
#include <array>
#include <atomic>
#include <cstdio>
#include <memory>
#include <string_view>
#include <utility>

#include "appearance/appearance.hpp"
#include "appearance/appearance_page.hpp"
#include "cli/cli.hpp"
#include "commissioning/commissioning.hpp"
#include "device/can_transport.hpp"
#include "device/gui_proxy.hpp"
#include "device/serial_session.hpp"
#include "device/status_readback.hpp"
#include "hardware_guide/guide_calibration_panel.hpp"
#include "hardware_guide/guide_firmware_identity.hpp"
#include "hardware_guide/guide_saved_configuration.hpp"
#include "hardware_guide/guide_spin_panel.hpp"
#include "hardware_guide/guide_spin_session.hpp"
#include "hardware_guide/hardware_guide_page.hpp"
#include "motor_profile/motor_profile_page.hpp"
#include "shell/window_controls.hpp"
#include "shell/workbench_frame.hpp"
#include "tone/tone_controller.hpp"
#include "tone/tone_page.hpp"
#include "wave/wave_export.hpp"
#include "wave/wave_page.hpp"
#include "wave/wave_plot.hpp"
#include "wave/wave_render.hpp"
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

using namespace Qt::StringLiterals;

namespace {
using Source = SerialSession::Source;

struct ConnectionTarget {
  Source source = Source::Serial;
  QString port;
  device::CanEndpoint can;

  bool isReal() const {
    return source == Source::Serial || source == Source::Can;
  }

  QString linkIdentity() const {
    if (source == Source::Can) return can.displayName();
    return source == Source::Serial ? port : QString{};
  }
};

enum class ParameterOperation { None, Read, SpinWrite, CalibrationWrite };

struct UnconfirmedCalibration {
  ConnectionTarget target;
  QString warning;
};

constexpr int kDeviceTab = 0;
constexpr int kToneTab = 1;
constexpr int kWaveTab = 2;
constexpr int kMotorsTab = 3;
constexpr int kAppearanceTab = 4;

enum class ReadinessTone { Unknown, Ready, Pending };

struct ReadinessColors {
  QColor ink;
  QColor dot;
};

const ReadinessColors& ColorsFor(ReadinessTone tone) {
  static const std::array<ReadinessColors, 3> colors{{
      {QColor("#66645c"), QColor("#f2f0e8")},
      {QColor("#3e5632"), QColor("#ecf1e6")},
      {QColor("#86572d"), QColor("#f7efe2")}}};
  return colors[static_cast<std::size_t>(tone)];
}

// 协议动作名和界面标签按同一下标配对，顺序决定就绪表的行号。
const std::array<const char*, 7> kActions{
    "current", "position", "r", "l", "commutation", "encoder", "cogging"};
const std::array<const char16_t*, 7> kActionNames{
    u"电流闭环", u"位置闭环", u"相电阻标定", u"相电感标定", u"换相标定", u"编码器修正", u"齿槽力矩标定"};
const std::array<const char*, 7> kActionTasks{"current.step",
                                              "position.hold",
                                              "cal.r",
                                              "cal.l",
                                              "cal.commutation",
                                              "cal.encoder-basic",
                                              "algorithm.cogging-calibration"};
const std::array<const char16_t*, 5> kFieldNames{
    u"PWM 输出", u"快环样本", u"编码器与位置", u"相电流 A / B / C", u"固件版本"};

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

QLabel* Label(const QString& text, const QString& role = {}) {
  auto* label = new QLabel(text);
  label->setObjectName(role);
  label->setTextFormat(Qt::PlainText);
  return label;
}

QFrame* Card(const QString& role = u"card"_s) {
  auto* frame = new QFrame;
  frame->setObjectName(role);
  return frame;
}

QIcon BrandMark() {
  QPixmap pixmap(128, 128);
  pixmap.fill(Qt::transparent);
  QPainter painter(&pixmap);
  painter.setRenderHint(QPainter::Antialiasing);
  painter.scale(4, 4);
  painter.setPen(Qt::NoPen);
  painter.setBrush(QColor("#d97757"));
  painter.drawRoundedRect(QRectF(0, 0, 32, 32), 7, 7);
  painter.setBrush(QColor("#fffefb"));
  QPainterPath mark;
  mark.moveTo(8, 25);
  mark.lineTo(12, 7);
  mark.lineTo(20, 7);
  mark.cubicTo(29, 7, 26, 20, 17, 20);
  mark.lineTo(13, 20);
  mark.lineTo(12, 25);
  mark.closeSubpath();
  mark.moveTo(14, 16);
  mark.lineTo(18, 16);
  mark.cubicTo(21, 16, 23, 11, 19, 11);
  mark.lineTo(15, 11);
  mark.closeSubpath();
  painter.drawPath(mark);
  painter.end();
  return QIcon(pixmap);
}

class Workbench : public WorkbenchFrame {
 public:
  Workbench(Source initial, QSettings& settings,
            QString motor_profiles_path = {})
      : settings_(settings),
        appearance_(loadAppearance(settings)),
        motor_profiles_path_(motor_profiles_path.isEmpty()
                                 ? QStandardPaths::writableLocation(
                                       QStandardPaths::AppLocalDataLocation) +
                                       u"/motor-profiles.json"_s
                                 : std::move(motor_profiles_path)) {
    QFont workbenchFont = font();
    workbenchFont.setFamilies({u"Microsoft YaHei UI"_s, u"Microsoft YaHei"_s,
                               u"Noto Sans CJK SC"_s, u"sans-serif"_s});
    workbenchFont.setPixelSize(16);
    setFont(workbenchFont);
    // 就绪阻塞原因到中文提示的映射；查不到时退回固件返回的原始 reason。
    QFile hints_file(u":/ready-hints.zh.json"_s);
    if (hints_file.open(QIODevice::ReadOnly)) {
      hints_ = QJsonDocument::fromJson(hints_file.readAll()).object();
    }
    setObjectName(u"root"_s);
    setWindowTitle(u"PhaseChord · 电机调试工作台"_s);
    setWindowIcon(BrandMark());
    setStyleSheet(appearance_.styleSheet());

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    // 允许窗口自由缩窄并由各页面布局重排或滚动，避免标签最小宽度锁死窗口。
    layout->setSizeConstraint(QLayout::SetNoConstraint);
    setMinimumSize(640, 480);
    layout->addWidget(BuildBanner());
    device_strip_ = BuildConnection();
    layout->addWidget(device_strip_);
    pages_ = new QStackedWidget;
    layout->addWidget(pages_, 1);
    auto* device = new QWidget;
    auto* device_layout = new QVBoxLayout(device);
    device_layout->setContentsMargins(0, 0, 0, 0);
    device_layout->setSpacing(0);
    guide_ = new HardwareGuidePage;
    guide_->setAppearance(appearance_);
    device_layout->addWidget(guide_, 1);
    status_dialog_ = new QDialog(this);
    status_dialog_->setObjectName(u"deviceStatusDialog"_s);
    status_dialog_->setWindowTitle(u"设备状态详情"_s);
    status_dialog_->resize(850, 640);
    auto* dialog_layout = new QVBoxLayout(status_dialog_);
    auto* scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->viewport()->setObjectName(u"scrollViewport"_s);
    auto* content = new QWidget;
    content->setObjectName(u"scrollContent"_s);
    auto* content_layout = new QVBoxLayout(content);
    content_layout->setContentsMargins(0, 0, 0, 0);
    content_layout->setSpacing(14);
    content_layout->addWidget(BuildSummary());
    auto* inspection = new QWidget;
    panels_ = new QBoxLayout(QBoxLayout::LeftToRight, inspection);
    panels_->setContentsMargins(0, 0, 0, 0);
    panels_->setSpacing(15);
    panels_->addWidget(BuildReadiness(), 58);
    panels_->addWidget(BuildTelemetry(), 42);
    content_layout->addWidget(inspection, 1);
    auto* backup_row = new QHBoxLayout;
    read_ram_ = new QPushButton(u"读取 RAM 参数"_s);
    read_ram_->setObjectName(u"deviceReadRam"_s);
    backup_ = new QPushButton(u"导出 RAM 备份…"_s);
    backup_->setObjectName(u"deviceBackup"_s);
    backup_row->addWidget(read_ram_);
    backup_row->addWidget(backup_);
    auto* board = new QPushButton(u"查看工程板图"_s);
    board->setObjectName(u"deviceBoardMap"_s);
    backup_row->addWidget(board);
    backup_row->addStretch();
    content_layout->addLayout(backup_row);
    ram_detail_ = new QPlainTextEdit;
    ram_detail_->setObjectName(u"deviceRamReadback"_s);
    ram_detail_->setReadOnly(true);
    ram_detail_->hide();
    content_layout->addWidget(ram_detail_);
    connect(read_ram_, &QPushButton::clicked, this, [this] { ReadRam({}); });
    connect(backup_, &QPushButton::clicked, this, [this] {
      const auto path = QFileDialog::getSaveFileName(
          status_dialog_, u"导出当前 RAM 快照"_s, {}, u"JSON (*.json)"_s);
      if (!path.isEmpty()) ReadRam(path);
    });
    connect(board, &QPushButton::clicked, this, [this] {
      if (guide_->openTaskFromStatus(u"power.first-dcbus"_s, u"vcc"_s))
        ShowGuideFromDetails();
    });
    scroll->setWidget(content);
    dialog_layout->addWidget(scroll);
    footer_ = Label({}, u"muted"_s);
    footer_->setObjectName(u"deviceFeedback"_s);
    footer_->setContentsMargins(24, 3, 24, 6);
    footer_->hide();
    footer_->setWordWrap(true);
    device_layout->addWidget(footer_);
    pages_->addWidget(device);
    tone_slot_ = new QWidget;
    auto* tone_layout = new QVBoxLayout(tone_slot_);
    tone_layout->setContentsMargins(0, 0, 0, 0);
    pages_->addWidget(tone_slot_);
    wave_slot_ = new QWidget;
    auto* wave_layout = new QVBoxLayout(wave_slot_);
    wave_layout->setContentsMargins(0, 0, 0, 0);
    wave_layout->setSpacing(0);
    pages_->addWidget(wave_slot_);
    motors_slot_ = new QWidget;
    motors_slot_->setObjectName(u"motorProfileSlot"_s);
    auto* motors_slot_layout = new QVBoxLayout(motors_slot_);
    motors_slot_layout->setContentsMargins(0, 0, 0, 0);
    motors_slot_layout->setSpacing(0);
    pages_->addWidget(motors_slot_);
    appearance_slot_ = new QWidget;
    appearance_slot_->setObjectName(u"appearanceSlot"_s);
    auto* appearance_slot_layout = new QVBoxLayout(appearance_slot_);
    appearance_slot_layout->setContentsMargins(0, 0, 0, 0);
    appearance_slot_layout->setSpacing(0);
    pages_->addWidget(appearance_slot_);
    auto canStartSpinOp = [this](bool allowWhenUnknown = false) {
      return !worker_ && !tone_output_locked_ && !session_.busy() &&
             (allowWhenUnknown || !OutputUnknown());
    };
    connect(guide_, &HardwareGuidePage::statusDetailsRequested, status_dialog_,
            &QDialog::open);
    connect(guide_, &HardwareGuidePage::cancelRequested, this,
            &Workbench::CancelWorker);
    if (auto* calibration = guide_->calibrationPanel()) {
      connect(
          calibration, &GuideCalibrationPanel::readRequested, this,
          [this, calibration] {
            if (!CurrentTarget().isReal()) {
              calibration->setSnapshot(session_.simulatedSnapshot());
              calibration->setSavedSnapshot(session_.simulatedSavedSnapshot());
            } else if (status_reply_["state"] != "fault" &&
                       !device::statusFlagSet(status_reply_["fault"]) &&
                       !device::statusFlagSet(status_reply_["board_fault"]))
              ReadRam({});
          });
      connect(calibration, &GuideCalibrationPanel::writeParametersRequested,
              this, [this](const QJsonObject& values) {
                WriteParameters(values, ParameterOperation::CalibrationWrite);
              });
      connect(
          calibration, &GuideCalibrationPanel::actionRequested, this,
          [this, calibration](const QString& task, const QString& action,
                              const QJsonObject& expected) {
            if (worker_ || spin_active_ || tone_output_locked_ ||
                proxy_command_active_ || session_.busy() ||
                !session_.connected() || OutputUnknown() ||
                expected["board_uid"] != info_reply_["board_uid"])
              return;
            const auto target = CurrentTarget();
            if (target.isReal()) {
              if (expected["source"] != "simulation")
                StartCalibration(target, task, action, expected);
              return;
            }
            if (expected["source"] != "simulation") return;
            if (task == "verify") {
              const bool matched = session_.rebootSimulatedConfiguration();
              calibration->showMessage(
                  matched ? u"模拟重启后，全部标量与两张 256 点表一致。"_s
                          : u"未找到模拟保存快照。"_s);
            } else {
              session_.applySimulatedAction(task, {});
              if (task == "config.save")
                calibration->showMessage(u"整份配置已保存到模拟 Flash。"_s);
            }
            calibration->setSnapshot(session_.simulatedSnapshot(), task);
            calibration->setSavedSnapshot(session_.simulatedSavedSnapshot());
            Refresh();
          });
    }

    connect(
        &spin_controller_, &guide::SpinController::activeChanged, this,
        [this](bool active) {
          if (active) {
            spin_active_ = true;
            // 借出连接前先保留试转上下文，避免短暂断连清除同设备读回标记。
            guide_->setSpinBusy(true);
            if (spin_target_.isReal() && session_.connected()) {
              spin_real_owned_ = true;
              session_.close();
            }
            UpdateButtons();
            return;
          }
          spin_active_ = false;
          const bool owned = spin_real_owned_;
          const bool read_ram = std::exchange(spin_read_ram_after_end_, false);
          parameter_operation_ = ParameterOperation::None;
          const bool reopened =
              owned && !closing_ && ReopenSession(spin_target_);
          spin_real_owned_ = false;
          guide_->setSpinBusy(false);
          if (reopened && read_ram &&
              !info_reply_.value(u"board_uid"_s).toString().isEmpty()) {
            ReadRam({});
          } else if (reopened) {
            Refresh();
          }
          UpdateButtons();
        });
    connect(
        &spin_controller_, &guide::SpinController::phaseChanged, this,
        [this](guide::SpinPhase phase, const QString& detail) {
          if (!CurrentTarget().isReal() && phase == guide::SpinPhase::Fault) {
            session_.setSimulatedEmergencyStop(true);
            QTimer::singleShot(0, this, [this] {
              if (!CurrentTarget().isReal()) Refresh();
            });
          }
          if (auto* spin = guide_->spinPanel()) {
            spin->setSpinPhase(phase, detail);
          }
          UpdateButtons();
        });
    connect(&spin_controller_, &guide::SpinController::telemetryBatchUpdated,
            this, [this](const QList<guide::SpinTelemetry>& samples) {
              if (auto* spin = guide_->spinPanel())
                spin->appendTelemetryBatch(samples);
            });
    connect(&spin_controller_, &guide::SpinController::parametersLoaded, this,
            [this](const QJsonObject& params) {
              if (auto* spin = guide_->spinPanel())
                spin->applyLoadedParameters(params);
            });
    connect(&spin_controller_, &guide::SpinController::parameterDeviceChanged,
            this, [this] { ResetDisplay(); });
    connect(&spin_controller_, &guide::SpinController::parametersWritten, this,
            [this](const QJsonObject& values, const QString& summary) {
              const bool from_calibration =
                  parameter_operation_ == ParameterOperation::CalibrationWrite;
              if (!CurrentTarget().isReal()) {
                session_.applySimulatedParameters(values);
                guide_->calibrationPanel()->setSnapshot(
                    session_.simulatedSnapshot());
              } else {
                spin_read_ram_after_end_ = from_calibration;
                guide_->calibrationPanel()->setSnapshot({});
              }
              if (from_calibration) {
                guide_->calibrationPanel()->notifyParametersWritten(values,
                                                                    summary);
                guide_->spinPanel()->applyLoadedParameters(values);
              } else {
                guide_->spinPanel()->notifyParametersWritten(values, summary);
              }
              if (!CurrentTarget().isReal()) Refresh();
              ShowFeedback({});
            });
    connect(&spin_controller_, &guide::SpinController::parameterWriteFailed,
            this, [this](const QString& message, bool uncertain) {
              if (uncertain) guide_->calibrationPanel()->setSnapshot({});
              if (parameter_operation_ == ParameterOperation::CalibrationWrite)
                guide_->calibrationPanel()->notifyParameterWriteFailed(
                    message, uncertain);
              else
                guide_->spinPanel()->notifyParameterWriteFailed(message,
                                                                uncertain);
            });
    connect(&spin_controller_, &guide::SpinController::operationFailed, this,
            [this](const QString& msg) {
              if (ParameterWriteActive()) return;
              spin_read_ram_after_end_ = false;
              if (auto* spin = guide_->spinPanel()) spin->showMessage(msg);
              if (auto* panel = guide_->calibrationPanel()) {
                auto* dlg =
                    panel->findChild<QDialog*>(u"calibrationParamsDialog"_s);
                if (panel->isVisible() || (dlg && dlg->isVisible()))
                  panel->showMessage(msg);
              }
              ShowFeedback(msg);
            });
    connect(&spin_controller_, &guide::SpinController::faultCleared, this,
            [this](const QString& message, const QJsonObject& ram) {
              if (!CurrentTarget().isReal()) {
                session_.setSimulatedEmergencyStop(false);
                Refresh();
              }
              if (auto* panel = guide_->calibrationPanel()) {
                if (!ram.isEmpty()) panel->setSnapshot(ram);
                panel->showMessage(message);
              }
              ShowFeedback({});
            });
    connect(&spin_controller_, &guide::SpinController::eventLogged, this,
            [this] { ShowFeedback({}); });
    connect(&spin_controller_, &guide::SpinController::positionReferenceSet,
            this, [this](const QString& message) {
              if (!CurrentTarget().isReal()) {
                session_.setSimulatedPositionReferenceValid(true);
                Refresh();
              }
              if (auto* spin = guide_->spinPanel()) spin->showMessage(message);
              ShowFeedback(message);
            });
    connect(&spin_controller_, &guide::SpinController::flashSaved, this,
            [this](const QString& message, const QJsonObject& saved) {
              if (!CurrentTarget().isReal()) {
                session_.applySimulatedAction(u"config.save"_s, {});
                if (auto* panel = guide_->calibrationPanel()) {
                  panel->setSnapshot(session_.simulatedSnapshot());
                  panel->setSavedSnapshot(session_.simulatedSavedSnapshot());
                }
                Refresh();
              } else if (!saved.isEmpty()) {
                const auto uid = saved.value(u"board_uid"_s).toString();
                if (!uid.isEmpty()) RecordCalibrationSave(uid, saved);
                if (auto* panel = guide_->calibrationPanel())
                  panel->setSnapshot(saved);
              }
              if (auto* spin = guide_->spinPanel()) spin->showMessage(message);
              ShowFeedback({});
            });

    if (auto* panel = guide_->calibrationPanel())
      connect(panel, &GuideCalibrationPanel::clearFaultRequested, this,
              [this, canStartSpinOp](const QString& uid) {
                if (uid.isEmpty() || uid != info_reply_["board_uid"] ||
                    !session_.connected() || spin_active_ || !canStartSpinOp())
                  return;
                ShowFeedback({});
                spin_target_ = CurrentTarget();
                spin_controller_.clearFault(
                    MakeSpinConsoleFactory(spin_target_), uid);
              });
    if (auto* spin = guide_->spinPanel()) {
      connect(spin, &GuideSpinPanel::startSpinRequested, this,
              [this, canStartSpinOp](const guide::SpinTarget& target) {
                if (!session_.connected() || !canStartSpinOp()) return;
                ShowFeedback({});
                spin_target_ = CurrentTarget();
                spin_controller_.setSimulatedMode(
                    !spin_target_.isReal(),
                    spin_target_.source == Source::Calibrated);
                spin_controller_.startSpin(
                    target, MakeSpinConsoleFactory(spin_target_));
              });
      connect(spin, &GuideSpinPanel::targetUpdated, this,
              [this](const guide::SpinTarget& target) {
                spin_controller_.updateTarget(target);
              });
      connect(
          spin, &GuideSpinPanel::relativeMoveRequested, this,
          [this](double turns) { spin_controller_.sendRelativeMove(turns); });
      connect(spin, &GuideSpinPanel::setPositionReferenceRequested, this,
              [this, canStartSpinOp](double turns) {
                if (!session_.connected() || !canStartSpinOp()) return;
                ShowFeedback({});
                spin_target_ = CurrentTarget();
                spin_controller_.setSimulatedMode(
                    !spin_target_.isReal(),
                    spin_target_.source == Source::Calibrated);
                spin_controller_.setPositionReference(
                    MakeSpinConsoleFactory(spin_target_), turns, device_uid_);
              });
      connect(spin, &GuideSpinPanel::simulationDisturbanceRequested, this,
              [this](double torqueNm) {
                spin_controller_.triggerSimulationDisturbance(torqueNm);
              });
      connect(spin, &GuideSpinPanel::stopSpinRequested, this,
              [this] { spin_controller_.stopSpin(); });
      connect(spin, &GuideSpinPanel::emergencyStopRequested, this, [this] {
        if (spin_active_) {
          spin_controller_.emergencyStop();
          return;
        }
        if (worker_ || (!session_.connected() && CurrentTarget().isReal()))
          return;
        spin_target_ = CurrentTarget();
        spin_controller_.setSimulatedMode(
            !spin_target_.isReal(), spin_target_.source == Source::Calibrated);
        spin_controller_.emergencyStop(MakeSpinConsoleFactory(spin_target_));
      });
      connect(
          spin, &GuideSpinPanel::clearFaultRequested, this,
          [this, canStartSpinOp] {
            if (!session_.connected() || !canStartSpinOp(true)) return;
            ShowFeedback({});
            spin_target_ = CurrentTarget();
            spin_controller_.clearFault(MakeSpinConsoleFactory(spin_target_));
          });
      connect(spin, &GuideSpinPanel::reprobeRequested, this,
              [this, canStartSpinOp] {
                if (!session_.connected() || !canStartSpinOp(true)) return;
                ShowFeedback({});
                spin_target_ = CurrentTarget();
                spin_controller_.reprobe(MakeSpinConsoleFactory(spin_target_));
              });
      connect(spin, &GuideSpinPanel::readParametersRequested, this,
              [this, canStartSpinOp] {
                if (!session_.connected() || !canStartSpinOp()) return;
                ReadSpinParameters();
              });
      connect(spin, &GuideSpinPanel::writeParametersRequested, this,
              [this](const QJsonObject& values) {
                WriteParameters(values, ParameterOperation::SpinWrite);
              });
      connect(spin, &GuideSpinPanel::saveToFlashRequested, this,
              [this, canStartSpinOp] {
                if (!session_.connected() || !canStartSpinOp()) return;
                ShowFeedback({});
                spin_target_ = CurrentTarget();
                spin_controller_.setSimulatedMode(
                    !spin_target_.isReal(),
                    spin_target_.source == Source::Calibrated);
                spin_controller_.saveToFlash(
                    MakeSpinConsoleFactory(spin_target_),
                    spin_target_.isReal()
                        ? info_reply_.value(u"board_uid"_s).toString()
                        : QString{});
              });
    }
    connect(
        guide_, &HardwareGuidePage::spinSectionEntered, this,
        [this, canStartSpinOp] {
          if (!CurrentTarget().isReal()) {
            const auto p =
                session_.simulatedSnapshot().value(u"parameters"_s).toObject();
            spin_controller_.setSimulatedParameters(p);
            if (auto* spin = guide_->spinPanel())
              spin->applyLoadedParameters(p);
          } else if (session_.connected() && canStartSpinOp() &&
                     !spin_active_ && !spin_ram_synced_) {
            spin_ram_synced_ = true;
            ReadSpinParameters();
          }
        });
    connect(nav_, &QTabBar::currentChanged, this, [this](int index) {
      if (current_tab_ == kMotorsTab && index != kMotorsTab &&
          motor_profiles_ && !motor_profiles_->confirmLeave()) {
        const QSignalBlocker blocker(nav_);
        nav_->setCurrentIndex(kMotorsTab);
        return;
      }
      if (index == kMotorsTab && !motor_profiles_) {
        AddMotorProfilePage();
      }
      if (index == kWaveTab && !waves_) {
        AddWavePage();
      }
      // 外观页的模型波形只在首次打开该页时加载。
      if (index == kAppearanceTab && !appearance_page_) {
        AddAppearancePage();
      }
      current_tab_ = index;
      if (index == kToneTab && !tone_page_) AddTonePage();
      device_strip_->setVisible(index == kDeviceTab || index == kToneTab);
      pages_->setCurrentIndex(index);
      // 首次进入波形页才加载内置演示；showWaves 已打开记录时 waves_loaded_ 为 true，不会覆盖。
      if (index == kWaveTab && waves_ && !waves_loaded_) {
        waves_loaded_ = waves_->openDemo();
      }
      if (index == kDeviceTab && status_reply_.isEmpty() &&
          session_.connected()) {
        Refresh();
      }
      if (index == kToneTab) RefreshToneParameters();
      UpdateBannerConnection();
    });

    connect(&session_, &SerialSession::reply, this,
            [this](const QString& action, const QJsonObject& reply) {
              if (action == u"info"_s) {
                ShowInfo(reply);
              } else if (action == u"status"_s) {
                ShowStatus(reply);
              } else if (action.startsWith(u"telemetry "_s)) {
                ShowCanTelemetry(reply);
              } else {
                ShowReadiness(action, reply);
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
      Refresh();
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
                if (guide_ && guide_->calibrationPanel())
                  guide_->calibrationPanel()->setSnapshot({});
              }
              UpdateButtons();
              if (done) done(ok, reply, error);
              if (proxy_state_dirty_ && !proxy_pending_reply_) {
                proxy_refresh_timer_.start(300);
              }
            });
    read_progress_timer_.setSingleShot(true);
    connect(&read_progress_timer_, &QTimer::timeout, this, [this] {
      auto* button = ram_read_active_ ? read_ram_ : refresh_;
      button->setMinimumWidth(button->sizeHint().width());
      const auto message =
          ram_read_active_ ? u"正在读取 RAM 参数…"_s : u"正在查询板卡状态…"_s;
      button->setText(ram_read_active_ ? u"读取中…"_s : u"刷新中…"_s);
      button->setToolTip(message);
      button->setAccessibleDescription(message);
    });
    connect(&session_, &SerialSession::busyChanged, this, [this](bool busy) {
      if (busy) {
        status_refresh_active_ = session_.refreshing();
        if (status_refresh_active_) read_progress_timer_.start(250);
      } else {
        const bool refreshed = std::exchange(status_refresh_active_, false);
        if (std::exchange(device_readback_pending_, false) &&
            session_.connected()) {
          PublishDeviceReadback();
        }
        if (refreshed) {
          read_progress_timer_.stop();
          refresh_->setText(u"只读刷新"_s);
          refresh_->setAccessibleDescription({});
          refresh_->setToolTip({});
        }
        if (refreshed && session_.connected()) {
          refresh_->setToolTip(u"状态更新于 %1"_s.arg(
              QTime::currentTime().toString(u"HH:mm:ss"_s)));
          if (!CurrentTarget().isReal()) {
            if (auto* panel = guide_->calibrationPanel()) {
              panel->setSnapshot(session_.simulatedSnapshot());
              panel->setSavedSnapshot(session_.simulatedSavedSnapshot());
            }
            const auto p =
                session_.simulatedSnapshot().value(u"parameters"_s).toObject();
            spin_controller_.setSimulatedParameters(p);
            if (auto* spin = guide_->spinPanel())
              spin->applyLoadedParameters(p);
          }
          if (current_tab_ == kToneTab) tone_parameters_pending_ = true;
        }
        if (tone_parameters_pending_ && current_tab_ == kToneTab)
          QTimer::singleShot(0, this, [this] { RefreshToneParameters(); });
      }
      UpdateButtons();
    });
    connect(&session_, &SerialSession::disconnected, this,
            [this](const QString& reason) {
              ResetDisplay();
              UpdateButtons();
              if (auto* panel = guide_->calibrationPanel())
                panel->showMessage(reason);
              ShowFeedback(reason);
            });
    connect(source_, &QComboBox::currentIndexChanged, this, [this] { SelectSource(); });
    connect(refresh_, &QPushButton::clicked, this, [this] {
      ShowFeedback({});
      if (current_tab_ == kToneTab && CurrentTarget().isReal() &&
          session_.supportsTone()) {
        if (tone_output_locked_)
          tone_controller_->reconcile();
        else
          RefreshToneParameters(true);
      } else {
        Refresh();
      }
    });
    connect(scan_ports_, &QPushButton::clicked, this, [this] { ScanPorts(); });
    connect(port_, &QComboBox::currentIndexChanged, this, [this] { UpdateButtons(); });
    connect(connect_, &QPushButton::clicked, this, [this] {
      spin_ram_synced_ = false;
      if (session_.connected()) {
        session_.close();
        ResetDisplay();
        ShowFeedback({});
      } else {
        ResetDisplay();
        // 连接成功后立即查询一次；失败时 open 已通过 disconnected 上报原因。
        if (session_.open(port_->currentData().toString())) {
          ShowFeedback({});
          Refresh();
        }
      }
      UpdateButtons();
    });
    connect(can_backend_, &QComboBox::currentIndexChanged, this,
            [this] { ScanCanChannels(); });
    connect(can_channel_, &QComboBox::currentTextChanged, this,
            [this] { UpdateButtons(); });
    connect(can_node_, &QSpinBox::valueChanged, this,
            [this] { UpdateButtons(); });
    connect(can_mode_, &QComboBox::currentIndexChanged, this,
            [this] { UpdateButtons(); });
    connect(scan_can_, &QPushButton::clicked, this,
            [this] { ScanCanChannels(); });
    connect(can_connect_, &QPushButton::clicked, this, [this] {
      spin_ram_synced_ = false;
      if (session_.connected()) {
        session_.close();
        ResetDisplay();
        ShowFeedback({});
      } else {
        ResetDisplay();
        if (session_.openCan(CurrentCanEndpoint())) {
          ShowFeedback({});
          Refresh();
        }
      }
      UpdateButtons();
    });
    connect(can_telemetry_, &QCheckBox::toggled, this, [this](bool checked) {
      if (!worker_ && !spin_active_ && session_.connected() &&
          !session_.busy()) {
        session_.setCanTelemetry(checked);
      }
    });

    {
      const QSignalBlocker blocker(source_);
      source_->setCurrentIndex(source_->findData(static_cast<int>(initial)));
    }
    // 音频状态随会话监听，即使没有打开音频页，也能识别板卡已有的输出。
    tone_controller_ = new ToneController(&session_, this);
    connect(tone_controller_, &ToneController::changed, this, [this] {
      const auto audio = tone_controller_->snapshot();
      const bool hold_link = audio.localOutputLocked && !audio.unknown;
      if (tone_output_locked_ == audio.outputLocked &&
          tone_holds_link_ == hold_link)
        return;
      tone_output_locked_ = audio.outputLocked;
      tone_holds_link_ = hold_link;
      UpdateButtons();
      if (!tone_output_locked_ && close_after_tone_ && session_.connected()) {
        QTimer::singleShot(0, this, [this] {
          if (std::exchange(close_after_tone_, false) && !tone_output_locked_ &&
              session_.connected())
            close();
        });
      }
    });
    SelectSource();
    UpdateResponsiveLayout(width());
  }

  ~Workbench() override {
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
    // 控制器监听会话；先释放页面和控制器，再让成员会话随窗口析构。
    delete tone_page_;
    delete tone_controller_;
  }

  // 借出会话供截图逻辑等待查询结束。引用随 Workbench 销毁而失效。
  SerialSession& session() { return session_; }

  /** 启动本机 CLI 复用代理；已被其他活跃窗口占用或监听失败时返回 false。 */
  bool startGuiProxy(const QString& serverName = {}) {
    if (gui_proxy_ && gui_proxy_->isListening()) {
      if (serverName.isEmpty() || gui_proxy_->serverName() == serverName) {
        return true;
      }
      gui_proxy_.reset();
    }
    device::GuiProxyBackend backend;
    backend.status = [this] { return ProxyStatus(); };
    backend.exchange = [this](const QString& command, int timeoutMs,
                              device::GuiProxyReplyCallback done) {
      ExecuteProxyCommand(command, timeoutMs, std::move(done));
    };
    backend.emergencyStop = [this](QString* error) {
      return TriggerProxyEmergencyStop(error);
    };
    backend.emergencyStopAsync =
        [this](std::function<void(bool ok, const QString& error)> done) {
          TriggerProxyEmergencyStopAsync(std::move(done));
        };
    auto server = std::make_unique<device::GuiProxyServer>(std::move(backend));
    if (!server->start(serverName)) {
      return false;
    }
    gui_proxy_ = std::move(server);
    return true;
  }

  QString guiProxyServerName() const {
    return gui_proxy_ ? gui_proxy_->serverName() : QString{};
  }

  // 打开基线并切到波形页。空 baseline 加载内置演示，非空 candidate 在基线加载成功后打开。
  // 任一指定记录读取失败时返回 false，波形页显示错误。
  bool showWaves(const QString& baseline, const QString& candidate) {
    AddWavePage();
    const bool loaded = baseline.isEmpty() ? waves_->openDemo() : waves_->openBaseline(baseline);
    // 切换页签会同步触发回调，先标记已尝试加载，避免回调覆盖指定录波或其错误提示。
    waves_loaded_ = true;
    nav_->setCurrentIndex(kWaveTab);
    return loaded && (candidate.isEmpty() || waves_->openCandidate(candidate));
  }

  // 打开离线引导。截图使用最终落点，素材载入失败时返回 false。
  bool showHardwareGuide(bool screenshot) {
    nav_->setCurrentIndex(kDeviceTab);
    UpdateButtons();
    return !screenshot || guide_->showFinalFrame();
  }

  // 切换到电机档案页，首次进入时按需初始化页面并加载档案库。
  void showMotorProfiles() { nav_->setCurrentIndex(kMotorsTab); }

  // 切换到外观页，首次进入时创建配色编辑器。
  void showAppearance() { nav_->setCurrentIndex(kAppearanceTab); }

  void showTone() { nav_->setCurrentIndex(kToneTab); }

 protected:
  void closeEvent(QCloseEvent* event) override {
    if (worker_ || spin_active_) {
      if (worker_) CancelWorker();
      if (spin_active_) spin_controller_.stopSpin();
      ShowFeedback(
          u"正在等待本次调试或试转收尾，请等结果返回后再关闭工作台。"_s);
      event->ignore();
      return;
    }
    if (motor_profiles_ && (motor_profiles_->hasModalOperation() ||
                            !motor_profiles_->confirmLeave())) {
      event->ignore();
      return;
    }
    // 确认期间主界面仍可操作，关闭前再次检查新启动的动作。
    if (worker_ || spin_active_) {
      event->ignore();
      return;
    }
    if (tone_output_locked_ && session_.connected()) {
      event->ignore();
      close_after_tone_ = true;
      if (tone_controller_->snapshot().canStop) {
        tone_controller_->stop();
      } else {
        tone_controller_->reconcile();
      }
      return;
    }
    closing_ = true;
    WorkbenchFrame::closeEvent(event);
  }

  void resizeEvent(QResizeEvent* event) override {
    WorkbenchFrame::resizeEvent(event);
    UpdateResponsiveLayout(event->size().width());
  }

 private:
  void ShowGuideFromDetails() {
    nav_->setCurrentIndex(kDeviceTab);
    status_dialog_->close();
  }

  void AddTonePage() {
    tone_page_ = new TonePage(tone_controller_, tone_slot_);
    tone_page_->setAppearance(appearance_);
    tone_slot_->layout()->addWidget(tone_page_);
    connect(tone_page_, &TonePage::recoveryRequested, this, [this] {
      if (OutputUnknown()) {
        nav_->setCurrentIndex(kDeviceTab);
        Refresh();
      } else {
        tone_controller_->reconcile();
      }
    });
    connect(tone_page_, &TonePage::emergencyStopRequested, tone_controller_,
            &ToneController::emergencyStop);
    UpdateButtons();
  }

  void RefreshToneParameters(bool force = false) {
    if (current_tab_ != kToneTab || !tone_controller_ ||
        !session_.connected() || tone_output_locked_ || worker_ || spin_active_)
      return;
    if (session_.source() == Source::Calibrated) {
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
    if (!tone_parameters_pending_ && session_.supportsTone())
      session_.refreshToneStatus(true);
  }

  void UpdateResponsiveLayout(int window_width) {
    device_summary_->setWordWrap(window_width < 900);
    panels_->setDirection(window_width < 760 ? QBoxLayout::TopToBottom
                                             : QBoxLayout::LeftToRight);
    if (banner_connection_) banner_connection_->setVisible(window_width >= 760);
  }

  void AddWavePage() {
    if (waves_ || !wave_slot_) return;
    waves_ = new WavePage(nullptr, &settings_);
    waves_->setAppearance(appearance_);
    waves_->setLiveAvailable(false);
    wave_slot_->layout()->addWidget(waves_);
  }

  void AddMotorProfilePage() {
    if (motor_profiles_) {
      return;
    }
    motor_profiles_ = new motor_profile::MotorProfilePage(
        motor_profiles_path_, appearance_, motors_slot_);
    motors_slot_->layout()->addWidget(motor_profiles_);
  }

  void AddAppearancePage() {
    if (appearance_page_) {
      return;
    }
    appearance_page_ = new AppearancePage(
        appearance_.overrides(),
        [this](const AppearanceOverrides& overrides) {
          if (!saveAppearance(settings_, overrides)) {
            return false;
          }
          const AppearanceTheme theme(overrides);
          if (theme.overrides() == appearance_.overrides()) {
            return true;
          }

          // 确认时重设一次样式，随后仅重绘已显示的数据，保留当前页面和会话。
          appearance_ = theme;
          setStyleSheet(appearance_.styleSheet());
          UpdateChromeColors();
          if (waves_) waves_->setAppearance(appearance_);
          guide_->setAppearance(appearance_);
          if (tone_page_) tone_page_->setAppearance(appearance_);
          if (motor_profiles_) motor_profiles_->setAppearance(appearance_);
          readiness_icons_.fill(QIcon{});
          for (int row = 0; row < readiness_->rowCount(); ++row) {
            PaintReadiness(row);
          }
          ShowSelectedAction();
          PaintFaultState();
          UpdateButtons();
          return true;
        },
        appearance_slot_);
    appearance_slot_->layout()->addWidget(appearance_page_);
  }

  QFrame* BuildBanner() {
    auto* frame = Card(u"banner"_s);
    frame->setFixedHeight(34);
    auto* row = new QHBoxLayout(frame);
    row->setContentsMargins(16, 0, usesIntegratedChrome() ? 8 : 16, 0);
    row->setSpacing(10);
    auto* logo = Label(u"P"_s, u"workbenchBrandMark"_s);
    logo->setFixedSize(20, 20);
    logo->setAlignment(Qt::AlignCenter);
    row->addWidget(logo);
    row->addWidget(Label(u"PhaseChord"_s, u"brand"_s));
    row->addSpacing(12);
    nav_ = new QTabBar;
    nav_->setObjectName(u"pageNav"_s);
    nav_->setDrawBase(false);
    nav_->addTab(u"设备调试"_s);
    nav_->addTab(u"电机音频"_s);
    nav_->addTab(u"波形分析"_s);
    nav_->addTab(u"电机档案"_s);
    nav_->addTab(u"外观"_s);
    row->addWidget(nav_);
    row->addStretch();
    banner_connection_ = new QWidget(frame);
    banner_connection_->setObjectName(u"bannerConnection"_s);
    auto* conn_row = new QHBoxLayout(banner_connection_);
    conn_row->setContentsMargins(0, 0, 0, 0);
    conn_row->setSpacing(5);
    connection_dot_ = Label(u"●"_s, u"connectionDot"_s);
    connection_ = Label({}, u"connection"_s);
    conn_row->addWidget(connection_dot_);
    conn_row->addWidget(connection_);
    row->addWidget(banner_connection_);
    if (usesIntegratedChrome()) {
      window_controls_ = new WindowControls(this, frame);
      row->addWidget(window_controls_);
      UpdateChromeColors();
      installChrome(frame, nav_, window_controls_->maximizeButton());
    }
    return frame;
  }

  void UpdateChromeColors() {
    if (!window_controls_) { return; }
    const auto background = appearance_.bannerBackground();
    window_controls_->setColors(background, appearance_.semanticInk(appearance_.text(), background),
                               appearance_.semanticInk(appearance_.accent(), background, 3.0));
    setFrameBorderColor(appearance_.frameBorderColor());
  }

  QFrame* BuildConnection() {
    auto* frame = new QFrame;
    frame->setObjectName(u"deviceStrip"_s);
    frame->setMinimumHeight(34);
    auto* layout = new QVBoxLayout(frame);
    layout->setContentsMargins(16, 4, 16, 4);
    layout->setSpacing(4);
    auto* row = new QHBoxLayout;
    row->setSpacing(10);
    device_summary_ = Label({}, u"deviceStatusSummary"_s);
    device_summary_->setWordWrap(false);
    device_summary_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    link_dot_ = Label(u"●"_s, u"deviceLinkDot"_s);
    row->addWidget(link_dot_);
    row->addWidget(device_summary_);
    refresh_ = new QPushButton(u"只读刷新"_s);
    refresh_->setObjectName(u"deviceRefresh"_s);
    row->addWidget(refresh_);
    auto* status = new QPushButton(u"状态详情"_s);
    status->setObjectName(u"deviceStatusDetails"_s);
    row->addWidget(status);
    connect(status, &QPushButton::clicked, this, [this] {
      if (!details_->isHidden()) UpdateRawDeviceReadback();
      status_dialog_->open();
    });
    row->addStretch(1);
    row->addWidget(Label(u"数据来源"_s, u"muted"_s));
    source_ = new QComboBox;
    source_->setObjectName(u"deviceSource"_s);
    source_->addItem(u"串口"_s, static_cast<int>(Source::Serial));
    source_->addItem(u"CAN"_s, static_cast<int>(Source::Can));
    source_->addItem(u"模拟"_s, static_cast<int>(Source::Calibrated));
    row->addWidget(source_);
    layout->addLayout(row);

    port_controls_ = new QWidget;
    port_controls_->setObjectName(u"deviceSerialControls"_s);
    auto* port_row = new QHBoxLayout(port_controls_);
    port_row->setContentsMargins(0, 0, 0, 0);
    port_row->setSpacing(10);
    port_row->addWidget(Label(u"端口"_s, u"muted"_s));
    port_ = new QComboBox;
    port_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    port_->setMinimumContentsLength(10);
    port_row->addWidget(port_, 1);
    scan_ports_ = new QPushButton(u"重扫端口"_s);
    port_row->addWidget(scan_ports_);
    connect_ = new QPushButton(u"连接"_s);
    connect_->setObjectName(u"primary"_s);
    port_row->addWidget(connect_);
    layout->addWidget(port_controls_);

    can_controls_ = new QWidget;
    auto* can_row = new QHBoxLayout(can_controls_);
    can_row->setContentsMargins(0, 0, 0, 0);
    can_row->setSpacing(10);
    can_row->addWidget(Label(u"后端"_s, u"muted"_s));
    can_backend_ = new QComboBox;
    can_backend_->setObjectName(u"deviceCanBackend"_s);
    can_row->addWidget(can_backend_);
    can_row->addWidget(Label(u"通道"_s, u"muted"_s));
    can_channel_ = new QComboBox;
    can_channel_->setObjectName(u"deviceCanChannel"_s);
    can_channel_->setEditable(true);
    can_channel_->setSizeAdjustPolicy(
        QComboBox::AdjustToMinimumContentsLengthWithIcon);
    can_channel_->setMinimumContentsLength(14);
    can_row->addWidget(can_channel_, 1);
    can_row->addWidget(Label(u"节点"_s, u"muted"_s));
    can_node_ = new QSpinBox;
    can_node_->setObjectName(u"deviceCanNode"_s);
    can_node_->setRange(1, 127);
    can_node_->setValue(1);
    can_row->addWidget(can_node_);
    can_row->addWidget(Label(u"模式"_s, u"muted"_s));
    can_mode_ = new QComboBox;
    can_mode_->setObjectName(u"deviceCanMode"_s);
    can_mode_->addItem(u"CAN FD 1M/5M"_s, true);
    can_mode_->addItem(u"CAN 2.0 1M"_s, false);
    can_mode_->setToolTip(
        u"选择链路模式，须与板卡 can_fd 参数一致：CAN FD（1M/5M，含 20B/16B 阻抗帧）或经典 CAN 2.0（1M，不支持阻抗帧）"_s);
    can_row->addWidget(can_mode_);
    scan_can_ = new QPushButton(u"重扫通道"_s);
    scan_can_->setObjectName(u"deviceScanCan"_s);
    can_row->addWidget(scan_can_);
    can_connect_ = new QPushButton(u"连接"_s);
    can_connect_->setObjectName(u"primary"_s);
    can_row->addWidget(can_connect_);
    can_telemetry_ = new QCheckBox(u"周期状态"_s);
    can_telemetry_->setObjectName(u"deviceCanTelemetry"_s);
    can_telemetry_->setToolTip(
        u"开关板卡 100 ms 周期 CAN 状态广播（上电默认关闭）"_s);
    can_row->addWidget(can_telemetry_);
    layout->addWidget(can_controls_);
    return frame;
  }

  QFrame* BuildSummary() {
    auto* frame = Card(u"summary"_s);
    auto* row = new QHBoxLayout(frame);
    row->setContentsMargins(22, 12, 22, 13);
    row->setSpacing(18);
    const std::array<QString, 4> labels{u"动作已就绪"_s, u"轴状态"_s, u"快环采样"_s, u"保护状态"_s};
    for (size_t i = 0; i < labels.size(); ++i) {
      if (i) {
        auto* line = Card(u"divider"_s);
        line->setFixedSize(1, 36);
        row->addWidget(line);
      }
      auto* metric = new QVBoxLayout;
      metric->setSpacing(3);
      metric->setAlignment(Qt::AlignVCenter);
      metric->addWidget(Label(labels[i], u"summaryLabel"_s));
      metrics_[i] = Label(u"—"_s, i ? u"summaryValue"_s : u"summaryCount"_s);
      metric->addWidget(metrics_[i]);
      row->addLayout(metric, 1);
    }
    return frame;
  }

  QFrame* BuildReadiness() {
    auto* frame = Card();
    auto* layout = new QVBoxLayout(frame);
    layout->setContentsMargins(16, 16, 16, 12);
    layout->addWidget(Label(u"动作就绪"_s, u"heading"_s));
    readiness_ = new QTableWidget(static_cast<int>(kActions.size()), 2, frame);
    readiness_->setHorizontalHeaderLabels({u"动作"_s, u"状态"_s});
    readiness_->setIconSize(QSize(12, 12));
    readiness_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    readiness_->setSelectionMode(QAbstractItemView::SingleSelection);
    readiness_->setSelectionBehavior(QAbstractItemView::SelectRows);
    readiness_->setAlternatingRowColors(false);
    readiness_->setShowGrid(false);
    readiness_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    readiness_->verticalHeader()->hide();
    readiness_->verticalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    readiness_->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    readiness_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    readiness_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Fixed);
    readiness_->setColumnWidth(1, 120);
    for (int row = 0; row < readiness_->rowCount(); ++row) {
      readiness_->setItem(row, 0, new QTableWidgetItem(QString::fromUtf16(kActionNames[row])));
      readiness_->setItem(row, 1, new QTableWidgetItem);
    }
    readiness_->horizontalHeader()->ensurePolished();
    readiness_->setMinimumHeight(readiness_->rowCount() * 40 +
                                readiness_->horizontalHeader()->sizeHint().height() + 2);
    layout->addWidget(readiness_, 1);
    connect(readiness_, &QTableWidget::currentCellChanged, this, [this] { ShowSelectedAction(); });
    return frame;
  }

  QFrame* BuildTelemetry() {
    auto* frame = Card();
    auto* layout = new QVBoxLayout(frame);
    layout->setContentsMargins(18, 16, 18, 14);
    layout->setSpacing(10);
    layout->addWidget(Label(u"动作详情"_s, u"heading"_s));
    auto* next_step = Card(u"nextStep"_s);
    auto* detail_layout = new QVBoxLayout(next_step);
    detail_layout->setContentsMargins(13, 9, 13, 10);
    detail_layout->setSpacing(5);
    next_title_ = Label({}, u"nextTitle"_s);
    next_text_ = Label({});
    next_text_->setWordWrap(true);
    next_text_->setMinimumHeight(40);
    next_text_->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    detail_layout->addWidget(next_title_);
    detail_layout->addWidget(next_text_);
    reason_button_ = new QPushButton(u"查看对应任务"_s);
    reason_button_->setObjectName(u"guideReasonNavigation"_s);
    detail_layout->addWidget(reason_button_);
    connect(reason_button_, &QPushButton::clicked, this, [this] {
      if (worker_ || spin_active_ || session_.busy() || !guide_) return;
      const int row = readiness_->currentRow();
      if (row < 0) return;
      const auto reply =
          readiness_replies_.value(QString::fromLatin1(kActions[row]))
              .toObject();
      if (reply[u"ready"_s].toBool()) {
        if (guide_->openTaskFromStatus(QString::fromLatin1(kActionTasks[row])))
          ShowGuideFromDetails();
      } else {
        guide_->navigateReason(reply[u"reason"_s].toString());
        ShowGuideFromDetails();
      }
    });
    layout->addWidget(next_step);
    readiness_->setCurrentCell(0, 0);
    layout->addSpacing(5);
    layout->addWidget(Label(u"板卡与采样"_s, u"heading"_s));
    auto* fields = new QGridLayout;
    fields->setHorizontalSpacing(12);
    fields->setVerticalSpacing(9);
    for (int i = 0; i < static_cast<int>(kFieldNames.size()); ++i) {
      fields->addWidget(Label(QString::fromUtf16(kFieldNames[i]), u"muted"_s), i, 0, Qt::AlignTop);
      values_[i] = Label({}, u"fieldValue"_s);
      values_[i]->setWordWrap(true);
      values_[i]->setTextInteractionFlags(Qt::TextSelectableByMouse);
      fields->addWidget(values_[i], i, 1);
    }
    fields->setColumnStretch(1, 1);
    layout->addSpacing(4);
    layout->addLayout(fields);
    auto* details_button = new QToolButton;
    details_button->setObjectName(u"disclosure"_s);
    details_button->setText(u"协议与原始数据"_s);
    details_button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    details_button->setArrowType(Qt::RightArrow);
    details_button->setCheckable(true);
    details_button->setAutoRaise(true);
    layout->addSpacing(8);
    layout->addWidget(details_button, 0, Qt::AlignLeft);
    details_ = new QPlainTextEdit;
    details_->setReadOnly(true);
    details_->setMinimumHeight(110);
    details_->hide();
    layout->addWidget(details_, 1);
    auto* spacer = new QWidget;
    layout->addWidget(spacer, 1);
    connect(details_button, &QToolButton::toggled, this, [this, details_button, spacer](bool open) {
      details_button->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
      if (open) UpdateRawDeviceReadback();
      details_->setVisible(open);
      spacer->setVisible(!open);
    });
    return frame;
  }

  void EnsureCanBackendsLoaded() {
    if (can_backends_loaded_) return;
    can_backends_loaded_ = true;
    const QSignalBlocker blocker(can_backend_);
    can_backend_->clear();
    const auto backends = device::availableCanBackends();
    for (const auto& backend : backends) {
      can_backend_->addItem(backend, backend);
    }
    if (can_backend_->count() == 0) {
      can_backend_->addItem(u"未检测到 CAN 插件"_s, QString{});
    } else if (const int pcanIndex = can_backend_->findData(u"peakcan"_s);
               pcanIndex >= 0) {
      can_backend_->setCurrentIndex(pcanIndex);
    }
  }

  void ApplyScannedPorts(quint64 gen,
                         const QList<QPair<QString, QString>>& found) {
    if (closing_ || gen != port_scan_gen_) return;
    port_scan_in_flight_ = false;
    if (session_.connected()) {
      UpdateButtons();
      return;
    }
    const QString current = port_->currentData().toString();
    const QString injected =
        (!current.isEmpty() && current != port_scan_selected_) ? current
                                                               : QString{};
    const QString target = !injected.isEmpty() ? injected : port_scan_selected_;
    {
      const QSignalBlocker blocker(port_);
      port_->clear();
      for (const auto& entry : found) {
        port_->addItem(entry.second, entry.first);
      }
      if (!injected.isEmpty() && port_->findData(injected) < 0) {
        port_->addItem(injected, injected);
      }
      if (port_->count() == 0) {
        port_->addItem(u"未检测到串口"_s, QString{});
      }
      const int index = port_->findData(target);
      if (index >= 0) port_->setCurrentIndex(index);
    }
    UpdateButtons();
  }

  void ScanPorts() {
    // 异步枚举本机串口，避免 SetupAPI/虚拟串口驱动枚举阻塞首帧显示。
    port_scan_selected_ = port_->currentData().toString();
    const quint64 gen = ++port_scan_gen_;
    port_scan_in_flight_ = true;
    if (port_->count() == 0) {
      const QSignalBlocker blocker(port_);
      port_->addItem(u"正在扫描串口…"_s, QString{});
    }
    UpdateButtons();
    const QPointer<Workbench> self(this);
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
              if (self) self->ApplyScannedPorts(gen, found);
            },
            Qt::QueuedConnection);
      }
    });
  }

  void ApplyScannedCanChannels(quint64 gen,
                               const QList<device::CanChannelInfo>& channels) {
    if (closing_ || gen != can_scan_gen_) return;
    can_scan_in_flight_ = false;
    if (session_.connected()) {
      UpdateButtons();
      return;
    }
    const QString current = CurrentCanChannel();
    const QString injected =
        (!current.isEmpty() && current != can_scan_selected_) ? current
                                                              : QString{};
    const QString target = !injected.isEmpty() ? injected : can_scan_selected_;
    {
      const QSignalBlocker blocker(can_channel_);
      can_channel_->clear();
      for (const auto& ch : channels) {
        can_channel_->addItem(
            ch.description.isEmpty()
                ? ch.channel
                : u"%1 · %2"_s.arg(ch.channel, ch.description),
            ch.channel);
      }
      if (!target.isEmpty()) {
        const int idx = can_channel_->findData(target);
        if (idx >= 0) {
          can_channel_->setCurrentIndex(idx);
        } else {
          can_channel_->setEditText(target);
        }
      }
    }
    UpdateButtons();
  }

  void ScanCanChannels() {
    EnsureCanBackendsLoaded();
    const QString backend = can_backend_->currentData().toString();
    can_scan_selected_ = CurrentCanChannel();
    const quint64 gen = ++can_scan_gen_;
    if (backend.isEmpty()) {
      ApplyScannedCanChannels(gen, {});
      return;
    }
    can_scan_in_flight_ = true;
    UpdateButtons();
    const QPointer<Workbench> self(this);
    QThreadPool::globalInstance()->start([self, gen, backend] {
      const auto channels = device::availableCanChannels(backend);
      if (auto* app = QCoreApplication::instance()) {
        QMetaObject::invokeMethod(
            app,
            [self, gen, channels] {
              if (self) self->ApplyScannedCanChannels(gen, channels);
            },
            Qt::QueuedConnection);
      }
    });
  }

  QString CurrentCanChannel() const {
    const int index = can_channel_->currentIndex();
    if (index >= 0 &&
        can_channel_->currentText() == can_channel_->itemText(index)) {
      const QString data = can_channel_->itemData(index).toString();
      if (!data.isEmpty()) {
        return data;
      }
    }
    return can_channel_->currentText().trimmed();
  }

  device::CanEndpoint CurrentCanEndpoint() const {
    const bool fd = !can_mode_ || can_mode_->currentData().toBool();
    return {can_backend_->currentData().toString(),
            CurrentCanChannel(),
            can_node_->value(),
            fd ? device::kDefaultCanArbitrationBitrate
               : device::kDefaultCanClassicBitrate,
            fd ? device::kDefaultCanDataBitrate : 0,
            fd};
  }

  bool HasCanTarget() const { return CurrentCanEndpoint().valid(); }

  ConnectionTarget CurrentTarget() const {
    const auto source = static_cast<Source>(source_->currentData().toInt());
    return {source, port_->currentData().toString(), CurrentCanEndpoint()};
  }

  static void OpenTarget(bench::Console& console,
                         const ConnectionTarget& target) {
    if (target.source == Source::Can) {
      console.openCan(target.can);
    } else {
      console.open(target.port);
    }
  }

  static guide::SpinController::ConsoleFactory MakeSpinConsoleFactory(
      const ConnectionTarget& target) {
    if (!target.isReal()) return {};
    return [target] {
      auto console = std::make_unique<bench::Console>();
      OpenTarget(*console, target);
      return console;
    };
  }

  bool ReopenSession(const ConnectionTarget& target) {
    if (target.source == Source::Can) {
      return session_.openCan(target.can);
    }
    if (target.source == Source::Serial) {
      return session_.open(target.port);
    }
    return true;
  }

  void SelectSource() {
    const auto source = static_cast<Source>(source_->currentData().toInt());
    spin_ram_synced_ = false;
    spin_controller_.setSimulatedMode(source == Source::Calibrated, true);
    session_.select(source);
    ResetDisplay();
    ShowFeedback({});
    if (source == Source::Serial) {
      ScanPorts();
    } else if (source == Source::Can) {
      ScanCanChannels();
    } else {
      Refresh();
    }
    UpdateButtons();
  }

  void Refresh() {
    if (worker_ || spin_active_ || !session_.connected() || session_.busy()) {
      return;
    }
    session_.refresh();
  }

  bool ParameterWriteActive() const {
    return parameter_operation_ == ParameterOperation::SpinWrite ||
           parameter_operation_ == ParameterOperation::CalibrationWrite;
  }

  void ReadSpinParameters() {
    spin_target_ = CurrentTarget();
    if (spin_target_.isReal() && device_uid_.isEmpty()) {
      spin_ram_synced_ = false;
      guide_->spinPanel()->showMessage(
          u"请先刷新设备状态，核对板卡 UID 后再读取 RAM。"_s);
      return;
    }
    parameter_operation_ = ParameterOperation::Read;
    spin_controller_.readParameters(MakeSpinConsoleFactory(spin_target_),
                                    guide::spinManagedParameterKeys(),
                                    device_uid_);
    if (!spin_active_) parameter_operation_ = ParameterOperation::None;
  }

  void WriteParameters(const QJsonObject& values, ParameterOperation origin) {
    if (values.isEmpty() || !session_.connected() || worker_ || spin_active_ ||
        tone_output_locked_ || session_.busy() || OutputUnknown())
      return;
    parameter_operation_ = origin;
    if (origin == ParameterOperation::CalibrationWrite)
      guide_->calibrationPanel()->setParameterWritePending();
    else
      guide_->spinPanel()->setParameterWritePending();
    spin_target_ = CurrentTarget();
    if (spin_target_.isReal() && device_uid_.isEmpty()) {
      const auto message = u"请先刷新设备状态，核对板卡 UID 后再写入 RAM。"_s;
      if (origin == ParameterOperation::CalibrationWrite)
        guide_->calibrationPanel()->notifyParameterWriteFailed(message, false);
      else
        guide_->spinPanel()->notifyParameterWriteFailed(message, false);
    } else {
      spin_controller_.writeParameters(MakeSpinConsoleFactory(spin_target_),
                                       values, device_uid_);
    }
    if (!spin_active_) parameter_operation_ = ParameterOperation::None;
  }

  bool LinkAvailable() const {
    return session_.connected() || spin_real_owned_ || worker_owns_link_;
  }

  bool SpinRunning() const {
    const auto phase = spin_controller_.phase();
    return spin_active_ && (phase == guide::SpinPhase::Running ||
                            phase == guide::SpinPhase::Stopping);
  }

  void ShowFeedback(const QString& message) {
    feedback_message_ = message;
    UpdateFeedback();
  }

  void UpdateFeedback() {
    QStringList messages;
    for (const auto& entry : unconfirmed_calibrations_)
      messages << entry.warning;
    messages.sort();
    if (!feedback_message_.isEmpty()) messages << feedback_message_;
    footer_->setText(messages.join(u"\n"_s));
    footer_->setVisible(!messages.isEmpty());
  }

  void UpdateDeviceSummary() {
    const auto uid = info_reply_.value(u"board_uid"_s).toString();
    const auto firmware = guide::firmwareIdentity(info_reply_);
    QStringList fields;
    fields << (LinkAvailable() ? u"已连接"_s : u"未连接"_s)
           << (uid.isEmpty() ? u"板卡未识别"_s
                             : u"G431 · %1"_s.arg(uid.right(6)));
    if (OutputUnknown())
      fields << u"输出未知 · 待人工恢复"_s;
    else if (SpinRunning())
      fields << u"试转进行中"_s;
    else if (!status_reply_.isEmpty())
      fields << device::axisStateNames().value(
                    status_reply_.value(u"state"_s).toString(),
                    status_reply_.value(u"state"_s).toString())
             << (status_reply_.value(u"pwm"_s).toInt(-1) == 0 &&
                         status_reply_.value(u"armed"_s).toInt(-1) == 0
                     ? u"已关桥"_s
                     : values_[0]->text());
    else
      fields << u"输出未读"_s;
    fields << (status_reply_.isEmpty() ? u"故障未读"_s :
               metrics_[3]->text() == u"无故障"_s ? u"无固件故障"_s : metrics_[3]->text());
    device_summary_->setText(fields.join(u"　"_s));
    const auto dot = OutputUnknown() ? appearance_.statusDangerInk()
                     : uid.isEmpty() ? appearance_.panelMuted(QColor("#76746b"))
                                     : appearance_.statusSuccessInk();
    const auto style = u"color:%1;"_s.arg(dot.name());
    if (link_dot_->styleSheet() != style) link_dot_->setStyleSheet(style);
    device_summary_->setToolTip(
        uid.isEmpty() ? u"尚未读取板卡 UID 与固件版本"_s
                      : u"UID: %1 · 固件: %2"_s.arg(uid, firmware));
  }

  bool CalibrationOutputUnknown() const {
    if (unconfirmed_calibrations_.isEmpty()) return false;
    const auto target = CurrentTarget();
    if (!target.isReal()) return false;
    if (!device_uid_.isEmpty())
      return unconfirmed_calibrations_.contains(device_uid_);
    for (const auto& entry : unconfirmed_calibrations_) {
      if (target.source == entry.target.source &&
          target.linkIdentity() == entry.target.linkIdentity()) {
        return true;
      }
    }
    return false;
  }

  bool OutputUnknown() const {
    return CalibrationOutputUnknown() ||
           spin_controller_.phase() == guide::SpinPhase::Uncertain;
  }

  // 保存基准按实际板卡 UID 保留，重启工作台后也可直接核对 Flash。
  QString CalibrationSaveKey(const QString& uid) const {
    return "calibration/saved/" + uid;
  }

  void RecordCalibrationSave(const QString& uid, const QJsonObject& saved) {
    if (saved.isEmpty())
      settings_.remove(CalibrationSaveKey(uid));
    else
      settings_.setValue(CalibrationSaveKey(uid),
                         QJsonDocument(saved).toJson(QJsonDocument::Compact));
    guide_->calibrationPanel()->setSavedSnapshot(saved);
  }

  void StartCalibration(const ConnectionTarget& target, const QString& task,
                        const QString& action, const QJsonObject& expected) {
    auto* panel = guide_->calibrationPanel();
    auto result = std::make_shared<commissioning::CalibrationReadback>();
    auto cancel = std::make_shared<std::atomic_bool>(false);
    cancel_ = cancel;
    const auto emergency = std::make_shared<bench::EmergencyStopRequest>();
    worker_emergency_stop_ = emergency;
    auto* worker = QThread::create(
        [this, target, action, expected, result, cancel, emergency] {
          try {
            bench::Console console(emergency);
            OpenTarget(console, target);
            *result = commissioning::runCalibration(
                action, expected, console, *cancel,
                [this, cancel](const QJsonObject& state) {
                  QMetaObject::invokeMethod(
                      this,
                      [this, cancel, state] {
                        if (cancel_ == cancel) guide_->updateProgress(state);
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
    UpdateButtons();
    session_.close();
    connect(worker, &QThread::finished, this,
            [this, worker, panel, task, target, expected, result] {
              cancel_.reset();
              worker_emergency_stop_.reset();
              worker->deleteLater();
              if (result->save_sent)
                RecordCalibrationSave(expected["board_uid"].toString(),
                                      result->saved);
              const bool connected =
                  !result->output_unknown && ReopenSession(target);
              if (!connected || result->ram_may_have_changed ||
                  !result->ram.isEmpty()) {
                panel->setSnapshot(connected ? result->ram : QJsonObject{},
                                   result->success ? task : QString{});
              }
              if (connected && !result->ram.isEmpty()) {
                if (auto* spin = guide_->spinPanel()) {
                  spin->applyLoadedParameters(
                      guide::configurationParameters(result->ram));
                }
              }
              if (!connected) ResetDisplay();
              if (result->output_unknown) {
                const auto uid = expected["board_uid"].toString();
                unconfirmed_calibrations_.insert(
                    uid, {target, u"板卡 %1 · %2"_s.arg(uid.right(6),
                                                        result->message)});
                UpdateFeedback();
              }
              if (!result->success || task == "verify" || task == "config.save")
                panel->showMessage(result->message);
              worker_owns_link_ = false;
              worker_ = nullptr;
              panel->setExecuting(false);
              if (connected) Refresh();
              UpdateButtons();
            });
    worker->start();
  }

  void ReadRam(const QString& path) {
    if (OutputUnknown() || tone_output_locked_ || worker_ || spin_active_ ||
        !session_.connected() || session_.busy())
      return;
    const QString uid = info_reply_.value(u"board_uid"_s).toString();
    if (uid.isEmpty()) return;
    const auto target = CurrentTarget();
    const bool real = target.isReal();
    const auto snapshot = std::make_shared<QJsonObject>(
        real ? QJsonObject{} : session_.simulatedSnapshot());
    const auto message = std::make_shared<QString>();
    const auto cancel = std::make_shared<std::atomic_bool>(false);
    cancel_ = cancel;
    const auto emergency = std::make_shared<bench::EmergencyStopRequest>();
    worker_emergency_stop_ = emergency;
    auto* worker = QThread::create([=] {
      try {
        if (real) {
          bench::Console console(emergency);
          OpenTarget(console, target);
          const auto state = console.exchange("status");
          if (state["ok"] != true || state["state"] != "idle")
            bench::fail(u"请先确认设备空闲。"_s);
          for (const auto* flag : {"pwm", "armed", "zero_active"}) {
            if (state[flag] != 0 && state[flag] != false)
              bench::fail(u"读取配置前须确认关桥且校零结束。"_s);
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
              file.write(data) != data.size() || !file.commit())
            *message = file.errorString();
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
    UpdateButtons();
    if (real) session_.close();
    connect(worker, &QThread::finished, this, [=] {
      cancel_.reset();
      worker_emergency_stop_.reset();
      worker->deleteLater();
      const bool reopened = !real || ReopenSession(target);
      if (!reopened) ResetDisplay();
      if (reopened && !snapshot->isEmpty()) {
        const auto parameters =
            real ? guide::configurationParameters(*snapshot)
                 : snapshot->value(u"parameters"_s).toObject();
        spin_ram_synced_ = true;
        if (auto* spin = guide_->spinPanel())
          spin->applyLoadedParameters(parameters);
        if (real && tone_controller_) {
          tone_controller_->updateDevice(
              info_reply_, status_reply_,
              readiness_replies_.value(u"tone"_s).toObject(), parameters);
        }
      }
      if (auto* panel = guide_->calibrationPanel()) {
        if (reopened && !snapshot->isEmpty()) {
          panel->setSnapshot(*snapshot);
          if (real) {
            panel->setSavedSnapshot(
                QJsonDocument::fromJson(
                    settings_.value(CalibrationSaveKey(uid)).toByteArray())
                    .object());
          }
        }
        if (!message->isEmpty()) panel->showMessage(*message);
      }
      worker_owns_link_ = false;
      read_progress_timer_.stop();
      read_ram_->setText(u"读取 RAM 参数"_s);
      read_ram_->setToolTip({});
      read_ram_->setAccessibleDescription({});
      ram_read_active_ = false;
      worker_ = nullptr;
      Refresh();
      UpdateButtons();
      if (!snapshot->isEmpty() && reopened)
        ram_detail_snapshot_ =
            QString::fromUtf8(QJsonDocument(*snapshot).toJson());
      if (!message->isEmpty() || !ram_detail_snapshot_.isEmpty()) {
        QString text = ram_detail_snapshot_;
        if (!message->isEmpty())
          text = text.isEmpty() ? *message : *message + u"\n\n"_s + text;
        ram_detail_->setPlainText(text);
        ram_detail_->show();
      }
    });
    worker->start();
  }

  void CancelWorker() {
    if (cancel_) {
      cancel_->store(true);
    }
  }

  void UpdateButtons() {
    const auto source = static_cast<Source>(source_->currentData().toInt());
    const bool serial = source == Source::Serial;
    const bool can = source == Source::Can;
    const bool real = serial || can;
    const bool connected = session_.connected();
    const bool job_active = worker_ != nullptr || spin_active_;
    if (tone_controller_)
      tone_controller_->setExternalBlocked(
          job_active || proxy_command_active_ || OutputUnknown());
    const bool tone_owns_link = tone_output_locked_ && connected;
    // 连接身份与临时占用分开传递，查询和同设备交接不代表板卡已断开。
    const bool session_busy = session_.busy();
    const QString port_name = port_->currentData().toString();
    const QString link_label =
        can ? u"CAN #%1"_s.arg(can_node_->value())
        : serial
            ? (port_name.isEmpty() ? u"串口"_s : u"串口 %1"_s.arg(port_name))
            : u"模拟"_s;
    const bool spin_ext_busy =
        worker_ != nullptr || session_busy ||
        (spin_active_ &&
         spin_controller_.phase() != guide::SpinPhase::Running &&
         spin_controller_.phase() != guide::SpinPhase::Stopping);
    const bool routine_read_or_write =
        status_refresh_active_ || ram_read_active_ ||
        parameter_operation_ != ParameterOperation::None;
    guide_->setDeviceState(
        LinkAvailable(), !real, job_active || session_busy || tone_owns_link,
        OutputUnknown(), spin_ext_busy || tone_owns_link, link_label,
        routine_read_or_write, CalibrationOutputUnknown());
    source_->setEnabled(!job_active && !tone_holds_link_);
    nav_->setEnabled(!job_active);
    const bool can_read_ram =
        connected && !job_active && !tone_owns_link && !session_.busy() &&
        !OutputUnknown() &&
        !info_reply_.value(u"board_uid"_s).toString().isEmpty();
    read_ram_->setEnabled(can_read_ram);
    backup_->setEnabled(can_read_ram);
    UpdateDeviceSummary();
    port_controls_->setVisible(serial);
    port_->setEnabled(!job_active && !connected);
    scan_ports_->setEnabled(!job_active && !connected && !port_scan_in_flight_);
    connect_->setEnabled(
        !job_active && !tone_holds_link_ &&
        (connected || !port_->currentData().toString().isEmpty()));
    connect_->setText(LinkAvailable() ? u"断开"_s : u"连接"_s);
    can_controls_->setVisible(can);
    can_backend_->setEnabled(!job_active && !connected);
    can_channel_->setEnabled(!job_active && !connected);
    can_node_->setEnabled(!job_active && !connected);
    can_mode_->setEnabled(!job_active && !connected);
    scan_can_->setEnabled(!job_active && !connected && !can_scan_in_flight_);
    can_connect_->setEnabled(!job_active && !tone_holds_link_ &&
                             (connected || HasCanTarget()));
    can_connect_->setText(LinkAvailable() ? u"断开"_s : u"连接"_s);
    can_telemetry_->setEnabled(!job_active && !tone_owns_link && can &&
                               connected && !session_.busy());
    refresh_->setEnabled(!job_active && connected && !session_.busy());
    ShowSelectedAction();
    if (waves_) waves_->setLiveAvailable(false);
    UpdateBannerConnection();
  }

  void UpdateBannerConnection() {
    const auto source = static_cast<Source>(source_->currentData().toInt());
    const bool can = source == Source::Can;
    const bool serial = source == Source::Serial;
    const bool connected = LinkAvailable();
    const bool job_active =
        (worker_ && !ram_read_active_) ||
        (spin_active_ && parameter_operation_ == ParameterOperation::None);
    auto setBannerBadge = [this](const QString& text, const QColor& dot) {
      connection_->setText(text);
      if (connection_dot_) {
        const auto style = u"color:%1; font-size:11px;"_s.arg(dot.name());
        if (connection_dot_->styleSheet() != style) {
          connection_dot_->setStyleSheet(style);
        }
      }
    };
    const QColor ok_dot = appearance_.statusSuccessInk();
    const QColor muted_dot = appearance_.panelMuted(QColor("#76746b"));
    if (job_active) {
      setBannerBadge(SpinRunning() ? (can      ? u"试转占用 CAN"_s
                                      : serial ? u"试转占用串口"_s
                                               : u"模拟试转"_s)
                                   : (can      ? u"调试任务占用 CAN"_s
                                      : serial ? u"调试任务占用串口"_s
                                               : u"模拟调试"_s),
                     ok_dot);
      return;
    }
    if (nav_->currentIndex() == kWaveTab) {
      setBannerBadge(u"录波回放"_s, muted_dot);
      return;
    }
    if (can) {
      const QString canModeLabel =
          (!can_mode_ || can_mode_->currentData().toBool()) ? u"CAN FD"_s
                                                            : u"CAN 2.0"_s;
      setBannerBadge(
          connected
              ? u"%1 已连接 · #%2"_s.arg(canModeLabel).arg(can_node_->value())
              : u"CAN 未连接"_s,
          connected ? ok_dot : muted_dot);
    } else if (serial) {
      setBannerBadge(connected ? u"串口已连接"_s : u"串口未连接"_s,
                     connected ? ok_dot : muted_dot);
    } else {
      setBannerBadge(u"模拟"_s, ok_dot);
    }
  }

  device::GuiProxyStatus ProxyStatus() const {
    device::GuiProxyStatus st;
    const auto src = session_.source();
    if (src != Source::Serial && src != Source::Can) {
      st.transport = u"none"_s;
      st.busy_reason =
          u"GUI 当前处于模拟模式，--via-gui 仅支持复用真实串口或 CAN 连接。"_s;
      return st;
    }
    const bool is_can = src == Source::Can;
    const auto target_label = [&]() -> QString {
      const QString live = session_.targetDisplayName();
      if (!live.isEmpty()) return live;
      const auto current = CurrentTarget();
      return is_can ? current.can.displayName() : current.port;
    };
    if (spin_active_) {
      st.connected = true;
      st.is_can = is_can;
      st.transport = is_can ? u"can"_s : u"serial"_s;
      st.target = target_label();
      st.can_node = is_can ? CurrentCanEndpoint().node : 0;
      st.busy = true;
      st.busy_reason = u"GUI 正在执行电机试转，请等待试转停止后再发命令。"_s;
      return st;
    }
    if (worker_ != nullptr) {
      st.connected = true;
      st.is_can = is_can;
      st.transport = is_can ? u"can"_s : u"serial"_s;
      st.target = target_label();
      st.can_node = is_can ? CurrentCanEndpoint().node : 0;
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

  void ExecuteProxyCommand(const QString& command, int timeoutMs,
                           device::GuiProxyReplyCallback done) {
    proxy_refresh_timer_.stop();
    const auto st = ProxyStatus();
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

  void TriggerProxyEmergencyStopAsync(
      std::function<void(bool ok, const QString& error)> done) {
    if (!done) return;
    if (!worker_) {
      QString err;
      const bool ok = TriggerProxyEmergencyStop(&err);
      done(ok, err);
      return;
    }
    const auto src = session_.source();
    if (src != Source::Serial && src != Source::Can) {
      done(false, u"GUI 当前处于模拟模式，无法对实板发送急停。"_s);
      return;
    }
    if (!worker_emergency_stop_) {
      CancelWorker();
      done(false, u"任务线程未确认急停写出，请立即物理断电检查。"_s);
      return;
    }
    auto estop = worker_emergency_stop_;
    estop->beginRequest();
    auto elapsed = std::make_shared<QElapsedTimer>();
    elapsed->start();
    auto* poll = new QTimer(this);
    connect(
        poll, &QTimer::timeout, this,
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
            CancelWorker();
            done(sent, sent
                           ? QString{}
                           : u"任务线程未确认急停写出，请立即物理断电检查。"_s);
          }
        });
    poll->start(5);
  }

  bool TriggerProxyEmergencyStop(QString* error) {
    const auto src = session_.source();
    if (src != Source::Serial && src != Source::Can) {
      if (error) {
        *error = u"GUI 当前处于模拟模式，无法对实板发送急停。"_s;
      }
      return false;
    }
    if (spin_active_) {
      spin_controller_.emergencyStop();
      return true;
    }
    if (worker_) {
      const bool sent =
          worker_emergency_stop_ && worker_emergency_stop_->request();
      CancelWorker();
      if (!sent && error)
        *error = u"任务线程未确认急停写出，请立即物理断电检查。"_s;
      return sent;
    }
    if (!session_.connected()) {
      if (error) *error = u"GUI 当前未连接实板，无法发送急停。"_s;
      return false;
    }
    if (tone_controller_ && tone_output_locked_)
      tone_controller_->externalStop();
    if (!session_.sendEmergencyStop()) {
      if (error) *error = u"急停命令发送失败，请立即物理断电检查。"_s;
      return false;
    }
    proxy_state_dirty_ = true;
    spin_ram_synced_ = false;
    proxy_refresh_timer_.start(300);
    return true;
  }

  void ResetDisplay() {
    close_after_tone_ = false;
    if (tone_controller_) tone_controller_->deviceChanged();
    tone_parameters_pending_ = false;
    if (auto* panel = guide_->calibrationPanel()) {
      panel->setSnapshot({});
      panel->setSavedSnapshot({});
      panel->showMessage({});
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
    {
      const QSignalBlocker blocker(can_telemetry_);
      can_telemetry_->setChecked(false);
    }
    if (details_->isVisible()) details_->clear();
    ram_detail_snapshot_.clear();
    ram_detail_->clear();
    ram_detail_->hide();
    guide_->setDeviceReadback({}, {}, {});
    UpdateDeviceSummary();
    PaintFaultState();
    for (auto* metric : metrics_) { metric->setText(u"—"_s); }
    for (auto* value : values_) { value->setText(u"—"_s); }
    for (int row = 0; row < readiness_->rowCount(); ++row) {
      SetReadiness(row, u"待查询"_s, {}, ReadinessTone::Unknown);
    }
  }

  void SetReadiness(int row, const QString& text, const QString& reason, ReadinessTone tone) {
    auto* item = readiness_->item(row, 1);
    if (item->text() == text && reasons_[row] == reason &&
        readiness_tones_[row] == tone && !item->icon().isNull()) {
      return;
    }
    item->setText(text);
    reasons_[row] = reason;
    const bool tone_changed =
        readiness_tones_[row] != tone || item->icon().isNull();
    readiness_tones_[row] = tone;
    if (tone_changed) {
      PaintReadiness(row);
    }
    if (row == readiness_->currentRow()) { ShowSelectedAction(); }
  }

  void PaintReadiness(int row) {
    const auto tone = readiness_tones_[row];
    const auto idx = static_cast<std::size_t>(tone);
    const auto surface = appearance_.surface();
    if (readiness_icon_surface_ != surface) {
      readiness_icon_surface_ = surface;
      readiness_icons_.fill(QIcon{});
    }
    const auto& colors = ColorsFor(tone);
    auto* item = readiness_->item(row, 1);
    item->setForeground(appearance_.semanticInk(colors.ink, surface));
    if (readiness_icons_[idx].isNull()) {
      const auto background =
          appearance_.semanticBackground(colors.dot, surface);
      QPixmap dot(24, 24);
      dot.fill(Qt::transparent);
      QPainter painter(&dot);
      painter.setRenderHint(QPainter::Antialiasing);
      painter.setPen(Qt::NoPen);
      painter.setBrush(background);
      painter.drawEllipse(QRectF(1, 1, 22, 22));
      painter.setBrush(appearance_.semanticInk(colors.ink, background, 3.0));
      painter.drawEllipse(QRectF(7, 7, 10, 10));
      painter.end();
      readiness_icons_[idx] = QIcon(dot);
    }
    item->setIcon(readiness_icons_[idx]);
  }

  void ShowSelectedAction() {
    const int row = readiness_->currentRow();
    if (row < 0) { return; }
    next_title_->setText(QString::fromUtf16(kActionNames[row]));
    const auto color = appearance_.semanticInk(ColorsFor(readiness_tones_[row]).ink, appearance_.detailBackground());
    const auto style = u"color: %1;"_s.arg(color.name());
    if (next_title_->styleSheet() != style) {
      next_title_->setStyleSheet(style);
    }
    next_text_->setText(reasons_[row].isEmpty() ? u"等待就绪查询。"_s : reasons_[row]);
    const auto reply =
        readiness_replies_.value(QString::fromLatin1(kActions[row])).toObject();
    reason_button_->setEnabled(!worker_ && !spin_active_ && !session_.busy() &&
                               reply[u"ok"_s].toBool());
  }

  void ShowInfo(const QJsonObject& object) {
    const auto uid = object.value(u"board_uid"_s).toString();
    const bool identified = object.value(u"ok"_s).toBool() && !uid.isEmpty();
    if (identified) {
      if (!device_uid_.isEmpty() && uid != device_uid_) ResetDisplay();
      device_uid_ = uid;
    }
    if (session_.refreshing()) readiness_replies_ = {};
    info_reply_ = object;
    if (!identified) info_reply_.remove(u"board_uid"_s);
    const auto build = guide::firmwareIdentity(object);
    values_[4]->setText(
        u"%1 · 协议 v%2"_s.arg(build.isEmpty() ? u"未返回构建身份"_s : build,
                               object.value(u"fw"_s).toVariant().toString()));
    UpdateDeviceSummary();
    QueueDeviceReadback();
  }

  void ShowStatus(const QJsonObject& reply) {
    auto object = reply;
    const auto reported_state = reply.value(u"state"_s).toString();
    const bool hasFaultReadback = device::hasConfirmedProtection(reply);
    const auto off = [&](const QString& key) {
      return reply.value(key) == 0 || reply.value(key) == false;
    };
    if (CurrentTarget().isReal() && hasFaultReadback &&
        (reported_state == u"idle"_s || reported_state == u"fault"_s) &&
        off(u"pwm"_s) && off(u"armed"_s) && off(u"zero_active"_s) &&
        unconfirmed_calibrations_.remove(
            info_reply_.value(u"board_uid"_s).toString())) {
      UpdateFeedback();
    }
    // 字段不全时仍发布新故障，并保留尚未完整核实的上一笔故障。
    if (!hasFaultReadback) {
      for (const auto& key : {u"board_fault"_s, u"fault"_s}) {
        if (!device::statusFlagSet(reply.value(key)) &&
            device::statusFlagSet(status_reply_.value(key)))
          object.insert(key, status_reply_.value(key));
      }
      if (status_reply_.value(u"state"_s) == u"fault"_s)
        object.insert(u"state"_s, u"fault"_s);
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
    values_[0]->setText(pwm);
    values_[1]->setText(device::statusFlagSet(object.value(u"fresh"_s))
                            ? u"采样有效"_s
                            : u"样本过期"_s);
    values_[2]->setText(u"%1 / %2"_s.arg(
        device::statusFlagSet(object.value(u"encoder_valid"_s))
            ? u"编码器有效"_s
            : u"编码器异常"_s,
        device::statusFlagSet(object.value(u"position_valid"_s))
            ? u"位置有效"_s
            : u"位置无效"_s));
    const auto currents = object.value(u"current_valid"_s).toArray();
    QStringList phases;
    for (const auto& current : currents) {
      phases.append(device::statusFlagSet(current) ? u"有效"_s : u"无效"_s);
    }
    // 旧固件不返回逐相有效位，不能据此判定三相电流异常。
    values_[3]->setText(phases.isEmpty() ? u"旧固件未提供"_s : phases.join(u" / "_s));
    metrics_[1]->setText(device::axisStateNames().value(state, state));
    const auto hz = object.value(u"pwm_hz"_s);
    metrics_[2]->setText(hz.isDouble() ? u"%1 kHz"_s.arg(hz.toDouble() / 1000, 0, 'g', 6) : u"—"_s);
    // 板级故障优先于轴故障显示。
    metrics_[3]->setText(
        device::statusFlagSet(object.value(u"board_fault"_s)) ? u"板级故障"_s
        : state == u"fault"_s || device::statusFlagSet(object.value(u"fault"_s))
            ? u"轴故障"_s
            : (hasFaultReadback ? u"无故障"_s : u"故障未读"_s));
    status_reply_ = object;
    status_raw_reply_ = reply;
    if (device::reportsFault(object)) {
      // 后续就绪查询可能超时，故障状态收到后立即显示。
      guide_->setDeviceReadback(info_reply_, status_reply_, readiness_replies_);
    }
    {
      const QSignalBlocker blocker(can_telemetry_);
      can_telemetry_->setChecked(
          device::statusFlagSet(object.value(u"can_telemetry"_s)));
    }
    PaintFaultState();
    UpdateDeviceSummary();
    QueueDeviceReadback();
  }

  void ShowCanTelemetry(const QJsonObject& object) {
    const QSignalBlocker blocker(can_telemetry_);
    if (!object.value(u"ok"_s).toBool()) {
      can_telemetry_->setChecked(
          device::statusFlagSet(status_reply_.value(u"can_telemetry"_s)));
      ShowFeedback(u"当前固件不支持 CAN 周期状态开关。"_s);
      return;
    }
    const bool enabled = device::statusFlagSet(object.value(u"can_periodic"_s));
    can_telemetry_->setChecked(enabled);
    if (!status_reply_.isEmpty()) {
      status_reply_.insert(u"can_telemetry"_s, enabled ? 1 : 0);
      status_raw_reply_.insert(u"can_telemetry"_s, enabled ? 1 : 0);
      QueueDeviceReadback();
    }
  }

  void PaintFaultState() {
    const bool fault = device::reportsFault(status_reply_);
    const auto ink = appearance_.semanticInk(QColor("#a13a32"), appearance_.summaryBackground());
    const auto style = fault ? u"color: %1;"_s.arg(ink.name()) : QString{};
    if (metrics_[3]->styleSheet() != style) metrics_[3]->setStyleSheet(style);
  }

  void UpdateRawDeviceReadback() {
    if (info_reply_.isEmpty() && status_reply_.isEmpty() &&
        readiness_replies_.isEmpty()) {
      details_->clear();
      return;
    }
    const QJsonObject data{{u"info"_s, info_reply_},
                           {u"status"_s, status_raw_reply_},
                           {u"ready"_s, readiness_replies_}};
    details_->setPlainText(QString::fromUtf8(QJsonDocument(data).toJson()));
  }

  void PublishDeviceReadback() {
    guide_->setDeviceReadback(info_reply_, status_reply_, readiness_replies_);
    if (details_->isVisible()) UpdateRawDeviceReadback();
  }

  void QueueDeviceReadback() {
    // 查询期间操作已锁定。解锁之前一次性发布快照，避免面板处理每条应答。
    if (session_.busy()) {
      device_readback_pending_ = true;
    } else {
      PublishDeviceReadback();
    }
  }

  void ShowReadiness(const QString& action, const QJsonObject& object) {
    if (action == u"impedance"_s || action == u"tone"_s) {
      readiness_replies_.insert(action, object);
      QueueDeviceReadback();
      return;
    }
    for (int row = 0; row < static_cast<int>(kActions.size()); ++row) {
      if (action != QString::fromLatin1(kActions[row])) { continue; }
      readiness_replies_.insert(action, object);
      // 七个动作都到齐后再统计，避免刷新过程中显示半截计数。
      const bool allSevenPresent = std::all_of(
          kActions.begin(), kActions.end(), [this](const char* key) {
            return readiness_replies_.contains(QString::fromLatin1(key));
          });
      if (allSevenPresent) {
        int ready = 0;
        for (const char* key : kActions) {
          if (readiness_replies_.value(QString::fromLatin1(key))
                  .toObject()
                  .value(u"ready"_s)
                  .toBool()) {
            ++ready;
          }
        }
        metrics_[0]->setText(u"%1 / %2"_s.arg(ready).arg(kActions.size()));
      }
      QueueDeviceReadback();
      if (!object.value(u"ok"_s).toBool()) {
        // ok=false 表示固件拒绝 ready 查询，不是动作未就绪。
        SetReadiness(row, u"不支持"_s, u"固件未提供 ready 查询。"_s, ReadinessTone::Unknown);
      } else if (object.value(u"ready"_s).toBool()) {
        SetReadiness(row, u"已就绪"_s, u"固件就绪检查通过"_s, ReadinessTone::Ready);
      } else {
        const auto reason = object.value(u"reason"_s).toString();
        const auto hint = hints_.value(reason).toString();
        SetReadiness(row, u"待处理"_s,
                     hint.isEmpty() ? reason : reason + u" · "_s + hint,
                     ReadinessTone::Pending);
      }
      return;
    }
  }

  QSettings& settings_;
  AppearanceTheme appearance_;
  QString motor_profiles_path_;
  int current_tab_ = kDeviceTab;
  QWidget* device_strip_ = nullptr;
  QWidget* tone_slot_ = nullptr;
  ToneController* tone_controller_ = nullptr;
  TonePage* tone_page_ = nullptr;
  bool tone_output_locked_ = false;
  bool tone_holds_link_ = false;
  bool tone_parameters_pending_ = false;
  bool close_after_tone_ = false;
  QWidget* motors_slot_ = nullptr;
  QWidget* appearance_slot_ = nullptr;
  motor_profile::MotorProfilePage* motor_profiles_ = nullptr;
  AppearancePage* appearance_page_ = nullptr;
  WindowControls* window_controls_ = nullptr;
  SerialSession session_;
  QDialog* status_dialog_ = nullptr;
  QLabel* device_summary_ = nullptr;
  QLabel* link_dot_ = nullptr;
  QPushButton* read_ram_ = nullptr;
  QPushButton* backup_ = nullptr;
  QPushButton* reason_button_ = nullptr;
  QPlainTextEdit* ram_detail_ = nullptr;
  QString ram_detail_snapshot_;
  QTimer read_progress_timer_;
  QThread* worker_ = nullptr;
  std::shared_ptr<std::atomic_bool> cancel_;
  std::shared_ptr<bench::EmergencyStopRequest> worker_emergency_stop_;
  QTabBar* nav_;
  QStackedWidget* pages_;
  QWidget* wave_slot_ = nullptr;
  WavePage* waves_ = nullptr;
  HardwareGuidePage* guide_ = nullptr;
  bool waves_loaded_ = false;
  bool can_backends_loaded_ = false;
  bool port_scan_in_flight_ = false;
  bool can_scan_in_flight_ = false;
  quint64 port_scan_gen_ = 0;
  quint64 can_scan_gen_ = 0;
  QString port_scan_selected_;
  QString can_scan_selected_;
  std::array<QLabel*, 4> metrics_{};
  QJsonObject hints_;
  QJsonObject info_reply_;
  QJsonObject status_reply_;
  QJsonObject status_raw_reply_;
  QString device_uid_;
  bool status_refresh_active_ = false;
  bool device_readback_pending_ = false;
  QJsonObject readiness_replies_;
  QComboBox* source_;
  QComboBox* port_;
  QWidget* port_controls_;
  QWidget* can_controls_;
  QComboBox* can_backend_;
  QComboBox* can_channel_;
  QSpinBox* can_node_;
  QComboBox* can_mode_;
  QPushButton* scan_can_;
  QPushButton* can_connect_;
  QCheckBox* can_telemetry_;
  QWidget* banner_connection_ = nullptr;
  QLabel* connection_dot_ = nullptr;
  QLabel* connection_ = nullptr;
  QLabel* footer_;
  QString feedback_message_;
  QHash<QString, UnconfirmedCalibration> unconfirmed_calibrations_;
  QPushButton* connect_;
  QPushButton* refresh_;
  QPushButton* scan_ports_;
  QTableWidget* readiness_;
  QPlainTextEdit* details_;
  QLabel* next_title_;
  QLabel* next_text_;
  QBoxLayout* panels_;
  std::array<QLabel*, kFieldNames.size()> values_{};
  std::array<QString, kActions.size()> reasons_{};
  std::array<ReadinessTone, kActions.size()> readiness_tones_{};
  std::array<QIcon, 3> readiness_icons_{};
  QColor readiness_icon_surface_;
  guide::SpinController spin_controller_;
  bool spin_active_ = false;
  bool spin_real_owned_ = false;
  bool spin_read_ram_after_end_ = false;
  ParameterOperation parameter_operation_ = ParameterOperation::None;
  bool worker_owns_link_ = false;
  bool ram_read_active_ = false;
  bool spin_ram_synced_ = false;
  bool closing_ = false;
  ConnectionTarget spin_target_;
  std::unique_ptr<device::GuiProxyServer> gui_proxy_;
  device::GuiProxyReplyCallback proxy_pending_reply_;
  bool proxy_command_active_ = false;
  bool proxy_command_mutates_ = false;
  bool proxy_state_dirty_ = false;
  QTimer proxy_refresh_timer_;
};
}  // namespace

int main(int argc, char** argv) {
  // 只认第一个参数：CLI 模式不需要 QApplication，也不初始化窗口系统。
  if (argc > 1 && std::string_view(argv[1]) == "--cli") {
    QCoreApplication app(argc, argv);
    return bench::runCli(app.arguments().mid(2));
  }
#ifdef Q_OS_WIN
  // 旧版 Windows 从资源管理器启动时可能分配私有控制台。仅在当前进程独占时释放。
  DWORD processId;
  if (GetConsoleProcessList(&processId, 1) == 1 && processId == GetCurrentProcessId()) { FreeConsole(); }
#endif
  QCoreApplication::setAttribute(Qt::AA_UseStyleSheetPropagationInWidgetStyles);
#ifdef Q_OS_WIN
  // Windows 高 DPI 下统一使用 FreeType
  // 字体栅格化，保留显式指定的测试或平台后端。
  if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
    qputenv("QT_QPA_PLATFORM", "windows:fontengine=freetype");
  }
#endif
  QApplication app(argc, argv);
  app.setOrganizationName(u"PhaseChord"_s);
  app.setApplicationName(u"Workbench"_s);
  app.setDesktopFileName(u"org.phasechord.Workbench"_s);
  app.setStyle(u"Fusion"_s);
#ifdef Q_OS_WIN
  app.setFont(QFont(u"Microsoft YaHei UI"_s, 10));
#endif
  QCommandLineParser parser;
  parser.setApplicationDescription(u"PhaseChord workbench. Use --cli [command ...] for bench commands.\n"
                                    "Waveform plotting uses Qwt (https://qwt.sourceforge.io/)."_s);
  parser.addHelpOption();
  const QCommandLineOption gui(
      u"gui"_s,
      u"Open device (default), tone, wave, motors, or appearance. The guide alias opens device."_s);
  parser.addOption(gui);
  parser.addPositionalArgument(u"page"_s, u"Page to open with --gui."_s,
                               u"[device|tone|wave|motors|guide|appearance]"_s);
  const QCommandLineOption demo(
      u"demo"_s, u"Start in simulated mode: calibrated or sim."_s, u"scene"_s,
      u"calibrated"_s);
  const QCommandLineOption screenshot(u"screenshot"_s, u"Save a demo PNG and exit."_s, u"file"_s);
  const QCommandLineOption wave(u"wave"_s, u"Open the waveform view (motor model demo by default)."_s);
  const QCommandLineOption baseline({u"trace"_s, u"baseline"_s}, u"Baseline CSV or CLI trial directory."_s, u"path"_s);
  const QCommandLineOption candidate(u"candidate"_s, u"Overlay a candidate CSV or trial directory."_s, u"path"_s);
  parser.addOptions({wave, baseline, candidate});
  parser.addOption(demo);
  parser.addOption(screenshot);
  parser.process(app);
  const auto pages = parser.positionalArguments();
  const auto page = pages.value(0);
  const bool open_appearance = page == u"appearance"_s;
  const bool open_motors = page == u"motors"_s;
  const bool open_guide = page == u"guide"_s;
  const bool open_tone = page == u"tone"_s;
  // 位置参数只允许与 --gui 搭配，且只能取已知页面名。
  if (pages.size() > 1 ||
      (!pages.isEmpty() &&
       (!parser.isSet(gui) ||
        (page != u"device"_s && page != u"wave"_s && !open_motors &&
         !open_appearance && !open_guide && !open_tone)))) {
    std::fputs(
        "Usage: --gui [device|tone|wave|motors|guide|appearance] or --cli "
        "[command "
        "...]\n",
        stderr);
    return 2;
  }
  Source initial = Source::Serial;
  if (parser.isSet(demo)) {
    const auto scene = parser.value(demo);
    if (scene != u"calibrated"_s && scene != u"sim"_s) {
      parser.showHelp(2);
    }
    initial = Source::Calibrated;
  }
  // 抓图走 QWidget 的栅格路径，避免读取原生窗口尚未合成的 OpenGL 画布。
  if (parser.isSet(screenshot)) { setWaveCanvasHardwareEnabled(false); }
  QSettings settings(u"PhaseChord"_s, u"Workbench"_s);
  settings.setFallbacksEnabled(false);
  Workbench window(initial, settings);
  if (parser.isSet(candidate) && !parser.isSet(baseline)) { parser.showHelp(2); }
  // 打开波形的选项与其他页面互斥，避免参数被静默忽略。
  const bool open_wave = page == u"wave"_s || parser.isSet(wave) || parser.isSet(baseline);
  if ((page == u"device"_s || open_motors || open_appearance || open_guide ||
       open_tone) &&
      open_wave) {
    std::fputs("Waveform options require the wave page.\n", stderr);
    return 2;
  }
  const bool wave_ok = !open_wave || window.showWaves(parser.value(baseline), parser.value(candidate));
  // 波形加载失败时普通启动仍继续显示窗口；截图则视为失败，避免留下误导性的图片。
  if (!wave_ok && parser.isSet(screenshot)) { return 2; }
  if (open_motors) {
    window.showMotorProfiles();
  }
  if (open_appearance) { window.showAppearance(); }
  if (open_tone) {
    window.showTone();
  }
  if (open_guide && !window.showHardwareGuide(parser.isSet(screenshot))) { return 2; }
  QSize size(1280, 800);
  if (const auto* screen = window.screen()) {
    // 为原生窗口边框预留空间，使窗口完整落在可用桌面内。
    size = size.boundedTo(screen->availableGeometry().size() - QSize(24, 56));
  }
  window.resize(size);
  window.show();
  if (!parser.isSet(screenshot)) {
    QTimer::singleShot(0, &window, [&window] { window.startGuiProxy(); });
  }
  if (parser.isSet(screenshot)) {
    auto save = [&] { app.exit(window.grab().save(parser.value(screenshot), "PNG") ? 0 : 1); };
    // 等首轮绘制完成再抓图；设备页若正在查询板卡，等会话空闲后再抓。
    if (open_wave || open_motors || open_appearance ||
        !window.session().busy()) {
      QTimer::singleShot(0, &window, save);
    } else {
      QObject::connect(&window.session(), &SerialSession::busyChanged, &window, [&, save](bool busy) {
        if (!busy) { QTimer::singleShot(0, &window, save); }
      });
    }
  }
  return app.exec();
}
