/** @file motor_profile_page_test.cpp
 *  @brief 验证嵌入式电机档案页（MotorProfileViewModel + MotorProfilePage
 * QML）的编辑、持久化与离开确认。
 */

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickView>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QTemporaryDir>
#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "appearance/appearance_model.hpp"
#include "motor_profile/motor_profile.hpp"
#include "motor_profile/motor_profile_view_model.hpp"

using namespace Qt::StringLiterals;
using motor_profile::MotorProfile;
using motor_profile::MotorProfileLibrary;

namespace {

void Require(bool condition, const char* message) {
  if (condition) {
    return;
  }
  std::fprintf(stderr, "%s\n", message);
  std::exit(1);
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
  if (!library.reload(&error)) {
    std::fprintf(stderr, "%s\n", qPrintable(error));
  }
  Require(error.isEmpty(), "saved library must reload through core API");
  return library.profiles();
}

MotorProfile ProfileNamed(const QString& path, const QString& name) {
  const auto profiles = Profiles(path);
  const auto found =
      std::find_if(profiles.cbegin(), profiles.cend(),
                   [&](const auto& p) { return p.name == name; });
  Require(found != profiles.cend(), "the saved profile must be present");
  return *found;
}

QString CellText(const MotorProfileFieldsModel* model, int row, int col) {
  const QModelIndex idx = model->index(row, 0);
  const int roles[] = {
      MotorProfileFieldsModel::NameRole, MotorProfileFieldsModel::ValueRole,
      MotorProfileFieldsModel::UnitRole, MotorProfileFieldsModel::NotesRole,
      MotorProfileFieldsModel::PageRole,
  };
  return model->data(idx, roles[col]).toString();
}

void TestCrudAndQmlLayout(const QString& path, const QString& screenshot) {
  const QString original_name = u"真实控件创建的电机资料"_s;
  const QString updated_name = u"更新后的电机资料"_s;
  const QString long_notes =
      u"厂家手册原文，不进行数值换算；不同工况允许同名参数。"_s.repeated(10);
  QString saved_id;
  {
    MotorProfileViewModel vm(path);
    Require(vm.profiles().size() == 1 && vm.totalFieldCount() == 37,
            "missing library must seed one 37-field example");
    Require(Profiles(path).size() == 1 &&
                Profiles(path).first().fields.size() == 37,
            "seeded example must persist to disk");

    // 加载 MotorProfilePage QML 并校验宽窄响应、无弹窗关闭按钮与底部可见性
    ThemeManager theme;
    ThemeManager::setGlobalInstance(&theme);
    QQuickView view;
    view.setResizeMode(QQuickView::SizeRootObjectToView);
    view.setInitialProperties({{u"viewModel"_s, QVariant::fromValue(&vm)}});
    view.loadFromModule(u"PhaseChord"_s, u"MotorProfilePage"_s);
    Require(view.status() == QQuickView::Ready,
            "MotorProfilePage QML load failed");
    view.resize(1120, 720);
    view.show();
    QCoreApplication::processEvents();

    auto* root = view.rootObject();
    Require(root->objectName() == u"motorProfilePage"_s,
            "page must expose stable objectName");
    Require(root->findChild<QQuickItem*>(u"motorProfileClose"_s) == nullptr,
            "embedded motor profile page must not show a Close button");
    auto* list = root->findChild<QQuickItem*>(u"motorProfileList"_s);
    auto* edit = root->findChild<QQuickItem*>(u"motorProfileEdit"_s);
    auto* save = root->findChild<QQuickItem*>(u"motorProfileSave"_s);
    auto* name = root->findChild<QQuickItem*>(u"motorProfileName"_s);
    Require(list && edit && save && name && list->isVisible(),
            "QML profile page items missing");
    Require(!vm.editing() && edit->isVisible() && !save->isVisible() &&
                !name->isVisible() && vm.keyFields().size() == 6,
            "a saved profile must open read-only with its key parameters");

    if (!screenshot.isEmpty()) {
      Require(QDir().mkpath(QFileInfo(screenshot).absolutePath()),
              "cannot create screenshot directory");
      Require(view.grabWindow().save(screenshot, "PNG"),
              "cannot save profile screenshot");
      view.resize(600, 500);
      QCoreApplication::processEvents();
      const QFileInfo target(screenshot);
      Require(view.grabWindow().save(
                  target.dir().filePath(target.completeBaseName() +
                                        u"-narrow.png"_s),
                  "PNG"),
              "cannot save narrow profile screenshot");
      view.resize(1120, 720);
      QCoreApplication::processEvents();
    }

    // 编辑时保存按钮固定在标题行，窄窗口 600x500 里也看得到
    vm.startEditing();
    view.resize(600, 500);
    QCoreApplication::processEvents();
    const QPointF save_br = save->mapToScene({save->width(), save->height()});
    Require(save->isVisible() && name->isVisible() && save_br.x() <= 600.5 &&
                save_br.y() <= 500.5,
            "Save action must remain visible at 600x500");
    vm.cancelEditing();
    Require(!vm.editing() && vm.pendingConfirmKind().isEmpty(),
            "cancelling without changes must return to read-only at once");

    // 添加参数后直接就能输入原名。
    view.resize(1120, 720);
    vm.startEditing();
    QCoreApplication::processEvents();
    auto* add_row = root->findChild<QQuickItem*>(u"motorProfileAddRow"_s);
    Require(add_row != nullptr && add_row->isVisible(), "add-row button");
    QMetaObject::invokeMethod(add_row, "clicked");
    QCoreApplication::processEvents();
    auto* focus = view.activeFocusItem();
    Require(vm.totalFieldCount() == 38 && focus != nullptr &&
                focus->inherits("QQuickTextEdit") &&
                focus->property("text").toString().isEmpty(),
            "a new parameter row must take the keyboard focus");
    vm.removeRow(37);
    vm.cancelEditing();
    vm.confirmPendingDiscard();
    Require(!vm.editing(), "discarding returns to the saved profile");
    Require(vm.profiles().first().toMap()[u"subtitle"_s].toString().contains(
                u"2804 · A0"_s),
            "the list must tell model and revision apart");

    // 增量 CRUD：新建、重复字段名、筛选清除与保存
    vm.requestNewProfile();
    Require(vm.editing() && vm.totalFieldCount() == 0 && vm.name().isEmpty(),
            "new profile must clear example fields and name");
    vm.setName(original_name);
    vm.setManufacturer(u"测试制造方"_s);
    vm.setModel(u"2804"_s);
    vm.setRevision(u"A0 原文"_s);
    vm.setSourceTitle(u"规格书.pdf"_s);
    vm.setSourcePath(u"C:/手册原件/规格书.pdf"_s);
    vm.setNotes(u"仅为本机手册资料，保留原始文字。"_s);

    vm.addRow();
    vm.addRow();
    Require(vm.totalFieldCount() == 2, "addRow must create editable rows");
    const QStringList first{u"电流"_s, u"0.50–2.00"_s, u"A"_s, long_notes,
                            u"P2"_s};
    const QStringList second{u"电流"_s, u"0.50 ± 0.01"_s, u"A"_s,
                             u"另一工况，保留原始精度"_s, u"P3"_s};
    for (int col = 0; col < 5; ++col) {
      vm.fieldsModel()->setCell(0, col, first[col]);
      vm.fieldsModel()->setCell(1, col, second[col]);
    }
    vm.setFilterText(u"无匹配过滤词"_s);
    vm.addRow();
    Require(vm.filterText().isEmpty() && vm.fieldsModel()->matchesRow(2),
            "adding row must clear filter and reveal new row");
    vm.removeRow(2);
    Require(vm.totalFieldCount() == 2, "removeRow must remove only target row");

    Require(vm.saveDraft() && !vm.editing(),
            "saveDraft failed or left the profile in edit mode");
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
            "save must preserve metadata, duplicates, and verbatim strings");

    vm.setName(updated_name);
    Require(vm.saveDraft() && Profiles(path).size() == 2 &&
                ProfileNamed(path, updated_name).id == saved_id,
            "editing saved profile must update same id");
    Require(vm.requestLeave([] {}),
            "clean page must allow leaving without confirmation");

    ThemeManager::setGlobalInstance(nullptr);
  }

  MotorProfileViewModel reopened(path);
  Require(reopened.profiles().size() == 2,
          "reopen must not reseed existing library");
  reopened.requestSelectProfile(saved_id);
  Require(reopened.totalFieldCount() == 2 &&
              CellText(reopened.fieldsModel(), 0, 0) == u"电流"_s &&
              CellText(reopened.fieldsModel(), 0, 1) == u"0.50–2.00"_s &&
              CellText(reopened.fieldsModel(), 1, 1) == u"0.50 ± 0.01"_s &&
              CellText(reopened.fieldsModel(), 0, 3) == long_notes &&
              reopened.sourcePath() == u"C:/手册原件/规格书.pdf"_s,
          "reopen must repopulate verbatim strings");

  Require(reopened.fieldCountText() == u"共 2 项"_s,
          "field count label must display total handbook fields");
  reopened.setFilterText(u"另一工况"_s);
  Require(!reopened.fieldsModel()->matchesRow(0) &&
              reopened.fieldsModel()->matchesRow(1) &&
              reopened.fieldCountText() == u"显示 1 / 2 项"_s,
          "filter must hide unmatched rows and update count");
  reopened.setFilterText({});
  Require(reopened.fieldsModel()->matchesRow(0) &&
              reopened.fieldsModel()->matchesRow(1) &&
              reopened.fieldCountText() == u"共 2 项"_s,
          "clearing filter must restore all rows");

  reopened.requestDeleteProfile();
  Require(reopened.pendingConfirmKind() == u"delete"_s,
          "delete must ask confirmation");
  reopened.cancelPending();
  Require(Profiles(path).size() == 2, "declining delete must preserve library");

  reopened.requestDeleteProfile();
  reopened.confirmPendingDelete();
  const auto remaining = Profiles(path);
  Require(remaining.size() == 1 && remaining.first().id != saved_id &&
              reopened.profiles().size() == 1,
          "confirmed delete must remove only selected profile");
}

void TestUnsavedChoices(const QString& path) {
  MotorProfileViewModel vm(path);
  vm.requestNewProfile();
  vm.setName(u"由未保存确认写入的草稿"_s);

  vm.requestNewProfile();
  Require(vm.pendingConfirmKind() == u"unsaved"_s,
          "dirty New must prompt unsaved");
  vm.cancelPending();
  Require(vm.name() == u"由未保存确认写入的草稿"_s,
          "Cancel must preserve draft");

  vm.requestNewProfile();
  vm.confirmPendingSave();
  Require(vm.name().isEmpty() && Profiles(path).size() == 2 &&
              ProfileNamed(path, u"由未保存确认写入的草稿"_s).fields.isEmpty(),
          "Save before New must persist profile before clearing");

  vm.setName(u"应丢弃的新建草稿"_s);
  vm.requestNewProfile();
  vm.confirmPendingDiscard();
  Require(vm.name().isEmpty() && Profiles(path).size() == 2,
          "Discard before New must clear draft without saving");

  const QString draft = u"取消离开后仍保留的草稿"_s;
  vm.setName(draft);
  bool left = false;
  Require(!vm.requestLeave([&] { left = true; }) &&
              vm.pendingConfirmKind() == u"unsaved"_s,
          "dirty leave must block and prompt");
  vm.cancelPending();
  Require(!left && vm.name() == draft,
          "Cancel must reject leaving and preserve draft");

  Require(!vm.requestLeave([&] { left = true; }),
          "dirty leave second attempt must prompt");
  vm.confirmPendingDiscard();
  Require(left && Profiles(path).size() == 2,
          "Discard must leave without persisting draft");

  // 取消编辑：有改动先确认，丢弃后回到这份档案的已存内容。
  const QString saved_name = vm.name();
  vm.startEditing();
  vm.setName(u"取消编辑时丢弃的名字"_s);
  vm.cancelEditing();
  Require(vm.editing() && vm.pendingConfirmKind() == u"unsaved"_s,
          "cancelling a dirty edit must prompt");
  vm.confirmPendingDiscard();
  Require(!vm.editing() && !vm.dirty() && vm.name() == saved_name,
          "discarding an edit must restore the saved profile");
}

void TestCellEditSurvivesCancelledLeaveQml(const QString& path) {
  ThemeManager theme;
  ThemeManager::setGlobalInstance(&theme);
  MotorProfileViewModel vm(path);
  QQuickView view;
  view.setResizeMode(QQuickView::SizeRootObjectToView);
  view.setInitialProperties({{u"viewModel"_s, QVariant::fromValue(&vm)}});
  view.loadFromModule(u"PhaseChord"_s, u"MotorProfilePage"_s);
  Require(view.status() == QQuickView::Ready, "MotorProfilePage QML failed");
  view.resize(1120, 720);
  view.show();
  QCoreApplication::processEvents();

  const auto original = Profiles(path).first();
  const QString edited = u"2804 A0 原始型号（仍在编辑中）"_s;
  vm.fieldsModel()->setCell(0, 1, edited);
  bool left = false;
  Require(!vm.requestLeave([&] { left = true; }) &&
              vm.pendingConfirmKind() == u"unsaved"_s,
          "cell edit must trigger unsaved prompt on leave");
  vm.cancelPending();
  Require(!left && CellText(vm.fieldsModel(), 0, 1) == edited,
          "Cancel must keep cell editor value");
  Require(vm.saveDraft(), "Save after cancelling leave failed");
  const auto saved = ProfileNamed(path, original.name);
  Require(saved.id == original.id && saved.fields.first().value == edited,
          "Save must persist edited cell");
  ThemeManager::setGlobalInstance(nullptr);
}

void TestLeaveDuringFileDialog(const QString& path) {
  MotorProfileViewModel vm(path);
  vm.setFileDialogOpen(true);
  bool left = false;
  Require(vm.hasModalOperation() && !vm.requestLeave([&] { left = true; }),
          "open file dialog must block leave");
  vm.setFileDialogOpen(false);
  Require(!vm.hasModalOperation() && Profiles(path).size() == 1 &&
              vm.requestLeave([&] { left = true; }),
          "closing file dialog restores leave");
}

void TestFailedSavePreservesDraft(const QString& path) {
  MotorProfileViewModel vm(path);
  Require(vm.profiles().size() == 1,
          "failed-save fixture must contain seed profile");
  const QString draft = u"保存失败也不能丢失的草稿"_s;
  vm.setName(draft);
  const QString previous_status = vm.statusText();
  const QByteArray broken("{broken");
  Write(path, broken);
  Require(!vm.saveDraft() && vm.name() == draft && !vm.statusText().isEmpty() &&
              vm.statusText() != previous_status && vm.statusError() &&
              Read(path) == broken,
          "core failure must report error and preserve draft and damaged file");
  bool left = false;
  Require(!vm.requestLeave([&] { left = true; }), "dirty leave must prompt");
  vm.confirmPendingDiscard();
  Require(left, "discard leaves damaged state");
}

void TestExistingEmptyLibrary(const QString& path) {
  Write(path, QByteArray("{\"schema_version\":1,\"profiles\":[]}"));
  MotorProfileViewModel vm(path);
  Require(vm.profiles().isEmpty() && vm.totalFieldCount() == 0 &&
              Profiles(path).isEmpty(),
          "existing empty library must remain empty instead of reseeding");
}

}  // namespace

int main(int argc, char** argv) {
  if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
  }
  QQuickStyle::setStyle(u"Basic"_s);
  QGuiApplication app(argc, argv);
  if (QGuiApplication::platformName() == u"offscreen"_s) {
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
  }

  QString screenshot;
  if (argc == 3 && QString::fromLocal8Bit(argv[1]) == u"--screenshot"_s) {
    screenshot = QString::fromLocal8Bit(argv[2]);
  } else {
    Require(argc == 1, "usage: motor_profile_page_test [--screenshot path]");
  }

  QTemporaryDir directory;
  Require(directory.isValid(), "temporary profile directory must be available");
  TestCrudAndQmlLayout(directory.filePath(u"crud.json"_s), screenshot);
  TestUnsavedChoices(directory.filePath(u"unsaved.json"_s));
  TestCellEditSurvivesCancelledLeaveQml(
      directory.filePath(u"active-editor.json"_s));
  TestLeaveDuringFileDialog(directory.filePath(u"modal-close.json"_s));
  TestFailedSavePreservesDraft(directory.filePath(u"failed-save.json"_s));
  TestExistingEmptyLibrary(directory.filePath(u"empty.json"_s));
  return 0;
}
