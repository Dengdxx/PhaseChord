/** @file workbench_layout_test.cpp
 *  @brief 验证固定逻辑字号下的响应式重排、试转控件可见性和启停栏对齐。
 */

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSettings>
#include <QTemporaryDir>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <functional>

#include "../common/test_support.hpp"
#include "appearance/appearance_model.hpp"
#include "hardware_guide/guide_calibration_view_model.hpp"
#include "hardware_guide/guide_spin_view_model.hpp"
#include "hardware_guide/hardware_guide_view_model.hpp"
#include "motor_profile/motor_profile_view_model.hpp"
#include "shell/win_frameless_helper.hpp"
#include "shell/workbench_app.hpp"
#include "tone/tone_view_model.hpp"
#include "wave/wave_view_model.hpp"

using namespace Qt::StringLiterals;

namespace {
using test_support::FindVisualItem;

void RequireLayout(bool condition, const char* message) {
  test_support::Require(condition, message);
}

void SettleLayout() { test_support::SettleEvents(8); }

QQuickItem* FindVisualItemPrefix(QQuickItem* parent, const QString& prefix) {
  if (!parent) return nullptr;
  if (parent->objectName().startsWith(prefix)) return parent;
  for (QQuickItem* child : parent->childItems()) {
    if (auto* hit = FindVisualItemPrefix(child, prefix)) {
      return hit;
    }
  }
  return nullptr;
}

QQuickItem* Item(QQuickWindow& win, const QString& name) {
  auto* item = FindVisualItem(win.contentItem(), name);
  if (!item && win.contentItem()) {
    item = win.contentItem()->findChild<QQuickItem*>(name);
  }
  RequireLayout(item != nullptr,
                qPrintable(u"missing workbench QML item: %1"_s.arg(name)));
  return item;
}

void ClickItem(QQuickWindow& win, QQuickItem* item) {
  RequireLayout(item != nullptr && item->isVisible() && item->isEnabled(),
                "clickable workbench QML item must be visible and enabled");
  const QPointF scene_pos =
      item->mapToScene(QPointF(item->width() * 0.5, item->height() * 0.5));
  const QPointF global_pos = win.mapToGlobal(scene_pos);
  QMouseEvent press(QEvent::MouseButtonPress, scene_pos, global_pos,
                    Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
  QMouseEvent release(QEvent::MouseButtonRelease, scene_pos, global_pos,
                      Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
  QCoreApplication::sendEvent(&win, &press);
  QCoreApplication::sendEvent(&win, &release);
  SettleLayout();
}

QList<QQuickItem*> NavTabButtons(QQuickWindow& win) {
  auto* nav = Item(win, u"pageNav"_s);
  QList<QQuickItem*> out;
  std::function<void(QQuickItem*)> walk = [&](QQuickItem* node) {
    if (!node) return;
    if (node->inherits("QQuickAbstractButton") && node->isVisible()) {
      out.append(node);
      return;
    }
    for (auto* child : node->childItems()) walk(child);
  };
  walk(nav);
  return out;
}

int ButtonFontPixelSize(QQuickItem* button) {
  int result = -1;
  std::function<void(QQuickItem*)> walk = [&](QQuickItem* node) {
    if (!node || result > 0) return;
    if (node->inherits("QQuickText")) {
      result = node->property("font").value<QFont>().pixelSize();
      return;
    }
    for (auto* child : node->childItems()) walk(child);
  };
  walk(button);
  return result;
}

QRectF SceneRect(const QQuickItem* item) {
  return QRectF(item->mapToScene(QPointF(0.0, 0.0)), item->size());
}

bool RectsEqual(const QRectF& a, const QRectF& b) {
  return std::abs(a.x() - b.x()) <= 0.5 && std::abs(a.y() - b.y()) <= 0.5 &&
         std::abs(a.width() - b.width()) <= 0.5 &&
         std::abs(a.height() - b.height()) <= 0.5;
}

void CheckRamFeedbackLayout(WorkbenchApp& workbench, QQuickWindow& window) {
  auto* guide = workbench.guide();
  auto* spin = guide->spin();
  auto* guide_item = Item(window, u"guidePage"_s);
  auto* refresh = Item(window, u"deviceRefresh"_s);
  auto* apply = Item(window, u"spinApplyParams"_s);
  auto* start = Item(window, u"spinStartButton"_s);
  auto* plot = Item(window, u"spinWavePlot"_s);
  guide->showSection(1);
  spin->setMode(1);
  SettleLayout();
  for (int width : {1280, 800}) {
    window.resize(width, 800);
    SettleLayout();
    const auto geometry = [&] {
      return std::array<QRectF, 4>{SceneRect(guide_item), SceneRect(apply),
                                   SceneRect(start), SceneRect(plot)};
    };
    const auto matches = [](const std::array<QRectF, 4>& a,
                            const std::array<QRectF, 4>& b) {
      for (size_t i = 0; i < a.size(); ++i) {
        if (!RectsEqual(a[i], b[i])) return false;
      }
      return true;
    };
    for (int step = 0; step < 2; ++step) {
      auto* action = step == 0 ? refresh : apply;
      if (step == 1) {
        spin->setParamDraftValue(
            u"current_bandwidth_hz"_s,
            spin->paramDraftValue(u"current_bandwidth_hz"_s) + 1.0);
      }
      SettleLayout();
      Q_UNUSED(window.grabWindow());
      SettleLayout();
      RequireLayout(action->isEnabled(), "feedback action must be available");
      const auto before = geometry();
      ClickItem(window, action);
      QElapsedTimer timeout;
      timeout.start();
      const auto dump_mismatch = [&](const char* stage,
                                     const std::array<QRectF, 4>& now) {
        std::fprintf(stderr,
                     "CheckRamFeedbackLayout mismatch [%s] width=%d step=%d "
                     "feedbackVisible=%d\n",
                     stage, width, step, workbench.feedbackVisible() ? 1 : 0);
        for (size_t i = 0; i < before.size(); ++i) {
          std::fprintf(
              stderr,
              "  rect[%zu]: before=(%.2f, %.2f, %.2f, %.2f) now=(%.2f, %.2f, "
              "%.2f, %.2f)\n",
              i, before[i].x(), before[i].y(), before[i].width(),
              before[i].height(), now[i].x(), now[i].y(), now[i].width(),
              now[i].height());
        }
      };
      do {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        const auto now = geometry();
        if (workbench.feedbackVisible() || !matches(now, before)) {
          dump_mismatch("during-busy", now);
          RequireLayout(
              false,
              "ordinary refresh and RAM write must preserve device geometry");
        }
      } while (workbench.session().busy() && timeout.elapsed() < 5000);
      SettleLayout();
      Q_UNUSED(window.grabWindow());
      SettleLayout();
      {
        const auto now = geometry();
        if (workbench.session().busy() || !matches(now, before)) {
          dump_mismatch("post-busy", now);
          RequireLayout(false,
                        "completed readback must preserve device geometry");
        }
      }
    }
  }
}

void CheckPerformance(WorkbenchApp& workbench, QQuickWindow& window,
                      const int& qmlWarnings) {
  auto* guide = workbench.guide();
  auto* cal = guide->calibration();
  auto* spin = guide->spin();
  auto* font_probe = Item(window, u"spinModeOpenLoop"_s);
  SettleLayout();
  const int design_font = ButtonFontPixelSize(font_probe);
  std::fprintf(stderr, "performance design-font pixelSize=%d\n", design_font);
  RequireLayout(std::abs(design_font - 15) <= 1,
                "initial segment button font must match the 15px QML size");

  const auto measure = [&](const char* label, qint64 max_ms, auto action) {
    SettleLayout();
    QElapsedTimer timer;
    timer.start();
    action();
    SettleLayout();
    const qint64 elapsed_ms = timer.elapsed();
    std::fprintf(
        stderr, "performance %s elapsed-ms=%lld budget-ms=%lld size=%dx%d\n",
        label, static_cast<long long>(elapsed_ms),
        static_cast<long long>(max_ms), window.width(), window.height());
    RequireLayout(elapsed_ms <= max_ms,
                  qPrintable(u"performance budget exceeded for %1: %2 > %3 ms"_s
                                 .arg(QString::fromLatin1(label))
                                 .arg(elapsed_ms)
                                 .arg(max_ms)));
  };
  measure("idle", 3000, [] {
    for (int i = 0; i < 6; ++i) QCoreApplication::processEvents();
  });
  measure("feedback-show-hide", 3000, [&] {
    for (int i = 0; i < 3; ++i) {
      cal->showMessage(u"模拟操作提示"_s);
      QCoreApplication::processEvents();
      cal->showMessage({});
      QCoreApplication::processEvents();
    }
  });
  window.resize(1600, 800);
  SettleLayout();
  measure("same-height-resize", 3000, [&] {
    for (int i = 0; i < 5; ++i) {
      window.resize(1600 + i * 2, 800);
      QCoreApplication::processEvents();
    }
  });
  measure("changing-aspect-resize", 3000, [&] {
    for (int i = 0; i < 3; ++i) {
      window.resize(1280 + i * 8, 720 + i * 4);
      QCoreApplication::processEvents();
    }
  });
  measure("fine-resize", 3000, [&] {
    for (int i = 0; i < 3; ++i) {
      window.resize(1274 + i, 800);
      QCoreApplication::processEvents();
    }
  });
  measure("narrow-roundtrip-resize", 3000, [&] {
    window.resize(800, 500);
    QCoreApplication::processEvents();
    window.resize(1280, 800);
    QCoreApplication::processEvents();
  });
  int replies = 0;
  const auto readback =
      QObject::connect(&workbench.session(), &SerialSession::reply, &window,
                       [&](const QString&, const QJsonObject&) { ++replies; });
  measure("read-only-refresh", 6000, [&] {
    ClickItem(window, Item(window, u"deviceRefresh"_s));
    QElapsedTimer timeout;
    timeout.start();
    while (workbench.session().busy() && timeout.elapsed() < 5000)
      QCoreApplication::processEvents();
  });
  QObject::disconnect(readback);
  RequireLayout(replies == 12 && !workbench.session().busy(),
                "performance refresh must complete all simulated replies "
                "including ready tone and encoder_refine");
  const auto tabs = NavTabButtons(window);
  auto* banner = Item(window, u"connection"_s);
  RequireLayout(tabs.size() == 5 && banner,
                "navigation must use the 5 workbench controls");
  constexpr int wave_tab = WorkbenchApp::WaveTab;
  constexpr int device_tab = WorkbenchApp::DeviceTab;
  ClickItem(window, tabs[wave_tab]);
  ClickItem(window, tabs[device_tab]);
  measure("wave-roundtrip", 6000, [&] {
    for (int index : {wave_tab, device_tab}) {
      ClickItem(window, tabs[index]);
      RequireLayout(workbench.currentTab() == index,
                    "tab click must select its page");
      RequireLayout(banner->property("text").toString() ==
                        (index == wave_tab ? u"录波回放"_s : u"模拟"_s),
                    "tab click must update the banner connection status");
    }
  });
  ClickItem(window, tabs[wave_tab]);
  auto* wave = workbench.wave();
  RequireLayout(wave != nullptr, "wave ViewModel must load on wave tab");
  int toggle_signal = -1;
  bool initially_checked = false;
  for (const auto& entry : wave->channelItems()) {
    const auto m = entry.toMap();
    if (!m.value(u"enabled"_s).toBool()) continue;
    if (toggle_signal < 0 || !m.value(u"checked"_s).toBool()) {
      toggle_signal = m.value(u"index"_s).toInt();
      initially_checked = m.value(u"checked"_s).toBool();
      if (!initially_checked) break;
    }
  }
  RequireLayout(toggle_signal >= 0,
                "wave channel toggle performance probe must exist");
  QStringList before_channels;
  for (const auto& ch : wave->plotChannels()) before_channels.append(ch.name);
  measure("wave-channel-toggle", 3000, [&] {
    wave->toggleChannel(toggle_signal);
    SettleLayout();
    QStringList after_toggle;
    for (const auto& ch : wave->plotChannels()) after_toggle.append(ch.name);
    if (!initially_checked) {
      RequireLayout(after_toggle.size() >= before_channels.size(),
                    "enabling wave channel must add its series");
    } else {
      RequireLayout(after_toggle.size() <= before_channels.size(),
                    "disabling wave channel must remove its series");
    }
    wave->toggleChannel(toggle_signal);
    SettleLayout();
    QStringList after_restore;
    for (const auto& ch : wave->plotChannels()) after_restore.append(ch.name);
    RequireLayout(
        after_restore == before_channels,
        "restoring wave channel must preserve identical plot channels");
  });
  ClickItem(window, tabs[device_tab]);
  ClickItem(window, Item(window, u"guideTabSpin"_s));
  auto* spin_plot = spin->scopePlot();
  RequireLayout(spin_plot != nullptr, "spin scope controller must exist");
  measure("spin-button-clicks", 3000, [&] {
    spin->setMode(0);
    spin->setMode(1);
    spin->setMode(2);
    RequireLayout(spin_plot->trackCount() == 3,
                  "spin outer view must start with 3 live tracks");
    spin->setOuterView(2);
    RequireLayout(spin_plot->trackCount() == 3,
                  "switching to impedance view must preserve 3 live tracks");
    spin->setOuterView(1);
    spin->setOuterView(0);
    RequireLayout(spin_plot->trackCount() == 3,
                  "switching back to cascade view must preserve 3 live tracks");
    spin->setExcitation(2);
    spin->setExcitation(4);
    spin->setExcitation(0);
    spin->setMode(1);
  });
  spin->setMode(2);
  spin->setOuterView(2);
  SettleLayout();
  auto* imp_slider =
      FindVisualItemPrefix(window.contentItem(), u"spinImpSlider-"_s);
  RequireLayout(imp_slider != nullptr,
                "spin impedance slider probe must exist");
  measure("spin-slider-drag", 3000, [&] {
    const double lp = imp_slider->property("leftPadding").toDouble();
    const double aw = imp_slider->property("availableWidth").toDouble();
    const double orig_val = imp_slider->property("value").toDouble();
    const QPointF start = imp_slider->mapToScene(
        QPointF(lp + imp_slider->property("visualPosition").toDouble() * aw,
                imp_slider->height() * 0.5));
    auto sendSlider = [&](QEvent::Type type, const QPointF& p,
                          Qt::MouseButton btn, Qt::MouseButtons btns) {
      QMouseEvent ev(type, p, window.mapToGlobal(p), btn, btns, Qt::NoModifier);
      QCoreApplication::sendEvent(&window, &ev);
    };
    sendSlider(QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
    for (int step = 1; step <= 20; ++step) {
      const QPointF p = imp_slider->mapToScene(
          QPointF(lp + aw * step / 20.0, imp_slider->height() * 0.5));
      sendSlider(QEvent::MouseMove, p, Qt::NoButton, Qt::LeftButton);
      QCoreApplication::processEvents();
    }
    sendSlider(QEvent::MouseButtonRelease, start, Qt::LeftButton, Qt::NoButton);
    spin->setImpFieldValue(0, orig_val, false);
    SettleLayout();
  });
  spin->setMode(1);
  guide->showSection(0);
  measure("guide-subtab-roundtrip", 6000, [&] {
    for (int i : {1, 2, 0}) {
      guide->showSection(i);
      QCoreApplication::processEvents();
    }
  });
  measure("other-tabs-first-open", 6000, [&] {
    for (int index : {int(WorkbenchApp::ToneTab), int(WorkbenchApp::MotorsTab),
                      int(WorkbenchApp::AppearanceTab), device_tab}) {
      ClickItem(window, tabs[index]);
    }
  });
  measure("all-tabs-roundtrip", 6000, [&] {
    for (int index : {int(WorkbenchApp::ToneTab), int(WorkbenchApp::WaveTab),
                      int(WorkbenchApp::MotorsTab),
                      int(WorkbenchApp::AppearanceTab), device_tab}) {
      ClickItem(window, tabs[index]);
    }
  });
  ClickItem(window, tabs[WorkbenchApp::AppearanceTab]);
  auto* wheel = Item(window, u"appearanceWheel"_s);
  auto* value_slider = Item(window, u"appearanceValue"_s);
  auto* undo_btn = Item(window, u"appearanceUndo"_s);
  RequireLayout(wheel && value_slider && undo_btn,
                "appearance wheel drag probes must exist");
  measure("appearance-wheel-drag", 3000, [&] {
    auto sendWheelMouse = [&](QEvent::Type type, const QPointF& local,
                              Qt::MouseButton button,
                              Qt::MouseButtons buttons) {
      const QPointF sc = wheel->mapToScene(local);
      QMouseEvent event(type, sc, window.mapToGlobal(sc), button, buttons,
                        Qt::NoModifier);
      QCoreApplication::sendEvent(&window, &event);
    };
    sendWheelMouse(QEvent::MouseButtonPress,
                   QPointF(wheel->width() * 0.75, wheel->height() * 0.34),
                   Qt::LeftButton, Qt::LeftButton);
    for (int step = 1; step <= 15; ++step) {
      const qreal t = step / 15.0;
      sendWheelMouse(QEvent::MouseMove,
                     QPointF(wheel->width() * (0.75 - 0.04 * t),
                             wheel->height() * (0.34 + 0.32 * t)),
                     Qt::NoButton, Qt::LeftButton);
      QCoreApplication::processEvents();
    }
    sendWheelMouse(QEvent::MouseButtonRelease,
                   QPointF(wheel->width() * 0.71, wheel->height() * 0.66),
                   Qt::LeftButton, Qt::NoButton);
  });
  ClickItem(window, undo_btn);
  ClickItem(window, tabs[device_tab]);
  const int rendered_font = ButtonFontPixelSize(font_probe);
  std::fprintf(stderr, "performance post-resize-font pixelSize=%d\n",
               rendered_font);
  RequireLayout(qmlWarnings == 0, "performance run emitted QML warnings");
  RequireLayout(std::abs(rendered_font - 15) <= 1,
                "fixed logical font size must remain 15px across resizes");
}
}  // namespace

int main(int argc, char** argv) {
  QQuickStyle::setStyle(u"Basic"_s);
  QGuiApplication app(argc, argv);
  if (QGuiApplication::platformName() == u"offscreen"_s) {
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
  }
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
  QElapsedTimer startup_timer;
  startup_timer.start();
  WorkbenchApp workbench(SerialSession::Source::Calibrated, settings,
                         temporary.filePath(u"motor-profiles.json"_s));
  WinFramelessHelper chrome;
  {
    QQmlApplicationEngine engine;
    int qmlWarnings = 0;
    QObject::connect(&engine, &QQmlEngine::warnings, &app,
                     [&](const QList<QQmlError>& warnings) {
                       for (const auto& w : warnings) {
                         std::fprintf(stderr, "QML warning: %s\n",
                                      qPrintable(w.toString()));
                         ++qmlWarnings;
                       }
                     });
    engine.setInitialProperties({
        {u"app"_s, QVariant::fromValue(&workbench)},
        {u"chrome"_s, QVariant::fromValue(&chrome)},
    });
    engine.loadFromModule(u"PhaseChord"_s, u"Main"_s);
    RequireLayout(!engine.rootObjects().isEmpty(), "Main QML failed to load");
    auto* window =
        qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
    RequireLayout(window != nullptr, "Main QML root must be QQuickWindow");
    window->resize(1280, 800);
    window->show();
    const qint64 construct_ms = startup_timer.elapsed();
    workbench.session().refresh();
    QElapsedTimer initialization;
    initialization.start();
    do {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    } while (workbench.session().busy() && initialization.elapsed() < 5000);
    RequireLayout(!workbench.session().busy(),
                  "simulated initial readback must finish");
    SettleLayout();
    const qint64 ready_ms = startup_timer.elapsed();
    if (argc > 1 && QString::fromLocal8Bit(argv[1]) == u"--performance"_s) {
      std::fprintf(stderr,
                   "performance startup-construct construct-ms=%lld "
                   "ready-ms=%lld\n",
                   static_cast<long long>(construct_ms),
                   static_cast<long long>(ready_ms));
      CheckPerformance(workbench, *window, qmlWarnings);
      CheckRamFeedbackLayout(workbench, *window);
      RequireLayout(qmlWarnings == 0, "performance run emitted QML warnings");
      return 0;
    }

    auto* guide = workbench.guide();
    auto* cal = guide->calibration();
    auto* spin = guide->spin();
    RequireLayout(
        FindVisualItem(window->contentItem(), u"guideTabCalibration"_s) &&
            FindVisualItem(window->contentItem(), u"guideTabSpin"_s) &&
            FindVisualItem(window->contentItem(), u"guideTabDiagnose"_s) &&
            guide->activeSection() == 0,
        "workbench guide must initialize on Calibration with 3 tabs");
    const auto tabs = NavTabButtons(*window);
    auto* banner_connection = Item(*window, u"bannerConnection"_s);
    auto* page_nav = Item(*window, u"pageNav"_s);
    RequireLayout(
        !FindVisualItem(window->contentItem(), u"motorProfileButton"_s) &&
            tabs.size() == 5 &&
            workbench.tabLabels().at(WorkbenchApp::ToneTab) == u"电机音频"_s &&
            workbench.tabLabels().at(WorkbenchApp::MotorsTab) ==
                u"电机档案"_s &&
            workbench.tone() == nullptr && workbench.wave() == nullptr &&
            workbench.motorProfiles() == nullptr &&
            workbench.appearanceEditor() == nullptr,
        "audio and motor profiles must have dedicated tabs without building "
        "lazy subpages up front");
    const auto verifyBannerTabsFit = [&](bool expect_connection_visible) {
      SettleLayout();
      RequireLayout(banner_connection->isVisible() == expect_connection_visible,
                    "banner connection indicator must hide below 760px width");
      const qreal nav_right =
          page_nav->mapToScene(QPointF(page_nav->width(), 0.0)).x();
      for (auto* tab_btn : tabs) {
        const qreal tab_right =
            tab_btn->mapToScene(QPointF(tab_btn->width(), 0.0)).x();
        RequireLayout(tab_right <= nav_right + 1.0,
                      "top-level navigation tabs must fit inside banner bar");
      }
    };
    verifyBannerTabsFit(true);

    auto quiet = workbench.session().simulatedReply(u"status"_s);
    auto active = quiet;
    active.insert(u"tone"_s, 1);
    active.insert(u"state"_s, u"tone"_s);
    active.insert(u"pwm"_s, 1);
    workbench.session().reply(u"status"_s, active);
    SettleLayout();
    RequireLayout(
        workbench.tone() == nullptr && !workbench.canReadRam(),
        "device actions must respect board audio before the audio page exists");
    workbench.session().reply(u"status"_s, quiet);
    SettleLayout();
    RequireLayout(workbench.canReadRam(),
                  "confirmed silence must restore device actions");

    workbench.showTone();
    SettleLayout();
    auto* tone = Item(*window, u"tonePage"_s);
    auto* device_strip = Item(*window, u"deviceStrip"_s);
    auto* play = Item(*window, u"tonePlay"_s);
    auto* stop = Item(*window, u"toneStop"_s);
    RequireLayout(tone && tone->isVisible() && device_strip &&
                      device_strip->isVisible() && play && stop &&
                      workbench.tone() != nullptr,
                  "audio page must share the active device strip");
    auto waitCond = [](auto pred) {
      QElapsedTimer clock;
      clock.start();
      while (!pred() && clock.elapsed() < 2000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
      return pred();
    };
    RequireLayout(waitCond([&] { return play->isEnabled(); }),
                  "simulated device must enable audio after readback");
    // 音符须长过慢机器上的界面刷新，否则检查前已自然播完。
    workbench.tone()->setDurationText(u"10000"_s);
    ClickItem(*window, play);
    RequireLayout(
        !workbench.sourceEnabled() &&
            waitCond([&] { return stop->isEnabled(); }),
        "audio must keep its device connection while a note is active");
    ClickItem(*window, stop);
    RequireLayout(waitCond([&] { return workbench.sourceEnabled(); }),
                  "confirmed silence must release the device connection");
    RequireLayout(
        waitCond(
            [&] { return Item(*window, u"deviceRefresh"_s)->isEnabled(); }),
        "audio status and readiness queries must finish before the next "
        "operation");

    workbench.selectTab(WorkbenchApp::DeviceTab);
    SettleLayout();
    RequireLayout(device_strip->isVisible(),
                  "the same device strip must remain on the device page");
    window->resize(640, 480);
    verifyBannerTabsFit(false);

    auto* serial_controls = Item(*window, u"deviceSerialControls"_s);
    RequireLayout(serial_controls != nullptr,
                  "serial connection controls must exist");
    const QList<QSize> sizes{{1280, 800}, {800, 500}, {1024, 640}, {1440, 810}};
    // 只显示真实连接控件行以覆盖高度预算；数据源仍是模型，不打开串口。
    for (const bool with_serial_controls : {false, true}) {
      const QString suffix = with_serial_controls ? u"-serial"_s : QString{};
      for (const auto size : sizes) {
        guide->showSection(1);
        serial_controls->setVisible(with_serial_controls);
        window->resize(size);
        SettleLayout();
        RequireLayout(
            device_strip->property("narrowStrip").toBool() ==
                (size.width() < 900),
            "device strip must wrap only below the logical breakpoint");
        const bool wide = size.width() >= 1080;
        const bool tall = size.height() >= 760;
        auto* spin_root = Item(*window, u"guideSpinPanel"_s);
        for (const auto& mode : {std::pair<int, QString>{0, u"Open"_s},
                                 std::pair<int, QString>{1, u"Current"_s},
                                 std::pair<int, QString>{2, u"Outer"_s}}) {
          spin->setMode(mode.first);
          if (mode.first == 1) spin->setIqTarget(-0.05, false);
          if (mode.first == 2) spin->setPosMove(-0.01, false);
          SettleLayout();
          if (mode.first == 2) {
            spin->setOuterView(2);
            SettleLayout();
            auto* control = Item(*window, u"spinControlCard"_s);
            auto* scope = Item(*window, u"spinScopePane"_s);
            auto* imp_start = Item(*window, u"spinStartButton"_s);
            auto* imp_stop = Item(*window, u"spinEstopButton"_s);
            RequireLayout(control && scope && imp_start && imp_stop,
                          "impedance layout widgets must exist");
            if (wide) {
              RequireLayout(control->mapToScene(QPointF{}).x() <
                                scope->mapToScene(QPointF{}).x(),
                            "wide impedance page must arrange columns "
                            "side-by-side");
            } else {
              RequireLayout(
                  scope->mapToScene(QPointF{}).y() >=
                      control->mapToScene(QPointF(0, control->height())).y() -
                          2.0,
                  "narrow impedance page must stack scope below control");
            }
            spin->setOuterView(0);
            SettleLayout();
          }
          auto* control = Item(*window, u"spinControlCard"_s);
          auto* scope = Item(*window, u"spinScopePane"_s);
          auto* start_btn = Item(*window, u"spinStartButton"_s);
          auto* estop_btn = Item(*window, u"spinEstopButton"_s);
          RequireLayout(control && scope && start_btn && estop_btn,
                        "spin layout widgets must exist");
          if (wide) {
            RequireLayout(
                control->mapToScene(QPointF{}).x() <
                    scope->mapToScene(QPointF{}).x(),
                "wide spin page must arrange control card beside scope pane");
            if (tall) {
              RequireLayout(
                  start_btn->mapToItem(spin_root,
                                       QPointF(0, start_btn->height()))
                              .y() <= spin_root->height() + 2.0 &&
                      estop_btn
                              ->mapToItem(spin_root,
                                          QPointF(0, estop_btn->height()))
                              .y() <= spin_root->height() + 2.0,
                  "start and estop must stay visible inside wide tall spin "
                  "panel");
            }
          } else {
            RequireLayout(
                scope->mapToScene(QPointF{}).y() >=
                    control->mapToScene(QPointF(0, control->height())).y() -
                        2.0,
                "narrow spin page must stack scope pane below control card");
          }
          RequireLayout(spin->scopePlot()->trackCount() == 3,
                        "all three waveform tracks must remain present");
          std::function<void(QQuickItem*)> check_inputs = [&](QQuickItem* n) {
            if (!n) return;
            if (n->inherits("QQuickTextInput") && n->isVisible()) {
              const QString text = n->property("text").toString();
              const QFont font = n->property("font").value<QFont>();
              const int req = QFontMetrics(font).horizontalAdvance(text);
              if (n->width() < req - 2 && n->width() > 0) {
                std::fprintf(stderr, "clipped input '%s' %.1f < %d\n",
                             qPrintable(text), n->width(), req);
                RequireLayout(
                    false,
                    "visible numeric values must fit without horizontal "
                    "clipping");
              }
            }
            for (auto* c : n->childItems()) check_inputs(c);
          };
          check_inputs(spin_root);
          if (argc > 1) {
            const auto file =
                QString::fromLocal8Bit(argv[1]) +
                u"/qt-%1%2-%3x%4.png"_s.arg(mode.second.toLower(), suffix)
                    .arg(size.width())
                    .arg(size.height());
            RequireLayout(window->grabWindow().save(file),
                          "cannot save workbench layout screenshot");
          }
        }
        guide->showSection(2);
        SettleLayout();
        auto* index = Item(*window, u"guideGroups"_s);
        auto* steps = Item(*window, u"guideDiagnoseChecks"_s);
        RequireLayout(index && steps, "diagnostic columns must exist");
        RequireLayout(
            index->mapToScene(QPointF{}).x() < steps->mapToScene(QPointF{}).x(),
            "diagnostic columns must stay side-by-side when >=740");
        if (argc > 1) {
          RequireLayout(window->grabWindow().save(
                            QString::fromLocal8Bit(argv[1]) +
                            u"/qt-diagnose%1-%2x%3.png"_s.arg(suffix)
                                .arg(size.width())
                                .arg(size.height())),
                        "cannot save diagnostic layout screenshot");
        }
      }
    }
    serial_controls->setVisible(false);

    guide->showSection(2);
    window->resize(700, 500);
    SettleLayout();
    {
      auto* index = Item(*window, u"guideGroups"_s);
      auto* steps = Item(*window, u"guideDiagnoseChecks"_s);
      RequireLayout(
          steps->mapToScene(QPointF{}).y() >=
              index->mapToScene(QPointF(0, index->height())).y() - 2.0,
          "narrow diagnostic page must stack steps below symptom index");
    }

    ClickItem(*window, tabs[WorkbenchApp::MotorsTab]);
    window->resize(1280, 800);
    SettleLayout();
    auto* mp_page = Item(*window, u"motorProfilePage"_s);
    auto* mp_save = Item(*window, u"motorProfileSave"_s);
    auto* mp_fields = Item(*window, u"motorProfileFields"_s);
    RequireLayout(
        mp_page && mp_page->isVisible() && mp_save && mp_fields &&
            mp_save->mapToScene(QPointF(mp_save->width(), mp_save->height()))
                    .y() <= window->height() + 1.0 &&
            mp_fields->mapToScene(QPointF{}).x() >= 0.0,
        "embedded motor profile page must fit inside the workbench");
    if (argc > 1) {
      RequireLayout(window->grabWindow().save(QString::fromLocal8Bit(argv[1]) +
                                              u"/qt-motors-1280x800.png"_s),
                    "cannot save motor profile layout screenshot");
    }

    RequireLayout(workbench.showWaves({}, {}), "demo waves must load");
    SettleLayout();
    auto* wave = workbench.wave();
    RequireLayout(wave && wave->analysisModeOptions().size() >= 3,
                  "wave analysis controls must exist");
    wave->setShowPrimary(true);
    wave->setAnalysisModeIndex(2);
    SettleLayout();
    window->resize(640, 480);
    SettleLayout();
    RequireLayout(window->size() == QSize(640, 480),
                  "workbench must shrink to 640x480 during wave analysis");
    ClickItem(*window, tabs[WorkbenchApp::MotorsTab]);
    RequireLayout(window->size() == QSize(640, 480),
                  "workbench must keep 640x480 when switching to motors tab");
    ClickItem(*window, tabs[WorkbenchApp::DeviceTab]);
    RequireLayout(
        window->size() == QSize(640, 480),
        "workbench must keep 640x480 when switching back to device tab");
    wave->setAnalysisModeIndex(0);
    SettleLayout();
    Q_UNUSED(cal);
    RequireLayout(qmlWarnings == 0,
                  "layout test emitted unexpected QML warnings");
  }
  return 0;
}
