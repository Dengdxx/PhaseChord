/** @file motor_profile_dialog_test.cpp
 *  @brief 通过真实控件验证本地电机资料编辑、持久化、布局及未保存草稿处理。
 */

#include "motor_profile/motor_profile_dialog.hpp"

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
using motor_profile::MotorProfileDialog;
using motor_profile::MotorProfileLibrary;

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

void Show(MotorProfileDialog& dialog) {
  Require(dialog.objectName() == u"motorProfileDialog"_s,
          "dialog must expose its stable object name");
  Require(!dialog.testAttribute(Qt::WA_DeleteOnClose),
          "a caller-owned dialog must survive close");
  dialog.setAttribute(Qt::WA_DontShowOnScreen);
  dialog.resize(900, 650);
  dialog.show();
  Settle();
  Require(dialog.isVisible() && !dialog.isModal(),
          "the library editor must open as a nonmodal window");
}

void Click(QWidget& owner, const QString& name) {
  auto* button = Child<QAbstractButton>(owner, name);
  Require(button->isEnabled(), "requested profile action must be enabled");
  button->click();
  Settle();
}

template <typename Action>
void Answer(MotorProfileDialog& dialog, const QString& name,
            QMessageBox::StandardButton answer, Action&& action) {
  bool answered = false;
  QTimer responder;
  QObject::connect(&responder, &QTimer::timeout, &dialog, [&] {
    for (auto* box : dialog.findChildren<QMessageBox*>(name)) {
      if (!box->isVisible()) continue;
      Require(box->windowModality() == Qt::WindowModal,
              "confirmation must only block its editor window");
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

void Select(MotorProfileDialog& dialog, const QString& name) {
  auto* list = Child<QListWidget>(dialog, u"motorProfileList"_s);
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

void CaptureProfileLayouts(MotorProfileDialog& dialog, const QString& path) {
  auto* scroll = Child<QScrollArea>(dialog, u"motorProfileEditorScroll"_s);
  auto* table = Child<QTableWidget>(dialog, u"motorProfileFields"_s);
  Require(QDir().mkpath(QFileInfo(path).absolutePath()),
          "cannot create the requested screenshot directory");
  const auto capture = [&](QSize size, const QString& output) {
    dialog.resize(size);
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
    Require(dialog.size() == size &&
                scroll->viewport()->rect().intersects(header_area) &&
                scroll->viewport()->rect().intersects(first_area),
            "profile screenshots must show the table header and first handbook "
            "field");
    Require(dialog.grab().save(output, "PNG"),
            "cannot save the requested profile editor screenshot");
  };
  capture(QSize(1120, 760), path);
  const QFileInfo target(path);
  capture(QSize(600, 500),
          target.dir().filePath(target.completeBaseName() + u"-narrow.png"_s));
  dialog.resize(900, 650);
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
    MotorProfileDialog dialog(path, theme);
    Show(dialog);
    auto* list = Child<QListWidget>(dialog, u"motorProfileList"_s);
    auto* table = Child<QTableWidget>(dialog, u"motorProfileFields"_s);
    Require(list->count() == 1,
            "a missing library must seed exactly one example");
    list->setCurrentRow(0);
    Settle();
    Require(table->rowCount() == 37,
            "the initial handbook example must contain its 37 original fields");
    Require(Profiles(path).size() == 1 &&
                Profiles(path).first().fields.size() == 37,
            "the explicitly seeded example must persist in the chosen file");
    if (!screenshot.isEmpty()) CaptureProfileLayouts(dialog, screenshot);
    for (const auto& action : {u"motorProfileImport"_s, u"motorProfileExport"_s,
                               u"motorProfileClose"_s})
      Child<QAbstractButton>(dialog, action);

    Click(dialog, u"motorProfileNew"_s);
    Require(
        table->rowCount() == 0 &&
            Child<QLineEdit>(dialog, u"motorProfileName"_s)->text().isEmpty(),
        "a new profile must not inherit the example's name or fields");
    Child<QLineEdit>(dialog, u"motorProfileName"_s)->setText(original_name);
    Child<QLineEdit>(dialog, u"motorProfileManufacturer"_s)
        ->setText(u"测试制造方"_s);
    Child<QLineEdit>(dialog, u"motorProfileModel"_s)->setText(u"2804"_s);
    Child<QLineEdit>(dialog, u"motorProfileRevision"_s)->setText(u"A0 原文"_s);
    Child<QLineEdit>(dialog, u"motorProfileSourceTitle"_s)
        ->setText(u"规格书.pdf"_s);
    Child<QLineEdit>(dialog, u"motorProfileSourcePath"_s)
        ->setText(u"C:/手册原件/规格书.pdf"_s);
    Child<QPlainTextEdit>(dialog, u"motorProfileNotes"_s)
        ->setPlainText(u"仅为本机手册资料，保留原始文字。"_s);
    Click(dialog, u"motorProfileAddRow"_s);
    Click(dialog, u"motorProfileAddRow"_s);
    Require(table->rowCount() == 2, "AddRow must create editable rows");
    const QStringList first{u"电流"_s, u"0.50–2.00"_s, u"A"_s, long_notes,
                            u"P2"_s};
    const QStringList second{u"电流"_s, u"0.50 ± 0.01"_s, u"A"_s,
                             u"另一工况，保留原始精度"_s, u"P3"_s};
    for (int column = 0; column < 5; ++column) {
      SetCell(*table, 0, column, first[column]);
      SetCell(*table, 1, column, second[column]);
    }
    Click(dialog, u"motorProfileAddRow"_s);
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
    Click(dialog, u"motorProfileSave"_s);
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
    Child<QLineEdit>(dialog, u"motorProfileName"_s)->setText(updated_name);
    Click(dialog, u"motorProfileSave"_s);
    Require(Profiles(path).size() == 2 &&
                ProfileNamed(path, updated_name).id == saved_id,
            "editing a saved profile must update its stable id without "
            "creating a copy");
    Click(dialog, u"motorProfileClose"_s);
    Require(!dialog.isVisible(),
            "a clean editor must close without confirmation");
  }

  MotorProfileDialog reopened(path, theme);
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
  reopened.resize(600, 500);
  reopened.setAppearance(theme);
  Settle();
  auto* footer = Child<QWidget>(reopened, u"motorProfileFooter"_s);
  auto* save = Child<QAbstractButton>(reopened, u"motorProfileSave"_s);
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
      "the profile editor must retain readable 16-pixel control fonts");
  Require(table->wordWrap() &&
              table->rowHeight(0) > table->fontMetrics().height() * 2,
          "long handbook notes must wrap into a taller table row");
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
  MotorProfileDialog dialog(path, AppearanceTheme{});
  Show(dialog);
  Click(dialog, u"motorProfileNew"_s);
  auto* name = Child<QLineEdit>(dialog, u"motorProfileName"_s);
  name->setText(u"由未保存确认写入的草稿"_s);
  Answer(dialog, u"motorProfileUnsaved"_s, QMessageBox::Cancel,
         [&] { Click(dialog, u"motorProfileNew"_s); });
  Require(name->text() == u"由未保存确认写入的草稿"_s,
          "Cancel must preserve the current draft when New is requested");
  Answer(dialog, u"motorProfileUnsaved"_s, QMessageBox::Save,
         [&] { Click(dialog, u"motorProfileNew"_s); });
  Require(name->text().isEmpty() && Profiles(path).size() == 2 &&
              ProfileNamed(path, u"由未保存确认写入的草稿"_s).fields.isEmpty(),
          "Save before New must persist a name-only profile before clearing "
          "the editor");
  name->setText(u"应丢弃的新建草稿"_s);
  Answer(dialog, u"motorProfileUnsaved"_s, QMessageBox::Discard,
         [&] { Click(dialog, u"motorProfileNew"_s); });
  Require(name->text().isEmpty() && Profiles(path).size() == 2,
          "Discard before New must clear the draft without creating a profile");
  const QString draft = u"取消关闭后仍保留的草稿"_s;
  name->setText(draft);
  bool closed = true;
  Answer(dialog, u"motorProfileUnsaved"_s, QMessageBox::Cancel,
         [&] { closed = dialog.close(); });
  Require(!closed && dialog.isVisible() && name->text() == draft,
          "Cancel must reject close and preserve the visible unsaved draft");
  Answer(dialog, u"motorProfileUnsaved"_s, QMessageBox::Discard,
         [&] { dialog.close(); });
  Require(!dialog.isVisible() && Profiles(path).size() == 2,
          "Discard must close without persisting the unsaved draft");
}

void TestActiveCellEditorSurvivesCancelledClose(const QString& path) {
  MotorProfileDialog dialog(path, AppearanceTheme{});
  Show(dialog);
  const auto original = Profiles(path).first();
  Select(dialog, original.name);
  auto* table = Child<QTableWidget>(dialog, u"motorProfileFields"_s);
  auto* item = table->item(0, 1);
  Require(item != nullptr,
          "the saved profile must have an editable value cell");
  const auto previous = item->text();
  dialog.activateWindow();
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
  bool closed = true;
  Answer(dialog, u"motorProfileUnsaved"_s, QMessageBox::Cancel,
         [&] { closed = dialog.close(); });
  Require(
      !closed && dialog.isVisible() &&
          (Cell(*table, 0, 1) == edited ||
           (editor && editor->toPlainText() == edited)),
      "Cancel must reject close and retain the active cell editor's new text");
  Click(dialog, u"motorProfileSave"_s);
  const auto saved = ProfileNamed(path, original.name);
  Require(
      saved.id == original.id && saved.fields.first().value == edited,
      "Save after cancelling close must persist the delegate's original text");
}

void TestCloseDuringFileDialog(const QString& path) {
  MotorProfileDialog dialog(path, AppearanceTheme{});
  Show(dialog);
  bool attempted = false;
  QTimer responder;
  QObject::connect(&responder, &QTimer::timeout, &dialog, [&] {
    auto* chooser = dialog.findChild<QFileDialog*>(u"motorProfileImportFile"_s);
    if (!chooser || !chooser->isVisible()) return;
    responder.stop();
    attempted = true;
    Require(!dialog.close() && dialog.isVisible() && chooser->isVisible(),
            "a window-modal file chooser must prevent its owner from closing");
    chooser->reject();
  });
  responder.start(1);
  Click(dialog, u"motorProfileImport"_s);
  Require(attempted && dialog.isVisible() && Profiles(path).size() == 1,
          "cancelling the file chooser must preserve its owner and library");
  Require(dialog.close(),
          "the owner must close after its modal operation ends");
}

void TestFailedSavePreservesDraft(const QString& path) {
  MotorProfileDialog dialog(path, AppearanceTheme{});
  Show(dialog);
  auto* list = Child<QListWidget>(dialog, u"motorProfileList"_s);
  Require(list->count() == 1,
          "failed-save fixture must contain the seed profile");
  list->setCurrentRow(0);
  auto* name = Child<QLineEdit>(dialog, u"motorProfileName"_s);
  auto* status = Child<QLabel>(dialog, u"motorProfileStatus"_s);
  const QString draft = u"保存失败也不能丢失的草稿"_s;
  name->setText(draft);
  const auto previous_status = status->text();
  const QByteArray broken("{broken");
  Write(path, broken);
  Click(dialog, u"motorProfileSave"_s);
  Require(name->text() == draft && !status->text().isEmpty() &&
              status->text() != previous_status && Read(path) == broken,
          "core failure must report an error and preserve both the draft and "
          "damaged file");
  Answer(dialog, u"motorProfileUnsaved"_s, QMessageBox::Discard,
         [&] { dialog.close(); });
}

void TestExistingEmptyLibrary(const QString& path) {
  Write(path, QByteArray("{\"schema_version\":1,\"profiles\":[]}"));
  MotorProfileDialog dialog(path, AppearanceTheme{});
  Show(dialog);
  Require(
      Child<QListWidget>(dialog, u"motorProfileList"_s)->count() == 0 &&
          Child<QTableWidget>(dialog, u"motorProfileFields"_s)->rowCount() ==
              0 &&
          Profiles(path).isEmpty(),
      "an existing empty library must remain empty instead of reseeding");
}
}  // namespace

int main(int argc, char** argv) {
  QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
  QApplication app(argc, argv);
  app.setStyle(u"Fusion"_s);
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
    Require(argc == 1, "usage: motor_profile_dialog_test [--screenshot path]");
  QTemporaryDir directory;
  Require(directory.isValid(), "temporary profile directory must be available");
  TestCrudAndLayout(directory.filePath(u"crud.json"_s), screenshot);
  TestUnsavedChoices(directory.filePath(u"unsaved.json"_s));
  TestActiveCellEditorSurvivesCancelledClose(
      directory.filePath(u"active-editor.json"_s));
  TestCloseDuringFileDialog(directory.filePath(u"modal-close.json"_s));
  TestFailedSavePreservesDraft(directory.filePath(u"failed-save.json"_s));
  TestExistingEmptyLibrary(directory.filePath(u"empty.json"_s));
  return 0;
}
