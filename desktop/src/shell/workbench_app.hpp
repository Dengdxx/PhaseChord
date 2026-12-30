/** @file workbench_app.hpp
 *  @brief 工作台顶层 Qt Quick 应用视图模型，统一页签、设备连接、标定试转协作与
 * GUI 代理。
 */

#pragma once

#include <QtQml/qqmlregistration.h>

#include <QColor>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPair>
#include <QSet>
#include <QSettings>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <array>
#include <atomic>
#include <functional>
#include <memory>

#include "appearance/appearance_model.hpp"
#include "cli/cli.hpp"
#include "device/can_transport.hpp"
#include "device/gui_proxy.hpp"
#include "device/serial_session.hpp"
#include "hardware_guide/guide_spin_session.hpp"
#include "hardware_guide/hardware_guide_view_model.hpp"
#include "motor_profile/motor_profile_view_model.hpp"
#include "tone/tone_view_model.hpp"
#include "wave/wave_view_model.hpp"

class QThread;
class ToneController;

/** @brief 驱动 Main.qml、DevicePage.qml 与 DeviceStatusDialog.qml
 * 的工作台核心状态控制器。 */
class WorkbenchApp final : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Provided by app")

  // 主题与子页面视图模型
  Q_PROPERTY(ThemeManager* themeManager READ themeManager CONSTANT)
  Q_PROPERTY(HardwareGuideViewModel* guide READ guide CONSTANT)
  Q_PROPERTY(ToneViewModel* tone READ tone NOTIFY pagesChanged)
  Q_PROPERTY(WaveViewModel* wave READ wave NOTIFY pagesChanged)
  Q_PROPERTY(MotorProfileViewModel* motorProfiles READ motorProfiles NOTIFY
                 pagesChanged)
  Q_PROPERTY(AppearanceEditorModel* appearanceEditor READ appearanceEditor
                 NOTIFY pagesChanged)

  // 顶栏页签与全局状态
  Q_PROPERTY(int currentTab READ currentTab NOTIFY stateChanged)
  Q_PROPERTY(QStringList tabLabels READ tabLabels CONSTANT)
  Q_PROPERTY(bool navLocked READ navLocked NOTIFY stateChanged)
  Q_PROPERTY(QString feedbackText READ feedbackText NOTIFY stateChanged)
  Q_PROPERTY(bool feedbackVisible READ feedbackVisible NOTIFY stateChanged)

  // 顶栏读数。各 *Tone 取 ok、hot、warn、danger 或空串，由 QML 映射到主题色。
  Q_PROPERTY(bool linkConnected READ linkAvailable NOTIFY stateChanged)
  Q_PROPERTY(QString linkText READ linkText NOTIFY stateChanged)
  Q_PROPERTY(QString linkTone READ linkTone NOTIFY stateChanged)
  Q_PROPERTY(QString linkFirmware READ linkFirmware NOTIFY stateChanged)
  Q_PROPERTY(bool readingsVisible READ readingsVisible NOTIFY stateChanged)
  Q_PROPERTY(QString outputText READ outputText NOTIFY stateChanged)
  Q_PROPERTY(QString outputTone READ outputTone NOTIFY stateChanged)
  Q_PROPERTY(QString busVoltageText READ busVoltageText NOTIFY stateChanged)
  Q_PROPERTY(QString protectionText READ protectionText NOTIFY stateChanged)
  Q_PROPERTY(QString protectionTone READ protectionTone NOTIFY stateChanged)
  Q_PROPERTY(QString flashText READ flashText NOTIFY stateChanged)
  Q_PROPERTY(QString flashTone READ flashTone NOTIFY stateChanged)
  Q_PROPERTY(QVariantMap flashAction READ flashAction NOTIFY stateChanged)
  Q_PROPERTY(bool canEmergencyStop READ canEmergencyStop NOTIFY stateChanged)
  Q_PROPERTY(bool toneOutputActive READ toneOutputActive NOTIFY stateChanged)

  // 提示条：同一时间只说一件事，输出未知优先，其次故障锁存，再次一般提示
  Q_PROPERTY(QString noticeTone READ noticeTone NOTIFY stateChanged)
  Q_PROPERTY(QString noticeTitle READ noticeTitle NOTIFY stateChanged)
  Q_PROPERTY(QString noticeText READ noticeText NOTIFY stateChanged)
  Q_PROPERTY(QVariantList noticeActions READ noticeActions NOTIFY stateChanged)

  // 保存与关闭对话框。saveStage 取空串、drafts 或 confirm；
  // closeStage 取空串、output 或 unsaved。
  Q_PROPERTY(QString saveStage READ saveStage NOTIFY stateChanged)
  Q_PROPERTY(int saveDraftCount READ saveDraftCount NOTIFY stateChanged)
  Q_PROPERTY(QStringList saveChanges READ saveChanges NOTIFY stateChanged)
  Q_PROPERTY(bool canConfirmSave READ canConfirmSave NOTIFY stateChanged)
  Q_PROPERTY(bool canWriteDrafts READ canWriteDrafts NOTIFY stateChanged)
  Q_PROPERTY(QString closeStage READ closeStage NOTIFY stateChanged)
  Q_PROPERTY(QString closeTitle READ closeTitle NOTIFY stateChanged)
  Q_PROPERTY(QString closeText READ closeText NOTIFY stateChanged)

  // 设备页
  Q_PROPERTY(QString deviceUid READ deviceUid NOTIFY stateChanged)
  Q_PROPERTY(QString linkDetailText READ linkDetailText NOTIFY stateChanged)
  Q_PROPERTY(QVariantMap nextStep READ nextStep NOTIFY stateChanged)
  Q_PROPERTY(QVariantList stages READ stages NOTIFY stateChanged)

  // 设备连接状态
  Q_PROPERTY(
      QString refreshButtonText READ refreshButtonText NOTIFY stateChanged)
  Q_PROPERTY(QString refreshButtonTooltip READ refreshButtonTooltip NOTIFY
                 stateChanged)
  Q_PROPERTY(bool canRefresh READ canRefresh NOTIFY stateChanged)

  Q_PROPERTY(QStringList sourceOptions READ sourceOptions CONSTANT)
  Q_PROPERTY(int sourceIndex READ sourceIndex NOTIFY stateChanged)
  Q_PROPERTY(bool sourceEnabled READ sourceEnabled NOTIFY stateChanged)

  Q_PROPERTY(QStringList portOptions READ portOptions NOTIFY stateChanged)
  Q_PROPERTY(int portIndex READ portIndex NOTIFY stateChanged)
  Q_PROPERTY(bool portEnabled READ portEnabled NOTIFY stateChanged)
  Q_PROPERTY(bool canScanPorts READ canScanPorts NOTIFY stateChanged)
  Q_PROPERTY(bool canConnectSerial READ canConnectSerial NOTIFY stateChanged)
  Q_PROPERTY(
      QString connectButtonText READ connectButtonText NOTIFY stateChanged)

  Q_PROPERTY(
      QStringList canBackendOptions READ canBackendOptions NOTIFY stateChanged)
  Q_PROPERTY(int canBackendIndex READ canBackendIndex NOTIFY stateChanged)
  Q_PROPERTY(
      bool canControlsEnabled READ canControlsEnabled NOTIFY stateChanged)
  Q_PROPERTY(
      QStringList canChannelOptions READ canChannelOptions NOTIFY stateChanged)
  Q_PROPERTY(int canChannelIndex READ canChannelIndex NOTIFY stateChanged)
  Q_PROPERTY(QString canChannelText READ canChannelText NOTIFY stateChanged)
  Q_PROPERTY(int canNode READ canNode NOTIFY stateChanged)
  Q_PROPERTY(QStringList canModeOptions READ canModeOptions CONSTANT)
  Q_PROPERTY(int canModeIndex READ canModeIndex NOTIFY stateChanged)
  Q_PROPERTY(bool canScanCan READ canScanCan NOTIFY stateChanged)
  Q_PROPERTY(bool canConnectCan READ canConnectCan NOTIFY stateChanged)
  Q_PROPERTY(
      bool canTelemetryChecked READ canTelemetryChecked NOTIFY stateChanged)
  Q_PROPERTY(
      bool canTelemetryEnabled READ canTelemetryEnabled NOTIFY stateChanged)

  // 设备状态详情弹窗
  Q_PROPERTY(bool statusDialogOpen READ statusDialogOpen WRITE
                 setStatusDialogOpen NOTIFY stateChanged)
  Q_PROPERTY(QString summaryReadyText READ summaryReadyText NOTIFY stateChanged)
  Q_PROPERTY(QString summaryAxisText READ summaryAxisText NOTIFY stateChanged)
  Q_PROPERTY(QString summaryRateText READ summaryRateText NOTIFY stateChanged)
  Q_PROPERTY(QString summaryProtectionText READ summaryProtectionText NOTIFY
                 stateChanged)
  Q_PROPERTY(bool summaryProtectionFault READ summaryProtectionFault NOTIFY
                 stateChanged)
  Q_PROPERTY(QColor summaryProtectionColor READ summaryProtectionColor NOTIFY
                 stateChanged)
  Q_PROPERTY(QVariantList readinessRows READ readinessRows NOTIFY stateChanged)
  Q_PROPERTY(int selectedReadinessRow READ selectedReadinessRow WRITE
                 setSelectedReadinessRow NOTIFY stateChanged)
  Q_PROPERTY(
      QString selectedActionTitle READ selectedActionTitle NOTIFY stateChanged)
  Q_PROPERTY(QColor selectedActionTitleColor READ selectedActionTitleColor
                 NOTIFY stateChanged)
  Q_PROPERTY(
      QString selectedActionText READ selectedActionText NOTIFY stateChanged)
  Q_PROPERTY(bool canNavigateSelectedAction READ canNavigateSelectedAction
                 NOTIFY stateChanged)
  Q_PROPERTY(QVariantList boardFields READ boardFields NOTIFY stateChanged)
  Q_PROPERTY(bool rawReadbackOpen READ rawReadbackOpen WRITE setRawReadbackOpen
                 NOTIFY stateChanged)
  Q_PROPERTY(
      QString rawReadbackText READ rawReadbackText NOTIFY rawReadbackChanged)
  Q_PROPERTY(bool canReadRam READ canReadRam NOTIFY stateChanged)
  Q_PROPERTY(
      QString readRamButtonText READ readRamButtonText NOTIFY stateChanged)
  Q_PROPERTY(QString readRamButtonTooltip READ readRamButtonTooltip NOTIFY
                 stateChanged)
  Q_PROPERTY(QString ramDetailText READ ramDetailText NOTIFY stateChanged)
  Q_PROPERTY(bool ramDetailVisible READ ramDetailVisible NOTIFY stateChanged)

 public:
  /** 左侧主导航的页面，顺序即显示顺序。标定、试转、排查三页共用
   * HardwareGuideViewModel，当前是哪一页由它决定。 */
  enum Tab {
    DeviceTab = 0,
    CalibrationTab = 1,
    SpinTab = 2,
    ToneTab = 3,
    DiagnoseTab = 4,
    WaveTab = 5,
    MotorsTab = 6,
    AppearanceTab = 7,
  };
  Q_ENUM(Tab)

  enum SourceKind {
    SerialSource = 0,
    CanSource = 1,
    SimulatedSource = 2,
  };
  Q_ENUM(SourceKind)

  /** settings 生命周期须长于本对象；motor_profiles_path
   * 为空时使用系统应用数据目录。 */
  WorkbenchApp(SerialSession::Source initial, QSettings& settings,
               QString motor_profiles_path = {}, QObject* parent = nullptr);
  ~WorkbenchApp() override;

  ThemeManager* themeManager() { return &theme_manager_; }
  HardwareGuideViewModel* guide() { return &guide_; }
  ToneViewModel* tone() { return tone_; }
  WaveViewModel* wave() { return wave_; }
  MotorProfileViewModel* motorProfiles() { return motor_profiles_; }
  AppearanceEditorModel* appearanceEditor() { return appearance_editor_; }
  SerialSession& session() { return session_; }
  guide::SpinController& spinController() { return spin_controller_; }
  ToneController* toneController() { return tone_controller_; }

  int currentTab() const { return guide_open_ ? guideTab() : current_tab_; }
  QStringList tabLabels() const;
  /** 试转或标定正在输出，只能停在当前页。 */
  bool navLocked() const;
  QString feedbackText() const { return feedback_text_; }
  bool feedbackVisible() const { return !feedback_text_.isEmpty(); }

  bool linkAvailable() const;
  QString linkText() const;
  QString linkTone() const;
  QString linkFirmware() const;
  bool readingsVisible() const;
  QString outputText() const;
  QString outputTone() const;
  /** 板卡没有母线采样，显示 RAM 中设定的 bus_voltage_v。 */
  QString busVoltageText() const;
  QString protectionText() const;
  QString protectionTone() const;
  QString flashText() const;
  QString flashTone() const;
  QVariantMap flashAction() const;
  bool canEmergencyStop() const;
  /** 音频正在发声。输出未知时不算：那时能做的是核对状态，不是停止发声。 */
  bool toneOutputActive() const {
    return tone_output_locked_ && !toneUnknown();
  }

  QString noticeTone() const;
  QString noticeTitle() const;
  QString noticeText() const;
  QVariantList noticeActions() const;

  QString saveStage() const;
  int saveDraftCount() const;
  QStringList saveChanges() const;
  bool canConfirmSave() const;
  bool canWriteDrafts() const;
  QString closeStage() const { return close_stage_; }
  QString closeTitle() const;
  QString closeText() const;

  QString deviceUid() const { return device_uid_; }
  QString linkDetailText() const;
  QVariantMap nextStep() const;
  QVariantList stages() const;

  QString refreshButtonText() const { return refresh_button_text_; }
  QString refreshButtonTooltip() const { return refresh_button_tooltip_; }
  bool canRefresh() const { return can_refresh_; }

  QStringList sourceOptions() const;
  int sourceIndex() const { return source_index_; }
  bool sourceEnabled() const { return source_enabled_; }

  QStringList portOptions() const { return port_labels_; }
  int portIndex() const { return port_index_; }
  bool portEnabled() const { return port_enabled_; }
  bool canScanPorts() const { return can_scan_ports_; }
  bool canConnectSerial() const { return can_connect_serial_; }
  QString connectButtonText() const { return connect_button_text_; }

  QStringList canBackendOptions() const { return can_backend_labels_; }
  int canBackendIndex() const { return can_backend_index_; }
  bool canControlsEnabled() const { return can_controls_enabled_; }
  QStringList canChannelOptions() const { return can_channel_labels_; }
  int canChannelIndex() const { return can_channel_index_; }
  QString canChannelText() const { return can_channel_text_; }
  int canNode() const { return can_node_; }
  QStringList canModeOptions() const;
  int canModeIndex() const { return can_mode_index_; }
  bool canScanCan() const { return can_scan_can_; }
  bool canConnectCan() const { return can_connect_can_; }
  bool canTelemetryChecked() const { return can_telemetry_checked_; }
  bool canTelemetryEnabled() const { return can_telemetry_enabled_; }

  bool statusDialogOpen() const { return status_dialog_open_; }
  void setStatusDialogOpen(bool open);
  QString summaryReadyText() const { return summary_metrics_[0]; }
  QString summaryAxisText() const { return summary_metrics_[1]; }
  QString summaryRateText() const { return summary_metrics_[2]; }
  QString summaryProtectionText() const { return summary_metrics_[3]; }
  bool summaryProtectionFault() const { return summary_protection_fault_; }
  QColor summaryProtectionColor() const { return summary_protection_color_; }
  QVariantList readinessRows() const { return readiness_rows_; }
  int selectedReadinessRow() const { return selected_readiness_row_; }
  void setSelectedReadinessRow(int row);
  QString selectedActionTitle() const { return selected_action_title_; }
  QColor selectedActionTitleColor() const {
    return selected_action_title_color_;
  }
  QString selectedActionText() const { return selected_action_text_; }
  bool canNavigateSelectedAction() const {
    return can_navigate_selected_action_;
  }
  QVariantList boardFields() const { return board_fields_; }
  bool rawReadbackOpen() const { return raw_readback_open_; }
  void setRawReadbackOpen(bool open);
  QString rawReadbackText() const { return raw_readback_text_; }
  bool canReadRam() const { return can_read_ram_; }
  QString readRamButtonText() const { return read_ram_button_text_; }
  QString readRamButtonTooltip() const { return read_ram_button_tooltip_; }
  QString ramDetailText() const { return ram_detail_text_; }
  bool ramDetailVisible() const { return !ram_detail_text_.isEmpty(); }

  // 供 QML 与命令行入口调用的操作
  Q_INVOKABLE void selectTab(int index);
  Q_INVOKABLE void selectSourceIndex(int index);
  Q_INVOKABLE void selectPortIndex(int index);
  Q_INVOKABLE void selectCustomPort(const QString& label, const QString& path);
  Q_INVOKABLE void scanPorts();
  Q_INVOKABLE void toggleSerialConnection();
  Q_INVOKABLE void selectCanBackendIndex(int index);
  Q_INVOKABLE void selectCanChannelIndex(int index);
  Q_INVOKABLE void setCanChannelText(const QString& text);
  Q_INVOKABLE void setCanNode(int node);
  Q_INVOKABLE void selectCanModeIndex(int index);
  Q_INVOKABLE void scanCanChannels();
  Q_INVOKABLE void toggleCanConnection();
  Q_INVOKABLE void setCanTelemetry(bool enabled);
  Q_INVOKABLE void requestRefresh();
  Q_INVOKABLE void openStatusDialog() { setStatusDialogOpen(true); }
  Q_INVOKABLE void navigateSelectedAction();
  /** 直接处理就绪表第 row 行：已就绪去执行页，未就绪去补条件。 */
  Q_INVOKABLE void navigateReadiness(int row);
  Q_INVOKABLE void requestReadRam();
  Q_INVOKABLE void exportRamBackupUrl(const QUrl& url);
  Q_INVOKABLE void exportRamBackupPath(const QString& path);
  Q_INVOKABLE void openBoardMap();
  Q_INVOKABLE bool canCloseWindow();

  /** 向当前占用连接的一方发出急停；空闲时直接对板卡急停。 */
  Q_INVOKABLE void emergencyStop();
  /** 执行提示条、顶栏或设备页给出的动作，id 取自对应的 *Actions 数据。 */
  Q_INVOKABLE void runShellAction(const QString& id);
  Q_INVOKABLE void dismissSave();
  Q_INVOKABLE void dropDrafts();
  Q_INVOKABLE void writeDrafts();
  Q_INVOKABLE void confirmSave();
  Q_INVOKABLE void dismissClose();
  /** 关闭对话框的主动作：输出中则停机后关闭，未保存则直接关闭。 */
  Q_INVOKABLE void confirmClose();
  /** 未保存时先走保存流程，存好后再由用户关闭。 */
  Q_INVOKABLE void saveBeforeClose();

  // 命令行参数导航与本地 IPC 代理入口
  bool startGuiProxy(const QString& serverName = {});
  QString guiProxyServerName() const;
  bool showWaves(const QString& baseline, const QString& candidate);
  bool showHardwareGuide(bool screenshot);
  void showMotorProfiles();
  void showAppearance();
  void showTone();

 signals:
  void stateChanged();
  void pagesChanged();
  void rawReadbackChanged();
  void closeWindowRequested();

 private:
  struct ConnectionTarget {
    SerialSession::Source source = SerialSession::Source::Serial;
    QString port;
    device::CanEndpoint can;

    bool isReal() const {
      return source == SerialSession::Source::Serial ||
             source == SerialSession::Source::Can;
    }
    QString linkIdentity() const {
      if (source == SerialSession::Source::Can) return can.displayName();
      return source == SerialSession::Source::Serial ? port : QString{};
    }
  };

  enum class ParameterOperation { None, Read, SpinWrite, CalibrationWrite };

  struct UnconfirmedCalibration {
    ConnectionTarget target;
    QString warning;
  };

  enum class ReadinessTone { Unknown, Ready, Pending };

  void initGuideConnections();
  void initSpinConnections();
  void initDeviceConnections();

  /** 当前占用输出的一方。读写参数、保存和清故障不算输出。 */
  enum class OutputOwner { None, Spin, Calibration, Tone };

  int guideTab() const;
  OutputOwner outputOwner() const;
  bool heldByOutput(int target);
  void stopOutput();
  void openGuide();
  void handleGuideStateChanged();
  void setNote(const QString& text, const QString& action_label = {},
               const QString& action_id = {});
  QString connectionName() const;
  bool faultLatched() const;
  QVariantMap calibrationStep(int index) const;
  void openSaveDialog();
  void finishPendingClose();

  void completeSelectTab(int index);
  void ensureTonePage();
  void ensureWavePage();
  void ensureMotorProfilePage();
  void ensureAppearancePage();
  void refreshToneParameters(bool force = false);

  void ensureCanBackendsLoaded();
  void applyScannedPorts(quint64 gen,
                         const QList<QPair<QString, QString>>& found);
  void applyScannedCanChannels(quint64 gen,
                               const QList<device::CanChannelInfo>& channels);
  QString currentPortValue() const;
  QString currentCanBackend() const;
  QString currentCanChannel() const;
  device::CanEndpoint currentCanEndpoint() const;
  bool hasCanTarget() const { return currentCanEndpoint().valid(); }
  ConnectionTarget currentTarget() const;
  SerialSession::Source currentSource() const;
  static void openTarget(bench::Console& console,
                         const ConnectionTarget& target);
  static guide::SpinController::ConsoleFactory makeSpinConsoleFactory(
      const ConnectionTarget& target);
  bool reopenSession(const ConnectionTarget& target);
  void selectSource();
  void refresh();
  bool parameterWriteActive() const;
  void readSpinParameters();
  void writeParameters(const QJsonObject& values, ParameterOperation origin);
  bool spinRunning() const;

  void showFeedback(const QString& message);
  void updateFeedback();
  bool calibrationOutputUnknown() const;
  bool outputUnknown() const;
  /** 音频输出未知。它由音频控制器自行核对，所以不并入 outputUnknown()。 */
  bool toneUnknown() const;
  bool anyOutputUnknown() const { return outputUnknown() || toneUnknown(); }
  QString calibrationSaveKey(const QString& uid) const;
  void recordCalibrationSave(const QString& uid, const QJsonObject& saved);

  void startCalibration(const ConnectionTarget& target, const QString& task,
                        const QString& action, const QJsonObject& expected);
  void readRam(const QString& path);
  void cancelWorker();
  void updateButtons();

  device::GuiProxyStatus proxyStatus() const;
  void executeProxyCommand(const QString& command, int timeoutMs,
                           device::GuiProxyReplyCallback done);
  void triggerProxyEmergencyStopAsync(
      std::function<void(bool ok, const QString& error)> done);
  bool triggerProxyEmergencyStop(QString* error);

  void resetDisplay();
  void setReadiness(int row, const QString& text, const QString& reason,
                    ReadinessTone tone);
  void rebuildReadinessRows();
  void rebuildBoardFields();
  void showSelectedAction();
  void showInfo(const QJsonObject& object);
  void showStatus(const QJsonObject& reply);
  void showCanTelemetry(const QJsonObject& object);
  void paintFaultState();
  void updateRawDeviceReadback();
  void publishDeviceReadback();
  void queueDeviceReadback();
  void showReadiness(const QString& action, const QJsonObject& object);

  QSettings& settings_;
  QString motor_profiles_path_;
  ThemeManager theme_manager_;
  SerialSession session_;
  HardwareGuideViewModel guide_;
  ToneController* tone_controller_ = nullptr;
  ToneViewModel* tone_ = nullptr;
  WaveViewModel* wave_ = nullptr;
  MotorProfileViewModel* motor_profiles_ = nullptr;
  AppearanceEditorModel* appearance_editor_ = nullptr;

  int current_tab_ = DeviceTab;
  bool guide_open_ = false;
  bool tone_output_locked_ = false;
  bool tone_holds_link_ = false;
  bool tone_parameters_pending_ = false;

  QTimer read_progress_timer_;
  QThread* worker_ = nullptr;
  std::shared_ptr<std::atomic_bool> cancel_;
  std::shared_ptr<bench::EmergencyStopRequest> worker_emergency_stop_;
  bool waves_loaded_ = false;
  bool can_backends_loaded_ = false;
  bool port_scan_in_flight_ = false;
  bool can_scan_in_flight_ = false;
  quint64 port_scan_gen_ = 0;
  quint64 can_scan_gen_ = 0;
  QString port_scan_selected_;
  QString can_scan_selected_;

  QJsonObject hints_;
  QJsonObject info_reply_;
  QJsonObject status_reply_;
  QJsonObject status_raw_reply_;
  QString device_uid_;
  bool status_refresh_active_ = false;
  bool device_readback_pending_ = false;
  QJsonObject readiness_replies_;

  int source_index_ = 0;
  bool source_enabled_ = true;
  QStringList port_labels_;
  QStringList port_values_;
  int port_index_ = 0;
  bool port_enabled_ = true;
  bool can_scan_ports_ = true;
  bool can_connect_serial_ = false;
  QString connect_button_text_;

  QStringList can_backend_labels_;
  QStringList can_backend_values_;
  int can_backend_index_ = 0;
  bool can_controls_enabled_ = true;
  QStringList can_channel_labels_;
  QStringList can_channel_values_;
  int can_channel_index_ = -1;
  QString can_channel_text_;
  int can_node_ = 1;
  int can_mode_index_ = 0;
  bool can_scan_can_ = true;
  bool can_connect_can_ = false;
  bool can_telemetry_checked_ = false;
  bool can_telemetry_enabled_ = false;

  QString note_action_label_;
  QString note_action_id_;
  bool powered_off_ = false;
  bool save_open_ = false;
  QString close_stage_;
  bool close_after_stop_ = false;
  bool discard_unsaved_ = false;
  // 保存过、还没断电重启核对的板卡 UID。
  QSet<QString> verify_pending_;
  QString worker_action_;
  bool spin_ran_ = false;

  QString refresh_button_text_;
  QString refresh_button_tooltip_;
  bool can_refresh_ = false;
  QString feedback_message_;
  QString feedback_text_;
  QHash<QString, UnconfirmedCalibration> unconfirmed_calibrations_;

  bool status_dialog_open_ = false;
  bool raw_readback_open_ = false;
  QString raw_readback_text_;
  bool can_read_ram_ = false;
  QString read_ram_button_text_;
  QString read_ram_button_tooltip_;
  QString ram_detail_snapshot_;
  QString ram_detail_text_;

  std::array<QString, 4> summary_metrics_;
  bool summary_protection_fault_ = false;
  QColor summary_protection_color_;
  std::array<QString, 5> field_values_;
  QVariantList board_fields_;
  std::array<QString, 7> readiness_statuses_;
  std::array<QString, 7> reasons_;
  std::array<ReadinessTone, 7> readiness_tones_{};
  QVariantList readiness_rows_;
  int selected_readiness_row_ = 0;
  QString selected_action_title_;
  QColor selected_action_title_color_;
  QString selected_action_text_;
  bool can_navigate_selected_action_ = false;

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
