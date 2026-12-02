/** @file proportional_ui_test.cpp
 *  @brief 验证原生控件比例缩放、字体继承、弹窗和动态控件的设计基线。
 */

#include "shell/proportional_ui.hpp"

#include <QApplication>
#include <QDialog>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFont>
#include <QFormLayout>
#include <QGridLayout>
#include <QLabel>
#include <QList>
#include <QMargins>
#include <QPlainTextEdit>
#include <QSpacerItem>
#include <QTextDocument>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>
#include <QtMath>
#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace Qt::StringLiterals;

namespace {

void Require(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", message);
    std::exit(1);
  }
}

template <typename Predicate>
bool WaitUntil(Predicate&& predicate) {
  QElapsedTimer timer;
  timer.start();
  while (!predicate() && timer.elapsed() < 1000) {
    QApplication::processEvents(QEventLoop::AllEvents, 20);
  }
  return predicate();
}

void DrainEvents() {
  for (int pass = 0; pass < 6; ++pass) {
    QApplication::sendPostedEvents();
    QApplication::processEvents(QEventLoop::AllEvents);
  }
}

bool Near(qreal actual, qreal expected) {
  return std::abs(actual - expected) < 0.0001;
}

QFont PixelFont(int size) {
  QFont font = QApplication::font();
  font.setPixelSize(size);
  return font;
}

void TestInternalDocumentEvents() {
  QWidget root;
  root.resize(1280, 720);
  QTextDocument document(&root);
  ProportionalUi ui(&root);
  ui.refresh();
  DrainEvents();
  int updates = 0;
  QObject::connect(&ui, &ProportionalUi::updated, &root,
                   [&](qreal) { ++updates; });
  new QObject(&document);
  DrainEvents();
  Require(updates == 0,
          "text document internals must not trigger a full metric refresh");
}

void TestResizeCoalescing() {
  QWidget root;
  root.setAttribute(Qt::WA_DontShowOnScreen);
  root.resize(1280, 720);
  auto* child = new QWidget(&root);
  child->setMinimumSize(160, 80);
  ProportionalUi ui(&root);
  ui.setStyleSheet(u"QWidget { color: #222222; }"_s);
  root.show();
  DrainEvents();
  int updates = 0;
  QObject::connect(&ui, &ProportionalUi::updated, &root,
                   [&](qreal) { ++updates; });
  for (int i = 0; i < 8; ++i) {
    root.resize(1200 - i * 10, 720 - i * 4);
    QApplication::processEvents();
  }
  Require(updates == 0,
          "a continuous resize burst must not reapply metrics between events");
  const qreal expected = 1130.0 / 1280.0;
  Require(WaitUntil([&] { return Near(ui.factor(), expected); }) &&
              updates == 1 &&
              child->minimumSize() ==
                  QSize(qRound(160 * expected), qRound(80 * expected)),
          "settled resize must apply the final native metrics exactly once");
}

void TestInitialRefreshAndManagedEvents() {
  QWidget root;
  root.setAttribute(Qt::WA_DontShowOnScreen);
  root.setFont(PixelFont(14));
  root.resize(640, 480);
  auto* layout = new QVBoxLayout(&root);
  layout->setSizeConstraint(QLayout::SetNoConstraint);
  auto* label = new QLabel(u"构造期设计值"_s);
  label->setObjectName(u"startupProbe"_s);
  label->setMinimumSize(160, 80);
  layout->addWidget(label);
  auto* managed = new QWidget;
  managed->setProperty("ownsProportionalMetrics", true);
  auto* managed_layout = new QVBoxLayout(managed);
  managed_layout->setSizeConstraint(QLayout::SetNoConstraint);
  layout->addWidget(managed);
  const QString sheet = u"QLabel#startupProbe { font-size: 16px; }"_s;
  root.setStyleSheet(sheet);
  root.ensurePolished();

  ProportionalUi ui(&root);
  QList<qreal> updates;
  QObject::connect(&ui, &ProportionalUi::updated, &root,
                   [&](qreal factor) { updates.append(factor); });
  ui.setStyleSheet(sheet);
  Require(updates.isEmpty() && Near(ui.factor(), 1) &&
              label->minimumSize() == QSize(160, 80) &&
              label->font().pixelSize() == 16,
          "construction must not apply the temporary 640x480 window scale");
  root.resize(1280, 800);
  DrainEvents();
  Require(updates.size() == 1 && Near(updates.first(), 1) &&
              label->minimumSize() == QSize(160, 80) &&
              label->font().pixelSize() == 16,
          "initial stylesheet and final window size must share one refresh");
  DrainEvents();
  Require(updates.size() == 1,
          "settled startup must not leave another stylesheet refresh queued");

  root.show();
  DrainEvents();
  updates.clear();
  auto* internal = new QLabel(u"自管图表内部控件"_s, managed);
  managed_layout->addWidget(internal);
  internal->show();
  managed->hide();
  managed->show();
  DrainEvents();
  Require(updates.isEmpty(),
          "self-managed children and show events must not rescan the root");

  root.resize(800, 450);
  ui.refresh();
  Require(Near(ui.factor(), 0.625) && !updates.isEmpty() &&
              Near(updates.last(), 0.625) &&
              label->minimumSize() == QSize(100, 50) &&
              label->font().pixelSize() == 10,
          "explicit refresh must still update native metrics synchronously");
  DrainEvents();
  updates.clear();
  root.resize(802, 450);
  DrainEvents();
  ui.setStyleSheet(sheet);
  DrainEvents();
  Require(updates.isEmpty() && Near(ui.factor(), 0.625),
          "unchanged scale and stylesheet must not reapply captured metrics");
  layout->addSpacing(32);
  auto* added_spacing = layout->itemAt(layout->count() - 1)->spacerItem();
  ui.refresh();
  Require(added_spacing->sizeHint().height() == 20,
          "explicit refresh must scale newly inserted spacing at an unchanged "
          "factor");
}

void TestDesignBaselines() {
  QWidget root;
  root.setAttribute(Qt::WA_DontShowOnScreen);
  root.setFont(PixelFont(14));
  root.resize(1280, 720);

  auto* column = new QVBoxLayout(&root);
  column->setSizeConstraint(QLayout::SetNoConstraint);
  column->setContentsMargins(16, 24, 32, 40);
  column->setSpacing(24);
  column->addSpacing(16);
  auto* spacer = column->itemAt(0)->spacerItem();

  auto* grid_panel = new QWidget;
  auto* grid = new QGridLayout(grid_panel);
  grid->setContentsMargins(8, 16, 24, 32);
  grid->setHorizontalSpacing(16);
  grid->setVerticalSpacing(24);
  auto* bounded = new QWidget;
  bounded->setMinimumSize(160, 80);
  bounded->setMaximumSize(640, 320);
  auto* icon_button = new QToolButton;
  icon_button->setIconSize(QSize(32, 24));
  grid->addWidget(bounded, 0, 0);
  grid->addWidget(icon_button, 1, 0);
  column->addWidget(grid_panel);

  auto* form_panel = new QWidget;
  auto* form = new QFormLayout(form_panel);
  form->setContentsMargins(16, 8, 32, 24);
  form->setHorizontalSpacing(32);
  form->setVerticalSpacing(40);
  auto* bold_label = new QLabel(u"继承字号"_s);
  // 只指定字重，避免复制父字体时把继承字号也固化成显式字号。
  QFont bold_font;
  bold_font.setBold(true);
  bold_label->setFont(bold_font);
  auto* sized_label = new QLabel(u"显式字号"_s);
  sized_label->setFont(PixelFont(20));
  form->addRow(u"字重"_s, bold_label);
  form->addRow(u"字号"_s, sized_label);
  column->addWidget(form_panel);

  auto* styled_label = new QLabel(u"样式字号"_s);
  styled_label->setObjectName(u"qssProbe"_s);
  column->addWidget(styled_label);

  auto* dialog = new QDialog(&root);
  dialog->setAttribute(Qt::WA_DontShowOnScreen);
  dialog->resize(640, 320);
  auto* dialog_layout = new QVBoxLayout(dialog);
  auto* dialog_label = new QLabel(u"弹窗默认字体"_s);
  dialog_layout->addWidget(dialog_label);
  auto* ram_readback = new QPlainTextEdit(dialog);
  ram_readback->setReadOnly(true);
  ram_readback->hide();
  dialog_layout->addWidget(ram_readback);

  auto* popup = new QWidget(&root, Qt::Popup);
  popup->setFont(PixelFont(18));
  auto* popup_button = new QToolButton(popup);
  popup_button->setMinimumSize(160, 80);
  popup_button->setIconSize(QSize(32, 24));

  auto* managed = new QWidget(&root);
  managed->setProperty("ownsProportionalMetrics", true);
  managed->setMinimumSize(160, 80);
  auto* managed_layout = new QVBoxLayout(managed);
  managed_layout->setSizeConstraint(QLayout::SetNoConstraint);
  managed_layout->setContentsMargins(16, 16, 16, 16);
  auto* managed_child = new QWidget;
  managed_child->setMinimumSize(160, 80);
  managed_layout->addWidget(managed_child);

  // 宿主通常先安装主题，再接入缩放；验证已有 QSS 的控件也能恢复字体传播。
  const QString design_sheet =
      u"QLabel#qssProbe { font-size: 16px; color: #000000; }"_s;
  root.setStyleSheet(design_sheet);
  root.ensurePolished();
  ProportionalUi ui(&root);
  qreal notified_factor = -1;
  int update_count = 0;
  QObject::connect(&ui, &ProportionalUi::updated, &root, [&](qreal factor) {
    notified_factor = factor;
    ++update_count;
  });
  ui.setStyleSheet(design_sheet);
  root.show();
  DrainEvents();
  Require(Near(ui.factor(), 1), "design size must use scale 1");
  Require(Near(ProportionalUi::factorFor(bold_label), 1),
          "logical width helper must find the root controller");
  Require(bold_label->font().pixelSize() == 14 && bold_label->font().bold(),
          "bold-only font must initially inherit the root size");
  Require(styled_label->font().pixelSize() == 16,
          "design stylesheet must apply its pixel font size");

  root.resize(800, 450);
  Require(WaitUntil([&] {
            return Near(ui.factor(), 0.625) && Near(notified_factor, 0.625);
          }),
          "root resize must apply and announce scale 0.625");
  DrainEvents();

  const auto require_scaled = [&] {
    Require(column->contentsMargins() == QMargins(10, 15, 20, 25) &&
                column->spacing() == 15 && spacer->sizeHint().height() == 10,
            "box margins and spacing must scale from the design values");
    Require(grid->contentsMargins() == QMargins(5, 10, 15, 20) &&
                grid->horizontalSpacing() == 10 &&
                grid->verticalSpacing() == 15,
            "grid must preserve separate horizontal and vertical spacing");
    Require(form->contentsMargins() == QMargins(10, 5, 20, 15) &&
                form->horizontalSpacing() == 20 &&
                form->verticalSpacing() == 25,
            "form must preserve separate horizontal and vertical spacing");
    Require(bounded->minimumSize() == QSize(100, 50) &&
                bounded->maximumSize() == QSize(400, 200),
            "explicit widget bounds must scale from the design values");
    Require(icon_button->iconSize() == QSize(20, 15),
            "explicit icon dimensions must scale with the controls");
    Require(root.font().pixelSize() == qRound(14 * 0.625) &&
                bold_label->font().pixelSize() == root.font().pixelSize() &&
                bold_label->font().bold(),
            "bold-only child must inherit the scaled root size exactly once");
    Require(sized_label->font().pixelSize() == qRound(20 * 0.625),
            "explicit child font size must scale independently of its parent");
    Require(styled_label->font().pixelSize() == 10,
            "stylesheet pixel size must scale from the unscaled stylesheet");
    Require(popup->font().pixelSize() == 18 &&
                popup_button->font().pixelSize() == 18 &&
                popup_button->minimumSize() == QSize(160, 80) &&
                popup_button->iconSize() == QSize(32, 24),
            "popup subtree must retain its own font, bounds and icon size");
    Require(managed->minimumSize() == QSize(100, 50) &&
                managed_layout->contentsMargins() == QMargins(16, 16, 16, 16) &&
                managed_child->minimumSize() == QSize(160, 80) &&
                Near(ProportionalUi::factorFor(managed_child), 0.625),
            "self-managed widget must scale its own bounds and preserve its "
            "subtree");
  };
  require_scaled();
  ui.refresh();
  ui.setStyleSheet(design_sheet);
  ui.refresh();
  DrainEvents();
  require_scaled();

  dialog->show();
  Require(WaitUntil([&] {
            return dialog->size() == QSize(400, 200) &&
                   dialog_label->font().pixelSize() == qRound(14 * 0.625);
          }),
          "dialog first show must scale its design size and default font once");
  dialog->hide();
  dialog->show();
  DrainEvents();
  Require(dialog->size() == QSize(400, 200),
          "reopening a dialog must not rescale its current size again");

  dialog->resize(500, 250);
  const int updates_before_readback = update_count;
  ram_readback->show();
  DrainEvents();
  Require(update_count == updates_before_readback &&
              dialog->size() == QSize(500, 250),
          "showing captured RAM readback must preserve the dialog size without "
          "reapplying metrics");
  ui.refresh();
  Require(
      dialog->size() == QSize(500, 250),
      "synchronous same-scale refresh must preserve the user's dialog size");

  auto* dynamic = new QLabel(u"动态继承字号"_s, &root);
  dynamic->setMinimumSize(160, 80);
  dynamic->setMaximumSize(640, 320);
  dynamic->setFont(bold_font);
  column->addWidget(dynamic);
  dynamic->show();
  Require(WaitUntil([&] {
            return dynamic->minimumSize() == QSize(100, 50) &&
                   dynamic->maximumSize() == QSize(400, 200) &&
                   dynamic->font().pixelSize() == root.font().pixelSize() &&
                   dynamic->font().bold();
          }),
          "new child must capture completed design bounds without scaling "
          "inherited font twice");

  root.resize(1280, 720);
  Require(WaitUntil(
              [&] { return Near(ui.factor(), 1) && Near(notified_factor, 1); }),
          "returning to the design size must announce scale 1");
  DrainEvents();
  Require(column->contentsMargins() == QMargins(16, 24, 32, 40) &&
              column->spacing() == 24 &&
              grid->contentsMargins() == QMargins(8, 16, 24, 32) &&
              grid->horizontalSpacing() == 16 &&
              grid->verticalSpacing() == 24 &&
              form->contentsMargins() == QMargins(16, 8, 32, 24) &&
              form->horizontalSpacing() == 32 && form->verticalSpacing() == 40,
          "layout metrics must restore exactly after a scale round trip");
  Require(
      bounded->minimumSize() == QSize(160, 80) &&
          bounded->maximumSize() == QSize(640, 320) &&
          icon_button->iconSize() == QSize(32, 24),
      "widget bounds and icon size must restore without accumulated rounding");
  Require(
      root.font().pixelSize() == 14 && bold_label->font().pixelSize() == 14 &&
          bold_label->font().bold() && sized_label->font().pixelSize() == 20 &&
          styled_label->font().pixelSize() == 16,
      "inherited, explicit and stylesheet fonts must restore their design "
      "sizes");
  Require(dialog->size() == QSize(640, 320) &&
              dialog_label->font().pixelSize() == 14,
          "dialog geometry and default font must restore their design values");
  Require(dynamic->minimumSize() == QSize(160, 80) &&
              dynamic->maximumSize() == QSize(640, 320) &&
              dynamic->font().pixelSize() == 14 && dynamic->font().bold(),
          "dynamic child must retain its unscaled bounds and font inheritance");
}

}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  app.setStyle(u"Fusion"_s);
  app.setFont(PixelFont(14));
  TestDesignBaselines();
  TestInitialRefreshAndManagedEvents();
  TestInternalDocumentEvents();
  TestResizeCoalescing();
  return 0;
}
