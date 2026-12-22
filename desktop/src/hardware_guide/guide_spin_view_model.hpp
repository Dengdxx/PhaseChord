/** @file guide_spin_view_model.hpp
 *  @brief 电机试转工作台的 QML 视图模型，承载三档模式控制、停机态 RAM
 * 调参、阻抗/参考发生器预检与 64 点分块实时示波缓存。
 */

#pragma once

#include <QtQml/qqmlregistration.h>

#include <QColor>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <array>
#include <memory>

#include "hardware_guide/guide_ref_curve.hpp"
#include "hardware_guide/guide_spin_session.hpp"
#include "wave/gpu_wave_plot_item.hpp"

class AppearanceTheme;

/** @brief 驱动 GuideSpinView.qml 与 SpinBenchDialog.qml
 * 的状态及实时波形控制器。 */
class GuideSpinViewModel final : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Provided by app")

  // 嵌入式三轨示波控制器
  Q_PROPERTY(WavePlotController* scopePlot READ scopePlot CONSTANT)

  // 静态规格表（供 Repeater 稳定复用）
  Q_PROPERTY(QVariantList benchSpecs READ benchSpecs CONSTANT)
  Q_PROPERTY(QVariantList innerSpecs READ innerSpecs CONSTANT)
  Q_PROPERTY(QVariantList singleSpecs READ singleSpecs CONSTANT)
  Q_PROPERTY(QVariantList cascadeSpecs READ cascadeSpecs CONSTANT)
  Q_PROPERTY(QVariantList sharedOuterSpecs READ sharedOuterSpecs CONSTANT)
  Q_PROPERTY(QVariantList impFieldSpecs READ impFieldSpecs CONSTANT)
  Q_PROPERTY(QVariantList impPresets READ impPresets CONSTANT)

  // 模式、视图与锁状态
  Q_PROPERTY(int mode READ mode NOTIFY stateChanged)
  Q_PROPERTY(QString modeTagText READ modeTagText NOTIFY stateChanged)
  Q_PROPERTY(int targetStackIndex READ targetStackIndex NOTIFY stateChanged)
  Q_PROPERTY(int outerView READ outerView NOTIFY stateChanged)
  Q_PROPERTY(bool supportsCascade READ supportsCascade NOTIFY stateChanged)
  Q_PROPERTY(bool deviceCascade READ deviceCascade NOTIFY stateChanged)
  Q_PROPERTY(int outerCmd READ outerCmd NOTIFY stateChanged)
  Q_PROPERTY(int excitation READ excitation NOTIFY stateChanged)
  Q_PROPERTY(bool isCurveMode READ isCurveMode NOTIFY stateChanged)
  Q_PROPERTY(bool isImpedanceView READ isImpedanceView NOTIFY stateChanged)
  Q_PROPERTY(bool controlsLocked READ controlsLocked NOTIFY stateChanged)
  Q_PROPERTY(bool targetLocked READ targetLocked NOTIFY stateChanged)
  Q_PROPERTY(bool canSwitchOuterCmd READ canSwitchOuterCmd NOTIFY stateChanged)

  // 就绪阻断/状态横幅
  Q_PROPERTY(bool bannerVisible READ bannerVisible NOTIFY stateChanged)
  Q_PROPERTY(QString bannerTone READ bannerTone NOTIFY stateChanged)
  Q_PROPERTY(QString bannerText READ bannerText NOTIFY stateChanged)
  Q_PROPERTY(
      QString bannerActionLabel READ bannerActionLabel NOTIFY stateChanged)
  Q_PROPERTY(
      bool bannerActionEnabled READ bannerActionEnabled NOTIFY stateChanged)

  // 开环给定
  Q_PROPERTY(double olVoltage READ olVoltage NOTIFY targetUiChanged)
  Q_PROPERTY(double olVoltageMax READ olVoltageMax NOTIFY targetUiChanged)
  Q_PROPERTY(QVariantList olVoltagePresetStates READ olVoltagePresetStates
                 NOTIFY olVoltagePresetsChanged)
  Q_PROPERTY(int olDir READ olDir NOTIFY targetUiChanged)
  Q_PROPERTY(QString olDirText READ olDirText NOTIFY targetUiChanged)
  Q_PROPERTY(int olUnit READ olUnit NOTIFY targetUiChanged)
  Q_PROPERTY(double olSpeedDisplay READ olSpeedDisplay NOTIFY targetUiChanged)
  Q_PROPERTY(double olSpeedMin READ olSpeedMin NOTIFY targetUiChanged)
  Q_PROPERTY(double olSpeedMax READ olSpeedMax NOTIFY targetUiChanged)
  Q_PROPERTY(double olSpeedStep READ olSpeedStep NOTIFY targetUiChanged)
  Q_PROPERTY(
      QString olSpeedUnitText READ olSpeedUnitText NOTIFY targetUiChanged)
  Q_PROPERTY(QString olEquivText READ olEquivText NOTIFY targetUiChanged)

  // 电流给定
  Q_PROPERTY(double iqTarget READ iqTarget NOTIFY targetUiChanged)
  Q_PROPERTY(double iqLimitMax READ iqLimitMax NOTIFY targetUiChanged)
  Q_PROPERTY(QString iqMinLabel READ iqMinLabel NOTIFY targetUiChanged)
  Q_PROPERTY(QString iqMaxLabel READ iqMaxLabel NOTIFY targetUiChanged)
  Q_PROPERTY(
      QVariantList iqPresetStates READ iqPresetStates NOTIFY iqPresetsChanged)

  // 外环位移 / 定速 / 激励曲线给定
  Q_PROPERTY(double posMove READ posMove NOTIFY targetUiChanged)
  Q_PROPERTY(bool sendMoveVisible READ sendMoveVisible NOTIFY targetUiChanged)
  Q_PROPERTY(bool sendMoveEnabled READ sendMoveEnabled NOTIFY targetUiChanged)
  Q_PROPERTY(int velUnit READ velUnit NOTIFY targetUiChanged)
  Q_PROPERTY(int velDir READ velDir NOTIFY targetUiChanged)
  Q_PROPERTY(QString velDirText READ velDirText NOTIFY targetUiChanged)
  Q_PROPERTY(double velSpeedDisplay READ velSpeedDisplay NOTIFY targetUiChanged)
  Q_PROPERTY(double velSpeedMin READ velSpeedMin NOTIFY targetUiChanged)
  Q_PROPERTY(double velSpeedMax READ velSpeedMax NOTIFY targetUiChanged)
  Q_PROPERTY(double velSpeedStep READ velSpeedStep NOTIFY targetUiChanged)
  Q_PROPERTY(QString velUnitText READ velUnitText NOTIFY targetUiChanged)
  Q_PROPERTY(QString velEquivText READ velEquivText NOTIFY targetUiChanged)

  Q_PROPERTY(bool refFeedforward READ refFeedforward NOTIFY targetUiChanged)
  Q_PROPERTY(bool refFfEnabled READ refFfEnabled NOTIFY targetUiChanged)
  Q_PROPERTY(QString refPresetId READ refPresetId NOTIFY targetUiChanged)
  Q_PROPERTY(
      QVariantList refPresetList READ refPresetList NOTIFY refPresetsChanged)
  Q_PROPERTY(
      bool refSummaryVisible READ refSummaryVisible NOTIFY targetUiChanged)
  Q_PROPERTY(QString refPeakVelText READ refPeakVelText NOTIFY targetUiChanged)
  Q_PROPERTY(QString refPeakAccText READ refPeakAccText NOTIFY targetUiChanged)
  Q_PROPERTY(QString refWireText READ refWireText NOTIFY targetUiChanged)
  Q_PROPERTY(
      QString refWirePeaksText READ refWirePeaksText NOTIFY targetUiChanged)
  Q_PROPERTY(
      bool refWirePeaksVisible READ refWirePeaksVisible NOTIFY targetUiChanged)
  Q_PROPERTY(
      QString refWirePillText READ refWirePillText NOTIFY targetUiChanged)
  Q_PROPERTY(
      QString refWirePillTone READ refWirePillTone NOTIFY targetUiChanged)
  Q_PROPERTY(
      QString refWirePillTooltip READ refWirePillTooltip NOTIFY targetUiChanged)

  // 阻抗给定与预检
  Q_PROPERTY(QString impPresetId READ impPresetId NOTIFY targetUiChanged)
  Q_PROPERTY(bool impAlignEnabled READ impAlignEnabled NOTIFY targetUiChanged)
  Q_PROPERTY(bool impPokeVisible READ impPokeVisible NOTIFY targetUiChanged)
  Q_PROPERTY(bool impPokeEnabled READ impPokeEnabled NOTIFY targetUiChanged)
  Q_PROPERTY(
      QString impPredTorqueText READ impPredTorqueText NOTIFY targetUiChanged)
  Q_PROPERTY(QString impPredIqText READ impPredIqText NOTIFY targetUiChanged)
  Q_PROPERTY(
      QString impWireProtoText READ impWireProtoText NOTIFY targetUiChanged)
  Q_PROPERTY(QString impWireText READ impWireText NOTIFY targetUiChanged)
  Q_PROPERTY(
      QString impWirePillText READ impWirePillText NOTIFY targetUiChanged)
  Q_PROPERTY(
      QString impWirePillTone READ impWirePillTone NOTIFY targetUiChanged)
  Q_PROPERTY(int impRenewHz READ impRenewHz NOTIFY targetUiChanged)

  // 共享时长 / 激励栏
  Q_PROPERTY(bool durRowVisible READ durRowVisible NOTIFY stateChanged)
  Q_PROPERTY(int durationMode READ durationMode NOTIFY stateChanged)
  Q_PROPERTY(double durationSec READ durationSec NOTIFY stateChanged)
  Q_PROPERTY(QString stepPeriodText READ stepPeriodText NOTIFY stateChanged)
  Q_PROPERTY(bool sharedStepPeriodVisible READ sharedStepPeriodVisible NOTIFY
                 stateChanged)
  Q_PROPERTY(bool outerStepPeriodVisible READ outerStepPeriodVisible NOTIFY
                 stateChanged)
  Q_PROPERTY(bool showSharedExcite READ showSharedExcite NOTIFY stateChanged)

  // 停机态参数账本与弹窗状态
  Q_PROPERTY(QString paramsTitle READ paramsTitle NOTIFY paramsUiChanged)
  Q_PROPERTY(QString paramsSyncText READ paramsSyncText NOTIFY paramsUiChanged)
  Q_PROPERTY(
      bool paramsSyncAttention READ paramsSyncAttention NOTIFY paramsUiChanged)
  Q_PROPERTY(
      QString paramsSyncTooltip READ paramsSyncTooltip NOTIFY paramsUiChanged)
  Q_PROPERTY(QString dialogSyncText READ dialogSyncText NOTIFY paramsUiChanged)
  Q_PROPERTY(
      bool dialogSyncAttention READ dialogSyncAttention NOTIFY paramsUiChanged)
  Q_PROPERTY(
      QString dialogSyncTooltip READ dialogSyncTooltip NOTIFY paramsUiChanged)
  Q_PROPERTY(QString dialogNoteText READ dialogNoteText NOTIFY paramsUiChanged)
  Q_PROPERTY(bool canEditRam READ canEditRam NOTIFY paramsUiChanged)
  Q_PROPERTY(bool canApplyParams READ canApplyParams NOTIFY paramsUiChanged)
  Q_PROPERTY(bool canApplyBench READ canApplyBench NOTIFY paramsUiChanged)
  Q_PROPERTY(bool canResetParams READ canResetParams NOTIFY paramsUiChanged)
  Q_PROPERTY(bool canSaveFlash READ canSaveFlash NOTIFY paramsUiChanged)
  Q_PROPERTY(
      QString saveFlashTooltip READ saveFlashTooltip NOTIFY paramsUiChanged)
  Q_PROPERTY(bool velDirectActive READ velDirectActive NOTIFY paramsUiChanged)
  Q_PROPERTY(bool cascadeVisible READ cascadeVisible NOTIFY paramsUiChanged)
  Q_PROPERTY(bool singleVisible READ singleVisible NOTIFY paramsUiChanged)
  Q_PROPERTY(
      bool sharedOuterVisible READ sharedOuterVisible NOTIFY paramsUiChanged)
  Q_PROPERTY(
      QString readonlyRampText READ readonlyRampText NOTIFY paramsUiChanged)
  Q_PROPERTY(QString readonlyWatchdogText READ readonlyWatchdogText NOTIFY
                 paramsUiChanged)
  Q_PROPERTY(
      QString benchSummaryText READ benchSummaryText NOTIFY paramsUiChanged)
  Q_PROPERTY(bool benchDialogOpen READ benchDialogOpen WRITE setBenchDialogOpen
                 NOTIFY paramsUiChanged)
  Q_PROPERTY(bool saveFlashConfirmOpen READ saveFlashConfirmOpen NOTIFY
                 paramsUiChanged)

  // 安全确认与启停
  Q_PROPERTY(bool confirmChecked READ confirmChecked NOTIFY stateChanged)
  Q_PROPERTY(bool confirmEnabled READ confirmEnabled NOTIFY stateChanged)
  Q_PROPERTY(bool canStart READ canStart NOTIFY stateChanged)
  Q_PROPERTY(bool canStop READ canStop NOTIFY stateChanged)
  Q_PROPERTY(bool canEstop READ canEstop NOTIFY stateChanged)

  // 右侧示波控制与图例配色
  Q_PROPERTY(double scopeWindowSec READ scopeWindowSec NOTIFY scopeUiChanged)
  Q_PROPERTY(int streamRateHz READ streamRateHz NOTIFY scopeUiChanged)
  Q_PROPERTY(
      bool canEditStreamRate READ canEditStreamRate NOTIFY scopeUiChanged)
  Q_PROPERTY(
      QString streamRateTooltip READ streamRateTooltip NOTIFY scopeUiChanged)
  Q_PROPERTY(bool showRefTraces READ showRefTraces NOTIFY scopeUiChanged)
  Q_PROPERTY(bool scopeFrozen READ scopeFrozen NOTIFY scopeUiChanged)
  Q_PROPERTY(bool canFreeze READ canFreeze NOTIFY scopeUiChanged)
  Q_PROPERTY(bool canClearScope READ canClearScope NOTIFY scopeUiChanged)
  Q_PROPERTY(
      bool canResetScopeView READ canResetScopeView NOTIFY scopeUiChanged)
  Q_PROPERTY(bool canExportScope READ canExportScope NOTIFY scopeUiChanged)
  Q_PROPERTY(bool showErrorTrack READ showErrorTrack NOTIFY scopeUiChanged)
  Q_PROPERTY(
      bool showCurveMetricsBar READ showCurveMetricsBar NOTIFY scopeUiChanged)
  Q_PROPERTY(
      bool showImpFeedbackBar READ showImpFeedbackBar NOTIFY scopeUiChanged)
  Q_PROPERTY(bool showOfflineHint READ showOfflineHint NOTIFY scopeUiChanged)
  Q_PROPERTY(bool showErrLegend READ showErrLegend NOTIFY scopeUiChanged)
  Q_PROPERTY(QColor legendColor0 READ legendColor0 NOTIFY scopeUiChanged)
  Q_PROPERTY(QColor legendColor1 READ legendColor1 NOTIFY scopeUiChanged)
  Q_PROPERTY(QColor legendColor2 READ legendColor2 NOTIFY scopeUiChanged)
  Q_PROPERTY(QColor legendColor3 READ legendColor3 NOTIFY scopeUiChanged)
  Q_PROPERTY(QColor legendColor4 READ legendColor4 NOTIFY scopeUiChanged)

  // 高频遥测（仅发 telemetryChanged，避免触发布局和编辑器重载）
  Q_PROPERTY(QString kpiVal0 READ kpiVal0 NOTIFY telemetryChanged)
  Q_PROPERTY(QString kpiSub0 READ kpiSub0 NOTIFY telemetryChanged)
  Q_PROPERTY(QString kpiVal1 READ kpiVal1 NOTIFY telemetryChanged)
  Q_PROPERTY(QString kpiSub1 READ kpiSub1 NOTIFY telemetryChanged)
  Q_PROPERTY(QString kpiVal2 READ kpiVal2 NOTIFY telemetryChanged)
  Q_PROPERTY(QString kpiSub2 READ kpiSub2 NOTIFY telemetryChanged)
  Q_PROPERTY(QString kpiVal3 READ kpiVal3 NOTIFY telemetryChanged)
  Q_PROPERTY(QString kpiSub3 READ kpiSub3 NOTIFY telemetryChanged)
  Q_PROPERTY(double iqMeterRatio READ iqMeterRatio NOTIFY telemetryChanged)
  Q_PROPERTY(QString iqMeterText READ iqMeterText NOTIFY telemetryChanged)
  Q_PROPERTY(QString iqMeterLevel READ iqMeterLevel NOTIFY telemetryChanged)
  Q_PROPERTY(QString auxMeterLabel READ auxMeterLabel NOTIFY telemetryChanged)
  Q_PROPERTY(double auxMeterRatio READ auxMeterRatio NOTIFY telemetryChanged)
  Q_PROPERTY(QString auxMeterText READ auxMeterText NOTIFY telemetryChanged)
  Q_PROPERTY(QString auxMeterLevel READ auxMeterLevel NOTIFY telemetryChanged)
  Q_PROPERTY(
      double runProgressRatio READ runProgressRatio NOTIFY telemetryChanged)
  Q_PROPERTY(
      bool runProgressVisible READ runProgressVisible NOTIFY telemetryChanged)
  Q_PROPERTY(bool liveDotActive READ liveDotActive NOTIFY telemetryChanged)
  Q_PROPERTY(QColor liveDotColor READ liveDotColor NOTIFY stateChanged)
  Q_PROPERTY(QString scopeTitle READ scopeTitle NOTIFY telemetryChanged)
  Q_PROPERTY(
      QString scopeSampleText READ scopeSampleText NOTIFY telemetryChanged)
  Q_PROPERTY(QString progressText READ progressText NOTIFY telemetryChanged)
  Q_PROPERTY(QString limitMetaText READ limitMetaText NOTIFY telemetryChanged)
  Q_PROPERTY(QString axisMetaText READ axisMetaText NOTIFY telemetryChanged)
  Q_PROPERTY(QString busIdMetaText READ busIdMetaText NOTIFY telemetryChanged)
  Q_PROPERTY(
      QString protectMetaText READ protectMetaText NOTIFY telemetryChanged)
  Q_PROPERTY(QString linkMetaText READ linkMetaText NOTIFY telemetryChanged)
  Q_PROPERTY(
      QString impWatchdogText READ impWatchdogText NOTIFY telemetryChanged)
  Q_PROPERTY(QString impFbTransport READ impFbTransport NOTIFY telemetryChanged)
  Q_PROPERTY(
      QString impFbAcceptText READ impFbAcceptText NOTIFY telemetryChanged)
  Q_PROPERTY(
      QString impFbAcceptTone READ impFbAcceptTone NOTIFY telemetryChanged)
  Q_PROPERTY(QString impFbQText READ impFbQText NOTIFY telemetryChanged)
  Q_PROPERTY(QString impFbQTone READ impFbQTone NOTIFY telemetryChanged)
  Q_PROPERTY(QString impFbWText READ impFbWText NOTIFY telemetryChanged)
  Q_PROPERTY(QString impFbWTone READ impFbWTone NOTIFY telemetryChanged)
  Q_PROPERTY(QString impFbIqText READ impFbIqText NOTIFY telemetryChanged)
  Q_PROPERTY(QString impFbIqTone READ impFbIqTone NOTIFY telemetryChanged)
  Q_PROPERTY(
      QString impFbTorqueText READ impFbTorqueText NOTIFY telemetryChanged)
  Q_PROPERTY(QString refTagText READ refTagText NOTIFY telemetryChanged)
  Q_PROPERTY(QString refPeakText READ refPeakText NOTIFY telemetryChanged)
  Q_PROPERTY(QString refRmsText READ refRmsText NOTIFY telemetryChanged)
  Q_PROPERTY(QString refLagText READ refLagText NOTIFY telemetryChanged)
  Q_PROPERTY(QString refAmpText READ refAmpText NOTIFY telemetryChanged)
  Q_PROPERTY(bool refSatVisible READ refSatVisible NOTIFY telemetryChanged)
  Q_PROPERTY(bool refIsSine READ refIsSine NOTIFY telemetryChanged)

 public:
  enum ModeKind {
    OpenLoopMode = 0,
    CurrentMode = 1,
    OuterMode = 2,
  };
  Q_ENUM(ModeKind)

  enum OuterViewKind {
    CascadeView = 0,
    SingleView = 1,
    ImpedanceView = 2,
  };
  Q_ENUM(OuterViewKind)

  enum OuterCmdKind {
    PositionCmd = 0,
    VelocityCmd = 1,
  };
  Q_ENUM(OuterCmdKind)

  enum SpeedUnitKind {
    RpsUnit = 0,
    RpmUnit = 1,
    ElecHzUnit = 2,
  };
  Q_ENUM(SpeedUnitKind)

  enum ExcitationKind {
    ConstantExcitation = 0,
    StepExcitation = 1,
    SineExcitation = 2,
    TriangleExcitation = 3,
    ChirpExcitation = 4,
  };
  Q_ENUM(ExcitationKind)

  enum DurationModeKind {
    TimedDuration = 0,
    ContinuousDuration = 1,
  };
  Q_ENUM(DurationModeKind)

  /** @brief 试转内存遥测 CSV 导出的结果与元数据。 */
  struct ScopeExportResult {
    bool ok = false;
    QString path;
    QString label;
    int samples = 0;
    double durationSec = 0.0;
    int sampleRateHz = 0;
    bool frozen = false;
    QString error;
  };

  explicit GuideSpinViewModel(QObject* parent = nullptr);
  ~GuideSpinViewModel() override;

  WavePlotController* scopePlot() { return &scope_plot_; }

  QVariantList benchSpecs() const { return bench_specs_; }
  QVariantList innerSpecs() const { return inner_specs_; }
  QVariantList singleSpecs() const { return single_specs_; }
  QVariantList cascadeSpecs() const { return cascade_specs_; }
  QVariantList sharedOuterSpecs() const { return shared_outer_specs_; }
  QVariantList impFieldSpecs() const { return imp_field_specs_; }
  QVariantList impPresets() const { return imp_presets_; }

  int mode() const { return static_cast<int>(mode_); }
  QString modeTagText() const;
  int targetStackIndex() const { return isImpedanceView() ? 3 : mode(); }
  int outerView() const { return static_cast<int>(effectiveOuterView()); }
  bool supportsCascade() const;
  bool deviceCascade() const;
  int outerCmd() const { return static_cast<int>(outer_cmd_); }
  int excitation() const;
  bool isCurveMode() const { return isCurveModeActive(); }
  bool isImpedanceView() const;
  bool controlsLocked() const;
  bool targetLocked() const;
  bool canSwitchOuterCmd() const;

  bool bannerVisible() const { return !banner_text_.isEmpty(); }
  QString bannerTone() const { return banner_tone_; }
  QString bannerText() const { return banner_text_; }
  QString bannerActionLabel() const { return banner_action_label_; }
  bool bannerActionEnabled() const { return banner_action_enabled_; }

  double olVoltage() const { return ol_voltage_; }
  double olVoltageMax() const { return ol_voltage_max_; }
  QVariantList olVoltagePresetStates() const {
    return ol_voltage_preset_states_;
  }
  int olDir() const { return ol_dir_; }
  QString olDirText() const {
    return ol_dir_ > 0 ? QStringLiteral("正转") : QStringLiteral("反转");
  }
  int olUnit() const { return static_cast<int>(ol_unit_); }
  double olSpeedDisplay() const { return ol_speed_display_; }
  double olSpeedMin() const { return ol_speed_min_; }
  double olSpeedMax() const { return ol_speed_max_; }
  double olSpeedStep() const { return ol_speed_step_; }
  QString olSpeedUnitText() const { return ol_speed_unit_text_; }
  QString olEquivText() const { return ol_equiv_text_; }

  double iqTarget() const { return iq_target_; }
  double iqLimitMax() const { return iq_limit_max_; }
  QString iqMinLabel() const { return iq_min_label_; }
  QString iqMaxLabel() const { return iq_max_label_; }
  QVariantList iqPresetStates() const { return iq_preset_states_; }

  double posMove() const { return pos_move_; }
  bool sendMoveVisible() const;
  bool sendMoveEnabled() const { return sendMoveVisible(); }
  int velUnit() const { return static_cast<int>(vel_unit_); }
  int velDir() const { return vel_dir_; }
  QString velDirText() const {
    return vel_dir_ > 0 ? QStringLiteral("正转") : QStringLiteral("反转");
  }
  double velSpeedDisplay() const { return vel_speed_display_; }
  double velSpeedMin() const { return vel_speed_min_; }
  double velSpeedMax() const { return vel_speed_max_; }
  double velSpeedStep() const { return vel_speed_step_; }
  QString velUnitText() const { return vel_unit_text_; }
  QString velEquivText() const { return vel_equiv_text_; }

  bool refFeedforward() const { return ref_curve_.feedforward; }
  bool refFfEnabled() const;
  QString refPresetId() const { return ref_preset_id_; }
  QVariantList refPresetList() const { return ref_preset_list_; }
  bool refSummaryVisible() const { return ref_summary_visible_; }
  QString refPeakVelText() const { return ref_peak_vel_text_; }
  QString refPeakAccText() const { return ref_peak_acc_text_; }
  QString refWireText() const { return ref_wire_text_; }
  QString refWirePeaksText() const { return ref_wire_peaks_text_; }
  bool refWirePeaksVisible() const { return !ref_summary_visible_; }
  QString refWirePillText() const { return ref_wire_pill_text_; }
  QString refWirePillTone() const { return ref_wire_pill_tone_; }
  QString refWirePillTooltip() const { return ref_wire_pill_tooltip_; }

  QString impPresetId() const { return imp_preset_id_; }
  bool impAlignEnabled() const { return !targetLocked(); }
  bool impPokeVisible() const { return isImpedanceView() && is_simulation_; }
  bool impPokeEnabled() const;
  QString impPredTorqueText() const { return imp_pred_torque_text_; }
  QString impPredIqText() const { return imp_pred_iq_text_; }
  QString impWireProtoText() const { return imp_wire_proto_text_; }
  QString impWireText() const { return imp_wire_text_; }
  QString impWirePillText() const { return imp_wire_pill_text_; }
  QString impWirePillTone() const { return imp_wire_pill_tone_; }
  int impRenewHz() const { return imp_renew_hz_; }

  bool durRowVisible() const { return !isImpedanceView(); }
  int durationMode() const { return static_cast<int>(duration_mode_); }
  double durationSec() const { return duration_sec_; }
  QString stepPeriodText() const;
  bool sharedStepPeriodVisible() const;
  bool outerStepPeriodVisible() const;
  bool showSharedExcite() const { return mode_ != guide::SpinMode::Outer; }

  QString paramsTitle() const { return params_title_; }
  QString paramsSyncText() const { return params_sync_text_; }
  bool paramsSyncAttention() const { return params_sync_attention_; }
  QString paramsSyncTooltip() const { return params_sync_tooltip_; }
  QString dialogSyncText() const { return dialog_sync_text_; }
  bool dialogSyncAttention() const { return dialog_sync_attention_; }
  QString dialogSyncTooltip() const { return dialog_sync_tooltip_; }
  QString dialogNoteText() const { return dialog_note_text_; }
  bool canEditRam() const;
  bool canApplyParams() const { return can_apply_params_; }
  bool canApplyBench() const { return can_apply_bench_; }
  bool canResetParams() const { return canEditRam(); }
  bool canSaveFlash() const { return can_save_flash_; }
  QString saveFlashTooltip() const { return save_flash_tooltip_; }
  bool velDirectActive() const;
  bool cascadeVisible() const;
  bool singleVisible() const;
  bool sharedOuterVisible() const { return !isImpedanceView(); }
  QString readonlyRampText() const { return readonly_ramp_text_; }
  QString readonlyWatchdogText() const { return readonly_watchdog_text_; }
  QString benchSummaryText() const { return bench_summary_text_; }
  bool benchDialogOpen() const { return bench_dialog_open_; }
  void setBenchDialogOpen(bool open);
  bool saveFlashConfirmOpen() const { return save_flash_confirm_open_; }

  bool confirmChecked() const { return confirm_checked_; }
  bool confirmEnabled() const { return !controlsLocked(); }
  bool canStart() const { return can_start_; }
  bool canStop() const { return phase_ == guide::SpinPhase::Running; }
  bool canEstop() const { return can_estop_; }

  double scopeWindowSec() const { return scope_window_sec_; }
  int streamRateHz() const { return stream_rate_hz_; }
  bool canEditStreamRate() const;
  QString streamRateTooltip() const;
  bool showRefTraces() const { return show_ref_traces_; }
  bool scopeFrozen() const { return scope_frozen_; }
  bool canFreeze() const;
  bool canClearScope() const;
  bool canResetScopeView() const;
  bool canExportScope() const;
  bool showErrorTrack() const { return show_error_track_; }
  bool showCurveMetricsBar() const { return showsCurveMetricsBar(); }
  bool showImpFeedbackBar() const { return isImpedanceView(); }
  bool showOfflineHint() const { return show_offline_hint_; }
  bool showErrLegend() const { return show_err_legend_; }
  QColor legendColor0() const { return legend_colors_[0]; }
  QColor legendColor1() const { return legend_colors_[1]; }
  QColor legendColor2() const { return legend_colors_[2]; }
  QColor legendColor3() const { return legend_colors_[3]; }
  QColor legendColor4() const { return legend_colors_[4]; }

  QString kpiVal0() const { return kpi_vals_[0]; }
  QString kpiSub0() const { return kpi_subs_[0]; }
  QString kpiVal1() const { return kpi_vals_[1]; }
  QString kpiSub1() const { return kpi_subs_[1]; }
  QString kpiVal2() const { return kpi_vals_[2]; }
  QString kpiSub2() const { return kpi_subs_[2]; }
  QString kpiVal3() const { return kpi_vals_[3]; }
  QString kpiSub3() const { return kpi_subs_[3]; }
  double iqMeterRatio() const { return iq_meter_ratio_; }
  QString iqMeterText() const { return iq_meter_text_; }
  QString iqMeterLevel() const { return iq_meter_level_; }
  QString auxMeterLabel() const { return aux_meter_label_; }
  double auxMeterRatio() const { return aux_meter_ratio_; }
  QString auxMeterText() const { return aux_meter_text_; }
  QString auxMeterLevel() const { return aux_meter_level_; }
  double runProgressRatio() const { return run_progress_ratio_; }
  bool runProgressVisible() const { return run_progress_visible_; }
  bool liveDotActive() const { return isBusy() && conn_available_; }
  QColor liveDotColor() const { return live_dot_color_; }
  QString scopeTitle() const { return scope_title_; }
  QString scopeSampleText() const { return scope_sample_text_; }
  QString progressText() const { return progress_text_; }
  QString limitMetaText() const { return limit_meta_text_; }
  QString axisMetaText() const { return axis_meta_text_; }
  QString busIdMetaText() const { return bus_id_meta_text_; }
  QString protectMetaText() const { return protect_meta_text_; }
  QString linkMetaText() const { return link_meta_text_; }
  QString impWatchdogText() const { return imp_watchdog_text_; }
  QString impFbTransport() const { return imp_fb_transport_; }
  QString impFbAcceptText() const { return imp_fb_accept_text_; }
  QString impFbAcceptTone() const { return imp_fb_accept_tone_; }
  QString impFbQText() const { return imp_fb_q_text_; }
  QString impFbQTone() const { return imp_fb_q_tone_; }
  QString impFbWText() const { return imp_fb_w_text_; }
  QString impFbWTone() const { return imp_fb_w_tone_; }
  QString impFbIqText() const { return imp_fb_iq_text_; }
  QString impFbIqTone() const { return imp_fb_iq_tone_; }
  QString impFbTorqueText() const { return imp_fb_torque_text_; }
  QString refTagText() const { return ref_tag_text_; }
  QString refPeakText() const { return ref_peak_text_; }
  QString refRmsText() const { return ref_rms_text_; }
  QString refLagText() const { return ref_lag_text_; }
  QString refAmpText() const { return ref_amp_text_; }
  bool refSatVisible() const { return ref_sat_visible_; }
  bool refIsSine() const { return ref_is_sine_; }

  // QML 交互方法
  Q_INVOKABLE void setPageActive(bool active);
  Q_INVOKABLE void setMode(int mode);
  Q_INVOKABLE void setOuterView(int view);
  Q_INVOKABLE void setOuterCmd(int cmd);
  Q_INVOKABLE void setExcitation(int excite);
  Q_INVOKABLE void cycleStepPeriod();
  Q_INVOKABLE void setDurationMode(int mode);
  Q_INVOKABLE void setDurationSec(double sec);

  Q_INVOKABLE void setOlVoltage(double volts, bool from_slider);
  Q_INVOKABLE void setOlUnit(int unit);
  Q_INVOKABLE void toggleOlDir();
  Q_INVOKABLE void setOlSpeedDisplay(double val, bool from_slider);
  Q_INVOKABLE void setIqTarget(double amps, bool from_slider);
  Q_INVOKABLE void setPosMove(double turns, bool from_slider);
  Q_INVOKABLE void sendRelativeMove();
  Q_INVOKABLE void setVelUnit(int unit);
  Q_INVOKABLE void toggleVelDir();
  Q_INVOKABLE void setVelSpeedDisplay(double val, bool from_slider);

  // 参考曲线 4 个槽位状态及输入同步
  Q_INVOKABLE QVariantMap refSlotMeta(int slot) const;
  Q_INVOKABLE double refSlotValue(int slot) const;
  Q_INVOKABLE double refSlotSliderMax(int slot) const;
  Q_INVOKABLE void setRefSlotValue(int slot, double val, bool from_slider);
  Q_INVOKABLE void applyRefPreset(const QString& preset_id);
  Q_INVOKABLE void setRefFeedforward(bool on);

  // 阻抗 5 个参数与预设
  Q_INVOKABLE double impFieldValue(int index) const;
  Q_INVOKABLE QVariantMap impFieldUiState(int index) const;
  Q_INVOKABLE void setImpFieldValue(int index, double val, bool from_slider);
  Q_INVOKABLE void applyImpedancePreset(int index);
  Q_INVOKABLE void alignImpedancePosition();
  Q_INVOKABLE void triggerSimulationDisturbance();
  Q_INVOKABLE void setImpRenewHz(int hz);

  Q_INVOKABLE void commitIdlePreviewAndTarget(bool from_slider);

  // 参数编辑器账本
  Q_INVOKABLE double paramDraftValue(const QString& key) const;
  Q_INVOKABLE void setParamDraftValue(const QString& key, double val);
  Q_INVOKABLE bool paramCellDisabled(const QString& key) const;
  Q_INVOKABLE bool feedforwardEnabled(int idx) const;
  Q_INVOKABLE void setFeedforwardEnabled(int idx, bool enabled);
  Q_INVOKABLE void resetActiveParams();
  Q_INVOKABLE void applyActiveParams();
  Q_INVOKABLE void applyBenchParams();
  Q_INVOKABLE void openBenchDialog();
  Q_INVOKABLE void requestSaveToFlash();
  Q_INVOKABLE void confirmSaveToFlash();
  Q_INVOKABLE void cancelSaveToFlash();

  // 安全确认与运行控制
  Q_INVOKABLE void setConfirmChecked(bool checked);
  Q_INVOKABLE void requestStart();
  Q_INVOKABLE void requestStop();
  Q_INVOKABLE void requestEmergencyStop();
  Q_INVOKABLE void triggerBannerAction();
  Q_INVOKABLE void requestStatusDetails();

  // 示波控制
  Q_INVOKABLE void setScopeWindowSec(int sec);
  Q_INVOKABLE void setStreamRateHz(int hz);
  Q_INVOKABLE void setShowRefTraces(bool on);
  Q_INVOKABLE void setScopeFrozen(bool on);
  Q_INVOKABLE void clearScopeTrace();
  Q_INVOKABLE void resetScopeView();
  Q_INVOKABLE bool exportScopeCsvUrl(const QUrl& url);
  Q_INVOKABLE bool exportScopeCsvPath(const QString& path);
  Q_INVOKABLE void setShowErrorTrack(bool on);

  /** @brief 将当前活动示波缓存（定格快照优先）原子导出为兼容波页回读的 CSV。
   *  调用前提：须在 GUI 线程调用；path 须为非空目标文件路径。
   *  失败行为：无运行遥测记录或写盘失败时返回 ok=false 并填写 error。 */
  ScopeExportResult exportScopeCsv(const QString& path) const;

  // C++ 业务协作接口（对应原 GuideSpinPanel）
  void selectMode(guide::SpinMode mode);
  void setAppearance(const AppearanceTheme& theme);
  void setConnectionState(bool available, bool simulation, bool external_busy,
                          bool unknown_output, const QString& link_label = {},
                          bool status_or_local_write = false);
  void setDeviceReadback(const QJsonObject& info, const QJsonObject& status,
                         const QJsonObject& readiness);
  void applyLoadedParameters(const QJsonObject& parameters);
  void setParameterWritePending();
  void notifyParameterWriteFailed(const QString& summary,
                                  bool verification_uncertain = false);
  void notifyParametersWritten(const QJsonObject& parameters,
                               const QString& summary);
  void setSpinPhase(guide::SpinPhase phase, const QString& detail = {});
  void appendTelemetry(const guide::SpinTelemetry& sample);
  void appendTelemetryBatch(const QList<guide::SpinTelemetry>& samples);
  void showMessage(const QString& message);
  guide::SpinTarget currentTarget() const;

 signals:
  void stateChanged();
  void targetUiChanged();
  void paramsUiChanged();
  void scopeUiChanged();
  void olVoltagePresetsChanged();
  void iqPresetsChanged();
  void refPresetsChanged();
  void telemetryChanged();
  void paramValuesChanged();
  void targetSpinsChanged();
  void targetSlidersChanged();

  void startSpinRequested(const guide::SpinTarget& target);
  void targetUpdated(const guide::SpinTarget& target);
  void streamRateHzChanged(int hz);
  void relativeMoveRequested(double turns);
  void stopSpinRequested();
  void emergencyStopRequested();
  void clearFaultRequested();
  void reprobeRequested();
  void readParametersRequested();
  void writeParametersRequested(const QJsonObject& values);
  void saveToFlashRequested();
  void statusDetailsRequested();
  void setPositionReferenceRequested(double turns);
  void simulationDisturbanceRequested(double torque_nm);

 private:
  struct Impl;
  std::unique_ptr<Impl> d_;

  enum class SpeedUnit { Rps, Rpm, Hz };
  enum class OuterView { Cascade, Single, Impedance };
  enum class RefFieldRole {
    None,
    PosAmp,
    VelAmp,
    Freq,
    ChirpStart,
    ChirpEnd,
    VelBias
  };

  double appliedValue(const QString& key, double fallback) const;
  double draftValue(const QString& key, double fallback) const;
  int activePolePairs() const;
  bool isBusy() const;
  bool isRemoteActive() const;
  bool statusFaulted() const;
  bool statusUnknown() const;
  void clearWriteFeedback();
  bool encoderValid() const;
  OuterView effectiveOuterView() const;
  bool isCurveModeActive() const;
  bool showsCurveMetricsBar() const;
  bool curveUnsupported() const;
  guide::RefCurveValidation currentCurveValidation() const;
  QString curveBlockerReason() const;
  bool outerViewMismatch() const;
  bool impedanceUnsupported() const;
  guide::SpinImpedanceTarget impTargetDraft() const;
  guide::ImpedanceValidation currentImpedanceValidation() const;
  QStringList collectImpedanceMissingParams(const QString& fw_reason,
                                            bool& missing_kt) const;
  bool impReadinessBlocked(
      const guide::ImpedanceValidation* pre_imp = nullptr) const;
  QStringList collectOuterMissingParams(bool cascade, guide::SpinOuterCmd cmd,
                                        const QString& fw_reason,
                                        bool& missing_kt) const;
  bool closedLoopBlocked(
      const guide::ImpedanceValidation* pre_imp = nullptr) const;
  bool openLoopUnsupported() const;
  QString cascadeBlocker(guide::SpinOuterCmd command) const;
  QStringList activeParamKeys() const;
  QJsonObject dirtyValues(const QStringList& keys) const;
  bool inlineWriteFeedback(const QStringList& keys) const;
  QString parameterReadbackLabel(const QStringList& keys, bool dirty,
                                 bool write_here) const;
  double speedRpsFromUnit(double display_val, SpeedUnit unit) const;
  double speedToUnit(double rps, SpeedUnit unit) const;
  double refFieldValue(RefFieldRole role) const;
  guide::SpinTarget buildTarget() const;

  void appendScopePoint(double t, double iq, double iq_ref, double spd,
                        double spd_ref, double pos, double pos_ref,
                        bool limited = false,
                        double id = std::numeric_limits<double>::quiet_NaN(),
                        double vq = std::numeric_limits<double>::quiet_NaN(),
                        bool current_limited = false,
                        bool voltage_limited = false);
  void rebuildIdleScopePreview(bool skip_if_unchanged);
  void resetIdleScopePreview();
  void refreshIdleScopePreview();
  void updateWavePlot(bool running);
  void refreshScopeOverlays(bool replot = true);
  void clearFreezeState();
  void requestIdleScopePreview(bool from_slider);
  void flushIdleScopePreview();
  void requestTargetChange(bool from_slider,
                           const guide::ImpedanceValidation* pre_imp = nullptr);
  void notifyTargetChange(const guide::ImpedanceValidation* pre_imp = nullptr);
  void flushTargetNotify();
  void ingestTelemetrySample(const guide::SpinTelemetry& sample,
                             bool& fault_changed);
  void flushTelemetryUi();
  void updateTelemetryWidgets(const guide::SpinTelemetry& sample);
  void refreshTargetBounds();
  void refreshProtection();
  void refreshParamBadges();
  void refreshBanner(const guide::ImpedanceValidation* pre_imp = nullptr);
  void refreshButtons(const guide::ImpedanceValidation* pre_imp = nullptr);
  void refreshStartButtonState(
      const guide::ImpedanceValidation* pre_imp = nullptr);
  void refreshImpedanceUi(const guide::ImpedanceValidation* pre_imp = nullptr);
  void updateImpFeedbackBar(const guide::ImpedanceValidation& val);
  void syncRefCurveUi(bool sync_metadata = true);
  void refreshCurveMetrics();
  void refreshOpenLoopTargetLabels();
  void refreshVelocityTargetLabels();
  void refreshOperationalUi(
      const guide::ImpedanceValidation* pre_imp = nullptr);
  void syncPresetLists();
  void refreshScopeSampleText();
  void refreshIdleStatus();
  void refreshAll(bool refresh_overlays = true);

  WavePlotController scope_plot_;
  QVariantList bench_specs_;
  QVariantList inner_specs_;
  QVariantList single_specs_;
  QVariantList cascade_specs_;
  QVariantList shared_outer_specs_;
  QVariantList imp_field_specs_;
  QVariantList imp_presets_;

  guide::SpinMode mode_ = guide::SpinMode::Current;
  OuterView outer_view_ = OuterView::Cascade;
  guide::SpinOuterCmd outer_cmd_ = guide::SpinOuterCmd::Position;
  guide::SpinExcitation excitation_ = guide::SpinExcitation::Constant;
  double step_period_sec_ = 2.0;
  guide::SpinDurationMode duration_mode_ = guide::SpinDurationMode::Timed;
  double duration_sec_ = 5.0;
  SpeedUnit ol_unit_ = SpeedUnit::Rps;
  SpeedUnit vel_unit_ = SpeedUnit::Rps;
  double ol_voltage_ = 1.5;
  double ol_voltage_max_ = 12.0;
  double ol_speed_rps_ = 6.0;
  double ol_speed_display_ = 6.0;
  double ol_speed_min_ = 0.5;
  double ol_speed_max_ = 50.0;
  double ol_speed_step_ = 0.5;
  QString ol_speed_unit_text_ = QStringLiteral("rev/s");
  QString ol_equiv_text_;
  int ol_dir_ = 1;
  double iq_target_ = 0.5;
  double iq_limit_max_ = 2.0;
  QString iq_min_label_ = QStringLiteral("-2.0 A");
  QString iq_max_label_ = QStringLiteral("+2.0 A");
  double pos_move_ = 1.0;
  double vel_speed_rps_ = 6.0;
  double vel_speed_display_ = 6.0;
  double vel_speed_min_ = 0.0;
  double vel_speed_max_ = 20.0;
  double vel_speed_step_ = 0.5;
  QString vel_unit_text_ = QStringLiteral("rev/s");
  QString vel_equiv_text_;
  int vel_dir_ = 1;

  guide::SpinPhase phase_ = guide::SpinPhase::Idle;
  QString phase_detail_;
  bool page_active_ = false;
  bool conn_available_ = false;
  bool is_simulation_ = true;
  bool ext_busy_ = false;
  bool unknown_out_ = false;
  bool quiet_operation_ = false;
  QString link_text_ = QStringLiteral("演练");

  bool confirm_checked_ = false;
  bool bench_dialog_open_ = false;
  bool save_flash_confirm_open_ = false;
  bool has_run_trace_ = false;

  QString imp_preset_id_ = QStringLiteral("spring");
  int imp_renew_hz_ = 50;
  std::array<double, 5> imp_values_{{0.5, 0.0, 0.25, 0.006, 0.0}};
  std::array<bool, 5> imp_invalid_{};
  std::array<QString, 5> imp_badges_;

  guide::SpinRefCurveConfig ref_curve_;
  QString ref_preset_id_ = QStringLiteral("std");
  std::array<RefFieldRole, 4> ref_roles_{
      {RefFieldRole::PosAmp, RefFieldRole::Freq, RefFieldRole::None,
       RefFieldRole::None}};
  std::array<bool, 4> ref_invalid_{};
  QVariantList ref_preset_list_;
  bool ref_summary_visible_ = true;
  QString ref_peak_vel_text_ = QStringLiteral("v_pk -- rev/s");
  QString ref_peak_acc_text_ = QStringLiteral("a_pk -- rev/s²");
  QString ref_wire_text_;
  QString ref_wire_peaks_text_;
  QString ref_wire_pill_text_ = QStringLiteral("合法可发");
  QString ref_wire_pill_tone_ = QStringLiteral("ok");
  QString ref_wire_pill_tooltip_;

  double scope_window_sec_ = 30.0;
  bool show_ref_traces_ = true;
  bool scope_frozen_ = false;
  bool show_error_track_ = false;
  bool show_err_legend_ = false;
  bool show_offline_hint_ = false;
  bool run_was_curve_ = false;
  bool last_run_was_curve_ = false;
  guide::RefCurveKind run_curve_kind_ = guide::RefCurveKind::Sine;
  bool run_outer_cmd_vel_ = false;
  double run_curve_freq_hz_ = 0.5;
  bool run_curve_feedforward_ = true;
  double run_metrics_start_sec_ = 0.0;
  QString run_export_label_ = QStringLiteral("spin");
  QElapsedTimer curve_metrics_timer_;
  bool cached_can_reset_view_ = false;
  bool cached_can_export_scope_ = false;

  QJsonObject applied_params_;
  QJsonObject draft_params_;
  QSet<QString> readback_keys_;
  QJsonObject info_reply_;
  QJsonObject status_reply_;
  QJsonObject readiness_reply_;

  bool write_pending_ = false;
  bool write_confirmed_ = false;
  bool write_uncertain_ = false;
  bool write_from_bench_ = false;
  QString write_message_;
  QStringList write_origin_keys_;

  bool pending_redraw_ = false;
  bool pending_idle_preview_ = false;
  bool pending_target_notify_ = false;
  bool idle_preview_from_slider_ = false;
  int active_sample_rate_hz_ = 0;
  int stream_rate_hz_ = 200;
  bool active_uart_stream_ = false;
  guide::SpinTelemetry latest_telemetry_{};
  bool has_latest_telemetry_ = false;
  bool telemetry_faulted_ = false;

  QTimer* write_feedback_timer_ = nullptr;
  QTimer* redraw_timer_ = nullptr;
  QTimer* idle_preview_timer_ = nullptr;
  QTimer* target_notify_timer_ = nullptr;

  // 派生视图属性缓存
  QString blocker_action_id_;
  QString banner_tone_ = QStringLiteral("info");
  QString banner_text_;
  QString banner_action_label_;
  bool banner_action_enabled_ = false;
  QString imp_pred_torque_text_ = QStringLiteral("τ +0.000 N·m");
  QString imp_pred_iq_text_ = QStringLiteral("Iq_cmd +0.00 A");
  QString imp_wire_proto_text_ = QStringLiteral("UART");
  QString imp_wire_text_;
  QString imp_wire_pill_text_ = QStringLiteral("合法可发");
  QString imp_wire_pill_tone_ = QStringLiteral("ok");
  QString params_title_ = QStringLiteral("电流环参数");
  QString params_sync_text_ = QStringLiteral("未读回");
  bool params_sync_attention_ = false;
  QString params_sync_tooltip_;
  QString dialog_sync_text_ = QStringLiteral("未读回");
  bool dialog_sync_attention_ = false;
  QString dialog_sync_tooltip_;
  QString dialog_note_text_;
  bool can_apply_params_ = false;
  bool can_apply_bench_ = false;
  bool can_save_flash_ = false;
  QString save_flash_tooltip_;
  QString readonly_ramp_text_;
  QString readonly_watchdog_text_;
  QString bench_summary_text_;
  bool can_start_ = false;
  bool can_estop_ = false;

  std::array<QColor, 5> legend_colors_{};
  QColor live_dot_color_;
  std::array<QString, 4> kpi_vals_{{QStringLiteral("—"), QStringLiteral("—"),
                                    QStringLiteral("—"), QStringLiteral("—")}};
  std::array<QString, 4> kpi_subs_{
      {QStringLiteral("待机"), QStringLiteral("待机"), QStringLiteral("待机"),
       QStringLiteral("待机")}};
  double iq_meter_ratio_ = 0.0;
  QString iq_meter_text_ = QStringLiteral("0.00 / 2.0 A");
  QString iq_meter_level_ = QStringLiteral("ok");
  QString aux_meter_label_ = QStringLiteral("调制深度");
  double aux_meter_ratio_ = 0.0;
  QString aux_meter_text_ = QStringLiteral("0% · 0.0 V");
  QString aux_meter_level_ = QStringLiteral("ok");
  double run_progress_ratio_ = 0.0;
  bool run_progress_visible_ = true;
  QString scope_title_ = QStringLiteral("未连接");
  QString scope_sample_text_;
  QString progress_text_ = QStringLiteral("待机 · 定时 5 s");
  QString limit_meta_text_ = QStringLiteral("2 A 限流 / 3 A 跳闸");
  QString axis_meta_text_ = QStringLiteral("状态 未连接");
  QString bus_id_meta_text_ = QStringLiteral("母线/Id --");
  QString protect_meta_text_ = QStringLiteral("保护 未知");
  QString link_meta_text_ = QStringLiteral("链路 串口 · 未连接");
  QString imp_watchdog_text_ = QStringLiteral("超时 500ms");
  QString imp_fb_transport_ = QStringLiteral("921600 · stream 200Hz");
  QString imp_fb_accept_text_ = QStringLiteral("ok=true");
  QString imp_fb_accept_tone_ = QStringLiteral("ok");
  QString imp_fb_q_text_ = QStringLiteral("q 有效");
  QString imp_fb_q_tone_ = QStringLiteral("ok");
  QString imp_fb_w_text_ = QStringLiteral("ω 有效");
  QString imp_fb_w_tone_ = QStringLiteral("ok");
  QString imp_fb_iq_text_ = QStringLiteral("Iq 有效");
  QString imp_fb_iq_tone_ = QStringLiteral("ok");
  QString imp_fb_torque_text_ =
      QStringLiteral("τ_cmd +0.000 · Kt·Iq +0.000 N·m");
  QString ref_tag_text_ = QStringLiteral("正弦 · 前馈开");
  QString ref_peak_text_ = QStringLiteral("Peak --");
  QString ref_rms_text_ = QStringLiteral("RMS --");
  QString ref_lag_text_ = QStringLiteral("滞后 --");
  QString ref_amp_text_ = QStringLiteral("幅比 --");
  QVariantList ol_voltage_preset_states_;
  QVariantList iq_preset_states_;
  double cached_ol_vmax_ = -1.0;
  double cached_iq_ilim_ = -1.0;
  bool cached_ol_locked_ = false;
  bool cached_iq_locked_ = false;
  bool presets_initialized_ = false;
  bool ref_sat_visible_ = false;
  bool ref_is_sine_ = true;
};
