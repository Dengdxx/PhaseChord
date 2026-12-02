/** @file motor_profile_dialog.cpp
 *  @brief 实现手册档案的本地编辑、导入导出和未保存草稿确认。
 */
#include "motor_profile_dialog.hpp"

#include <QAbstractButton>
#include <QBoxLayout>
#include <QCloseEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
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
#include <QScreen>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <algorithm>
#include <array>
#include <utility>

#include "appearance/appearance.hpp"
#include "motor_profile.hpp"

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
  using QTableWidget::QTableWidget;
  void fitColumns() {
    const int width = std::max(680, viewport()->width()) - 44;
    const std::array<int, 5> shares{20, 17, 13, 36, 14};
    for (int column = 0; column < 5; ++column)
      setColumnWidth(column, width * shares[column] / 100);
    setColumnWidth(5, 44);
    resizeRowsToContents();
  }

 protected:
  void resizeEvent(QResizeEvent* event) override {
    QTableWidget::resizeEvent(event);
    fitColumns();
  }
};

QLabel* Text(const QString& text, QWidget* parent = nullptr) {
  auto* label = new QLabel(text, parent);
  label->setTextFormat(Qt::PlainText);
  return label;
}
}  // namespace

struct MotorProfileDialog::Ui {
  Ui(MotorProfileDialog* owner, QString path)
      : owner(owner), path(std::move(path)), library(this->path) {}

  QPushButton* button(const QString& text, const char* name, QBoxLayout* row) {
    auto* result = new QPushButton(text);
    result->setObjectName(QString::fromLatin1(name));
    result->setAutoDefault(false);
    row->addWidget(result);
    return result;
  }

  void setup() {
    auto* root = new QVBoxLayout(owner);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    auto* head = new QFrame;
    head->setObjectName(u"motorProfileHeader"_s);
    auto* header = new QVBoxLayout(head);
    header->setContentsMargins(20, 14, 20, 14);
    auto* title = Text(u"电机手册档案"_s);
    title->setObjectName(u"motorProfileTitle"_s);
    header->addWidget(title);
    auto* subtitle = Text(
        u"只录手册已有的固有参数，保留名称、原值、单位与条件；不修改设备配置。"_s);
    subtitle->setWordWrap(true);
    header->addWidget(subtitle);
    root->addWidget(head);

    auto* workspace = new QWidget;
    body = new QBoxLayout(QBoxLayout::LeftToRight, workspace);
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(0);
    list = new QListWidget;
    list->setObjectName(u"motorProfileList"_s);
    list->setAccessibleName(u"本机电机手册档案"_s);
    list->setWordWrap(true);
    body->addWidget(list);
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
    content->setSpacing(12);
    auto* tools = new QHBoxLayout;
    tools->setSpacing(8);
    auto* create = button(u"新建档案"_s, "motorProfileNew", tools);
    auto* import_button = button(u"导入 JSON"_s, "motorProfileImport", tools);
    export_button = button(u"导出 JSON"_s, "motorProfileExport", tools);
    delete_button = button(u"删除档案"_s, "motorProfileDelete", tools);
    tools->addStretch();
    content->addLayout(tools);
    metadata = new QGridLayout;
    metadata->setHorizontalSpacing(14);
    metadata->setVerticalSpacing(10);
    const QStringList labels{
        u"档案名（必填）"_s,         u"厂家（可空）"_s,
        u"型号（可空）"_s,           u"手册版本（可空）"_s,
        u"手册名称／来源（可空）"_s, u"本机手册路径（可空）"_s};
    const std::array<const char*, 6> names{
        "motorProfileName",        "motorProfileManufacturer",
        "motorProfileModel",       "motorProfileRevision",
        "motorProfileSourceTitle", "motorProfileSourcePath"};
    for (int index = 0; index < 6; ++index) {
      auto* cell = new QWidget;
      auto* column = new QVBoxLayout(cell);
      column->setContentsMargins(0, 0, 0, 0);
      auto* label = Text(labels[index]);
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
    content->addWidget(Text(u"档案备注（可空）"_s));
    notes = new QPlainTextEdit;
    notes->setObjectName(u"motorProfileNotes"_s);
    notes->setMaximumHeight(64);
    notes->setMinimumHeight(44);
    content->addWidget(notes);
    table = new OriginalFieldsTable;
    table->setObjectName(u"motorProfileFields"_s);
    table->setColumnCount(6);
    table->setHorizontalHeaderLabels({u"参数原名"_s, u"原始值\n范围／文本"_s,
                                      u"原始单位"_s, u"条件／原文备注"_s,
                                      u"页码"_s, QString{}});
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    table->verticalHeader()->hide();
    table->setWordWrap(true);
    // 长原文可能超过整个视口，允许滚动查看单行内尚未显示的部分。
    table->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    delegate = new OriginalTextDelegate(table);
    table->setItemDelegate(delegate);
    table->setMinimumHeight(240);
    table->setSelectionBehavior(QAbstractItemView::SelectItems);
    content->addWidget(table, 1);
    empty = Text(u"手册给出什么就添加什么，没有的参数不占空行。"_s);
    empty->setWordWrap(true);
    content->addWidget(empty);
    auto* add = new QPushButton(u"＋ 添加手册参数"_s);
    add->setObjectName(u"motorProfileAddRow"_s);
    add->setAutoDefault(false);
    content->addWidget(add, 0, Qt::AlignLeft);
    scroll->setWidget(editor);
    body->addWidget(scroll, 1);
    root->addWidget(workspace, 1);

    auto* footer = new QFrame;
    footer->setObjectName(u"motorProfileFooter"_s);
    auto* bottom = new QHBoxLayout(footer);
    bottom->setContentsMargins(20, 12, 20, 12);
    status = Text({});
    status->setObjectName(u"motorProfileStatus"_s);
    status->setWordWrap(true);
    status->setMinimumWidth(0);
    bottom->addWidget(status, 1);
    auto* close = button(u"关闭"_s, "motorProfileClose", bottom);
    auto* save = button(u"保存档案"_s, "motorProfileSave", bottom);
    root->addWidget(footer);
    QObject::connect(close, &QPushButton::clicked, owner, &QWidget::close);
    QObject::connect(save, &QPushButton::clicked, owner,
                     [this] { saveDraft(); });
    QObject::connect(create, &QPushButton::clicked, owner, [this] {
      if (resolveDraft()) showProfile({});
    });
    QObject::connect(add, &QPushButton::clicked, owner, [this] {
      appendRow({});
      changed();
      table->scrollToBottom();
      table->setCurrentCell(table->rowCount() - 1, 0);
      table->editItem(table->currentItem());
    });
    QObject::connect(notes, &QPlainTextEdit::textChanged, owner,
                     [this] { changed(); });
    QObject::connect(table, &QTableWidget::itemChanged, owner, [this] {
      table->resizeRowsToContents();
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
    status_error = error;
    status->setText(text);
    status->setStyleSheet(
        u"color: %1;"_s.arg((error ? appearance.statusDangerInk()
                                   : appearance.panelMuted(QColor("#66645c")))
                                .name()));
  }

  void changed() {
    if (filling) return;
    dirty = true;
    export_button->setEnabled(true);
    message(u"尚未保存的本机草稿"_s);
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

  void appendRow(const MotorProfileField& field) {
    const int row = table->rowCount();
    table->insertRow(row);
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
      for (int row = 0; row < table->rowCount(); ++row) {
        if (table->cellWidget(row, 5) != remove) continue;
        table->removeRow(row);
        empty->setVisible(table->rowCount() == 0);
        changed();
        break;
      }
    });
    empty->setVisible(false);
    table->resizeRowsToContents();
  }

  void showProfile(const MotorProfile& profile) {
    filling = true;
    const QSignalBlocker blocker(table);
    draft = profile;
    const std::array<QString, 6> values{
        profile.name,     profile.manufacturer, profile.model,
        profile.revision, profile.source_title, profile.source_path};
    for (int index = 0; index < 6; ++index)
      edits[index]->setText(values[index]);
    notes->setPlainText(profile.notes);
    table->setRowCount(0);
    for (const auto& field : profile.fields) appendRow(field);
    empty->setVisible(profile.fields.isEmpty());
    table->fitColumns();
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
    const bool narrow = owner->width() < 760;
    body->setDirection(narrow ? QBoxLayout::TopToBottom
                              : QBoxLayout::LeftToRight);
    list->setMinimumWidth(narrow ? 0 : 180);
    list->setMaximumWidth(narrow ? QWIDGETSIZE_MAX : 240);
    list->setMaximumHeight(narrow ? 120 : QWIDGETSIZE_MAX);
    const int columns = narrow ? 2 : 3;
    if (columns != metadata_columns) {
      while (auto* item = metadata->takeAt(0)) delete item;
      for (int index = 0; index < cells.size(); ++index)
        metadata->addWidget(cells[index], index / columns, index % columns);
      metadata_columns = columns;
    }
    table->fitColumns();
  }

  MotorProfileDialog* owner;
  QString path;
  MotorProfileLibrary library;
  AppearanceTheme appearance;
  MotorProfile draft;
  bool dirty = false, filling = false, status_error = false;
  int metadata_columns = 0;
  QBoxLayout* body = nullptr;
  QListWidget* list = nullptr;
  QGridLayout* metadata = nullptr;
  QVector<QWidget*> cells;
  std::array<QLineEdit*, 6> edits{};
  QPlainTextEdit* notes = nullptr;
  OriginalFieldsTable* table = nullptr;
  OriginalTextDelegate* delegate = nullptr;
  QLabel* empty = nullptr;
  QLabel* status = nullptr;
  QPushButton* delete_button = nullptr;
  QPushButton* export_button = nullptr;
};

MotorProfileDialog::MotorProfileDialog(QString storage_file,
                                       const AppearanceTheme& appearance,
                                       QWidget* parent)
    : QDialog(parent),
      ui_(std::make_unique<Ui>(this, std::move(storage_file))) {
  setObjectName(u"motorProfileDialog"_s);
  setWindowTitle(u"电机手册档案"_s);
  setWindowModality(Qt::NonModal);
  QFont text = font();
  text.setFamilies({u"Microsoft YaHei UI"_s, u"Microsoft YaHei"_s,
                    u"Noto Sans CJK SC"_s, u"sans-serif"_s});
  text.setPixelSize(16);
  setFont(text);
  setMinimumSize(480, 360);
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
  QSize initial(1120, 760);
  if (const auto* display = screen())
    initial =
        initial.boundedTo(display->availableGeometry().size() - QSize(28, 28));
  resize(initial);
  ui_->resize();
}

MotorProfileDialog::~MotorProfileDialog() = default;

void MotorProfileDialog::setAppearance(const AppearanceTheme& appearance) {
  ui_->appearance = appearance;
  const auto surface = appearance.surface().name();
  const auto line = appearance.panelMuted(QColor("#e2e0d6")).name();
  const auto ink = appearance.text().name();
  const auto accent = appearance.accent().name();
  const auto selected = appearance.selectionBackground().name();
  const auto selected_ink = appearance.selectionText(appearance.text()).name();
  setStyleSheet(
      uR"(
    QDialog, QWidget#motorProfileEditor { background: %1; color: %2; }
    QLabel, QLineEdit, QPlainTextEdit, QListWidget, QTableWidget, QHeaderView, QPushButton { font-size: 16px; color: %2; }
    QLabel#motorProfileTitle { font-size: 22px; font-weight: 600; }
    QFrame#motorProfileHeader, QFrame#motorProfileFooter { border: 0; background: %1; }
    QFrame#motorProfileHeader { border-bottom: 1px solid %3; }
    QFrame#motorProfileFooter { border-top: 1px solid %3; }
    QListWidget#motorProfileList { background: %4; border: 0; border-right: 1px solid %3; }
    QListWidget::item { padding: 10px 12px; }
    QListWidget::item:selected { background: %5; color: %6; }
    QLineEdit, QPlainTextEdit, QTableWidget { background: %1; border: 1px solid %3; border-radius: 4px; padding: 5px; selection-background-color: %5; selection-color: %6; }
    QTableWidget { gridline-color: %3; padding: 0; }
    QTableWidget::item { padding: 5px 4px; }
    QHeaderView::section { background: %7; border: 0; border-bottom: 1px solid %3; padding: 8px; }
    QPushButton { background: %1; border: 1px solid %3; border-radius: 4px; padding: 5px 10px; min-height: 24px; }
    QPushButton:focus, QLineEdit:focus, QPlainTextEdit:focus { border-color: %8; }
    QPushButton#motorProfileSave { background: %8; border-color: %8; color: %9; }
    QPushButton:disabled { color: %10; }
    QPushButton#motorProfileRemoveRow { border: 0; padding: 0; min-height: 30px; }
  )"_s.arg(surface, ink, line, appearance.background().name(), selected,
           selected_ink, appearance.subtleBackground().name(), accent,
           appearance.semanticInk(Qt::white, appearance.accent()).name(),
           appearance.panelMuted(QColor("#66645c")).name()));
  ui_->message(ui_->status->text(), ui_->status_error);
}

void MotorProfileDialog::reject() { close(); }

void MotorProfileDialog::closeEvent(QCloseEvent* event) {
  // 主窗口可在资料窗的模态操作期间请求关闭，须先让该操作正常返回。
  for (auto* child :
       findChildren<QDialog*>(QString{}, Qt::FindDirectChildrenOnly)) {
    if (!child->isVisible() || !child->isModal()) continue;
    event->ignore();
    return;
  }
  if (!ui_->resolveDraft()) {
    event->ignore();
    return;
  }
  setResult(QDialog::Rejected);
  event->accept();
}

void MotorProfileDialog::resizeEvent(QResizeEvent* event) {
  QDialog::resizeEvent(event);
  if (ui_) ui_->resize();
}

}  // namespace motor_profile
