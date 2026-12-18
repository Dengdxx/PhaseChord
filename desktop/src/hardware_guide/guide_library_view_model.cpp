/** @file guide_library_view_model.cpp
 *  @brief 实现故障排查症状分组浏览与测点目录检索逻辑。
 */

#include "hardware_guide/guide_library_view_model.hpp"

#include <QFile>
#include <QJsonDocument>
#include <QVariantMap>
#include <algorithm>
#include <utility>

#include "hardware_guide/guide_measurement_labels.hpp"

using namespace Qt::StringLiterals;

namespace {

QString LabelFor(const guide::Task& task, const guide::Measurement& m) {
  if (task.id == u"power.first-dcbus"_s) {
    if (const auto* meta = guide::FindPowerMeta(m.id)) {
      return QString::fromUtf16(meta->label);
    }
  }
  return task.measurements.size() == 1 ? task.title
                                       : m.id + u" · "_s + m.description;
}

QString RouteHint(const QString& task_id) {
  if (task_id == u"sense.zero"_s || task_id == u"cal.r"_s ||
      task_id == u"cal.l"_s || task_id == u"cal.commutation"_s ||
      task_id == u"cal.encoder-basic"_s || task_id == u"cal.encoder"_s ||
      task_id == u"algorithm.cogging-calibration"_s) {
    return u"前往标定"_s;
  }
  if (task_id == u"config.bench-params"_s) return u"标定参数"_s;
  if (task_id == u"config.save"_s) return u"标定保存"_s;
  if (task_id == u"current.step"_s || task_id == u"config.position-params"_s ||
      task_id == u"position.hold"_s || task_id == u"position.small-move"_s) {
    return u"前往试转"_s;
  }
  return u"查看指引"_s;
}

QString CheckButtonTitle(const guide::Task& task, const QString& measure) {
  if (task.id == u"config.bench-params"_s) return u"标定参数设置"_s;
  if (task.id == u"config.position-params"_s) return u"外环试转参数"_s;
  if (task.id == u"config.save"_s) return u"标定校准 · 保存与核对"_s;
  QString text = task.title;
  for (const auto& m : task.measurements) {
    if (m.id == measure) {
      text = LabelFor(task, m);
    }
  }
  return text;
}

}  // namespace

GuideLibraryViewModel::GuideLibraryViewModel(const guide::Catalog& catalog,
                                             QObject* parent)
    : QObject(parent), catalog_(catalog) {
  QFile file(u":/guide-data/navigation.json"_s);
  if (file.open(QIODevice::ReadOnly)) {
    navigation_ = QJsonDocument::fromJson(file.readAll()).object();
  }
  loadGroups();
}

void GuideLibraryViewModel::loadGroups() {
  symptoms_.clear();
  groups_ = navigation_.value(u"symptoms"_s).toArray();
  for (int i = 0; i < groups_.size(); ++i) {
    const QString title = groups_.at(i).toObject().value(u"title"_s).toString();
    symptoms_.append(QVariantMap{
        {u"index"_s, i},
        {u"title"_s, title},
    });
  }
  selected_symptom_index_ = 0;
  refresh();
}

void GuideLibraryViewModel::setSearchText(const QString& text) {
  if (search_text_ == text) {
    return;
  }
  search_text_ = text;
  refresh();
}

void GuideLibraryViewModel::selectSymptom(int index) {
  if (groups_.isEmpty()) {
    return;
  }
  const int clamped =
      std::clamp(index, 0, static_cast<int>(groups_.size()) - 1);
  if (!search_text_.isEmpty()) {
    search_text_.clear();
  }
  selected_symptom_index_ = clamped;
  refresh();
}

void GuideLibraryViewModel::toggleCheck(int check_index) {
  if (check_index < 0) {
    return;
  }
  auto& expanded = expanded_checks_[selected_symptom_index_];
  if (expanded.contains(check_index)) {
    expanded.remove(check_index);
  } else {
    expanded.insert(check_index);
  }
  refresh();
}

void GuideLibraryViewModel::activateAction(bool is_status,
                                           const QString& task_id,
                                           const QString& measurement_id) {
  if (is_status) {
    emit statusRequested();
    return;
  }
  if (!task_id.isEmpty()) {
    emit taskRequested(task_id, measurement_id);
  }
}

void GuideLibraryViewModel::activateSearchResult(int row) {
  if (row < 0 || row >= search_results_.size()) {
    return;
  }
  const QVariantMap item = search_results_[row].toMap();
  if (item.value(u"isSymptom"_s).toBool()) {
    selectSymptom(item.value(u"symptomIndex"_s).toInt());
    return;
  }
  const QString task_id = item.value(u"taskId"_s).toString();
  const QString meas_id = item.value(u"measurementId"_s).toString();
  if (!task_id.isEmpty()) {
    emit taskRequested(task_id, meas_id);
  }
}

void GuideLibraryViewModel::refresh() {
  checks_.clear();
  search_results_.clear();
  const QString query = search_text_.trimmed();
  const bool searching = !query.isEmpty();

  if (searching) {
    int top_hits = 0;
    for (const auto& task : catalog_.tasks()) {
      const bool whole =
          (task.id + u" "_s + task.title).contains(query, Qt::CaseInsensitive);
      QVariantList matched_rows;
      for (const auto& m : task.measurements) {
        const QString label = LabelFor(task, m);
        QString terms = m.id + u" "_s + label + u" "_s + m.description;
        if (task.id == u"power.first-dcbus"_s) {
          if (const auto* meta = guide::FindPowerMeta(m.id)) {
            terms += u" "_s + QString::fromUtf16(meta->tokens);
          }
        }
        if (const auto* scene = catalog_.scene(m.scene)) {
          terms += u" "_s + scene->title + u" "_s + scene->red.component +
                   u" "_s + scene->red.schematic_net + u" "_s +
                   scene->reference;
        }
        if (!whole && !terms.contains(query, Qt::CaseInsensitive)) {
          continue;
        }
        matched_rows.append(QVariantMap{
            {u"isTaskGroup"_s, false},
            {u"isSymptom"_s, false},
            {u"indented"_s, task.measurements.size() > 1},
            {u"taskId"_s, task.id},
            {u"measurementId"_s, m.id},
            {u"title"_s, label},
            {u"routeHint"_s, RouteHint(task.id) + u"  ›"_s},
            {u"tooltip"_s, m.description},
        });
      }
      if (!matched_rows.isEmpty()) {
        ++top_hits;
        if (task.measurements.size() > 1) {
          search_results_.append(QVariantMap{
              {u"isTaskGroup"_s, true},
              {u"isSymptom"_s, false},
              {u"indented"_s, false},
              {u"taskId"_s, QString{}},
              {u"measurementId"_s, QString{}},
              {u"title"_s, task.title},
              {u"routeHint"_s, QString{}},
              {u"tooltip"_s, QString{}},
          });
        }
        search_results_.append(matched_rows);
      }
    }

    for (int i = 0; i < groups_.size(); ++i) {
      const QJsonObject symptom = groups_.at(i).toObject();
      const QString title = symptom.value(u"title"_s).toString();
      if (!(title + u" "_s + symptom.value(u"keywords"_s).toString())
               .contains(query, Qt::CaseInsensitive)) {
        continue;
      }
      ++top_hits;
      search_results_.append(QVariantMap{
          {u"isTaskGroup"_s, false},
          {u"isSymptom"_s, true},
          {u"symptomIndex"_s, i},
          {u"indented"_s, false},
          {u"taskId"_s, QString{}},
          {u"measurementId"_s, QString{}},
          {u"title"_s, title},
          {u"routeHint"_s, u"查看排查步骤  ›"_s},
          {u"tooltip"_s, QString{}},
      });
    }

    heading_text_ = top_hits > 0 ? u"搜索结果"_s : u"没有匹配的任务或测项"_s;
    count_text_ = top_hits > 0 ? u"%1 项"_s.arg(top_hits) : QString{};
  } else if (!groups_.isEmpty()) {
    const QJsonObject group = groups_.at(selected_symptom_index_).toObject();
    const QJsonArray raw_checks = group.value(u"checks"_s).toArray();
    heading_text_ = group.value(u"title"_s).toString();
    count_text_ = u"%1 步排查"_s.arg(raw_checks.size());
    if (!expanded_checks_.contains(selected_symptom_index_)) {
      expanded_checks_[selected_symptom_index_].insert(0);
    }
    const auto& expanded = expanded_checks_[selected_symptom_index_];

    for (int i = 0; i < raw_checks.size(); ++i) {
      const QJsonArray step = raw_checks.at(i).toArray();
      QVariantList actions;
      if (selected_symptom_index_ == 0 && i == 0) {
        actions.append(QVariantMap{
            {u"label"_s, u"查看连接状态 ›"_s},
            {u"isStatus"_s, true},
            {u"taskId"_s, QString{}},
            {u"measurementId"_s, QString{}},
        });
      }
      for (const auto& reference : step.at(2).toArray()) {
        const QStringList parts = reference.toString().split(QLatin1Char('/'));
        const auto* task = catalog_.task(parts.value(0));
        if (!task) {
          continue;
        }
        const QString measure = parts.value(1);
        actions.append(QVariantMap{
            {u"label"_s, CheckButtonTitle(*task, measure) + u" ›"_s},
            {u"isStatus"_s, false},
            {u"taskId"_s, task->id},
            {u"measurementId"_s, measure},
        });
      }
      checks_.append(QVariantMap{
          {u"index"_s, i},
          {u"title"_s, step.at(0).toString()},
          {u"instructions"_s, step.at(1).toString()},
          {u"expanded"_s, expanded.contains(i)},
          {u"actions"_s, actions},
      });
    }
  } else {
    heading_text_.clear();
    count_text_.clear();
  }

  emit stateChanged();
}
