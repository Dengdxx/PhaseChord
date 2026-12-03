/** @file guide_calibration_panel.hpp
 *  @brief 集中展示六项标定的设备读回和单圈补偿曲线。
 */
#pragma once

#include <QJsonObject>
#include <QWidget>
#include <memory>

class AppearanceTheme;
class GuideCalibrationPanel final : public QWidget {
  Q_OBJECT
 public:
  explicit GuideCalibrationPanel(QWidget* parent = nullptr);
  ~GuideCalibrationPanel() override;
  /** 让补偿曲线使用当前工作台的强调色。 */
  void setAppearance(const AppearanceTheme& theme);
  /** 接收同一设备的全量 RAM 快照。空快照使之前的数值和曲线失效。 */
  void setSnapshot(const QJsonObject& snapshot,
                   const QString& completedTask = {});
  /** 保存前的完整配置用于与当前 RAM 比较；传空对象清除该保存记录。 */
  void setSavedSnapshot(const QJsonObject& snapshot);
  /** 根据当前连接、诊断和准备阶段更新按钮。此处的就绪显示不授予实板执行许可。
   */
  void setState(const QJsonObject& device, bool available, bool busy,
                bool unknown, const QString& prepared, const QString& blocker,
                bool canVerify, bool executing);
  /** 在本页呈现后台读回、取消或执行失败的原因。 */
  void showMessage(const QString& message);

 signals:
  void readRequested();
  void actionRequested(const QString& task);
  void detailRequested(const QString& task);
  void verifyRequested();
  void cancelRequested();

 protected:
  void resizeEvent(QResizeEvent* event) override;

 private:
  struct Ui;
  std::unique_ptr<Ui> ui_;
};
