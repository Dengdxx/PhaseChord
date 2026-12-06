/** @file hardware_guide_page.hpp
 *  @brief
 * 设备调试子工作区页面，统一标定校准、电机试转、故障排查与只读工程板图指引。
 */
#pragma once

#include <QJsonObject>
#include <QScrollArea>
#include <memory>

#include "hardware_guide/guide_catalog.hpp"

class AppearanceTheme;
class GuideSpinPanel;
class GuideCalibrationPanel;

class HardwareGuidePage : public QScrollArea {
  Q_OBJECT
 public:
  /** 创建页面；资源或工程测点无效时显示原因，不允许操作。 */
  explicit HardwareGuidePage(QWidget* parent = nullptr);
  ~HardwareGuidePage() override;
  /** 显示最终落点；候选区域不绘制精确探头，加载失败返回 false。 */
  bool showFinalFrame();
  /** 兼容旧工作台外观设置；工程板图始终静态显示。 */
  void setAnimationsEnabled(bool enabled);
  /** 同步工作台配色主题，重绘导航图标、板图叠加层及标定/试转面板。 */
  void setAppearance(const AppearanceTheme& theme);
  /** 选择目录任务并打开只读工程板图与排查指引页；不存在或忙碌时返回 false。 */
  bool selectTask(const QString& id);
  /** 选择当前任务的指定测项；不存在或忙碌时返回 false。 */
  bool selectMeasurement(const QString& id);
  QString selectedTask() const;
  QString selectedMeasurement() const;
  const guide::Catalog& catalog() const;
  /** 同步独占连接状态与来源类型（真实连接 / 模拟），刷新标定与试转可用性。 */
  void setConnection(bool available, bool simulation);
  /** 同时同步导航、标定与试转的操作锁，试转使用独立的外部占用状态。 */
  void setDeviceState(bool available, bool simulation, bool busy, bool unknown,
                      bool spinExternalBusy, const QString& linkLabel,
                      bool statusOrLocalWrite = false,
                      bool spinExternalUnknown = false);
  /** 标记「电机试转」占用设备连接期间锁定其他页签与标定操作。 */
  void setSpinBusy(bool active);
  /** 返回嵌入式「电机试转」面板实例（资源加载失败时为空指针）。 */
  GuideSpinPanel* spinPanel() const;
  /** 返回共享设备读回的标定页；目录加载失败时为空。 */
  GuideCalibrationPanel* calibrationPanel() const;
  /** 在状态消息条呈现标定或动作进度。 */
  void updateProgress(const QJsonObject& progress);
  /** 更新当前独占连接的只读快照（info/status/ready），不主动触发设备动作。 */
  void setDeviceReadback(const QJsonObject& info, const QJsonObject& status,
                         const QJsonObject& readiness);
  /** 从状态详情按任务 ID 直达对应功能区或工程板图，并记住返回位置。 */
  bool openTaskFromStatus(const QString& task_id,
                          const QString& measurement_id = {});
  /** 返回固件阻塞原因对应的任务 ID，未识别的原因返回空串。 */
  static QString taskForReason(const QString& reason);
  /** 将固件阻塞原因直接导航至对应页面、参数弹窗或工程板图；未知原因仅提示文本。
   */
  void navigateReason(const QString& reason);

 signals:
  /** 返回打开测项前的设备状态详情。 */
  void statusDetailsRequested();
  /** 请求取消正在进行的标定动作。 */
  void cancelRequested();
  /** 用户切换到「电机试转」子页时发出，供宿主按需触发只读参数同步。 */
  void spinSectionEntered();

 protected:
  void resizeEvent(QResizeEvent* event) override;

 private:
  struct Ui;
  std::unique_ptr<Ui> ui_;
};
