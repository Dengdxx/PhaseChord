/** @file guide_library_panel.hpp
 *  @brief 按故障现象与关键词浏览任务目录，查看排查步骤与测项入口。
 */
#pragma once

#include <QHash>
#include <QJsonArray>
#include <QSet>
#include <QWidget>

#include "hardware_guide/guide_session.hpp"

class QBoxLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QResizeEvent;
class QScrollArea;
class QTreeWidget;
class QTreeWidgetItem;

class GuideLibraryPanel : public QWidget {
  Q_OBJECT
 public:
  /** 目录须在面板存续期间有效；未建会话即可搜索症状与测点。 */
  explicit GuideLibraryPanel(const guide::Catalog& catalog,
                             QWidget* parent = nullptr);
  /** 使用当前会话刷新可见测项的状态，空指针表示仅浏览。 */
  void setSession(const guide::Session* session);

 protected:
  void resizeEvent(QResizeEvent* event) override;

 signals:
  /** 请求打开任务的指定测项，空测项表示任务首页，不触发设备操作。 */
  void taskRequested(const QString& task, const QString& measurement);
  void statusRequested();

 private:
  void updateResponsiveLayout();
  void loadGroups();
  void refresh();
  void showChecks(const QJsonArray& checks, int group);
  void setRecordState(QTreeWidgetItem* item, const QString& id,
                      const QString& measurement) const;
  void addTask(const guide::Task& task, QTreeWidgetItem* parent,
               const QString& measurement, const QString& query);
  const guide::Catalog& catalog_;
  const guide::Session* session_ = nullptr;
  QBoxLayout* split_ = nullptr;
  QWidget* index_ = nullptr;
  QWidget* steps_ = nullptr;
  QJsonObject navigation_;
  QJsonArray groups_;
  QLineEdit* search_;
  QListWidget* groups_list_;
  QTreeWidget* tasks_;
  QScrollArea* checks_;
  QLabel* hint_;
  QLabel* count_;
  QHash<int, QSet<int>> expanded_checks_;
};
