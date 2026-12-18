/** @file guide_library_view_model.hpp
 *  @brief 硬件排障目录与症状检索页面的 QML 视图模型。
 */

#pragma once

#include <QtQml/qqmlregistration.h>

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QString>
#include <QVariantList>

#include "hardware_guide/guide_catalog.hpp"

/** @brief 驱动 GuideLibraryView.qml
 * 的症状分组浏览、排查步骤折叠与全量测点搜索。 */
class GuideLibraryViewModel final : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Provided by app")

  Q_PROPERTY(QString searchText READ searchText WRITE setSearchText NOTIFY
                 stateChanged)
  Q_PROPERTY(bool isSearching READ isSearching NOTIFY stateChanged)
  Q_PROPERTY(QVariantList symptoms READ symptoms NOTIFY stateChanged)
  Q_PROPERTY(int selectedSymptomIndex READ selectedSymptomIndex WRITE
                 selectSymptom NOTIFY stateChanged)
  Q_PROPERTY(QString headingText READ headingText NOTIFY stateChanged)
  Q_PROPERTY(QString countText READ countText NOTIFY stateChanged)
  Q_PROPERTY(QVariantList checks READ checks NOTIFY stateChanged)
  Q_PROPERTY(QVariantList searchResults READ searchResults NOTIFY stateChanged)

 public:
  explicit GuideLibraryViewModel(const guide::Catalog& catalog,
                                 QObject* parent = nullptr);

  QString searchText() const { return search_text_; }
  void setSearchText(const QString& text);
  bool isSearching() const { return !search_text_.trimmed().isEmpty(); }
  QVariantList symptoms() const { return symptoms_; }
  int selectedSymptomIndex() const { return selected_symptom_index_; }
  QString headingText() const { return heading_text_; }
  QString countText() const { return count_text_; }
  QVariantList checks() const { return checks_; }
  QVariantList searchResults() const { return search_results_; }

  Q_INVOKABLE void selectSymptom(int index);
  Q_INVOKABLE void toggleCheck(int check_index);
  Q_INVOKABLE void activateAction(bool is_status, const QString& task_id,
                                  const QString& measurement_id);
  Q_INVOKABLE void activateSearchResult(int row);

 signals:
  void stateChanged();
  void taskRequested(const QString& task, const QString& measurement);
  void statusRequested();

 private:
  void loadGroups();
  void refresh();

  const guide::Catalog& catalog_;
  QJsonObject navigation_;
  QJsonArray groups_;
  QVariantList symptoms_;
  int selected_symptom_index_ = 0;
  QString search_text_;
  QString heading_text_;
  QString count_text_;
  QVariantList checks_;
  QVariantList search_results_;
  QHash<int, QSet<int>> expanded_checks_;
};
