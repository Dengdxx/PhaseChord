/** @file guide_calibration_panel.hpp
 *  @brief 集中展示四项标定的设备读回和单圈补偿曲线。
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
  /** 若目录任务对应本页的一项标定，则选中该项；导航不执行动作。 */
  bool selectTask(const QString& task);
  /** 当前是否已持有与已连接设备 UID 一致的新鲜 RAM 快照。 */
  bool hasFreshSnapshot() const;
  /** 让补偿曲线使用当前工作台的强调色。 */
  void setAppearance(const AppearanceTheme& theme);
  /** 接收同一设备的全量 RAM 快照。空快照使之前的数值和曲线失效。 */
  void setSnapshot(const QJsonObject& snapshot,
                   const QString& completedTask = {});
  /** 保存前的完整配置用于与当前 RAM 比较；传空对象清除该保存记录。 */
  void setSavedSnapshot(const QJsonObject& snapshot);
  /** 更新设备可用性和操作锁。普通查询和 RAM 写入只锁定操作。 */
  void setState(const QJsonObject& device, bool available, bool busy,
                bool unknown, bool statusOrLocalWrite = false);
  /** 独占执行期间显示取消入口，终态由设备读回确认。 */
  void setExecuting(bool executing);
  /** 在本页呈现后台读回、取消或执行失败的原因。 */
  void showMessage(const QString& message);
  /** 打开标定专用 RAM 参数弹窗；非空闲关桥态仅可查看，不允许写入。 */
  void openParametersDialog();
  /** 锁定 RAM 编辑器，较慢的写入在参数徽标中显示进度。 */
  void setParameterWritePending();
  /** 显示写入或读回校验失败的原因，保留待写草稿。 */
  void notifyParameterWriteFailed(const QString& summary,
                                  bool verificationUncertain = false);
  /** 写后读回成功时同步基线并在参数徽标中确认。 */
  void notifyParametersWritten(const QJsonObject& parameters,
                               const QString& summary);

 signals:
  void readRequested();
  /** 用户已确认此单项；快照绑定当时的板卡、RAM 或待核对的 Flash。 */
  void actionRequested(const QString& task, const QString& action,
                       const QJsonObject& expected);
  void cancelRequested();
  /** 人工请求清除当前板卡的锁存故障，不启动标定。 */
  void clearFaultRequested(const QString& boardUid);
  /** 请求在空闲关桥态将已修改的 calibration_* 键值写入 RAM 并读回校验。 */
  void writeParametersRequested(const QJsonObject& values);

 protected:
  void resizeEvent(QResizeEvent* event) override;

 private:
  struct Ui;
  std::unique_ptr<Ui> ui_;
};
