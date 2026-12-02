/** @file spin_control_render_test.cpp
 *  @brief 验证真实主题下数字步进箭头的像素、点击行为和数值显示区域。
 */
#include <QApplication>
#include <QDir>
#include <QDoubleSpinBox>
#include <QEventLoop>
#include <QFontDatabase>
#include <QFontInfo>
#include <QHash>
#include <QImage>
#include <QLineEdit>
#include <QMouseEvent>
#include <QStyle>
#include <QStyleOptionSpinBox>
#include <QVector>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "appearance/appearance.hpp"
#include "shell/proportional_ui.hpp"

using namespace Qt::StringLiterals;

namespace {
void Require(bool condition, const char* message) {
  if (condition) return;
  std::fprintf(stderr, "%s\n", message);
  std::exit(1);
}

void Settle() {
  for (int i = 0; i < 5; ++i) {
    QApplication::sendPostedEvents();
    QApplication::processEvents(QEventLoop::AllEvents, 10);
  }
}

// 避开按钮边框，并以填充色为基准寻找连通墨迹，防止边线冒充箭头。
QRect ArrowInk(const QImage& image, QRect button) {
  const auto area = button.adjusted(2, 2, -2, -2).intersected(image.rect());
  QHash<QRgb, int> counts;
  for (int y = area.top(); y <= area.bottom(); ++y)
    for (int x = area.left(); x <= area.right(); ++x)
      ++counts[image.pixel(x, y)];
  QRgb background = 0;
  int most = 0;
  for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
    if (it.value() <= most) continue;
    background = it.key();
    most = it.value();
  }
  QVector<QPoint> ink;
  for (int y = area.top(); y <= area.bottom(); ++y)
    for (int x = area.left(); x <= area.right(); ++x)
      if (AppearanceTheme::contrastRatio(image.pixelColor(x, y),
                                         QColor(background)) >= 2.0)
        ink.append({x, y});
  QRect largest;
  while (!ink.isEmpty()) {
    QVector<QPoint> pending{ink.takeLast()};
    QRect component;
    while (!pending.isEmpty()) {
      const auto point = pending.takeLast();
      component = component.united(QRect(point, QSize(1, 1)));
      for (qsizetype i = ink.size(); i-- > 0;) {
        const auto delta = ink[i] - point;
        if (std::abs(delta.x()) > 1 || std::abs(delta.y()) > 1) continue;
        pending.append(ink.takeAt(i));
      }
    }
    if (component.width() * component.height() >
        largest.width() * largest.height())
      largest = component;
  }
  return largest;
}

void Click(QWidget& widget, QPoint point) {
  const QPointF global(widget.mapToGlobal(point));
  QMouseEvent press(QEvent::MouseButtonPress, QPointF(point), global,
                    Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
  QApplication::sendEvent(&widget, &press);
  QMouseEvent release(QEvent::MouseButtonRelease, QPointF(point), global,
                      Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
  QApplication::sendEvent(&widget, &release);
  Settle();
}

void Check(const AppearanceTheme& theme, const QString& name, qreal scale,
           const QString& screenshots) {
  QWidget root;
  root.setObjectName(u"guidePage"_s);
  root.setAttribute(Qt::WA_DontShowOnScreen);
  auto palette = root.palette();
  palette.setColor(QPalette::Window, theme.surface());
  root.setPalette(palette);
  root.setAutoFillBackground(true);
  QWidget cell(&root);
  cell.setObjectName(u"spinParamCell"_s);
  cell.setGeometry(qRound(8 * scale), qRound(8 * scale), qRound(112 * scale),
                   qRound(36 * scale));
  QDoubleSpinBox spin(&cell);
  spin.setDecimals(3);
  spin.setRange(-100.0, 100.0);
  spin.setSingleStep(0.005);
  spin.setAlignment(Qt::AlignRight);
  spin.setValue(-12.345);
  spin.setGeometry(0, 0, qRound(112 * scale), qRound(32 * scale));
  const auto sheet = theme.styleSheet();
  Require(!sheet.isEmpty() && !sheet.contains(u'@'),
          "the fixture must load the real resolved theme resources");
  root.setStyleSheet(ProportionalUi::scaledStyleSheet(sheet, scale));
  root.resize(qRound(128 * scale), qRound(52 * scale));
  root.show();
  Settle();
  auto* edit = spin.findChild<QLineEdit*>();
  Require(edit && QFontInfo(edit->font()).pixelSize() == qRound(16 * scale),
          "the parameter font must scale from its 16-pixel design size");
  QStyleOptionSpinBox option;
  option.initFrom(&spin);
  option.rect = spin.rect();
  option.frame = spin.hasFrame();
  option.buttonSymbols = spin.buttonSymbols();
  option.stepEnabled =
      QAbstractSpinBox::StepUpEnabled | QAbstractSpinBox::StepDownEnabled;
  const auto up = spin.style()->subControlRect(QStyle::CC_SpinBox, &option,
                                               QStyle::SC_SpinBoxUp, &spin);
  const auto down = spin.style()->subControlRect(QStyle::CC_SpinBox, &option,
                                                 QStyle::SC_SpinBoxDown, &spin);
  // 在逻辑像素画布上执行真实控件绘制，使裁图坐标不受屏幕 DPR 影响。
  QImage rendered(root.size(), QImage::Format_ARGB32_Premultiplied);
  rendered.fill(Qt::transparent);
  root.render(&rendered);
  const auto image =
      rendered.copy(QRect(spin.mapTo(&root, QPoint{}), spin.size()));
  const auto up_ink = ArrowInk(image, up), down_ink = ArrowInk(image, down);
  const auto margins = edit->textMargins();
  const int available =
      edit->contentsRect().width() - margins.left() - margins.right() - 4;
  const int required =
      edit->fontMetrics().horizontalAdvance(edit->displayText());
  const QRect text_area =
      edit->geometry().adjusted(margins.left() + 2, 0, -margins.right() - 2, 0);
  std::fprintf(stderr, "%s scale=%.2f font=%d arrows=%dx%d/%dx%d text=%d/%d\n",
               qPrintable(name), scale, QFontInfo(edit->font()).pixelSize(),
               up_ink.width(), up_ink.height(), down_ink.width(),
               down_ink.height(), available, required);
  if (!screenshots.isEmpty())
    Require(image.save(screenshots + u"/"_s + name + u"-"_s +
                       QString::number(scale, 'f', 2) + u".png"_s),
            "cannot save the requested render screenshot");
  Require(up_ink.width() >= 3 && up_ink.height() >= 2 &&
              down_ink.width() >= 3 && down_ink.height() >= 2,
          "both spin arrows must render visible two-dimensional ink");
  Require(available >= required && !text_area.intersects(up) &&
              !text_area.intersects(down),
          "the complete signed value must fit outside the step buttons");
  const double before = spin.value();
  Click(spin, up.center());
  Require(std::abs(spin.value() - before - spin.singleStep()) < 1e-8,
          "clicking the visible up button must increment the value");
  Click(spin, down.center());
  Require(std::abs(spin.value() - before) < 1e-8,
          "clicking the visible down button must decrement the value");
}
}  // namespace

int main(int argc, char** argv) {
  QCoreApplication::setAttribute(Qt::AA_UseStyleSheetPropagationInWidgetStyles);
  QApplication app(argc, argv);
  app.setStyle(u"Fusion"_s);
#ifdef Q_OS_WIN
  QFontDatabase::addApplicationFont(qEnvironmentVariable("WINDIR") +
                                    u"/Fonts/consola.ttf"_s);
#endif
  const QString screenshots =
      argc == 2 ? QString::fromLocal8Bit(argv[1]) : QString{};
  Require(argc <= 2, "usage: spin_control_render_test [screenshot-directory]");
  if (!screenshots.isEmpty())
    Require(QDir().mkpath(screenshots),
            "cannot create the screenshot directory");
  const AppearanceTheme defaults;
  const AppearanceTheme dark({QColor("#141a22"), QColor("#202936"),
                              QColor("#eceff4"), QColor("#8ab8ef")});
  for (qreal scale : {0.8, 1.0, 1.25}) {
    Check(defaults, u"default"_s, scale, screenshots);
    Check(dark, u"dark"_s, scale, screenshots);
  }
  return 0;
}
