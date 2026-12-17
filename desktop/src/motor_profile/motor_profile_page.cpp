/** @file motor_profile_page.cpp
 *  @brief 实现嵌入主窗口的电机手册档案编辑、导入导出与离开前草稿确认。
 */
#include "motor_profile_page.hpp"

#include <QAbstractButton>
#include <QBoxLayout>
#include <QDialog>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QTimer>
#include <algorithm>
#include <array>
#include <utility>

#include "appearance/appearance.hpp"
#include "motor_profile.hpp"
#include "shell/elided_label.hpp"

using namespace Qt::StringLiterals;

namespace motor_profile {
namespace {
class OriginalTextDelegate final : public QStyledItemDelegate {
 public:
  using QStyledItemDelegate::QStyledItemDelegate;
  QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem&,
                        const QModelIndex&) const override {
    auto* editor = new QPlainTextEdit(parent);
    editor->setTabChangesFocus(true);
    editor_ = editor;
    return editor;
  }
  void destroyEditor(QWidget* editor, const QModelIndex& index) const override {
    if (editor_ == editor) editor_.clear();
    QStyledItemDelegate::destroyEditor(editor, index);
  }
  void commitEditor() {
    if (editor_) emit commitData(editor_);
  }
  void setEditorData(QWidget* editor, const QModelIndex& index) const override {
    static_cast<QPlainTextEdit*>(editor)->setPlainText(
        index.data(Qt::EditRole).toString());
  }
  void setModelData(QWidget* editor, QAbstractItemModel* model,
                    const QModelIndex& index) const override {
    model->setData(index, static_cast<QPlainTextEdit*>(editor)->toPlainText(),
                   Qt::EditRole);
  }

 private:
  mutable QPointer<QPlainTextEdit> editor_;
};

class OriginalFieldsTable final : public QTableWidget {
 public:
  explicit OriginalFieldsTable(QWidget* parent = nullptr)
      : QTableWidget(parent) {
    row_layout_.setSingleShot(true);
    row_layout_.setInterval(50);
    connect(&row_layout_, &QTimer::timeout, this,
            &QTableWidget::resizeRowsToContents);
  }

  void fitColumns(bool contents_changed = false) {
    constexpr int kDeleteColWidth = 36;
    const int width = std::max(460, viewport()->width()) - kDeleteColWidth - 4;
    const std::array<int, 5> shares{18, 21, 11, 41, 9};
    bool widths_changed = false;
    for (int column = 0; column <= 5; ++column) {
      const int target =
          column == 5 ? kDeleteColWidth : width * shares[column] / 100;
      const int previous = columnWidth(column);
      if (previous == target) continue;
      setColumnWidth(column, target);
      widths_changed |= columnWidth(column) != previous;
    }
    if (contents_changed || (widths_changed && !isVisible())) {
      row_layout_.stop();
      resizeRowsToContents();
    } else if (widths_changed) {
      // 连续改变列宽时先更新列宽，等拖动停下来再按最终列宽换行。
      row_layout_.start();
    }
  }

 protected:
  void resizeEvent(QResizeEvent* event) override {
    QTableWidget::resizeEvent(event);
    fitColumns();
  }

 private:
  QTimer row_layout_;
};

QLabel* Text(const QString& text, QWidget* parent = nullptr) {
  auto* label = new QLabel(text, parent);
  label->setTextFormat(Qt::PlainText);
  return label;
}
}  // namespace

struct MotorProfilePage::Ui {
  Ui(MotorProfilePage* owner, QString path)
      : owner(owner), path(std::move(path)), library(this->path) {}

  QPushButton* button(const QString& text, const char* name, QBoxLayout* row) {
    auto* result = new QPushButton(text);
    result->setObjectName(QString::fromLatin1(name));
    result->setAutoDefault(false);
    row->addWidget(result);
    return result;
  }

  void setup() {
    auto* outer = new QVBoxLayout(owner);
    outer->setContentsMargins(16, 12, 16, 12);
    outer->setSpacing(0);

    auto* shell = new QFrame;
    shell->setObjectName(u"motorProfileShell"_s);
    auto* root = new QVBoxLayout(shell);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto* head = new QFrame;
    head->setObjectName(u"motorProfileHeader"_s);
    auto* header = new QVBoxLayout(head);
    header->setContentsMargins(18, 12, 18, 12);
    header->setSpacing(4);
    auto* title = Text(u"电机档案"_s);
    title->setObjectName(u"motorProfileTitle"_s);
    header->addWidget(title);
    auto* subtitle = Text(
        u"只录手册已有的固有参数，保留名称、原值、单位与条件；切换档案仅用于查看参考。"_s);
    subtitle->setObjectName(u"motorProfileSubtitle"_s);
    subtitle->setWordWrap(true);
    header->addWidget(subtitle);
    root->addWidget(head);

    auto* workspace = new QWidget;
    body = new QBoxLayout(QBoxLayout::LeftToRight, workspace);
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(0);
    auto* list_host = new QWidget;
    list_host->setObjectName(u"motorProfileListHost"_s);
    auto* list_host_layout = new QVBoxLayout(list_host);
    list_host_layout->setContentsMargins(0, 0, 0, 0);
    list_host_layout->setSpacing(0);
    list = new QListWidget;
    list->setObjectName(u"motorProfileList"_s);
    list->setAccessibleName(u"本机电机手册档案"_s);
    list->setWordWrap(true);
    list_host_layout->addWidget(list);
    body->addWidget(list_host);

    auto* scroll = new QScrollArea;
    scroll->setObjectName(u"motorProfileEditorScroll"_s);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setMinimumSize(0, 0);
    scroll->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    auto* editor = new QWidget;
    editor->setObjectName(u"motorProfileEditor"_s);
    auto* content = new QVBoxLayout(editor);
    content->setContentsMargins(18, 14, 18, 14);
    content->setSpacing(10);

    tools_layout = new QBoxLayout(QBoxLayout::LeftToRight);
    tools_layout->setContentsMargins(0, 0, 0, 0);
    tools_layout->setSpacing(8);
    auto* tools_left = new QHBoxLayout;
    tools_left->setContentsMargins(0, 0, 0, 0);
    tools_left->setSpacing(6);
    auto* create = button(u"新建档案"_s, "motorProfileNew", tools_left);
    auto* import_button =
        button(u"导入 JSON"_s, "motorProfileImport", tools_left);
    export_button = button(u"导出 JSON"_s, "motorProfileExport", tools_left);
    tools_left->addStretch();
    auto* tools_right = new QHBoxLayout;
    tools_right->setContentsMargins(0, 0, 0, 0);
    tools_right->setSpacing(8);
    filter_edit = new QLineEdit;
    filter_edit->setObjectName(u"motorProfileFilter"_s);
    filter_edit->setClearButtonEnabled(true);
    filter_edit->setPlaceholderText(u"筛选参数名 / 值 / 备注…"_s);
    filter_edit->setAccessibleName(u"筛选参数"_s);
    filter_edit->setMinimumWidth(80);
    filter_edit->setMaximumWidth(220);
    field_count = Text(u"共 0 项"_s);
    field_count->setObjectName(u"motorProfileFieldCount"_s);
    tools_right->addWidget(filter_edit, 1);
    tools_right->addWidget(field_count);
    delete_button = button(u"删除档案"_s, "motorProfileDelete", tools_right);
    tools_layout->addLayout(tools_left);
    tools_layout->addLayout(tools_right, 1);
    content->addLayout(tools_layout);

    metadata = new QGridLayout;
    metadata->setHorizontalSpacing(12);
    metadata->setVerticalSpacing(8);
    const QStringList labels{u"档案名"_s,
                             u"厂家（可空）"_s,
                             u"型号（可空）"_s,
                             u"手册版本（可空）"_s,
                             u"手册名称 / 来源（可空）"_s,
                             u"本机手册路径（可空）"_s};
    const std::array<const char*, 6> names{
        "motorProfileName",        "motorProfileManufacturer",
        "motorProfileModel",       "motorProfileRevision",
        "motorProfileSourceTitle", "motorProfileSourcePath"};
    for (int index = 0; index < 6; ++index) {
      auto* cell = new QWidget;
      auto* column = new QVBoxLayout(cell);
      column->setContentsMargins(0, 0, 0, 0);
      column->setSpacing(4);
      auto* label = Text(labels[index]);
      label->setObjectName(u"motorProfileFieldLabel"_s);
      label->setWordWrap(true);
      edits[index] = new QLineEdit;
      edits[index]->setObjectName(QString::fromLatin1(names[index]));
      edits[index]->setAccessibleName(labels[index]);
      column->addWidget(label);
      column->addWidget(edits[index]);
      cells.push_back(cell);
      QObject::connect(edits[index], &QLineEdit::textChanged, owner,
                       [this] { changed(); });
    }
    content->addLayout(metadata);

    auto* notes_label = Text(u"档案备注"_s);
    notes_label->setObjectName(u"motorProfileFieldLabel"_s);
    content->addWidget(notes_label);
    notes = new QPlainTextEdit;
    notes->setObjectName(u"motorProfileNotes"_s);
    notes->setMinimumHeight(34);
    notes->setMaximumHeight(52);
    content->addWidget(notes);

    table = new OriginalFieldsTable;
    table->setObjectName(u"motorProfileFields"_s);
    table->setColumnCount(6);
    table->setHorizontalHeaderLabels({u"参数原名"_s, u"原始值/范围/文本"_s,
                                      u"原始单位"_s, u"条件/原文备注"_s,
                                      u"页码"_s, QString{}});
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft |
                                                   Qt::AlignVCenter);
    table->verticalHeader()->hide();
    table->setWordWrap(true);
    // 长原文可能超过视口高度，按像素滚动以便完整核对每条手册条目。
    table->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    delegate = new OriginalTextDelegate(table);
    table->setItemDelegate(delegate);
    table->setMinimumHeight(210);
    table->setSelectionBehavior(QAbstractItemView::SelectItems);
    content->addWidget(table, 1);

    empty = Text(u"手册给出什么就添加什么，没有的参数不占空行。"_s);
    empty->setObjectName(u"muted"_s);
    empty->setWordWrap(true);
    content->addWidget(empty);
    auto* add = new QPushButton(u"+ 添加手册参数"_s);
    add->setObjectName(u"motorProfileAddRow"_s);
    add->setAutoDefault(false);
    content->addWidget(add, 0, Qt::AlignLeft);

    scroll->setWidget(editor);
    body->addWidget(scroll, 1);
    root->addWidget(workspace, 1);

    auto* footer = new QFrame;
    footer->setObjectName(u"motorProfileFooter"_s);
    auto* bottom = new QHBoxLayout(footer);
    bottom->setContentsMargins(18, 10, 18, 10);
    bottom->setSpacing(10);
    status = new ElidedLabel(Qt::ElideRight);
    status->setObjectName(u"motorProfileStatus"_s);
    status->setProperty("statusError", false);
    bottom->addWidget(status, 1);
    auto* save = button(u"保存档案"_s, "motorProfileSave", bottom);
    save->setProperty("guidePrimary", true);
    root->addWidget(footer);

    outer->addWidget(shell, 1);

    QObject::connect(save, &QPushButton::clicked, owner,
                     [this] { saveDraft(); });
    QObject::connect(create, &QPushButton::clicked, owner, [this] {
      if (resolveDraft()) showProfile({});
    });
    QObject::connect(add, &QPushButton::clicked, owner, [this] {
      clearFilter();
      const int row = table->rowCount();
      {
        const QSignalBlocker blocker(table);
        table->insertRow(row);
        populateRow(row, {});
      }
      table->resizeRowToContents(row);
      empty->setVisible(false);
      applyFilter();
      changed();
      table->scrollToBottom();
      table->setCurrentCell(row, 0);
      table->editItem(table->currentItem());
    });
    QObject::connect(filter_edit, &QLineEdit::textChanged, owner,
                     [this] { applyFilter(); });
    QObject::connect(notes, &QPlainTextEdit::textChanged, owner,
                     [this] { changed(); });
    QObject::connect(table, &QTableWidget::itemChanged, owner,
                     [this](QTableWidgetItem* item) {
                       table->resizeRowToContents(item->row());
                       applyFilter();
                       changed();
                     });
    QObject::connect(list, &QListWidget::currentItemChanged, owner,
                     [this](QListWidgetItem* item) {
                       if (filling || !item) return;
                       const auto id = item->data(Qt::UserRole).toString();
                       if (id == draft.id) return;
                       if (resolveDraft())
                         select(id);
                       else
                         selectListItem(draft.id);
                     });
    QObject::connect(import_button, &QPushButton::clicked, owner,
                     [this] { importFile(); });
    QObject::connect(export_button, &QPushButton::clicked, owner,
                     [this] { exportFile(); });
    QObject::connect(delete_button, &QPushButton::clicked, owner,
                     [this] { remove(); });
  }

  void message(const QString& text, bool error = false) {
    status->setFullText(text);
    if (status_error == error) return;
    status_error = error;
    status->setProperty("statusError", error);
    status->style()->unpolish(status);
    status->style()->polish(status);
  }

  void changed() {
    if (filling) return;
    dirty = true;
    export_button->setEnabled(true);
    const auto draft_status = u"尚未保存的本机草稿"_s;
    if (status_error || status->fullText() != draft_status)
      message(draft_status);
  }

  MotorProfile readDraft() const {
    auto result = draft;
    result.name = edits[0]->text();
    result.manufacturer = edits[1]->text();
    result.model = edits[2]->text();
    result.revision = edits[3]->text();
    result.source_title = edits[4]->text();
    result.source_path = edits[5]->text();
    result.notes = notes->toPlainText();
    result.fields.clear();
    for (int row = 0; row < table->rowCount(); ++row)
      result.fields.append(
          {table->item(row, 0)->text(), table->item(row, 1)->text(),
           table->item(row, 2)->text(), table->item(row, 3)->text(),
           table->item(row, 4)->text()});
    return result;
  }

  void selectListItem(const QString& id) {
    const QSignalBlocker blocker(list);
    list->setCurrentRow(-1);
    for (int row = 0; row < list->count(); ++row)
      if (list->item(row)->data(Qt::UserRole).toString() == id)
        list->setCurrentRow(row);
  }

  void rebuildList(const QString& id) {
    const QSignalBlocker blocker(list);
    list->clear();
    for (const auto& profile : library.profiles()) {
      QStringList description{profile.name};
      QStringList identity;
      for (const auto& value :
           {profile.manufacturer, profile.model, profile.revision})
        if (!value.isEmpty()) identity.append(value);
      if (!identity.isEmpty()) description.append(identity.join(u" · "_s));
      description.append(u"%1 项手册参数"_s.arg(profile.fields.size()));
      auto* item = new QListWidgetItem(description.join(u'\n'), list);
      item->setData(Qt::UserRole, profile.id);
    }
    selectListItem(id);
  }

  void populateRow(int row, const MotorProfileField& field) {
    const std::array<QString, 5> values{field.name, field.value, field.unit,
                                        field.notes, field.page};
    for (int column = 0; column < 5; ++column)
      table->setItem(row, column, new QTableWidgetItem(values[column]));
    auto* remove = new QPushButton(u"×"_s);
    remove->setObjectName(u"motorProfileRemoveRow"_s);
    remove->setAccessibleName(u"删除此参数行"_s);
    remove->setAutoDefault(false);
    table->setCellWidget(row, 5, remove);
    QObject::connect(remove, &QPushButton::clicked, owner, [this, remove] {
      for (int r = 0; r < table->rowCount(); ++r) {
        if (table->cellWidget(r, 5) != remove) continue;
        table->removeRow(r);
        empty->setVisible(table->rowCount() == 0);
        applyFilter();
        changed();
        break;
      }
    });
  }

  void clearFilter() {
    if (!filter_edit || filter_edit->text().isEmpty()) return;
    const QSignalBlocker b(filter_edit);
    filter_edit->clear();
  }

  void applyFilter() {
    if (!table || !field_count) return;
    const QString query =
        filter_edit ? filter_edit->text().trimmed() : QString{};
    const int total = table->rowCount();
    int visible = 0;
    for (int row = 0; row < total; ++row) {
      bool match = query.isEmpty();
      if (!match) {
        for (int col = 0; col <= 3; ++col) {
          const auto* item = table->item(row, col);
          if (item && item->text().contains(query, Qt::CaseInsensitive)) {
            match = true;
            break;
          }
        }
      }
      table->setRowHidden(row, !match);
      if (match) ++visible;
    }
    field_count->setText(query.isEmpty()
                             ? u"共 %1 项"_s.arg(total)
                             : u"显示 %1 / %2 项"_s.arg(visible).arg(total));
  }

  void showProfile(const MotorProfile& profile) {
    filling = true;
    clearFilter();
    const QSignalBlocker blocker(table);
    draft = profile;
    const std::array<QString, 6> values{
        profile.name,     profile.manufacturer, profile.model,
        profile.revision, profile.source_title, profile.source_path};
    for (int index = 0; index < 6; ++index)
      edits[index]->setText(values[index]);
    notes->setPlainText(profile.notes);
    table->setRowCount(0);
    table->setRowCount(profile.fields.size());
    for (int row = 0; row < table->rowCount(); ++row)
      populateRow(row, profile.fields[row]);
    empty->setVisible(profile.fields.isEmpty());
    // 整表行高在所有数据就位后一次计算。
    table->fitColumns(true);
    applyFilter();
    dirty = false;
    filling = false;
    selectListItem(profile.id);
    delete_button->setEnabled(!profile.id.isEmpty());
    export_button->setEnabled(!profile.id.isEmpty());
    message(profile.id.isEmpty() ? u"新档案：各厂家字段可以不同。"_s
                                 : u"本机手册原始资料"_s);
  }

  void select(const QString& id) {
    for (const auto& profile : library.profiles())
      if (profile.id == id) {
        showProfile(profile);
        return;
      }
    message(u"档案已不存在，请重新选择或新建档案。"_s, true);
  }

  bool saveDraft() {
    delegate->commitEditor();
    auto profile = readDraft();
    QString error;
    if (!library.reload(&error)) {
      message(error, true);
      return false;
    }
    const auto id = library.save(profile, &error);
    if (id.isEmpty()) {
      message(error, true);
      return false;
    }
    profile.id = id;
    draft = profile;
    dirty = false;
    rebuildList(id);
    delete_button->setEnabled(true);
    export_button->setEnabled(true);
    message(u"已保存到本机档案库 · %1 项手册参数"_s.arg(profile.fields.size()));
    return true;
  }

  QMessageBox::StandardButton ask(const QString& title, const QString& text,
                                  QMessageBox::StandardButtons buttons,
                                  const char* name) {
    QMessageBox box(QMessageBox::Question, title, text, buttons, owner);
    box.setObjectName(QString::fromLatin1(name));
    box.setTextFormat(Qt::PlainText);
    box.setWindowModality(Qt::WindowModal);
    for (const auto& label :
         std::array<std::pair<QMessageBox::StandardButton, QString>, 5>{
             {{QMessageBox::Save, u"保存"_s},
              {QMessageBox::Discard, u"不保存"_s},
              {QMessageBox::Cancel, u"取消"_s},
              {QMessageBox::Yes, u"删除"_s},
              {QMessageBox::No, u"取消"_s}}})
      if (auto* button = box.button(label.first)) button->setText(label.second);
    box.setDefaultButton(buttons.testFlag(QMessageBox::Cancel)
                             ? QMessageBox::Cancel
                             : QMessageBox::No);
    return static_cast<QMessageBox::StandardButton>(box.exec());
  }

  bool resolveDraft() {
    delegate->commitEditor();
    if (!dirty) return true;
    const auto answer =
        ask(u"保存档案更改？"_s, u"当前本机草稿尚未保存。"_s,
            QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
            "motorProfileUnsaved");
    if (answer == QMessageBox::Save) return saveDraft();
    if (answer != QMessageBox::Discard) return false;
    for (const auto& profile : library.profiles()) {
      if (profile.id != draft.id) continue;
      showProfile(profile);
      return true;
    }
    showProfile({});
    return true;
  }

  QString chooseFile(bool save) {
    QFileDialog dialog(owner,
                       save ? u"导出电机手册档案"_s : u"导入电机手册档案"_s);
    dialog.setObjectName(save ? u"motorProfileExportFile"_s
                              : u"motorProfileImportFile"_s);
    dialog.setWindowModality(Qt::WindowModal);
    dialog.setNameFilter(u"电机手册档案 (*.json);;所有文件 (*)"_s);
    dialog.setAcceptMode(save ? QFileDialog::AcceptSave
                              : QFileDialog::AcceptOpen);
    dialog.setFileMode(save ? QFileDialog::AnyFile : QFileDialog::ExistingFile);
    dialog.setDefaultSuffix(u"json"_s);
    if (save) dialog.selectFile(u"motor-profile.json"_s);
    return dialog.exec() == QDialog::Accepted ? dialog.selectedFiles().first()
                                              : QString{};
  }

  void importFile() {
    const auto file = chooseFile(false);
    if (file.isEmpty() || !resolveDraft()) return;
    QString error;
    if (!library.reload(&error)) {
      message(error, true);
      return;
    }
    const auto id = library.importFile(file, &error);
    if (id.isEmpty()) {
      message(error, true);
      return;
    }
    rebuildList(id);
    select(id);
    message(u"已作为新档案导入本机资料库。"_s);
  }

  void exportFile() {
    if (!resolveDraft()) return;
    if (draft.id.isEmpty()) {
      message(u"请先保存档案再导出。"_s, true);
      return;
    }
    const auto file = chooseFile(true);
    if (file.isEmpty()) return;
    QString error;
    if (!library.exportFile(draft.id, file, &error)) {
      message(error, true);
      return;
    }
    message(u"已导出已保存的档案。"_s);
  }

  void remove() {
    if (!resolveDraft() || draft.id.isEmpty()) return;
    if (ask(u"删除档案？"_s, u"删除本机档案“%1”？"_s.arg(draft.name),
            QMessageBox::Yes | QMessageBox::No,
            "motorProfileDeleteConfirmation") != QMessageBox::Yes)
      return;
    QString error;
    if (!library.remove(draft.id, &error)) {
      message(error, true);
      return;
    }
    const auto profile = library.profiles().isEmpty()
                             ? MotorProfile{}
                             : library.profiles().first();
    rebuildList(profile.id);
    showProfile(profile);
    message(u"档案已从本机资料库删除。"_s);
  }

  void resize() {
    const int effective_width = owner->width() > 0 ? owner->width() : 1120;
    const bool narrow = effective_width < 760;
    if (tools_layout) {
      tools_layout->setDirection(narrow ? QBoxLayout::TopToBottom
                                        : QBoxLayout::LeftToRight);
    }
    body->setDirection(narrow ? QBoxLayout::TopToBottom
                              : QBoxLayout::LeftToRight);
    list->setMinimumWidth(narrow ? 0 : 200);
    list->setMaximumWidth(narrow ? QWIDGETSIZE_MAX : 236);
    list->setMaximumHeight(narrow ? 120 : QWIDGETSIZE_MAX);
    const int columns = narrow ? 2 : 3;
    if (columns != metadata_columns) {
      while (auto* item = metadata->takeAt(0)) delete item;
      for (int index = 0; index < cells.size(); ++index)
        metadata->addWidget(cells[index], index / columns, index % columns);
      for (int col = 0; col < 3; ++col)
        metadata->setColumnStretch(col, col < columns ? 1 : 0);
      metadata_columns = columns;
    }
  }

  MotorProfilePage* owner;
  QString path;
  MotorProfileLibrary library;
  AppearanceTheme appearance;
  MotorProfile draft;
  bool dirty = false, filling = false, status_error = false;
  int metadata_columns = 0;
  QBoxLayout* body = nullptr;
  QBoxLayout* tools_layout = nullptr;
  QListWidget* list = nullptr;
  QGridLayout* metadata = nullptr;
  QVector<QWidget*> cells;
  std::array<QLineEdit*, 6> edits{};
  QLineEdit* filter_edit = nullptr;
  QLabel* field_count = nullptr;
  QPlainTextEdit* notes = nullptr;
  OriginalFieldsTable* table = nullptr;
  OriginalTextDelegate* delegate = nullptr;
  QLabel* empty = nullptr;
  ElidedLabel* status = nullptr;
  QPushButton* delete_button = nullptr;
  QPushButton* export_button = nullptr;
};

MotorProfilePage::MotorProfilePage(QString storage_file,
                                   const AppearanceTheme& appearance,
                                   QWidget* parent)
    : QWidget(parent),
      ui_(std::make_unique<Ui>(this, std::move(storage_file))) {
  setObjectName(u"motorProfilePage"_s);
  setAttribute(Qt::WA_StyledBackground);
  ui_->setup();
  setAppearance(appearance);
  const bool missing = !QFileInfo::exists(ui_->path);
  QString error;
  if (!ui_->library.reload(&error)) {
    ui_->showProfile({});
    ui_->message(error, true);
  } else {
    if (missing &&
        ui_->library.importFile(u":/motor-profiles/2804-a0.json"_s, &error)
            .isEmpty())
      ui_->message(error, true);
    const auto profile = ui_->library.profiles().isEmpty()
                             ? MotorProfile{}
                             : ui_->library.profiles().first();
    ui_->rebuildList(profile.id);
    ui_->showProfile(profile);
    if (!error.isEmpty()) ui_->message(error, true);
  }
  ui_->resize();
}

MotorProfilePage::~MotorProfilePage() = default;

void MotorProfilePage::setAppearance(const AppearanceTheme& appearance) {
  ui_->appearance = appearance;
  ui_->message(ui_->status->fullText(), ui_->status_error);
}

bool MotorProfilePage::hasModalOperation() const {
  for (auto* child :
       findChildren<QDialog*>(QString{}, Qt::FindDirectChildrenOnly)) {
    if (child->isVisible() && child->isModal()) return true;
  }
  return false;
}

bool MotorProfilePage::confirmLeave() {
  if (hasModalOperation()) return false;
  return ui_->resolveDraft();
}

void MotorProfilePage::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  if (ui_) ui_->resize();
}

void MotorProfilePage::showEvent(QShowEvent* event) {
  QWidget::showEvent(event);
  if (ui_) ui_->resize();
}

}  // namespace motor_profile
