/** @file workbench_layout_test.cpp
 *  @brief 验证整窗比例缩放、试转控件可见性和启停栏的底部对齐。
 */

#include <QButtonGroup>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFontDatabase>
#include <QFontInfo>
#include <QScrollBar>
#include <QTemporaryDir>
#include <cstdio>
#include <cstdlib>

// 主窗口尚未独立成可链接模块，复用真实实现以覆盖跨页面布局与缩放。
#define main PhaseChordApplicationMain
#include "../../src/main.cpp"
#undef main

namespace {
void RequireLayout(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", message);
    std::exit(1);
  }
}

void SettleLayout() {
  for (int pass = 0; pass < 10; ++pass) {
    QApplication::sendPostedEvents();
    QApplication::processEvents(QEventLoop::AllEvents, 20);
  }
}
}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  app.setStyle(u"Fusion"_s);
#ifdef Q_OS_WIN
  for (const auto& file :
       {u"msyh.ttc"_s, u"msyhbd.ttc"_s, u"consola.ttf"_s, u"consolab.ttf"_s,
        u"segoeui.ttf"_s, u"segoeuib.ttf"_s})
    QFontDatabase::addApplicationFont(qEnvironmentVariable("WINDIR") +
                                      u"/Fonts/"_s + file);
#endif
  QTemporaryDir temporary;
  QSettings settings(temporary.filePath(u"workbench.ini"_s),
                     QSettings::IniFormat);
  Workbench window(Source::Calibrated, settings);
  window.setAttribute(Qt::WA_DontShowOnScreen);
  window.resize(1280, 800);
  window.show();
  QElapsedTimer initialization;
  initialization.start();
  do {
    QApplication::processEvents(QEventLoop::AllEvents, 20);
  } while (window.session().busy() && initialization.elapsed() < 5000);
  RequireLayout(!window.session().busy(),
                "simulated initial readback must finish");
  auto* sections = window.findChild<QButtonGroup*>(u"guideSections"_s);
  auto* guide = window.findChild<HardwareGuidePage*>(u"guidePage"_s);
  RequireLayout(sections && guide, "workbench guide must initialize");
  sections->button(1)->click();
  auto* panel = guide->spinPanel();
  const QList<QSize> sizes{{1280, 800}, {800, 500}, {1024, 640}, {1440, 810}};
  for (const auto size : sizes) {
    sections->button(1)->click();
    window.resize(size);
    SettleLayout();
    auto* summary = window.findChild<QLabel*>(u"deviceStatusSummary"_s);
    RequireLayout(summary && !summary->wordWrap(),
                  "device strip must use the updated logical window width");
    for (const auto& mode : {u"Open"_s, u"Current"_s, u"Outer"_s}) {
      panel->findChild<QPushButton*>(u"spinMode"_s + mode)->click();
      SettleLayout();
      auto* control = panel->findChild<QWidget*>(u"spinControlCard"_s);
      auto* scope = panel->findChild<QWidget*>(u"spinScopePane"_s);
      auto* start = panel->findChild<QPushButton*>(u"spinStartButton"_s);
      auto* stop = panel->findChild<QPushButton*>(u"spinEstopButton"_s);
      RequireLayout(control && scope && start && stop,
                    "spin layout widgets must exist");
      const auto bottom = [panel](QWidget* child) {
        return child->mapTo(panel, child->rect().bottomLeft()).y();
      };
      if (guide->verticalScrollBar()->maximum() ||
          std::abs(bottom(control) - bottom(scope)) > 2) {
        std::fprintf(
            stderr,
            "layout %dx%d %s: scroll=%d control=%d scope=%d factor=%.3f\n",
            size.width(), size.height(), qPrintable(mode),
            guide->verticalScrollBar()->maximum(), bottom(control),
            bottom(scope), ProportionalUi::factorFor(&window));
        RequireLayout(false, "spin page must fit and align both columns");
      }
      RequireLayout(panel->rect().contains(
                        start->mapTo(panel, start->rect().bottomRight())) &&
                        panel->rect().contains(
                            stop->mapTo(panel, stop->rect().bottomRight())),
                    "start and estop must remain inside the visible panel");
      for (auto* button :
           {panel->findChild<QPushButton*>(u"spinModeOpen"_s), start})
        RequireLayout(
            std::abs(QFontInfo(button->font()).pixelSize() -
                     qRound(13 * ProportionalUi::factorFor(&window))) <= 1,
            "button typography must follow the current window scale");
      if (argc > 1) {
        const auto file = QString::fromLocal8Bit(argv[1]) +
                          u"/qt-%1-%2x%3.png"_s.arg(mode.toLower())
                              .arg(size.width())
                              .arg(size.height());
        RequireLayout(window.grab().save(file),
                      "cannot save workbench layout screenshot");
      }
    }
    sections->button(2)->click();
    SettleLayout();
    auto* diagnose = window.findChild<QWidget*>(u"guideDiagnose"_s);
    auto* index = diagnose->findChild<QWidget*>(u"guideDiagnoseIndex"_s);
    auto* steps = diagnose->findChild<QWidget*>(u"guideDiagnoseSteps"_s);
    RequireLayout(index && steps, "diagnostic columns must exist");
    RequireLayout(guide->verticalScrollBar()->maximum() == 0,
                  "diagnostic card must fit inside the workbench");
    RequireLayout(std::abs(index->height() - steps->height()) <= 2,
                  "diagnostic columns must use the same available height");
    if (argc > 1)
      RequireLayout(
          window.grab().save(
              QString::fromLocal8Bit(argv[1]) +
              u"/qt-diagnose-%1x%2.png"_s.arg(size.width()).arg(size.height())),
          "cannot save diagnostic layout screenshot");
  }
  return 0;
}
