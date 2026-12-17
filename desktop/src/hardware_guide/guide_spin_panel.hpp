/** @file guide_spin_panel.hpp
 *  @brief 电机试转工作台面板：三档模式目标控制、停机态 RAM
 * 调参与三轨同步示波器。
 */

#pragma once

#include <QJsonObject>
#include <QList>
#include <QWidget>
#include <memory>

#include "hardware_guide/guide_spin_session.hpp"

class AppearanceTheme;
class QResizeEvent;

/** 电机试转页面部件。
 *
 *  包含开环/电流/外环目标设定、往复激励器、停机态 RAM 参数账本、
 *  保存到 Flash、独立断电前确认勾选及急停动作，并复用 WavePlot
 *  同时显示电流、转速与位置三轨波形。
 */
class GuideSpinPanel final : public QWidget {
  Q_OBJECT

 public:
  explicit GuideSpinPanel(QWidget* parent = nullptr);
  ~GuideSpinPanel() override;
  /** 仅切换到给定试转模式，不确认或启动轴。 */
  void selectMode(guide::SpinMode mode);
  /** 打开台架参数编辑弹窗（停机空闲态可写入 RAM）。 */
  void openBenchDialog();

  /** 同步工作台配色主题至波形绘图区与语义卡片。 */
  void setAppearance(const AppearanceTheme& theme);
  /** 更新宿主连接可用性、模拟状态、操作占用及未知输出锁止状态。普通查询和本页
   * RAM 写入只锁定操作。 */
  void setConnectionState(bool available, bool simulation, bool externalBusy,
                          bool unknownOutput, const QString& linkLabel = {},
                          bool statusOrLocalWrite = false);
  /** 注入板卡 info/status/ready
   * 只读快照，用于判断闭环标定、编码器及远程占用阻塞。 */
  void setDeviceReadback(const QJsonObject& info, const QJsonObject& status,
                         const QJsonObject& readiness);
  /** 更新设备或模拟快照的 RAM 基线；保留已有未写入草稿，其余编辑器随读回同步。
   */
  void applyLoadedParameters(const QJsonObject& parameters);
  /** 锁定 RAM 编辑器，较慢的写入在参数徽标中显示进度。 */
  void setParameterWritePending();
  /** 显示写入或读回校验失败的原因，保留待写草稿。 */
  void notifyParameterWriteFailed(const QString& summary,
                                  bool verificationUncertain = false);
  /** 写后读回成功时同步基线并在参数徽标中确认。 */
  void notifyParametersWritten(const QJsonObject& parameters,
                               const QString& summary);
  /** 由控制器或宿主驱动试转运行阶段切换，并按安全规范刷新锁定与勾选状态。 */
  void setSpinPhase(guide::SpinPhase phase, const QString& detail = {});
  /** 逐拍保留 200 Hz 推流或 5 Hz
   * 抽样，可见时合并刷新运行读数和波形，停机时显示末帧。 */
  void appendTelemetry(const guide::SpinTelemetry& sample);
  /** 批量接收已合并的高频遥测样本，整批入队后再统一触发界面重绘。 */
  void appendTelemetryBatch(const QList<guide::SpinTelemetry>& samples);
  /** 显示操作失败或拒绝提示，不改变已锁定故障外的参数基线。 */
  void showMessage(const QString& message);

  /** 返回当前界面设定的试转目标与已生效参数快照。 */
  guide::SpinTarget currentTarget() const;
  /** 按宿主滚动视口的可用逻辑宽度更新左右并列或上下堆叠布局。 */
  void setAvailableWidth(int width);

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void showEvent(QShowEvent* event) override;

 signals:
  void startSpinRequested(const guide::SpinTarget& target);
  void targetUpdated(const guide::SpinTarget& target);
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
  void simulationDisturbanceRequested(double torqueNm);

 private:
  struct Ui;
  std::unique_ptr<Ui> ui_;
};
