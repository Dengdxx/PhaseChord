/** @file guide_calibration_view_model.hpp
 *  @brief 电机校准向导页面的 QML 视图模型，管理 3 工装阶段 × 7
 *  步防耦合标定与参数辨识流程、256 点表曲线及随步骤显示的标定限值。
 */

#pragma once

#include <QtQml/qqmlregistration.h>

#include <QColor>
#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <array>

class AppearanceTheme;

/** @brief 驱动 GuideCalibrationView.qml 的 7 步防耦合标定状态机。 */
class GuideCalibrationViewModel final : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Provided by app")

  // 头部与故障横幅
  Q_PROPERTY(bool faultStripVisible READ faultStripVisible NOTIFY stateChanged)
  Q_PROPERTY(bool canClearFault READ canClearFault NOTIFY stateChanged)
  Q_PROPERTY(bool canReadRam READ canReadRam NOTIFY stateChanged)

  // 左侧 3 阶段 7 步标定目录
  Q_PROPERTY(QVariantList itemsModel READ itemsModel NOTIFY stateChanged)
  Q_PROPERTY(int selectedIndex READ selectedIndex NOTIFY stateChanged)
  Q_PROPERTY(bool itemsEnabled READ itemsEnabled NOTIFY stateChanged)

  // 右侧详情、防耦合说明、RAM 指标与 256 点曲线
  Q_PROPERTY(int stepNumber READ stepNumber NOTIFY stateChanged)
  Q_PROPERTY(QString itemTitle READ itemTitle NOTIFY stateChanged)
  Q_PROPERTY(QString ownerLabel READ ownerLabel NOTIFY stateChanged)
  Q_PROPERTY(QString readyText READ readyText NOTIFY stateChanged)
  Q_PROPERTY(QString readyTone READ readyTone NOTIFY stateChanged)
  Q_PROPERTY(QString statusBannerText READ statusBannerText NOTIFY stateChanged)
  Q_PROPERTY(QString statusBannerTone READ statusBannerTone NOTIFY stateChanged)
  Q_PROPERTY(int prereqJumpIndex READ prereqJumpIndex NOTIFY stateChanged)
  Q_PROPERTY(QString prereqJumpLabel READ prereqJumpLabel NOTIFY stateChanged)
  Q_PROPERTY(QString descriptionText READ descriptionText NOTIFY stateChanged)
  Q_PROPERTY(QString isolationText READ isolationText NOTIFY stateChanged)
  Q_PROPERTY(QString invalidationText READ invalidationText NOTIFY stateChanged)
  Q_PROPERTY(QVariantList metrics READ metrics NOTIFY stateChanged)
  Q_PROPERTY(QString diagNoteText READ diagNoteText NOTIFY stateChanged)
  Q_PROPERTY(QVariantList curveNodes READ curveNodes NOTIFY stateChanged)
  Q_PROPERTY(double curveScale READ curveScale NOTIFY stateChanged)
  Q_PROPERTY(double curveFullScale READ curveFullScale NOTIFY stateChanged)
  Q_PROPERTY(bool curveEncoder READ curveEncoder NOTIFY stateChanged)
  Q_PROPERTY(QColor curveLineColor READ curveLineColor NOTIFY stateChanged)
  Q_PROPERTY(bool showCurve READ showCurve NOTIFY stateChanged)
  Q_PROPERTY(bool showCurveEmpty READ showCurveEmpty NOTIFY stateChanged)
  Q_PROPERTY(
      QString curveScaleMaxText READ curveScaleMaxText NOTIFY stateChanged)
  Q_PROPERTY(
      QString curveScaleMinText READ curveScaleMinText NOTIFY stateChanged)

  // 执行条件与底部 Flash 保存
  Q_PROPERTY(QString setupText READ setupText NOTIFY stateChanged)
  Q_PROPERTY(QString doingText READ doingText NOTIFY stateChanged)
  Q_PROPERTY(
      bool encoderTableVisible READ encoderTableVisible NOTIFY stateChanged)
  Q_PROPERTY(bool encoderTableChecked READ encoderTableChecked WRITE
                 setEncoderTableChecked NOTIFY stateChanged)
  Q_PROPERTY(
      bool encoderTableEnabled READ encoderTableEnabled NOTIFY stateChanged)
  Q_PROPERTY(
      bool applyLoopInitVisible READ applyLoopInitVisible NOTIFY stateChanged)
  Q_PROPERTY(bool applyLoopInitChecked READ applyLoopInitChecked WRITE
                 setApplyLoopInitChecked NOTIFY stateChanged)
  Q_PROPERTY(double targetVelocityBandwidthHz READ targetVelocityBandwidthHz
                 WRITE setTargetVelocityBandwidthHz NOTIFY stateChanged)
  Q_PROPERTY(double recommendedVelocityBandwidthHz READ
                 recommendedVelocityBandwidthHz NOTIFY stateChanged)
  Q_PROPERTY(bool effectVisible READ effectVisible NOTIFY stateChanged)
  Q_PROPERTY(QString effectText READ effectText NOTIFY stateChanged)
  Q_PROPERTY(
      bool canStartCalibration READ canStartCalibration NOTIFY stateChanged)
  Q_PROPERTY(QString startButtonText READ startButtonText NOTIFY stateChanged)
  Q_PROPERTY(bool canSkipStep READ canSkipStep NOTIFY stateChanged)
  Q_PROPERTY(int nextStepIndex READ nextStepIndex NOTIFY stateChanged)
  Q_PROPERTY(QString nextStepLabel READ nextStepLabel NOTIFY stateChanged)
  Q_PROPERTY(
      bool encoderRefineVisible READ encoderRefineVisible NOTIFY stateChanged)
  Q_PROPERTY(
      bool canStartEncoderRefine READ canStartEncoderRefine NOTIFY stateChanged)
  Q_PROPERTY(QString encoderRefineReadyText READ encoderRefineReadyText NOTIFY
                 stateChanged)
  Q_PROPERTY(bool cancelVisible READ cancelVisible NOTIFY stateChanged)
  Q_PROPERTY(bool cancelling READ cancelling NOTIFY stateChanged)
  Q_PROPERTY(double progress READ progress NOTIFY stateChanged)
  Q_PROPERTY(QString feedbackText READ feedbackText NOTIFY stateChanged)
  Q_PROPERTY(QString storageText READ storageText NOTIFY stateChanged)
  Q_PROPERTY(bool canSaveFlash READ canSaveFlash NOTIFY stateChanged)
  Q_PROPERTY(bool verifyVisible READ verifyVisible NOTIFY stateChanged)
  Q_PROPERTY(bool canVerifyFlash READ canVerifyFlash NOTIFY stateChanged)

  // 收尾两步（保存、核对）与现场确认
  Q_PROPERTY(int tailStep READ tailStep NOTIFY stateChanged)
  Q_PROPERTY(bool setupConfirmed READ setupConfirmed WRITE setSetupConfirmed
                 NOTIFY stateChanged)
  Q_PROPERTY(QVariantList tailItems READ tailItems NOTIFY stateChanged)
  Q_PROPERTY(QVariantList stepLimits READ stepLimits NOTIFY stateChanged)
  Q_PROPERTY(bool stepLimitsDirty READ stepLimitsDirty NOTIFY stateChanged)
  Q_PROPERTY(bool saveReviewOpen READ saveReviewOpen NOTIFY stateChanged)

  // 标定限值的写入状态
  Q_PROPERTY(QString paramsSyncText READ paramsSyncText NOTIFY stateChanged)
  Q_PROPERTY(
      bool paramsSyncAttention READ paramsSyncAttention NOTIFY stateChanged)
  Q_PROPERTY(
      QString paramsSyncTooltip READ paramsSyncTooltip NOTIFY stateChanged)
  Q_PROPERTY(QString paramsErrorText READ paramsErrorText NOTIFY stateChanged)
  Q_PROPERTY(bool paramsEditable READ paramsEditable NOTIFY stateChanged)
  Q_PROPERTY(
      bool paramsApplyEnabled READ paramsApplyEnabled NOTIFY stateChanged)

 public:
  /** 七个标定步骤之后的收尾步骤；NoTail 表示当前停在标定步骤上。 */
  enum TailStep { NoTail = 0, SaveStep = 1, VerifyStep = 2 };
  Q_ENUM(TailStep)

  /** RAM 相对上次保存快照的状态。快照只记录本机经工作台保存的配置，
   * 没有快照不代表 Flash 为空。 */
  enum class FlashState { Unread, Unrecorded, Changed, Same };

  explicit GuideCalibrationViewModel(QObject* parent = nullptr);

  // QML 只读/可写属性访问器
  bool faultStripVisible() const { return fault_strip_visible_; }
  bool canClearFault() const { return can_clear_fault_; }
  bool canReadRam() const { return can_read_ram_; }

  QVariantList itemsModel() const { return items_model_; }
  int selectedIndex() const { return index_; }
  bool itemsEnabled() const { return !busy_; }

  int stepNumber() const { return index_ + 1; }
  QString itemTitle() const { return item_title_; }
  QString ownerLabel() const { return owner_label_; }
  QString readyText() const { return ready_text_; }
  QString readyTone() const { return ready_tone_; }
  QString statusBannerText() const { return status_banner_text_; }
  QString statusBannerTone() const { return status_banner_tone_; }
  int prereqJumpIndex() const { return prereq_jump_index_; }
  QString prereqJumpLabel() const { return prereq_jump_label_; }
  QString descriptionText() const { return description_text_; }
  QString isolationText() const { return isolation_text_; }
  QString invalidationText() const { return invalidation_text_; }
  QVariantList metrics() const { return metrics_; }
  QString diagNoteText() const { return diag_note_text_; }
  QVariantList curveNodes() const { return curve_nodes_; }
  double curveScale() const { return curve_scale_; }
  double curveFullScale() const { return curve_full_scale_; }
  bool curveEncoder() const { return curve_encoder_; }
  QColor curveLineColor() const { return curve_line_color_; }
  bool showCurve() const { return show_curve_; }
  bool showCurveEmpty() const { return show_curve_empty_; }
  QString curveScaleMaxText() const { return curve_scale_max_text_; }
  QString curveScaleMinText() const { return curve_scale_min_text_; }

  QString setupText() const { return setup_text_; }
  /** 执行期间的现场说明，写明轴会不会动。 */
  QString doingText() const { return doing_text_; }
  bool encoderTableVisible() const { return index_ == 3; }
  bool encoderTableChecked() const { return encoder_table_checked_; }
  void setEncoderTableChecked(bool checked);
  bool encoderTableEnabled() const { return !busy_; }
  bool applyLoopInitVisible() const { return index_ == 4; }
  bool applyLoopInitChecked() const { return apply_loop_init_checked_; }
  void setApplyLoopInitChecked(bool checked);
  double targetVelocityBandwidthHz() const { return target_velocity_bw_hz_; }
  void setTargetVelocityBandwidthHz(double bw_hz);
  double recommendedVelocityBandwidthHz() const {
    return recommended_velocity_bw_hz_;
  }
  bool effectVisible() const { return !effect_text_.isEmpty(); }
  QString effectText() const { return effect_text_; }
  bool canStartCalibration() const { return can_start_calibration_; }
  QString startButtonText() const { return start_button_text_; }
  bool canSkipStep() const { return can_skip_step_; }
  int nextStepIndex() const { return next_step_index_; }
  QString nextStepLabel() const { return next_step_label_; }
  bool encoderRefineVisible() const { return false; }
  bool canStartEncoderRefine() const { return can_start_encoder_refine_; }
  QString encoderRefineReadyText() const { return encoder_refine_ready_text_; }
  bool cancelVisible() const { return executing_; }
  bool cancelling() const { return cancelling_; }
  /** 执行进度 0–1；固件或上位机没有报告进度时为负值。 */
  double progress() const { return progress_; }
  QString feedbackText() const { return feedback_text_; }
  QString storageText() const { return storage_text_; }
  bool canSaveFlash() const { return can_save_flash_; }
  bool verifyVisible() const { return verify_visible_; }
  bool canVerifyFlash() const { return can_verify_flash_; }

  int tailStep() const { return tail_step_; }
  bool setupConfirmed() const { return setup_confirmed_; }
  void setSetupConfirmed(bool confirmed);
  /** 收尾两步在目录里的标题、摘要和完成情况。 */
  QVariantList tailItems() const;
  /** 当前步骤会用到、可就地修改的限值及其范围。 */
  QVariantList stepLimits() const;
  /** 当前步骤有限值改了还没写入 RAM，写入前不能执行。 */
  bool stepLimitsDirty() const;
  bool saveReviewOpen() const { return save_review_open_; }

  QString paramsSyncText() const { return params_sync_text_; }
  bool paramsSyncAttention() const { return params_sync_attention_; }
  QString paramsSyncTooltip() const { return params_sync_tooltip_; }
  QString paramsErrorText() const { return write_error_; }
  bool paramsEditable() const { return params_editable_; }
  bool paramsApplyEnabled() const { return params_apply_enabled_; }

  // QML 交互方法
  Q_INVOKABLE void selectItem(int index);
  Q_INVOKABLE void selectTailStep(int step);
  Q_INVOKABLE void skipCurrentStep();
  Q_INVOKABLE void requestReadRam();
  Q_INVOKABLE void requestClearFault();
  Q_INVOKABLE void requestCancel();
  /** 执行当前步骤。须先勾选现场确认，且没有未写入的限值。 */
  Q_INVOKABLE void requestRunCalibration();
  Q_INVOKABLE void requestVerifyFlash();
  Q_INVOKABLE void requestSaveToFlash();
  Q_INVOKABLE void confirmSaveToFlash();
  Q_INVOKABLE void cancelSaveToFlash();

  Q_INVOKABLE double paramDraftValue(const QString& key) const;
  Q_INVOKABLE void setParamDraftValue(const QString& key, double value);
  /** 把当前步骤的限值改回固件默认值，仍须写入 RAM 才生效。 */
  Q_INVOKABLE void resetParametersToDefault();
  Q_INVOKABLE void applyParametersToRam();
  Q_INVOKABLE void dropParamDrafts();

  // C++ 业务协作接口
  bool selectTask(const QString& task);
  /** 转到会用到限值 key 的步骤；当前步骤已经用到时不动。 */
  void selectLimit(const QString& key);
  /** 保存之后还没有断电重启核对过。 */
  void setVerifyPending(bool pending);
  bool hasFreshSnapshot() const;
  FlashState flashState() const;
  /** RAM 与上次保存快照的差异，每项一行“键 旧值 → 新值”。 */
  QStringList pendingChanges() const;
  /** 界面上已修改、尚未写入 RAM 的标定限值。 */
  QJsonObject dirtyParamValues() const;
  void setAppearance(const AppearanceTheme& theme);
  void setIdentificationMetrics(const QString& task,
                                const QJsonObject& metrics);
  void setSnapshot(const QJsonObject& snapshot,
                   const QString& completed_task = {});
  void setSavedSnapshot(const QJsonObject& snapshot);
  void setState(const QJsonObject& device, bool available, bool busy,
                bool unknown, bool status_or_local_write = false);
  void setExecuting(bool executing);
  void setProgress(double ratio);
  void showMessage(const QString& message);
  void setParameterWritePending();
  void notifyParameterWriteFailed(const QString& summary,
                                  bool verification_uncertain = false);
  void notifyParametersWritten(const QJsonObject& parameters,
                               const QString& summary);

 signals:
  void stateChanged();
  void paramValuesChanged();
  void readRequested();
  void actionRequested(const QString& task, const QString& action,
                       const QJsonObject& expected);
  void cancelRequested();
  void clearFaultRequested(const QString& boardUid);
  void writeParametersRequested(const QJsonObject& values);

 private:
  static constexpr int kStepCount = 7;

  bool isDeviceIdle() const;
  bool canEditParams() const;
  bool statusFaulted() const;
  void clearWriteFeedback();
  bool isEncoderRefined() const {
    return encoder_refined_in_session_ || encoder_table_has_high_order_;
  }
  void resetFlowTracking();
  void applyCompletionPropagation(int completed_idx, bool prev_encoder_refined);
  void syncBaselineFromSnapshot();
  void syncParamsState(bool emit_values);
  void refresh();
  void refreshState();

  int index_ = 0;
  bool encoder_table_checked_ = true;
  bool apply_loop_init_checked_ = true;
  bool apply_loop_init_user_edited_ = false;
  double target_velocity_bw_hz_ = 25.0;
  double recommended_velocity_bw_hz_ = 25.0;
  bool target_velocity_bw_user_edited_ = false;

  std::array<QString, kStepCount> step_flow_states_;
  std::array<QString, kStepCount> step_flow_reasons_;
  bool encoder_refined_in_session_ = false;
  bool encoder_table_has_high_order_ = false;
  QHash<QString, QJsonObject> id_metrics_;

  QJsonObject snapshot_;
  QJsonObject saved_;
  QJsonObject parameters_;
  QJsonObject device_;
  QJsonValue snapshot_uid_;
  QJsonValue snapshot_source_;
  QHash<QString, QString> last_readbacks_;

  bool available_ = false;
  bool busy_ = false;
  bool unknown_ = false;
  bool executing_ = false;
  bool cancelling_ = false;
  double progress_ = -1.0;
  bool quiet_operation_ = false;

  // 标定限值的草稿与写入状态
  QVariantList param_specs_;
  QJsonObject param_baseline_;
  QJsonObject param_draft_;
  bool write_pending_ = false;
  bool write_confirmed_ = false;
  bool write_uncertain_ = false;
  QString write_error_;
  QString write_confirmed_summary_;
  QTimer* write_feedback_timer_ = nullptr;

  int tail_step_ = NoTail;
  bool setup_confirmed_ = false;
  bool save_review_open_ = false;
  bool verify_pending_ = false;

  // 派生的视图属性缓存
  bool fault_strip_visible_ = false;
  bool can_clear_fault_ = false;
  bool can_read_ram_ = false;
  QVariantList items_model_;
  QString item_title_;
  QString owner_label_;
  QString ready_text_;
  QString ready_tone_;
  QString status_banner_text_;
  QString status_banner_tone_;
  int prereq_jump_index_ = -1;
  QString prereq_jump_label_;
  QString description_text_;
  QString isolation_text_;
  QString invalidation_text_;
  QVariantList metrics_;
  QString diag_note_text_;
  QVariantList curve_nodes_;
  double curve_scale_ = 0.0;
  double curve_full_scale_ = 32767.0;
  bool curve_encoder_ = false;
  QColor curve_line_color_;
  bool show_curve_ = false;
  bool show_curve_empty_ = false;
  QString curve_scale_max_text_;
  QString curve_scale_min_text_;
  QString setup_text_;
  QString doing_text_;
  QString effect_text_;
  bool can_start_calibration_ = false;
  QString start_button_text_;
  bool can_skip_step_ = false;
  int next_step_index_ = -1;
  QString next_step_label_;
  bool can_start_encoder_refine_ = false;
  QString encoder_refine_ready_text_;
  QString feedback_text_;
  QString storage_text_;
  bool can_save_flash_ = false;
  bool verify_visible_ = false;
  bool can_verify_flash_ = false;
  QString params_sync_text_;
  bool params_sync_attention_ = false;
  QString params_sync_tooltip_;
  bool params_editable_ = false;
  bool params_apply_enabled_ = false;
};
