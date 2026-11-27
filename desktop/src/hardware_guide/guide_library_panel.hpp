/** @file guide_library_panel.hpp
 *  @brief 按症状、板卡验收或专项浏览同一份任务目录。
 */
#pragma once

#include <QJsonArray>
#include <QHash>
#include <QSet>
#include <QWidget>

#include "hardware_guide/guide_session.hpp"

class QButtonGroup;
class QLabel;
class QLineEdit;
class QListWidget;
class QScrollArea;
class QTreeWidget;
class QTreeWidgetItem;

class GuideLibraryPanel : public QWidget {
  Q_OBJECT
 public:
  enum class Area { Diagnose, Acceptance, Special };
  /** 目录须在面板存续期间有效；未建会话即可搜索测点。 */
  GuideLibraryPanel(const guide::Catalog& catalog, Area area,
                    QWidget* parent = nullptr);
  /** 使用当前会话刷新可见测项的状态，空指针表示仅浏览。 */
  void setSession(const guide::Session* session);
 signals:
  /** 请求打开任务的指定测项，空测项表示任务首页，不触发设备操作。 */
  void taskRequested(const QString& task, const QString& measurement);
  void statusRequested();

 private:
  void loadGroups();
  void refresh();
  void showChecks(const QJsonArray& checks, int group);
  void setRecordState(QTreeWidgetItem* item, const QString& id, const QString& measurement) const;
  void addTask(const guide::Task& task, QTreeWidgetItem* parent,
               const QString& measurement, const QString& query);
  const guide::Catalog& catalog_;
  Area area_;
  const guide::Session* session_ = nullptr;
  QJsonObject navigation_;
  QJsonArray groups_;
  QButtonGroup* scope_ = nullptr;
  QLineEdit* search_;
  QListWidget* groups_list_;
  QTreeWidget* tasks_;
  QScrollArea* checks_;
  QLabel* hint_;
  QLabel* count_;
  QHash<int, QSet<int>> expanded_checks_;
};
