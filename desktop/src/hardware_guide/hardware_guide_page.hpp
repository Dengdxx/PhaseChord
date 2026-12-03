/** @file hardware_guide_page.hpp
 *  @brief 共用任务目录的会话、测量证据与单项请求页面。
 */
#pragma once

#include <QScrollArea>
#include <memory>

#include "hardware_guide/guide_workflow.hpp"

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
  /** 同步工作台配色主题，重绘语义标签与提示卡片，保持对比度可读。 */
  void setAppearance(const AppearanceTheme& theme);
  /** 创建/打开追加式会话；当前输出未知时须先明确恢复，不允许替换会话。
   * 失败保留当前会话并返回原因。 */
  bool createSession(const QString& directory, const guide::Context& context,
                     QString* error = nullptr);
  bool openSession(const QString& directory, QString* error = nullptr);
  /** 更新人工身份及工况；批准仅从独立 JSON 文件载入，不能由准备勾选产生。 */
  bool updateSessionContext(const guide::Context& context,
                            QString* error = nullptr);
  bool loadApprovalFile(const QString& file, QString* error = nullptr);
  /** 公开选择稳定任务/测项 ID；不存在时返回 false，不创建历史。 */
  bool selectTask(const QString& id);
  bool selectMeasurement(const QString& id);
  QString selectedTask() const;
  QString selectedMeasurement() const;
  const guide::Catalog& catalog() const;
  const guide::Session* session() const;
  /** 追加当前测项记录或关联已执行 attempt；失败不伪造通过。 */
  bool recordMeasurement(guide::EvidenceRecord record,
                         QString* error = nullptr);
  /** 本次人工确认与独占连接可用才请求只读核对；每次执行后须重新核对。 */
  bool requestPreparation(bool manually_confirmed, QString* error = nullptr);
  void applyPreparation(const QString& task_id,
                        const guide::Preparation& preparation);
  /** 先 startAttempt 持久化再发送单项请求；缺准入或未知状态零请求。 */
  bool requestExecution(const QJsonObject& options, bool confirmed,
                        QString* error = nullptr);
  bool completeExecution(const QString& attempt_id,
                         const guide::ExecutionResult& result,
                         QString* error = nullptr);
  /** 人工重启后只读复验已有保存 attempt；缺快照/确认或来源不符时零请求。 */
  bool requestSaveVerification(const QString& attempt_id, bool confirm_reboot,
                               QString* error = nullptr);
  /** 只在 UI 线程关联完整配置读回；上下文已变或不完整时不判通过。 */
  bool completeSaveVerification(const guide::SaveVerificationResult& result,
                                QString* error = nullptr);
  /** 新连接只读核对后才能人工恢复；不自动 clear/start/save。 */
  bool acknowledgeRecovery(QString* error = nullptr);
  /** 主窗口提供串口仲裁结果；来源不同禁止执行和只读核对。 */
  void setConnection(bool available, bool simulation);
  void setBusy(bool busy);
  /** 使上次动作准备与人工确认失效；保留试转面板的参数读回。 */
  void invalidatePreparation();
  /** 标记「电机试转」占用设备连接期间锁定其他页签与单项任务操作。 */
  void setSpinBusy(bool active);
  /** 返回嵌入式「电机试转」面板实例（资源加载失败时为空指针）。 */
  GuideSpinPanel* spinPanel() const;
  /** 返回共享设备读回的标定页；目录加载失败时为空。 */
  GuideCalibrationPanel* calibrationPanel() const;
  /** 打开会话和台架工况设置；当前运行期间不允许替换会话。 */
  void openSessionSettings();
  void updateProgress(const QJsonObject& progress);
  /** 更新当前独占连接的只读快照。空对象清除旧显示；快照不授予动作许可。 */
  void setDeviceReadback(const QJsonObject& info, const QJsonObject& status,
                         const QJsonObject& readiness);
  /** 从状态详情进入共用测项并记住返回位置。忙碌或目录无此项时返回 false。 */
  bool openTaskFromStatus(const QString& task_id,
                          const QString& measurement_id = {});
  /** 返回固件阻塞原因对应的任务 ID，未识别的原因返回空串。 */
  static QString taskForReason(const QString& reason);
  /** 将固件 reason 导航至同一目录任务；未知 reason 保留原文，不放行动作。 */
  void navigateReason(const QString& reason);

 signals:
  /** 返回打开测项前的设备状态详情。 */
  void statusDetailsRequested();
  /** 已创建或载入持久化会话，宿主须重新读取当前输出锁止状态。 */
  void sessionChanged();
  /** 人工恢复成功后通知宿主刷新可用性，不表示旧执行通过。 */
  void recoveryAcknowledged();
  void preparationRequested(const guide::Task& task,
                            const guide::Context& context);
  void executionRequested(const guide::ExecutionRequest& request,
                          const QString& attempt_id);
  void saveVerificationRequested(const guide::SaveVerificationRequest& request);
  void cancelRequested();
  void waveRequested(const QString& baseline, const QString& candidate);
  /** 用户切换到「电机试转」子页时发出，供宿主按需触发只读参数同步。 */
  void spinSectionEntered();
  /** 模拟来源且没有实板执行会话时，仅修改内存演练设备。 */
  void calibrationDemoRequested(const QString& task);

 protected:
  void resizeEvent(QResizeEvent* event) override;

 private:
  struct Ui;
  std::unique_ptr<Ui> ui_;
};
