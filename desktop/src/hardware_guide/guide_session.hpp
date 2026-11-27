/** @file guide_session.hpp
 *  @brief 追加式测项会话、证据准入与失效；不持有串口，不自动续跑。
 */
#pragma once

#include <QDateTime>
#include <QJsonArray>
#include <QMap>
#include <QSet>

#include "hardware_guide/guide_catalog.hpp"

namespace guide {
enum class State {
  NeedsPreparation,
  Blocked,
  Running,
  PendingEvidence,
  Pass,
  Fail,
  Cancelled,
  Aborted,
  Unknown
};
QString stateName(State state);

enum class ReadingRange { Unapproved, Within, Outside };
/** 比较本测项的批准上下限与有限读数；无可用批准或边界时返回 Unapproved。 */
ReadingRange compareReading(const QJsonObject& approval, double reading);
struct Context {
  bool simulation = false;
  QString board_id;
  QString uid;
  QString pcb_revision;
  QString firmware;
  QJsonObject assembly;
  QJsonObject supply;
  QJsonObject mechanical;
  QJsonObject parameters;
  QJsonObject approvals;
};
struct EvidenceRecord {
  QString task_id;
  QString measurement_id;
  QString attempt_id;
  QDateTime utc;
  QString source;
  QString original_source;
  QString provenance;
  Context context;
  QString instrument;
  QString probe;
  QString point;
  QString reference;
  std::optional<double> reading;
  QString unit;
  QString approval_key;
  QString approval_source;
  QString approval_version;
  QStringList attachments;
  std::optional<double> actual_interval_s;
  std::optional<int> dropped_samples;
  QStringList events;
  bool observed_out_of_limit = false;
  bool stop_confirmed = false;
  QString note;
  QString verdict;
  QStringList related_attempts;
  QJsonObject parameter_diff;
};
struct ExecutionRecord {
  bool success = false;
  bool cancelled = false;
  bool stop_confirmed = false;
  bool output_unknown = false;
  QStringList artifacts;
  QJsonObject readback_parameters;
  QJsonObject boundary;
  QStringList messages;
};
struct Attempt {
  QString id;
  QString task_id;
  QString measurement_id;
  QDateTime started_utc;
  Context context;
  bool controlled = false;
  bool terminal = false;
  ExecutionRecord execution;
  QList<EvidenceRecord> evidence;
};
struct Evaluation {
  State state = State::PendingEvidence;
  bool action_permitted = false;
  bool record_permitted = true;
  QStringList blockers;
  QStringList missing_evidence;
  QStringList next_steps;
};
struct Conclusion {
  QString mode;
  bool complete = false;
  bool hardware_pass = false;
  QStringList outstanding_tasks;
};

class Session {
 public:
  explicit Session(const Catalog& catalog);
  /** 目录须不存在 session.json；身份未知时须提供人工
   * board_id。写失败不创建有效会话。 */
  bool create(const QString& directory, const Context& context,
              QString* error = nullptr);
  /** 从会话和 sidecar 读取；受控开始无终态视为未知，准备/读回须重新确认。 */
  bool load(const QString& directory, QString* error = nullptr);
  /** 只更新上下文，不改历史证据；按任务绑定键及相关参数重新计算有效性。 */
  bool updateContext(const Context& context, QString* error = nullptr);
  /** 当前人工/设备准备分开确认；缺批准不能由此绕过。须重新读取设备状态。 */
  void confirmPreparation(const QString& task_id, const QStringList& manual,
                          const QStringList& device);
  /** 仅接收本连接只读核对；未知状态仍须 acknowledgeRecovery() 人工继续。 */
  void setReadback(const QJsonObject& readback);
  /** 须新连接只读身份/固件/参数及关桥核对后人工调用。
   *  unknown 时接纳实际参数/固件差异并失效受影响证据，不改/重发旧 attempt；
   *  fault/off 仅建立关桥边界，不赋予新动作许可。缺核对返回 false。
   */
  bool acknowledgeRecovery(QString* error = nullptr);
  /** 当前仍须新连接核对并人工恢复时返回 true，不把历史 Unknown 当作锁止。
   * false 仅表示没有此锁，调用方仍须检查连接、忙碌及动作准入。 */
  bool outputUnknown() const { return unknown_; }
  /** 测项可单独追加重测；先持久化开始计划。受控任务无许可返回空 ID。 */
  QString startAttempt(const QString& task_id,
                       const QString& measurement_id = {},
                       QString* error = nullptr);
  /** 证据须匹配已开始测项和上下文；追加 sidecar，不改旧 result.json。失败返回
   * false；人工文本不能替代原始严格检查或覆盖已观测失败。 */
  bool appendEvidence(const EvidenceRecord& record, QString* error = nullptr);
  /** 先持久化执行终态；unknown 锁止新动作，stop_confirmed 不等于通过。 */
  bool finishAttempt(const QString& attempt_id, const ExecutionRecord& record,
                     QString* error = nullptr);
  Evaluation evaluate(const QString& task_id) const;
  Evaluation evaluateMeasurement(const QString& task_id,
                                 const QString& measurement_id) const;
  QStringList nextTasks(const QString& scope = {}) const;
  /** 汇总结论；acceptance 按各测项的已测工况归集当前装配证据。
   * board-acceptance 独立核验板卡电气证据，不要求新电机已验收。
   * 调用方仍须用 evaluate() 核对当次准入，本结论不授予动作许可。
   * 缺证据/验收工况、身份或相关配置变化、输出未知时未完成；模拟不构成硬件通过。
   */
  Conclusion conclusion(const QString& mode) const;
  const Context& context() const;
  const QList<Attempt>& attempts() const;
  QString attemptDirectory(const QString& attempt_id) const;

 private:
  const Catalog& catalog_;
  QString directory_;
  Context context_;
  QList<Attempt> attempts_;
  QMap<QString, QStringList> manual_;
  QMap<QString, QStringList> device_;
  QJsonObject readback_;
  bool unknown_ = false;
  QJsonArray recovery_records_;
  bool persist(QString* error) const;
  bool readyReadback() const;
  bool recovered(const QString& attempt_id) const;
  Context evidenceContext(const Attempt& attempt, const Task& task) const;
  bool measuredTaskPassed(const Task& task, bool fullAcceptance) const;
  Evaluation evaluateTask(const Task& task, QSet<QString>& visiting) const;
  Evaluation measurementEvidence(
      const Task& task, const Measurement& measurement,
      const Attempt* selected = nullptr,
      const Context* evaluation_context = nullptr) const;
};
}  // namespace guide
