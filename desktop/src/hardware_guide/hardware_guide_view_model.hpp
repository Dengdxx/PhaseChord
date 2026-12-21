/** @file hardware_guide_view_model.hpp
 *  @brief 设备调试子工作区的 QML
 * 视图模型，统一标定校准、电机试转、故障排查与只读工程板图指引。
 */

#pragma once

#include <QtQml/qqmlregistration.h>

#include <QColor>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QObject>
#include <QPointF>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QStringList>
#include <array>
#include <memory>
#include <optional>

#include "hardware_guide/guide_calibration_view_model.hpp"
#include "hardware_guide/guide_catalog.hpp"
#include "hardware_guide/guide_library_view_model.hpp"
#include "hardware_guide/guide_spin_view_model.hpp"

class AppearanceTheme;

/** @brief 驱动 HardwareGuidePage.qml 与 GuideDetailView.qml
 * 的顶层设备调试状态器。 */
class HardwareGuideViewModel final : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Provided by app")

  Q_PROPERTY(GuideCalibrationViewModel* calibration READ calibration CONSTANT)
  Q_PROPERTY(GuideSpinViewModel* spin READ spin CONSTANT)
  Q_PROPERTY(GuideLibraryViewModel* library READ library CONSTANT)

  Q_PROPERTY(QString loadError READ loadError CONSTANT)
  Q_PROPERTY(int activeSection READ activeSection NOTIFY stateChanged)
  Q_PROPERTY(bool detailVisible READ detailVisible NOTIFY stateChanged)
  Q_PROPERTY(bool navLocked READ navLocked NOTIFY stateChanged)
  Q_PROPERTY(QString statusNotice READ statusNotice NOTIFY stateChanged)
  Q_PROPERTY(
      bool statusNoticeVisible READ statusNoticeVisible NOTIFY stateChanged)
  Q_PROPERTY(
      QString statusNoticeTooltip READ statusNoticeTooltip NOTIFY stateChanged)

  // 配色衍生属性（供 QML 只读板图/页签渲染复用）
  Q_PROPERTY(QColor minimapBorderColor READ minimapBorderColor NOTIFY
                 appearanceChanged)
  Q_PROPERTY(QColor sectionActiveColor READ sectionActiveColor NOTIFY
                 appearanceChanged)
  Q_PROPERTY(
      QColor sectionMutedColor READ sectionMutedColor NOTIFY appearanceChanged)

  // 只读工程板图与排查指引详情属性
  Q_PROPERTY(QString taskTitle READ taskTitle NOTIFY stateChanged)
  Q_PROPERTY(QString regionTitle READ regionTitle NOTIFY stateChanged)
  Q_PROPERTY(QString regionTooltip READ regionTooltip NOTIFY stateChanged)
  Q_PROPERTY(QString taskContext READ taskContext NOTIFY stateChanged)
  Q_PROPERTY(
      bool taskContextVisible READ taskContextVisible NOTIFY stateChanged)
  Q_PROPERTY(QStringList measurementOptions READ measurementOptions NOTIFY
                 stateChanged)
  Q_PROPERTY(int selectedMeasurementIndex READ selectedMeasurementIndex NOTIFY
                 stateChanged)
  Q_PROPERTY(
      bool measurementsVisible READ measurementsVisible NOTIFY stateChanged)
  Q_PROPERTY(QString methodHeading READ methodHeading NOTIFY stateChanged)
  Q_PROPERTY(bool referenceToggleVisible READ referenceToggleVisible NOTIFY
                 stateChanged)
  Q_PROPERTY(bool referenceToggleChecked READ referenceToggleChecked NOTIFY
                 stateChanged)
  Q_PROPERTY(QString measurementDescription READ measurementDescription NOTIFY
                 stateChanged)
  Q_PROPERTY(bool measurementDescriptionVisible READ
                 measurementDescriptionVisible NOTIFY stateChanged)

  Q_PROPERTY(bool boardVisible READ boardVisible NOTIFY stateChanged)
  Q_PROPERTY(QString boardNotice READ boardNotice NOTIFY stateChanged)
  Q_PROPERTY(QString boardTag READ boardTag NOTIFY stateChanged)
  Q_PROPERTY(int displayFace READ displayFace NOTIFY stateChanged)
  Q_PROPERTY(QString activeFaceLabel READ activeFaceLabel NOTIFY stateChanged)
  Q_PROPERTY(bool overview READ overview NOTIFY stateChanged)
  Q_PROPERTY(bool hasScene READ hasScene NOTIFY stateChanged)
  Q_PROPERTY(bool wrongFace READ wrongFace NOTIFY stateChanged)
  Q_PROPERTY(bool precise READ precise NOTIFY stateChanged)
  Q_PROPERTY(QString faceAsset READ faceAsset NOTIFY stateChanged)
  Q_PROPERTY(QSize faceSize READ faceSize NOTIFY stateChanged)
  Q_PROPERTY(QRectF roi READ roi NOTIFY stateChanged)
  Q_PROPERTY(QRectF localView READ localView NOTIFY stateChanged)
  Q_PROPERTY(double padding READ padding NOTIFY stateChanged)
  Q_PROPERTY(QPointF redPoint READ redPoint NOTIFY stateChanged)
  Q_PROPERTY(QString redLabel READ redLabel NOTIFY stateChanged)
  Q_PROPERTY(QPointF blackPoint READ blackPoint NOTIFY stateChanged)
  Q_PROPERTY(QString blackLabel READ blackLabel NOTIFY stateChanged)
  Q_PROPERTY(QString boardAccessibleDescription READ boardAccessibleDescription
                 NOTIFY stateChanged)

  Q_PROPERTY(QString probeDetails READ probeDetails NOTIFY stateChanged)
  Q_PROPERTY(bool probeVisible READ probeVisible NOTIFY stateChanged)
  Q_PROPERTY(QString instructions READ instructions NOTIFY stateChanged)
  Q_PROPERTY(QString referenceInfo READ referenceInfo NOTIFY stateChanged)
  Q_PROPERTY(
      bool referenceInfoVisible READ referenceInfoVisible NOTIFY stateChanged)

 public:
  enum DisplayFace {
    FrontFace = 0,
    BackFace = 1,
  };
  Q_ENUM(DisplayFace)

  explicit HardwareGuideViewModel(QObject* parent = nullptr);
  ~HardwareGuideViewModel() override;

  GuideCalibrationViewModel* calibration() { return &calibration_; }
  GuideSpinViewModel* spin() { return &spin_; }
  GuideLibraryViewModel* library() { return library_.get(); }

  QString loadError() const { return load_error_; }
  int activeSection() const { return active_section_; }
  bool detailVisible() const { return detail_visible_; }
  bool navLocked() const { return busy_ || spin_busy_; }
  QString statusNotice() const { return status_notice_; }
  bool statusNoticeVisible() const {
    return !status_notice_.isEmpty() &&
           (detail_visible_ || active_section_ == 2);
  }
  QString statusNoticeTooltip() const { return status_notice_tooltip_; }

  QColor minimapBorderColor() const { return minimap_border_color_; }
  QColor sectionActiveColor() const { return section_active_color_; }
  QColor sectionMutedColor() const { return section_muted_color_; }

  QString taskTitle() const { return task_title_; }
  QString regionTitle() const { return region_title_; }
  QString regionTooltip() const { return region_tooltip_; }
  QString taskContext() const { return task_context_; }
  bool taskContextVisible() const { return !task_context_.isEmpty(); }
  QStringList measurementOptions() const { return measurement_options_; }
  int selectedMeasurementIndex() const { return selected_measurement_index_; }
  bool measurementsVisible() const { return measurement_ids_.size() > 1; }
  QString methodHeading() const { return method_heading_; }
  bool referenceToggleVisible() const { return reference_toggle_visible_; }
  bool referenceToggleChecked() const { return reference_toggle_checked_; }
  QString measurementDescription() const { return measurement_description_; }
  bool measurementDescriptionVisible() const { return active_scene_present_; }

  bool boardVisible() const { return active_scene_present_; }
  QString boardNotice() const { return board_notice_; }
  QString boardTag() const { return board_tag_; }
  int displayFace() const { return static_cast<int>(display_face_); }
  QString activeFaceLabel() const { return active_face_label_; }
  bool overview() const { return overview_; }
  bool hasScene() const { return active_scene_present_; }
  bool wrongFace() const { return wrong_face_; }
  bool precise() const { return precise_; }
  QString faceAsset() const { return face_asset_; }
  QSize faceSize() const { return face_size_; }
  QRectF roi() const { return roi_; }
  QRectF localView() const { return local_view_; }
  double padding() const { return padding_; }
  QPointF redPoint() const { return red_point_; }
  QString redLabel() const { return red_label_; }
  QPointF blackPoint() const { return black_point_; }
  QString blackLabel() const { return black_label_; }
  QString boardAccessibleDescription() const { return board_a11y_desc_; }

  QString probeDetails() const { return probe_details_; }
  bool probeVisible() const { return !probe_details_.isEmpty(); }
  QString instructions() const { return instructions_; }
  QString referenceInfo() const { return reference_info_; }
  bool referenceInfoVisible() const { return !reference_info_.isEmpty(); }

  // QML 交互方法
  Q_INVOKABLE void showSection(int index);
  Q_INVOKABLE void goBack();
  Q_INVOKABLE void selectMeasurementIndex(int index);
  Q_INVOKABLE void setReferenceToggleChecked(bool checked);
  Q_INVOKABLE void setDisplayFace(int face_index);
  Q_INVOKABLE void setOverview(bool overview);
  Q_INVOKABLE void toggleOverview();

  // C++ 业务协作接口（对应原 HardwareGuidePage）
  bool showFinalFrame() const;
  void setAnimationsEnabled(bool) {}
  void setAppearance(const AppearanceTheme& theme);
  bool selectTask(const QString& id);
  bool selectMeasurement(const QString& id);
  QString selectedTask() const { return current_task_; }
  QString selectedMeasurement() const;
  const guide::Catalog& catalog() const { return catalog_; }
  void setConnection(bool available, bool simulation);
  void setDeviceState(bool available, bool simulation, bool busy, bool unknown,
                      bool spin_external_busy, const QString& link_label,
                      bool status_or_local_write = false,
                      bool spin_external_unknown = false);
  void setSpinBusy(bool active);
  GuideSpinViewModel* spinViewModel() { return &spin_; }
  GuideCalibrationViewModel* calibrationViewModel() { return &calibration_; }
  GuideLibraryViewModel* libraryViewModel() { return library_.get(); }
  void updateProgress(const QJsonObject& progress);
  void setDeviceReadback(const QJsonObject& info, const QJsonObject& status,
                         const QJsonObject& readiness);
  bool openTaskFromStatus(const QString& task_id,
                          const QString& measurement_id = {});
  static QString taskForReason(const QString& reason);
  void navigateReason(const QString& reason);

 signals:
  void stateChanged();
  void appearanceChanged();
  void statusDetailsRequested();
  void cancelRequested();
  void spinSectionEntered();

 private:
  struct Impl;
  std::unique_ptr<Impl> d_;

  bool selectNode(const QString& id, const QString& measurement);
  bool openDetail(const QString& id, const QString& measurement);
  bool routeTask(const QString& id, const QString& measurement,
                 bool from_status);
  void chooseTask(const QString& id);
  void chooseMeasurement();
  void updateBoardScene();
  void refreshCalibration();
  void notify(const QString& message);

  guide::Catalog catalog_;
  GuideCalibrationViewModel calibration_;
  GuideSpinViewModel spin_;
  std::unique_ptr<GuideLibraryViewModel> library_;

  QString load_error_;
  int active_section_ = 0;
  bool detail_visible_ = false;
  QString status_notice_;
  QString status_notice_tooltip_;

  QJsonObject device_readback_;
  bool return_to_status_ = false;
  QString return_task_;
  QString return_measurement_;
  bool connection_available_ = false;
  bool connection_simulation_ = false;
  bool busy_ = false;
  bool spin_busy_ = false;
  bool output_unknown_ = false;
  bool quiet_operation_ = false;

  QString current_task_;
  QStringList measurement_ids_;
  QStringList measurement_options_;
  int selected_measurement_index_ = -1;
  bool reference_toggle_visible_ = false;
  bool reference_toggle_checked_ = false;
  size_t display_face_ = 0;
  bool overview_ = false;

  QString task_title_;
  QString region_title_;
  QString region_tooltip_;
  QString task_context_;
  QString method_heading_ = QStringLiteral("本项检查");
  QString measurement_description_;
  QString board_notice_;
  QString board_tag_;
  QString active_face_label_;
  bool active_scene_present_ = false;
  bool wrong_face_ = false;
  bool precise_ = false;
  QString face_asset_;
  QSize face_size_;
  QRectF roi_;
  QRectF local_view_;
  double padding_ = 1.0;
  QPointF red_point_;
  QString red_label_;
  QPointF black_point_;
  QString black_label_;
  QString board_a11y_desc_;
  QString probe_details_;
  QString instructions_;
  QString reference_info_;

  QColor minimap_border_color_{QStringLiteral("#c9c6b9")};
  QColor section_active_color_{QStringLiteral("#d97757")};
  QColor section_muted_color_{QStringLiteral("#4d4c46")};
};
