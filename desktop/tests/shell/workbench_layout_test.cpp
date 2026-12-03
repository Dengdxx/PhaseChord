/** @file workbench_layout_test.cpp
 *  @brief 验证整窗比例缩放、试转控件可见性和启停栏的底部对齐。
 */

#include <QButtonGroup>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFontDatabase>
#include <QFontInfo>
#include <QLineEdit>
#include <QScrollBar>
#include <QTemporaryDir>
#include <cstdio>
#include <cstdlib>

#include "hardware_guide/guide_daily_panel.hpp"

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

void SettleLayout(Workbench& window) {
  auto* scale =
      window.findChild<ProportionalUi*>(QString{}, Qt::FindDirectChildrenOnly);
  const auto expected = [&window] {
    return std::min(window.contentsRect().width() / 1280.0,
                    window.contentsRect().height() / 720.0);
  };
  QElapsedTimer timeout;
  timeout.start();
  int pass = 0;
  do {
    QApplication::sendPostedEvents();
    QApplication::processEvents(QEventLoop::AllEvents, 20);
  } while ((++pass < 10 || std::abs(scale->factor() - expected()) > 0.00001) &&
           timeout.elapsed() < 5000);
  RequireLayout(std::abs(scale->factor() - expected()) <= 0.00001,
                "native scale must settle to the latest window size");
}

class RootStyleChanges final : public QObject {
 public:
  int count = 0;
  bool eventFilter(QObject*, QEvent* event) override {
    if (event->type() == QEvent::StyleChange) ++count;
    return false;
  }
};

void CheckPerformance(Workbench& window) {
  auto* scale =
      window.findChild<ProportionalUi*>(QString{}, Qt::FindDirectChildrenOnly);
  auto* summary = window.findChild<QLabel*>(u"deviceStatusSummary"_s);
  auto* daily = window.findChild<GuideDailyPanel*>();
  auto* font_probe = window.findChild<QPushButton*>(u"spinModeOpen"_s);
  RequireLayout(scale && summary && daily && font_probe,
                "performance fixture must use the real workbench");
  SettleLayout(window);
  const int design_font = QFontInfo(font_probe->font()).pixelSize();
  std::fprintf(stderr,
               "performance design-font requested=%d actual=%d factor=%.6f\n",
               font_probe->font().pixelSize(), design_font, scale->factor());
  int updates = 0;
  RootStyleChanges styles;
  window.installEventFilter(&styles);
  const auto connection = QObject::connect(scale, &ProportionalUi::updated,
                                           &window, [&](qreal) { ++updates; });
  const auto measure = [&](const char* label, auto action) {
    SettleLayout(window);
    updates = 0;
    styles.count = 0;
    QElapsedTimer timer;
    timer.start();
    action();
    SettleLayout(window);
    std::fprintf(stderr,
                 "performance %s updates=%d styles=%d elapsed-ms=%lld "
                 "widgets=%lld factor=%.4f\n",
                 label, updates, styles.count,
                 static_cast<long long>(timer.elapsed()),
                 static_cast<long long>(window.findChildren<QWidget*>().size()),
                 scale->factor());
    return updates;
  };
  const int idle = measure("idle", [] {
    for (int i = 0; i < 6; ++i) QApplication::processEvents();
  });
  const int labels = measure("label-text", [&] {
    for (int i = 0; i < 6; ++i) {
      summary->setText(u"模拟状态 %1"_s.arg(i));
      QApplication::processEvents();
    }
  });
  const int visibility = measure("feedback-show-hide", [&] {
    for (int i = 0; i < 3; ++i) {
      daily->showMessage(u"模拟操作提示"_s);
      QApplication::processEvents();
      daily->showMessage({});
      QApplication::processEvents();
    }
  });
  window.resize(1600, 800);
  SettleLayout(window);
  const int same_scale = measure("same-factor-resize", [&] {
    for (int i = 0; i < 5; ++i) {
      window.resize(1600 + i * 2, 800);
      QApplication::processEvents();
    }
  });
  const int changing_scale = measure("changing-factor-resize", [&] {
    for (int i = 0; i < 3; ++i) {
      window.resize(1280 + i * 8, 720 + i * 4);
      QApplication::processEvents();
    }
  });
  const int changing_styles = styles.count;
  const int fine_scale = measure("fine-factor-resize", [&] {
    for (int i = 0; i < 3; ++i) {
      window.resize(1274 + i, 800);
      QApplication::processEvents();
    }
  });
  const int fine_styles = styles.count;
  int replies = 0;
  const auto readback =
      QObject::connect(&window.session(), &SerialSession::reply, &window,
                       [&](const QString&, const QJsonObject&) { ++replies; });
  measure("read-only-refresh", [&] {
    window.findChild<QPushButton*>(u"deviceRefresh"_s)->click();
    QElapsedTimer timeout;
    timeout.start();
    while (window.session().busy() && timeout.elapsed() < 5000)
      QApplication::processEvents();
  });
  QObject::disconnect(readback);
  RequireLayout(replies == 9 && !window.session().busy(),
                "performance refresh must complete the nine simulated replies");
  const int rendered_font = QFontInfo(font_probe->font()).pixelSize();
  const int expected_font = qRound(design_font * scale->factor());
  std::fprintf(
      stderr,
      "performance near-design-font factor=%.6f actual=%d expected=%d\n",
      scale->factor(), rendered_font, expected_font);
  QObject::disconnect(connection);
  RequireLayout(
      idle == 0 && labels == 0,
      "idle and label text changes must not reapply proportional metrics");
  RequireLayout(visibility == 0,
                "showing an already captured feedback label must not reapply "
                "whole-window metrics");
  RequireLayout(
      same_scale == 0,
      "resizing at an unchanged factor must not reapply whole-window metrics");
  RequireLayout(changing_scale == 1 && changing_styles == 1 &&
                    fine_scale == 1 && fine_styles == 1,
                "a resize burst must apply and repolish only its final scale");
  RequireLayout(
      rendered_font == expected_font,
      "near-design QSS fonts must match the rounded native pixel size");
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
  Workbench window(Source::Calibrated, settings,
                   temporary.filePath(u"motor-profiles.json"_s));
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
  if (argc > 1 && QString::fromLocal8Bit(argv[1]) == u"--performance"_s) {
    CheckPerformance(window);
    return 0;
  }
  auto* sections = window.findChild<QButtonGroup*>(u"guideSections"_s);
  auto* guide = window.findChild<HardwareGuidePage*>(u"guidePage"_s);
  RequireLayout(sections && guide, "workbench guide must initialize");
  auto* page_nav = window.findChild<QTabBar*>(u"pageNav"_s);
  RequireLayout(
      window.findChild<QPushButton*>(u"motorProfileButton"_s) == nullptr &&
          page_nav && page_nav->count() == 4 &&
          page_nav->tabText(2) == u"电机档案"_s,
      "motor profiles must live in its top-level tab beside the three pages");
  sections->button(1)->click();
  auto* panel = guide->spinPanel();
  auto* serial_controls = window.findChild<QWidget*>(u"deviceSerialControls"_s);
  RequireLayout(serial_controls, "serial connection controls must exist");
  const QList<QSize> sizes{{1280, 800}, {800, 500}, {1024, 640}, {1440, 810}};
  // 只显示真实连接控件行以覆盖高度预算；数据源仍是模型，不打开串口。
  for (const bool with_serial_controls : {false, true}) {
    const QString suffix = with_serial_controls ? u"-serial"_s : QString{};
    for (const auto size : sizes) {
      sections->button(1)->click();
      serial_controls->setVisible(with_serial_controls);
      window.resize(size);
      SettleLayout(window);
      auto* summary = window.findChild<QLabel*>(u"deviceStatusSummary"_s);
      RequireLayout(summary && !summary->wordWrap(),
                    "device strip must use the updated logical window width");
      for (const auto& mode : {u"Open"_s, u"Current"_s, u"Outer"_s}) {
        panel->findChild<QPushButton*>(u"spinMode"_s + mode)->click();
        if (mode == u"Current"_s)
          panel->findChild<QDoubleSpinBox*>(u"spinIqSpin"_s)->setValue(-0.05);
        if (mode == u"Outer"_s)
          panel->findChild<QDoubleSpinBox*>(u"spinPosMoveSpin"_s)
              ->setValue(-0.01);
        SettleLayout(window);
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
          std::fprintf(stderr,
                       "layout %dx%d %s serial=%d: scroll=%d control=%d "
                       "scope=%d factor=%.3f\n",
                       size.width(), size.height(), qPrintable(mode),
                       with_serial_controls,
                       guide->verticalScrollBar()->maximum(), bottom(control),
                       bottom(scope), ProportionalUi::factorFor(&window));
          RequireLayout(false, "spin page must fit and align both columns");
        }
        RequireLayout(panel->rect().contains(
                          start->mapTo(panel, start->rect().bottomRight())) &&
                          panel->rect().contains(
                              stop->mapTo(panel, stop->rect().bottomRight())),
                      "start and estop must remain inside the visible panel");
        auto* waveScroll = panel->findChild<QScrollArea*>(u"wavePlotScroll"_s);
        RequireLayout(waveScroll, "spin waveform scroll area must exist");
        if (waveScroll->verticalScrollBar()->maximum()) {
          std::fprintf(
              stderr,
              "wave scroll %dx%d %s serial=%d: maximum=%d viewport=%d "
              "host=%d\n",
              size.width(), size.height(), qPrintable(mode),
              with_serial_controls, waveScroll->verticalScrollBar()->maximum(),
              waveScroll->viewport()->height(), waveScroll->widget()->height());
          RequireLayout(false,
                        "all three waveform tracks must remain visible without "
                        "internal scrolling");
        }
        for (auto* button :
             {panel->findChild<QPushButton*>(u"spinModeOpen"_s), start})
          RequireLayout(
              std::abs(QFontInfo(button->font()).pixelSize() -
                       qRound(16 * ProportionalUi::factorFor(&window))) <= 1,
              "button typography must follow the current window scale");
        for (auto* input : panel->findChildren<QDoubleSpinBox*>()) {
          if (!input->isVisibleTo(panel)) continue;
          auto* text = input->findChild<QLineEdit*>();
          const auto margins = text->textMargins();
          const int available = text->contentsRect().width() - margins.left() -
                                margins.right() - 4;
          const int required =
              text->fontMetrics().horizontalAdvance(text->displayText());
          if (available < required) {
            std::fprintf(
                stderr,
                "clipped %s at %dx%d: available=%d required=%d "
                "spin=%dx%d text=%d,%d,%dx%d contents=%dx%d margins=%d,%d\n",
                qPrintable(input->objectName()), size.width(), size.height(),
                available, required, input->width(), input->height(), text->x(),
                text->y(), text->width(), text->height(),
                text->contentsRect().width(), text->contentsRect().height(),
                margins.left(), margins.right());
            RequireLayout(
                false,
                "visible numeric values must fit without horizontal clipping");
          }
        }
        if (argc > 1) {
          const auto file = QString::fromLocal8Bit(argv[1]) +
                            u"/qt-%1%2-%3x%4.png"_s.arg(mode.toLower(), suffix)
                                .arg(size.width())
                                .arg(size.height());
          RequireLayout(window.grab().save(file),
                        "cannot save workbench layout screenshot");
        }
      }
      sections->button(2)->click();
      SettleLayout(window);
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
            window.grab().save(QString::fromLocal8Bit(argv[1]) +
                               u"/qt-diagnose%1-%2x%3.png"_s.arg(suffix)
                                   .arg(size.width())
                                   .arg(size.height())),
            "cannot save diagnostic layout screenshot");
    }
  }
  page_nav->setCurrentIndex(2);
  window.resize(1280, 800);
  SettleLayout(window);
  auto* mp_page = window.findChild<QWidget*>(u"motorProfilePage"_s);
  auto* mp_save = window.findChild<QPushButton*>(u"motorProfileSave"_s);
  auto* mp_fields = window.findChild<QTableWidget*>(u"motorProfileFields"_s);
  RequireLayout(mp_page && mp_page->isVisible() && mp_save && mp_fields &&
                    window.rect().contains(mp_save->mapTo(
                        &window, mp_save->rect().bottomRight())) &&
                    window.rect().contains(
                        mp_fields->mapTo(&window, mp_fields->rect().topLeft())),
                "embedded motor profile page must fit inside the workbench");
  if (argc > 1) {
    RequireLayout(window.grab().save(QString::fromLocal8Bit(argv[1]) +
                                     u"/qt-motors-1280x800.png"_s),
                  "cannot save motor profile layout screenshot");
  }
  page_nav->setCurrentIndex(0);
  SettleLayout(window);
  return 0;
}
