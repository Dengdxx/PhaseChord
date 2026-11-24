/** @file commissioning_panel.hpp
 *  @brief 设备诊断页的逐项调试任务面板。
 */

#pragma once

#include <QFrame>
#include <array>
#include <optional>

#include "commissioning.hpp"

class QBoxLayout;
class QCheckBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QResizeEvent;

class CommissioningPanel : public QFrame {
  Q_OBJECT

 public:
  /** 创建调试面板，由宿主接收并执行任务请求。 */
  explicit CommissioningPanel(QWidget* parent = nullptr);

  /** 更新设备来源和任务可用性。切换来源或读到不同 UID 时重新识别板卡。 */
  void setConnection(bool available, const QString& source,
                     const QString& observedUid);

  /** 更新宿主的执行状态，忙时禁止发起新任务或切换任务记录。 */
  void setBusy(bool busy);

  /** 接收最近一次任务的最终结果。只有当前任务验证通过才推进。 */
  void setResult(const commissioning::Request& request,
                 const commissioning::Result& result);

  /** 显示当前任务读到的状态和校准进度。任务已停止或正在取消时忽略。 */
  void updateProgress(const QJsonObject& status);

 signals:
  /** 请求执行当前任务。宿主须回传一次最终结果，包括无法启动的情况。 */
  void stepRequested(const commissioning::Request& request);

  /** 请求停止当前任务。界面等待宿主确认结果。 */
  void cancelRequested();

 protected:
  void resizeEvent(QResizeEvent* event) override;

 private:
  bool working() const;
  void resetRun(bool clear_assembly);
  void startStep();
  void refresh();

  QBoxLayout* body_;
  QListWidget* steps_;
  QLabel* count_;
  QLabel* context_;
  QLabel* title_;
  QLabel* instruction_;
  QLabel* progress_;
  QLabel* feedback_;
  QLabel* values_;
  QWidget* intake_;
  QWidget* timing_;
  QLineEdit* assembly_;
  QLineEdit* directory_;
  QDoubleSpinBox* timeout_;
  QCheckBox* confirm_;
  QPushButton* start_;
  QPushButton* stop_;
  QPushButton* reset_;
  QPushButton* evidence_;

  QString source_;
  QString observed_uid_;
  QString board_uid_;
  QString last_feedback_;
  QJsonObject parameters_;
  std::array<std::optional<commissioning::Result>, 5> results_;
  std::optional<quint64> pending_generation_;
  quint64 generation_ = 0;
  int completed_ = 0;
  bool available_ = false;
  bool busy_ = false;
  bool stopping_ = false;
  bool output_unknown_ = false;
};
