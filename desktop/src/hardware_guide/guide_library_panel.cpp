/** @file guide_library_panel.cpp
 *  @brief
 * 从任务目录解析故障排查症状分组与测点定位，保持浏览和实测记录相互独立。
 */
#include "guide_library_panel.hpp"

#include <QBoxLayout>
#include <QFile>
#include <QGridLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMap>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QToolButton>
#include <QTreeWidget>
#include <algorithm>

#include "guide_measurement_labels.hpp"

using namespace Qt::StringLiterals;

namespace {
QString labelFor(const guide::Task& task, const guide::Measurement& m) {
  if (task.id == u"power.first-dcbus") {
    if (const auto* meta = guide::FindPowerMeta(m.id))
      return QString::fromUtf16(meta->label);
  }
  return task.measurements.size() == 1 ? task.title
                                       : m.id + u" · "_s + m.description;
}

QString RouteHint(const QString& taskId) {
  if (taskId == u"sense.zero"_s || taskId == u"cal.r"_s ||
      taskId == u"cal.l"_s || taskId == u"cal.commutation"_s ||
      taskId == u"cal.encoder-basic"_s || taskId == u"cal.encoder"_s ||
      taskId == u"algorithm.cogging-calibration"_s) {
    return u"前往标定"_s;
  }
  if (taskId == u"config.bench-params"_s) return u"标定参数"_s;
  if (taskId == u"config.save"_s) return u"标定保存"_s;
  if (taskId == u"current.step"_s || taskId == u"config.position-params"_s ||
      taskId == u"position.hold"_s || taskId == u"position.small-move"_s) {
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
    if (m.id == measure) text = labelFor(task, m);
  }
  return text;
}

QTreeWidgetItem* row(QTreeWidget* tree, QTreeWidgetItem* parent,
                     const QString& text) {
  return parent ? new QTreeWidgetItem(parent, {text})
                : new QTreeWidgetItem(tree, {text});
}

// 条目高度随已缩放的行内控件计算，避免沿用固定像素高度。
class SymptomItemDelegate final : public QStyledItemDelegate {
 public:
  using QStyledItemDelegate::QStyledItemDelegate;

  QSize sizeHint(const QStyleOptionViewItem& option,
                 const QModelIndex& index) const override {
    auto hint = QStyledItemDelegate::sizeHint(option, index);
    const auto* view = qobject_cast<const QListWidget*>(parent());
    auto* content = view->itemWidget(view->item(index.row()));
    if (!content) return hint;
    const int height = content->hasHeightForWidth() && option.rect.width() > 0
                           ? content->heightForWidth(option.rect.width())
                           : content->sizeHint().height();
    hint.setHeight(std::max(content->minimumHeight(), height));
    return hint;
  }
};
}  // namespace

GuideLibraryPanel::GuideLibraryPanel(const guide::Catalog& catalog,
                                     QWidget* parent)
    : QWidget(parent), catalog_(catalog) {
  setObjectName(u"guideDiagnose"_s);
  setAttribute(Qt::WA_StyledBackground);
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
  QFile file(u":/guide-data/navigation.json"_s);
  if (file.open(QIODevice::ReadOnly))
    navigation_ = QJsonDocument::fromJson(file.readAll()).object();

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(16, 16, 16, 16);
  layout->setSpacing(12);

  auto* bar = new QHBoxLayout;
  bar->setSpacing(16);
  auto* title = new QLabel(u"故障排查"_s);
  title->setObjectName(u"guideLibraryTitle"_s);
  bar->addWidget(title);
  bar->addStretch();
  search_ = new QLineEdit;
  search_->setObjectName(u"guideSignalSearch"_s);
  search_->setClearButtonEnabled(true);
  search_->setPlaceholderText(u"搜索症状或测点"_s);
  search_->setAccessibleName(u"搜索测项"_s);
  search_->setMaximumWidth(280);
  search_->setFixedHeight(32);
  bar->addWidget(search_, 1);
  layout->addLayout(bar);

  split_ = new QBoxLayout(QBoxLayout::LeftToRight);
  split_->setSpacing(20);
  groups_list_ = new QListWidget;
  groups_list_->setObjectName(u"guideGroups"_s);
  groups_list_->setAccessibleName(u"任务分组"_s);
  groups_list_->setWordWrap(true);
  groups_list_->setMinimumWidth(90);
  groups_list_->setItemDelegate(new SymptomItemDelegate(groups_list_));
  groups_list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  groups_list_->setResizeMode(QListView::Adjust);
  groups_list_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);

  index_ = new QWidget;
  index_->setObjectName(u"guideDiagnoseIndex"_s);
  auto* index_layout = new QVBoxLayout(index_);
  index_layout->setContentsMargins(0, 0, 12, 0);
  index_layout->addWidget(groups_list_);
  split_->addWidget(index_, 24);

  auto* right = new QVBoxLayout;
  right->setContentsMargins(0, 0, 0, 0);
  right->setSpacing(8);
  auto* group_head = new QHBoxLayout;
  hint_ = new QLabel;
  hint_->setObjectName(u"heading"_s);
  hint_->setWordWrap(true);
  group_head->addWidget(hint_, 1);
  count_ = new QLabel;
  count_->setObjectName(u"muted"_s);
  group_head->addWidget(count_);
  right->addLayout(group_head);

  auto* divider = new QFrame;
  divider->setObjectName(u"dailyDivider"_s);
  divider->setFixedHeight(1);
  right->addWidget(divider);

  checks_ = new QScrollArea;
  checks_->setObjectName(u"guideDiagnoseChecks"_s);
  checks_->viewport()->setObjectName(u"guideDiagnoseChecksViewport"_s);
  checks_->setFrameShape(QFrame::NoFrame);
  checks_->setWidgetResizable(true);
  checks_->setMinimumSize(0, 0);
  checks_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
  right->addWidget(checks_, 1);

  tasks_ = new QTreeWidget;
  tasks_->setObjectName(u"guideTasks"_s);
  tasks_->setProperty("taskBrowser", true);
  tasks_->setHeaderHidden(true);
  tasks_->setWordWrap(true);
  tasks_->setColumnCount(2);
  tasks_->header()->setStretchLastSection(false);
  tasks_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
  tasks_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
  tasks_->setRootIsDecorated(false);
  tasks_->setAccessibleName(u"任务与测项"_s);
  right->addWidget(tasks_, 1);

  steps_ = new QWidget;
  steps_->setObjectName(u"guideDiagnoseSteps"_s);
  steps_->setLayout(right);
  split_->addWidget(steps_, 76);
  layout->addLayout(split_, 1);
  updateResponsiveLayout();

  const auto activate = [this](QTreeWidgetItem* item) {
    if (!item) return;
    if (item->data(0, Qt::UserRole + 2).isValid()) {
      groups_list_->setCurrentRow(item->data(0, Qt::UserRole + 2).toInt());
      search_->clear();
      return;
    }
    const auto id = item->data(0, Qt::UserRole).toString();
    if (!id.isEmpty())
      emit taskRequested(id, item->data(0, Qt::UserRole + 1).toString());
    else
      item->setExpanded(!item->isExpanded());
  };
  connect(tasks_, &QTreeWidget::itemClicked, this, activate);
  connect(tasks_, &QTreeWidget::itemActivated, this, activate);
  connect(groups_list_, &QListWidget::currentRowChanged, this, [this] {
    if (search_->text().isEmpty())
      refresh();
    else
      search_->clear();
  });
  connect(search_, &QLineEdit::textChanged, this, &GuideLibraryPanel::refresh);
  loadGroups();
}

void GuideLibraryPanel::loadGroups() {
  const QSignalBlocker block(groups_list_);
  groups_list_->clear();
  groups_ = navigation_.value(u"symptoms"_s).toArray();
  for (const auto& g : groups_) {
    const auto itemTitle = g.toObject()[u"title"_s].toString();
    auto* item = new QListWidgetItem(groups_list_);
    item->setData(Qt::AccessibleTextRole, itemTitle);
    auto* content = new QWidget;
    content->setObjectName(u"guideSymptomRow"_s);
    content->setMinimumHeight(48);
    content->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto* line = new QHBoxLayout(content);
    line->setContentsMargins(12, 8, 12, 8);
    auto* title = new QLabel(itemTitle);
    title->setWordWrap(true);
    line->addWidget(title, 1);
    auto* count = new QLabel(u"›"_s);
    count->setObjectName(u"muted"_s);
    line->addWidget(count);
    groups_list_->setItemWidget(item, content);
  }
  groups_list_->setCurrentRow(0);
  refresh();
}

void GuideLibraryPanel::showChecks(const QJsonArray& checks, int group) {
  auto* content = new QWidget;
  content->setObjectName(u"guideDiagnoseChecksContent"_s);
  auto* list = new QVBoxLayout(content);
  list->setContentsMargins(24, 0, 0, 0);
  list->setSpacing(0);
  if (!expanded_checks_.contains(group)) expanded_checks_[group].insert(0);
  for (int i = 0; i < checks.size(); ++i) {
    const auto step = checks.at(i).toArray();
    auto* heading = new QToolButton;
    heading->setProperty("guideCheckHeading", true);
    heading->setText(step.at(0).toString());
    heading->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    heading->setCheckable(true);
    heading->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    list->addWidget(heading);

    auto* body = new QWidget;
    auto* body_layout = new QVBoxLayout(body);
    body_layout->setContentsMargins(0, 0, 0, 12);
    body_layout->setSpacing(8);
    body->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);

    auto* instructions = new QLabel(step.at(1).toString());
    instructions->setObjectName(u"guideDiagnoseInstructions"_s);
    instructions->setWordWrap(true);
    body_layout->addWidget(instructions);

    auto* actions = new QGridLayout;
    int index = 0;
    const auto add = [&](QPushButton* button) {
      button->setObjectName(u"guideDiagnoseTask"_s);
      button->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Maximum);
      actions->addWidget(button, index / 2, index % 2, Qt::AlignLeft);
      ++index;
    };
    if (group == 0 && i == 0) {
      auto* status = new QPushButton(u"查看连接状态 ›"_s);
      add(status);
      connect(status, &QPushButton::clicked, this,
              &GuideLibraryPanel::statusRequested);
    }
    for (const auto& reference : step.at(2).toArray()) {
      const auto parts = reference.toString().split('/');
      const auto* task = catalog_.task(parts.value(0));
      if (!task) continue;
      const auto measure = parts.value(1);
      auto* button =
          new QPushButton(CheckButtonTitle(*task, measure) + u" ›"_s);
      add(button);
      connect(
          button, &QPushButton::clicked, this,
          [this, id = task->id, measure] { emit taskRequested(id, measure); });
    }
    actions->setColumnStretch(2, 1);
    body_layout->addLayout(actions);
    list->addWidget(body);

    connect(heading, &QToolButton::toggled, body,
            [this, heading, body, group, i](bool open) {
              body->setVisible(open);
              heading->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
              if (open)
                expanded_checks_[group].insert(i);
              else
                expanded_checks_[group].remove(i);
            });
    body->hide();
    heading->setArrowType(Qt::RightArrow);
    heading->setChecked(expanded_checks_[group].contains(i));
  }
  list->addStretch();
  checks_->setWidget(content);
}

void GuideLibraryPanel::addTask(const guide::Task& task,
                                QTreeWidgetItem* parent,
                                const QString& measurement,
                                const QString& query) {
  const bool whole =
      query.isEmpty() ||
      (task.id + u" "_s + task.title).contains(query, Qt::CaseInsensitive);
  QTreeWidgetItem* taskRow = nullptr;
  for (const auto& m : task.measurements) {
    if (!measurement.isEmpty() && m.id != measurement) continue;
    const auto label = labelFor(task, m);
    QString terms = m.id + u" "_s + label + u" "_s + m.description;
    if (task.id == u"power.first-dcbus")
      if (const auto* meta = guide::FindPowerMeta(m.id))
        terms += u" "_s + QString::fromUtf16(meta->tokens);
    if (const auto* scene = catalog_.scene(m.scene))
      terms += u" "_s + scene->title + u" "_s + scene->red.component + u" "_s +
               scene->red.schematic_net + u" "_s + scene->reference;
    if (!whole && !terms.contains(query, Qt::CaseInsensitive)) continue;
    if (task.measurements.size() > 1 && measurement.isEmpty() && !taskRow) {
      taskRow = row(tasks_, parent, task.title);
      taskRow->setData(0, Qt::UserRole, task.id);
      taskRow->setExpanded(!query.isEmpty());
    }
    auto* leaf = row(tasks_, taskRow ? taskRow : parent, label);
    leaf->setData(0, Qt::UserRole, task.id);
    leaf->setData(0, Qt::UserRole + 1, m.id);
    leaf->setToolTip(0, m.description);
    leaf->setText(1, RouteHint(task.id) + u"  ›"_s);
    leaf->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
    if (!tasks_->currentItem()) tasks_->setCurrentItem(leaf);
  }
}

void GuideLibraryPanel::refresh() {
  tasks_->clear();
  const auto query = search_->text().trimmed();
  const int selected = groups_list_->currentRow();
  const auto group = groups_.at(selected);
  const bool steps = query.isEmpty();
  checks_->setVisible(steps);
  tasks_->setVisible(!steps);
  groups_list_->setVisible(steps);
  count_->clear();
  if (!steps) {
    for (const auto& task : catalog_.tasks()) addTask(task, nullptr, {}, query);
    for (int i = 0; i < groups_.size(); ++i) {
      const auto symptom = groups_.at(i).toObject();
      const auto title = symptom[u"title"_s].toString();
      if (!(title + u" "_s + symptom[u"keywords"_s].toString())
               .contains(query, Qt::CaseInsensitive))
        continue;
      auto* match = row(tasks_, nullptr, title);
      match->setData(0, Qt::UserRole + 2, i);
      match->setText(1, u"查看排查步骤  ›"_s);
    }
    const int hits = tasks_->topLevelItemCount();
    hint_->setText(hits ? u"搜索结果"_s : u"没有匹配的任务或测项"_s);
    if (hits > 0) count_->setText(u"%1 项"_s.arg(hits));
  } else {
    const auto checks = group.toObject().value(u"checks"_s).toArray();
    hint_->setText(group.toObject()[u"title"_s].toString());
    count_->setText(u"%1 步排查"_s.arg(checks.size()));
    showChecks(checks, selected);
  }
}

void GuideLibraryPanel::updateResponsiveLayout() {
  if (!split_ || !index_ || !steps_ || !groups_list_) return;
  const bool narrow = width() > 0 && width() < 740;
  split_->setDirection(narrow ? QBoxLayout::TopToBottom
                              : QBoxLayout::LeftToRight);
  split_->setStretchFactor(index_, narrow ? 0 : 24);
  split_->setStretchFactor(steps_, narrow ? 1 : 76);
  groups_list_->setMinimumHeight(narrow ? 100 : 0);
  groups_list_->setMaximumHeight(narrow ? 140 : QWIDGETSIZE_MAX);
}

void GuideLibraryPanel::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  updateResponsiveLayout();
}
