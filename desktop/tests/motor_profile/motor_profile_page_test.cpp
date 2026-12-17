/** @file motor_profile_page_test.cpp
 *  @brief
 * 通过真实控件验证嵌入式电机档案页的资料编辑、持久化、响应式布局与离开确认。
 */

#include "motor_profile/motor_profile_page.hpp"

#include <QAbstractButton>
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFontMetrics>
#include <QGridLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QScrollArea>
#include <QScrollBar>
#include <QStringList>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QWidget>
#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "appearance/appearance.hpp"
#include "motor_profile/motor_profile.hpp"

using namespace Qt::StringLiterals;
using motor_profile::MotorProfile;
using motor_profile::MotorProfileLibrary;
using motor_profile::MotorProfilePage;

namespace {
void Require(bool condition, const char* message) {
  if (condition) return;
  std::fprintf(stderr, "%s\n", message);
  std::exit(1);
}

template <typename Widget>
Widget* Child(QWidget& owner, const QString& name) {
  auto* child = owner.findChild<Widget*>(name);
  if (!child) std::fprintf(stderr, "missing control: %s\n", qPrintable(name));
  Require(child != nullptr, "motor profile control must exist");
  return child;
}

template <typename Predicate>
bool WaitUntil(Predicate&& predicate) {
  QElapsedTimer timeout;
  timeout.start();
  while (!predicate() && timeout.elapsed() < 3000)
    QApplication::processEvents(QEventLoop::AllEvents, 20);
  return predicate();
}

void Settle() {
  for (int pass = 0; pass < 8; ++pass) {
    QApplication::sendPostedEvents();
    QApplication::processEvents(QEventLoop::AllEvents, 20);
  }
}

void Show(MotorProfilePage& page) {
  Require(page.objectName() == u"motorProfilePage"_s,
          "page must expose its stable object name");
  Require(page.findChild<QAbstractButton*>(u"motorProfileClose"_s) == nullptr,
          "embedded motor profile page must not show a dialog Close button");
  page.setAttribute(Qt::WA_DontShowOnScreen);
  page.resize(1120, 720);
  page.show();
  Settle();
  Require(page.isVisible(), "the motor profile page must open cleanly");
}

void Click(QWidget& owner, const QString& name) {
  auto* button = Child<QAbstractButton>(owner, name);
  Require(button->isEnabled(), "requested profile action must be enabled");
  button->click();
  Settle();
}

template <typename Action>
void Answer(MotorProfilePage& page, const QString& name,
            QMessageBox::StandardButton answer, Action&& action) {
  bool answered = false;
  QTimer responder;
  QObject::connect(&responder, &QTimer::timeout, &page, [&] {
    for (auto* box : page.findChildren<QMessageBox*>(name)) {
      if (!box->isVisible()) continue;
      Require(box->windowModality() == Qt::WindowModal,
              "confirmation must stay scoped to its host window");
      auto* button = box->button(answer);
      Require(button != nullptr,
              "confirmation must offer the requested choice");
      answered = true;
      responder.stop();
      button->click();
      return;
    }
  });
  responder.start(1);
  action();
  Require(WaitUntil([&] { return answered; }),
          "the expected confirmation did not appear");
  Settle();
}

void Write(const QString& path, const QByteArray& bytes) {
  QFile file(path);
  Require(file.open(QIODevice::WriteOnly), "cannot write local test fixture");
  Require(file.write(bytes) == bytes.size(), "incomplete local test fixture");
}

QByteArray Read(const QString& path) {
  QFile file(path);
  Require(file.open(QIODevice::ReadOnly), "cannot read local test fixture");
  return file.readAll();
}

QVector<MotorProfile> Profiles(const QString& path) {
  MotorProfileLibrary library(path);
  QString error;
  if (!library.reload(&error)) std::fprintf(stderr, "%s\n", qPrintable(error));
  Require(error.isEmpty(), "saved library must reload through the core API");
  return library.profiles();
}

MotorProfile ProfileNamed(const QString& path, const QString& name) {
  const auto profiles = Profiles(path);
  const auto found =
      std::find_if(profiles.cbegin(), profiles.cend(),
                   [&](const auto& profile) { return profile.name == name; });
  Require(found != profiles.cend(), "the saved profile must be present");
  return *found;
}

void Select(MotorProfilePage& page, const QString& name) {
  auto* list = Child<QListWidget>(page, u"motorProfileList"_s);
  for (int row = 0; row < list->count(); ++row) {
    if (!list->item(row)->text().contains(name)) continue;
    list->setCurrentRow(row);
    Settle();
    return;
  }
  Require(false, "the requested profile must appear in the list");
}

void SetCell(QTableWidget& table, int row, int column, const QString& text) {
  Require(row < table.rowCount() && column < 5,
          "editable field cell must exist");
  if (!table.item(row, column))
    table.setItem(row, column, new QTableWidgetItem);
  table.item(row, column)->setText(text);
}

QString Cell(const QTableWidget& table, int row, int column) {
  Require(table.item(row, column) != nullptr,
          "loaded field cell must contain an item");
  return table.item(row, column)->text();
}

void CaptureProfileLayouts(MotorProfilePage& page, const QString& path) {
  auto* scroll = Child<QScrollArea>(page, u"motorProfileEditorScroll"_s);
  auto* table = Child<QTableWidget>(page, u"motorProfileFields"_s);
  Require(QDir().mkpath(QFileInfo(path).absolutePath()),
          "cannot create the requested screenshot directory");
  const auto capture = [&](QSize size, const QString& output) {
    page.resize(size);
    Settle();
    scroll->verticalScrollBar()->setValue(
        size.width() >= 760 ? 0 : scroll->verticalScrollBar()->maximum());
    table->horizontalScrollBar()->setValue(0);
    table->scrollToItem(table->item(0, 0), QAbstractItemView::PositionAtTop);
    Settle();
    scroll->ensureWidgetVisible(table->horizontalHeader(), 0, 0);
    Settle();
    const auto header = table->horizontalHeader();
    const QRect header_area(header->mapTo(scroll->viewport(), QPoint{}),
                            header->size());
    const auto first = table->visualItemRect(table->item(0, 0));
    const QRect first_area(
        table->viewport()->mapTo(scroll->viewport(), first.topLeft()),
        first.size());
    Require(page.size() == size &&
                scroll->viewport()->rect().intersects(header_area) &&
                scroll->viewport()->rect().intersects(first_area),
            "profile screenshots must show the table header and first handbook "
            "field");
    Require(page.grab().save(output, "PNG"),
            "cannot save the requested profile editor screenshot");
  };
  capture(QSize(1120, 720), path);
  const QFileInfo target(path);
  capture(QSize(600, 500),
          target.dir().filePath(target.completeBaseName() + u"-narrow.png"_s));
  page.resize(1120, 720);
  scroll->verticalScrollBar()->setValue(0);
  Settle();
}

void TestCrudAndLayout(const QString& path, const QString& screenshot) {
  const AppearanceTheme theme;
  const QString original_name = u"真实控件创建的电机资料"_s;
  const QString updated_name = u"更新后的电机资料"_s;
  const QString long_notes =
      u"厂家手册原文，不进行数值换算；不同工况允许同名参数。"_s.repeated(10);
  QString saved_id;
  {
    MotorProfilePage page(path, theme);
    Show(page);
    auto* list = Child<QListWidget>(page, u"motorProfileList"_s);
    auto* table = Child<QTableWidget>(page, u"motorProfileFields"_s);
    Require(list->count() == 1,
            "a missing library must seed exactly one example");
    list->setCurrentRow(0);
    Settle();
    Require(table->rowCount() == 37,
            "the initial handbook example must contain its 37 original fields");
    Require(Profiles(path).size() == 1 &&
                Profiles(path).first().fields.size() == 37,
            "the explicitly seeded example must persist in the chosen file");
    if (!screenshot.isEmpty()) CaptureProfileLayouts(page, screenshot);
    for (const auto& action :
         {u"motorProfileImport"_s, u"motorProfileExport"_s})
      Child<QAbstractButton>(page, action);

    Click(page, u"motorProfileNew"_s);
    Require(table->rowCount() == 0 &&
                Child<QLineEdit>(page, u"motorProfileName"_s)->text().isEmpty(),
            "a new profile must not inherit the example's name or fields");
    Child<QLineEdit>(page, u"motorProfileName"_s)->setText(original_name);
    Child<QLineEdit>(page, u"motorProfileManufacturer"_s)
        ->setText(u"测试制造方"_s);
    Child<QLineEdit>(page, u"motorProfileModel"_s)->setText(u"2804"_s);
    Child<QLineEdit>(page, u"motorProfileRevision"_s)->setText(u"A0 原文"_s);
    Child<QLineEdit>(page, u"motorProfileSourceTitle"_s)
        ->setText(u"规格书.pdf"_s);
    Child<QLineEdit>(page, u"motorProfileSourcePath"_s)
        ->setText(u"C:/手册原件/规格书.pdf"_s);
    Child<QPlainTextEdit>(page, u"motorProfileNotes"_s)
        ->setPlainText(u"仅为本机手册资料，保留原始文字。"_s);
    Click(page, u"motorProfileAddRow"_s);
    Click(page, u"motorProfileAddRow"_s);
    Require(table->rowCount() == 2, "AddRow must create editable rows");
    const QStringList first{u"电流"_s, u"0.50–2.00"_s, u"A"_s, long_notes,
                            u"P2"_s};
    const QStringList second{u"电流"_s, u"0.50 ± 0.01"_s, u"A"_s,
                             u"另一工况，保留原始精度"_s, u"P3"_s};
    for (int column = 0; column < 5; ++column) {
      SetCell(*table, 0, column, first[column]);
      SetCell(*table, 1, column, second[column]);
    }
    auto* filter = Child<QLineEdit>(page, u"motorProfileFilter"_s);
    filter->setText(u"无匹配过滤词"_s);
    Settle();
    Click(page, u"motorProfileAddRow"_s);
    Require(filter->text().isEmpty() && !table->isRowHidden(2),
            "adding a field row must clear active filter and reveal new row");
    auto* row_widget = table->cellWidget(2, 5);
    Require(row_widget != nullptr,
            "each field row must expose its delete action");
    auto* remove_row = qobject_cast<QAbstractButton*>(row_widget);
    if (!remove_row)
      remove_row =
          row_widget->findChild<QAbstractButton*>(u"motorProfileRemoveRow"_s);
    Require(
        remove_row && remove_row->objectName() == u"motorProfileRemoveRow"_s,
        "row delete action must have its stable object name");
    remove_row->click();
    Settle();
    Require(table->rowCount() == 2, "row delete must remove only that row");
    Click(page, u"motorProfileSave"_s);
    const auto saved = ProfileNamed(path, original_name);
    saved_id = saved.id;
    Require(Profiles(path).size() == 2 && saved.fields.size() == 2 &&
                saved.manufacturer == u"测试制造方"_s &&
                saved.model == u"2804"_s && saved.revision == u"A0 原文"_s &&
                saved.source_title == u"规格书.pdf"_s &&
                saved.source_path == u"C:/手册原件/规格书.pdf"_s &&
                saved.notes == u"仅为本机手册资料，保留原始文字。"_s &&
                saved.fields[0].name == saved.fields[1].name &&
                saved.fields[0].value == first[1] &&
                saved.fields[0].notes == long_notes &&
                saved.fields[1].value == second[1] &&
                saved.fields[1].page == u"P3"_s,
            "control save must preserve metadata, duplicate names and original "
            "range strings");
    Child<QLineEdit>(page, u"motorProfileName"_s)->setText(updated_name);
    Click(page, u"motorProfileSave"_s);
    Require(Profiles(path).size() == 2 &&
                ProfileNamed(path, updated_name).id == saved_id,
            "editing a saved profile must update its stable id without "
            "creating a copy");
    Require(page.confirmLeave(),
            "a clean page must allow leaving without confirmation");
  }

  MotorProfilePage reopened(path, theme);
  Show(reopened);
  Require(Child<QListWidget>(reopened, u"motorProfileList"_s)->count() == 2,
          "an existing library must not seed another example on reopen");
  Select(reopened, updated_name);
  auto* table = Child<QTableWidget>(reopened, u"motorProfileFields"_s);
  Require(
      table->rowCount() == 2 && Cell(*table, 0, 0) == u"电流"_s &&
          Cell(*table, 1, 0) == u"电流"_s &&
          Cell(*table, 0, 1) == u"0.50–2.00"_s &&
          Cell(*table, 1, 1) == u"0.50 ± 0.01"_s &&
          Cell(*table, 0, 3) == long_notes &&
          Child<QLineEdit>(reopened, u"motorProfileSourcePath"_s)->text() ==
              u"C:/手册原件/规格书.pdf"_s,
      "reopening must populate the original strings back into real controls");
  auto* reopen_filter = Child<QLineEdit>(reopened, u"motorProfileFilter"_s);
  auto* reopen_count = Child<QLabel>(reopened, u"motorProfileFieldCount"_s);
  Require(reopen_count->text() == u"共 2 项"_s,
          "field count label must display total handbook fields");
  reopen_filter->setText(u"另一工况"_s);
  Settle();
  Require(table->isRowHidden(0) && !table->isRowHidden(1) &&
              reopen_count->text() == u"显示 1 / 2 项"_s,
          "profile filter must hide unmatched rows and update count badge");
  reopen_filter->clear();
  Settle();
  Require(!table->isRowHidden(0) && !table->isRowHidden(1) &&
              reopen_count->text() == u"共 2 项"_s,
          "clearing profile filter must restore all rows");
  const int wide_notes_width = table->columnWidth(3);
  const int wide_first_row_height = table->rowHeight(0);
  reopened.resize(600, 500);
  reopened.setAppearance(theme);
  Settle();
  auto* footer = Child<QWidget>(reopened, u"motorProfileFooter"_s);
  auto* save = Child<QAbstractButton>(reopened, u"motorProfileSave"_s);
  auto* edit_name = Child<QLineEdit>(reopened, u"motorProfileName"_s);
  auto* edit_mfg = Child<QLineEdit>(reopened, u"motorProfileManufacturer"_s);
  auto* edit_model = Child<QLineEdit>(reopened, u"motorProfileModel"_s);
  auto* editor_widget = Child<QWidget>(reopened, u"motorProfileEditor"_s);
  QGridLayout* meta_grid = nullptr;
  for (auto* grid : editor_widget->findChildren<QGridLayout*>()) {
    if (grid->rowCount() >= 3 && grid->columnCount() >= 2) {
      meta_grid = grid;
      break;
    }
  }
  Require(meta_grid != nullptr && meta_grid->columnStretch(0) == 1 &&
              meta_grid->columnStretch(1) == 1 &&
              meta_grid->columnStretch(2) == 0 &&
              std::abs(edit_name->width() - edit_mfg->width()) <= 2 &&
              edit_model->mapTo(&reopened, QPoint{}).y() >
                  edit_name->mapTo(&reopened, QPoint{}).y(),
          "narrow metadata grid must balance two columns with zero third "
          "column stretch");
  Require(reopened.size() == QSize(600, 500) && footer->isVisible() &&
              reopened.rect().contains(
                  footer->mapTo(&reopened, footer->rect().bottomRight())) &&
              reopened.rect().contains(
                  save->mapTo(&reopened, save->rect().bottomRight())),
          "the footer and Save action must remain visible at 600x500");
  Require(
      QFontInfo(table->font()).pixelSize() == 16 &&
          QFontInfo(Child<QLineEdit>(reopened, u"motorProfileName"_s)->font())
                  .pixelSize() == 16,
      "the profile page must retain readable 16-pixel control fonts");
  Require(table->wordWrap() && table->columnWidth(3) < wide_notes_width &&
              WaitUntil(
                  [&] { return table->rowHeight(0) > wide_first_row_height; }),
          "long handbook notes must rewrap after the profile narrows");
  reopened.resize(1120, 720);
  Require(WaitUntil([&] {
            return table->columnWidth(3) == wide_notes_width &&
                   table->rowHeight(0) == wide_first_row_height;
          }),
          "the original column width must restore the original row height");
  Answer(reopened, u"motorProfileDeleteConfirmation"_s, QMessageBox::No,
         [&] { Click(reopened, u"motorProfileDelete"_s); });
  Require(Profiles(path).size() == 2,
          "declining deletion must preserve the library");
  Answer(reopened, u"motorProfileDeleteConfirmation"_s, QMessageBox::Yes,
         [&] { Click(reopened, u"motorProfileDelete"_s); });
  const auto remaining = Profiles(path);
  Require(remaining.size() == 1 && remaining.first().id != saved_id &&
              Child<QListWidget>(reopened, u"motorProfileList"_s)->count() == 1,
          "confirmed deletion must remove only the selected saved profile");
}

void TestUnsavedChoices(const QString& path) {
  MotorProfilePage page(path, AppearanceTheme{});
  Show(page);
  Click(page, u"motorProfileNew"_s);
  auto* name = Child<QLineEdit>(page, u"motorProfileName"_s);
  name->setText(u"由未保存确认写入的草稿"_s);
  Answer(page, u"motorProfileUnsaved"_s, QMessageBox::Cancel,
         [&] { Click(page, u"motorProfileNew"_s); });
  Require(name->text() == u"由未保存确认写入的草稿"_s,
          "Cancel must preserve the current draft when New is requested");
  Answer(page, u"motorProfileUnsaved"_s, QMessageBox::Save,
         [&] { Click(page, u"motorProfileNew"_s); });
  Require(name->text().isEmpty() && Profiles(path).size() == 2 &&
              ProfileNamed(path, u"由未保存确认写入的草稿"_s).fields.isEmpty(),
          "Save before New must persist a name-only profile before clearing "
          "the editor");
  name->setText(u"应丢弃的新建草稿"_s);
  Answer(page, u"motorProfileUnsaved"_s, QMessageBox::Discard,
         [&] { Click(page, u"motorProfileNew"_s); });
  Require(name->text().isEmpty() && Profiles(path).size() == 2,
          "Discard before New must clear the draft without creating a profile");
  const QString draft = u"取消离开后仍保留的草稿"_s;
  name->setText(draft);
  bool left = true;
  Answer(page, u"motorProfileUnsaved"_s, QMessageBox::Cancel,
         [&] { left = page.confirmLeave(); });
  Require(!left && name->text() == draft,
          "Cancel must reject leaving and preserve the visible unsaved draft");
  Answer(page, u"motorProfileUnsaved"_s, QMessageBox::Discard,
         [&] { left = page.confirmLeave(); });
  Require(left && Profiles(path).size() == 2,
          "Discard must leave without persisting the unsaved draft");
}

void TestActiveCellEditorSurvivesCancelledLeave(const QString& path) {
  MotorProfilePage page(path, AppearanceTheme{});
  Show(page);
  const auto original = Profiles(path).first();
  Select(page, original.name);
  auto* table = Child<QTableWidget>(page, u"motorProfileFields"_s);
  auto* item = table->item(0, 1);
  Require(item != nullptr,
          "the saved profile must have an editable value cell");
  const auto previous = item->text();
  page.activateWindow();
  table->setCurrentItem(item);
  table->setFocus(Qt::OtherFocusReason);
  table->editItem(item);
  QPointer<QPlainTextEdit> editor;
  Require(WaitUntil([&] {
            for (auto* candidate : table->findChildren<QPlainTextEdit*>()) {
              if (!candidate->isVisible()) continue;
              editor = candidate;
              return true;
            }
            return false;
          }),
          "editing a value cell must create its visible plain-text delegate");
  const QString edited = u"2804 A0 原始型号（仍在委托编辑器中）"_s;
  editor->setFocus(Qt::OtherFocusReason);
  editor->setPlainText(edited);
  Require(item->text() == previous,
          "the regression must start with delegate text not yet committed "
          "to the item");
  bool left = true;
  Answer(page, u"motorProfileUnsaved"_s, QMessageBox::Cancel,
         [&] { left = page.confirmLeave(); });
  Require(!left && (Cell(*table, 0, 1) == edited ||
                    (editor && editor->toPlainText() == edited)),
          "Cancel must reject leaving and retain the active cell editor's new "
          "text");
  Click(page, u"motorProfileSave"_s);
  const auto saved = ProfileNamed(path, original.name);
  Require(
      saved.id == original.id && saved.fields.first().value == edited,
      "Save after cancelling leave must persist the delegate's original text");
}

void TestLeaveDuringFileDialog(const QString& path) {
  MotorProfilePage page(path, AppearanceTheme{});
  Show(page);
  bool attempted = false;
  QTimer responder;
  QObject::connect(&responder, &QTimer::timeout, &page, [&] {
    auto* chooser = page.findChild<QFileDialog*>(u"motorProfileImportFile"_s);
    if (!chooser || !chooser->isVisible()) return;
    responder.stop();
    attempted = true;
    Require(page.hasModalOperation() && !page.confirmLeave() &&
                chooser->isVisible(),
            "a window-modal file chooser must prevent leaving its host");
    chooser->reject();
  });
  responder.start(1);
  Click(page, u"motorProfileImport"_s);
  Require(attempted && !page.hasModalOperation() && Profiles(path).size() == 1,
          "cancelling the file chooser must preserve its page and library");
  Require(page.confirmLeave(),
          "the page must allow leaving after its modal operation ends");
}

void TestFailedSavePreservesDraft(const QString& path) {
  MotorProfilePage page(path, AppearanceTheme{});
  Show(page);
  auto* list = Child<QListWidget>(page, u"motorProfileList"_s);
  Require(list->count() == 1,
          "failed-save fixture must contain the seed profile");
  list->setCurrentRow(0);
  auto* name = Child<QLineEdit>(page, u"motorProfileName"_s);
  auto* status = Child<QLabel>(page, u"motorProfileStatus"_s);
  auto* save = Child<QAbstractButton>(page, u"motorProfileSave"_s);
  page.resize(600, 500);
  Settle();
  const QString draft = u"保存失败也不能丢失的草稿"_s;
  name->setText(draft);
  const auto previous_status = status->text();
  Settle();
  const auto before_save = save->mapTo(&page, QPoint{});
  const auto before_footer = status->parentWidget()->height();
  const QByteArray broken("{broken");
  Write(path, broken);
  Click(page, u"motorProfileSave"_s);
  Settle();
  Require(name->text() == draft && !status->text().isEmpty() &&
              status->text() != previous_status &&
              status->property("statusError").toBool() && Read(path) == broken,
          "core failure must report an error and preserve both the draft and "
          "damaged file");
  Require(save->mapTo(&page, QPoint{}) == before_save &&
              status->parentWidget()->height() == before_footer &&
              !status->toolTip().isEmpty() &&
              status->accessibleDescription() == status->toolTip(),
          "failed save must keep the narrow footer fixed and provide the full "
          "error");
  Answer(page, u"motorProfileUnsaved"_s, QMessageBox::Discard,
         [&] { Require(page.confirmLeave(), "discard leaves damaged state"); });
}

void TestExistingEmptyLibrary(const QString& path) {
  Write(path, QByteArray("{\"schema_version\":1,\"profiles\":[]}"));
  MotorProfilePage page(path, AppearanceTheme{});
  Show(page);
  Require(
      Child<QListWidget>(page, u"motorProfileList"_s)->count() == 0 &&
          Child<QTableWidget>(page, u"motorProfileFields"_s)->rowCount() == 0 &&
          Profiles(path).isEmpty(),
      "an existing empty library must remain empty instead of reseeding");
}
}  // namespace

int main(int argc, char** argv) {
  QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
  QApplication app(argc, argv);
  app.setStyle(u"Fusion"_s);
  app.setStyleSheet(AppearanceTheme{}.styleSheet());
#ifdef Q_OS_WIN
  for (const auto& file :
       {u"msyh.ttc"_s, u"msyhbd.ttc"_s, u"consola.ttf"_s, u"consolab.ttf"_s,
        u"segoeui.ttf"_s, u"segoeuib.ttf"_s})
    QFontDatabase::addApplicationFont(qEnvironmentVariable("WINDIR") +
                                      u"/Fonts/"_s + file);
#endif
  QString screenshot;
  if (argc == 3 && QString::fromLocal8Bit(argv[1]) == u"--screenshot"_s)
    screenshot = QString::fromLocal8Bit(argv[2]);
  else
    Require(argc == 1, "usage: motor_profile_page_test [--screenshot path]");
  QTemporaryDir directory;
  Require(directory.isValid(), "temporary profile directory must be available");
  TestCrudAndLayout(directory.filePath(u"crud.json"_s), screenshot);
  TestUnsavedChoices(directory.filePath(u"unsaved.json"_s));
  TestActiveCellEditorSurvivesCancelledLeave(
      directory.filePath(u"active-editor.json"_s));
  TestLeaveDuringFileDialog(directory.filePath(u"modal-close.json"_s));
  TestFailedSavePreservesDraft(directory.filePath(u"failed-save.json"_s));
  TestExistingEmptyLibrary(directory.filePath(u"empty.json"_s));
  return 0;
}
