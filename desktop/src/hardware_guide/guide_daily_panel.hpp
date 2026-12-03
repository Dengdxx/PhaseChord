/** @file guide_daily_panel.hpp
 *  @brief 展示日常电流和位置试验，向宿主请求一次准备、执行或保存复验。
 */
#pragma once

#include <QJsonObject>
#include <QWidget>
#include <memory>

namespace guide {
class Catalog;
class Session;
}  // namespace guide

class GuideDailyPanel : public QWidget {
  Q_OBJECT
 public:
  /** 创建任务面板；目录须在面板存续期间有效。 */
  explicit GuideDailyPanel(const guide::Catalog& catalog,
                           QWidget* parent = nullptr);
  ~GuideDailyPanel() override;
  /** 刷新借用的会话和当前设备状态。替换会话、连接或准备结果后，宿主须同步调用。
   *  无会话可浏览任务；缺本次只读准备、有效证据或执行确认时不请求输出。
   */
  void setState(const guide::Session* session, bool connectionAvailable,
                bool simulation, bool busy, bool unknown,
                const QString& preparedTask, const QJsonObject& readback);
  /** 显示当前单项的执行反馈或宿主拒绝原因。 */
  void showMessage(const QString& message);

 signals:
  /** 打开相应的试转面板，不发送电机指令。 */
  void spinRequested(bool position);
  /** 请求宿主选择指定测项并开始只读准备，不会启动试验。 */
  void prepareRequested(const QString& taskId, const QString& measurementId,
                        bool confirmed);
  /** 请求宿主按当前会话准入执行一个已确认的单项；宿主仍须复核准备和参数边界。
   */
  void executeRequested(const QString& taskId, const QString& measurementId,
                        const QJsonObject& options, bool confirmed);
  /** 请求人工重启后的完整读回；关联原保存执行。 */
  void verifyRequested(const QString& attemptId, bool rebootConfirmed);
  /** 请求取消当前动作，终态和关桥仍待设备报告。 */
  void cancelRequested();
  /** 打开同目录的任务或测项，供补证和重测。 */
  void taskRequested(const QString& taskId, const QString& measurementId);
  /** 打开宿主的会话、工况与批准入口。 */
  void sessionRequested();
  /** 打开波形页，不需要执行会话。 */
  void waveRequested();

 protected:
  void resizeEvent(QResizeEvent* event) override;

 private:
  struct Ui;
  std::unique_ptr<Ui> ui_;
};
