/** @file workbench_layout_test.cpp
 *  @brief 验证固定逻辑字号下的响应式重排、试转控件可见性和启停栏对齐。
 */

#include <qwt_plot.h>

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFontDatabase>
#include <QFontInfo>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QScrollBar>
#include <QSlider>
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

void SettleLayout(Workbench&) {
  for (int pass = 0; pass < 8; ++pass) {
    QApplication::sendPostedEvents();
    QApplication::processEvents(QEventLoop::AllEvents, 20);
  }
}

class StyleChanges final : public QObject {
 public:
  int count = 0;
  bool eventFilter(QObject*, QEvent* event) override {
    if (event->type() == QEvent::StyleChange) ++count;
    return false;
  }
};

void ClickAt(QWidget* widget, const QPoint& pos) {
  const QPoint global = widget->mapToGlobal(pos);
  QMouseEvent press(QEvent::MouseButtonPress, pos, global, Qt::LeftButton,
                    Qt::LeftButton, Qt::NoModifier);
  QMouseEvent release(QEvent::MouseButtonRelease, pos, global, Qt::LeftButton,
                      Qt::NoButton, Qt::NoModifier);
  QApplication::sendEvent(widget, &press);
  QApplication::sendEvent(widget, &release);
}

void CheckRamFeedbackLayout(Workbench& window) {
  auto* sections = window.findChild<QButtonGroup*>(u"guideSections"_s);
  auto* guide = window.findChild<HardwareGuidePage*>(u"guidePage"_s);
  auto* refresh = window.findChild<QPushButton*>(u"deviceRefresh"_s);
  auto* footer = window.findChild<QLabel*>(u"deviceFeedback"_s);
  auto* mode = window.findChild<QPushButton*>(u"spinModeCurrent"_s);
  auto* edit =
      window.findChild<QDoubleSpinBox*>(u"spinParam-current_bandwidth_hz"_s);
  auto* apply = window.findChild<QPushButton*>(u"spinApplyParams"_s);
  auto* start = window.findChild<QPushButton*>(u"spinStartButton"_s);
  auto* plot = window.findChild<QWidget*>(u"spinWavePlot"_s);
  RequireLayout(sections && guide && refresh && footer && mode && edit &&
                    apply && start && plot,
                "missing workbench RAM feedback controls");
  sections->button(1)->click();
  mode->click();
  for (int width : {1280, 800}) {
    window.resize(width, 800);
    SettleLayout(window);
    const auto bounds = [&](QWidget* w) {
      return QRect(w->mapTo(&window, QPoint()), w->size());
    };
    const auto geometry = [&] {
      return std::array<QRect, 4>{bounds(guide), bounds(apply), bounds(start),
                                  bounds(plot)};
    };
    for (auto* action : {refresh, apply}) {
      if (action == apply) edit->stepUp();
      SettleLayout(window);
      RequireLayout(action->isEnabled(), "feedback action must be available");
      const auto before = geometry();
      action->click();
      QElapsedTimer timeout;
      timeout.start();
      do {
        QApplication::processEvents(QEventLoop::AllEvents, 5);
        RequireLayout(
            !footer->isVisible() && geometry() == before,
            "ordinary refresh and RAM write must preserve device geometry");
      } while (window.session().busy() && timeout.elapsed() < 5000);
      SettleLayout(window);
      RequireLayout(!window.session().busy() && geometry() == before,
                    "completed readback must preserve device geometry");
    }
  }
}

void CheckPerformance(Workbench& window) {
  auto* summary = window.findChild<QLabel*>(u"deviceStatusSummary"_s);
  auto* calibration = window.findChild<GuideCalibrationPanel*>();
  auto* font_probe = window.findChild<QPushButton*>(u"spinModeOpen"_s);
  RequireLayout(summary && calibration && font_probe,
                "performance fixture must use the real workbench");
  SettleLayout(window);
  const int design_font = QFontInfo(font_probe->font()).pixelSize();
  std::fprintf(stderr, "performance design-font requested=%d actual=%d\n",
               font_probe->font().pixelSize(), design_font);
  RequireLayout(std::abs(design_font - 16) <= 1,
                "initial button font must match the 16px design size");
  StyleChanges styles;
  window.installEventFilter(&styles);
  const auto measure = [&](const char* label, auto action) {
    SettleLayout(window);
    styles.count = 0;
    QElapsedTimer timer;
    timer.start();
    action();
    SettleLayout(window);
    std::fprintf(stderr,
                 "performance %s styles=%d elapsed-ms=%lld widgets=%lld "
                 "size=%dx%d\n",
                 label, styles.count, static_cast<long long>(timer.elapsed()),
                 static_cast<long long>(window.findChildren<QWidget*>().size()),
                 window.width(), window.height());
    return styles.count;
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
      calibration->showMessage(u"模拟操作提示"_s);
      QApplication::processEvents();
      calibration->showMessage({});
      QApplication::processEvents();
    }
  });
  window.resize(1600, 800);
  SettleLayout(window);
  const int same_height_resize = measure("same-height-resize", [&] {
    for (int i = 0; i < 5; ++i) {
      window.resize(1600 + i * 2, 800);
      QApplication::processEvents();
    }
  });
  const int changing_resize = measure("changing-aspect-resize", [&] {
    for (int i = 0; i < 3; ++i) {
      window.resize(1280 + i * 8, 720 + i * 4);
      QApplication::processEvents();
    }
  });
  const int fine_resize = measure("fine-resize", [&] {
    for (int i = 0; i < 3; ++i) {
      window.resize(1274 + i, 800);
      QApplication::processEvents();
    }
  });
  const int narrow_roundtrip = measure("narrow-roundtrip-resize", [&] {
    window.resize(800, 500);
    QApplication::processEvents();
    window.resize(1280, 800);
    QApplication::processEvents();
  });
  int replies = 0;
  const auto readback =
      QObject::connect(&window.session(), &SerialSession::reply, &window,
                       [&](const QString&, const QJsonObject&) { ++replies; });
  const int refresh_styles = measure("read-only-refresh", [&] {
    window.findChild<QPushButton*>(u"deviceRefresh"_s)->click();
    QElapsedTimer timeout;
    timeout.start();
    while (window.session().busy() && timeout.elapsed() < 5000)
      QApplication::processEvents();
  });
  QObject::disconnect(readback);
  RequireLayout(replies == 11 && !window.session().busy(),
                "performance refresh must complete all simulated replies "
                "including ready tone");
  auto* nav = window.findChild<QTabBar*>(u"pageNav"_s);
  auto* link_dot = window.findChild<QLabel*>(u"deviceLinkDot"_s);
  auto* banner = window.findChild<QLabel*>(u"connection"_s);
  RequireLayout(nav && link_dot && banner,
                "navigation must use the workbench controls");
  constexpr int wave_tab = kWaveTab;
  constexpr int device_tab = 0;
  ClickAt(nav, nav->tabRect(wave_tab).center());
  SettleLayout(window);
  ClickAt(nav, nav->tabRect(device_tab).center());
  SettleLayout(window);
  StyleChanges device_styles;
  link_dot->installEventFilter(&device_styles);
  const int navigation_styles = measure("wave-roundtrip", [&] {
    for (int index : {wave_tab, device_tab}) {
      ClickAt(nav, nav->tabRect(index).center());
      SettleLayout(window);
      RequireLayout(nav->currentIndex() == index,
                    "tab click must select its page");
      RequireLayout(
          banner->text() == (index == wave_tab ? u"录波回放"_s : u"模拟"_s),
          "tab click must update the banner connection status");
    }
  });
  RequireLayout(device_styles.count == 0,
                "switching pages must not repolish unchanged device status");
  ClickAt(nav, nav->tabRect(wave_tab).center());
  SettleLayout(window);
  auto* wave_plot = window.findChild<QWidget*>(u"wavePlotPanel"_s);
  auto* wave_channels = window.findChild<QListWidget*>(u"waveChannels"_s);
  QListWidgetItem* toggle_item = nullptr;
  for (int row = 0; wave_channels && row < wave_channels->count(); ++row) {
    auto* item = wave_channels->item(row);
    if (!item || !item->flags().testFlag(Qt::ItemIsEnabled) ||
        !item->flags().testFlag(Qt::ItemIsUserCheckable)) {
      continue;
    }
    if (!toggle_item || item->checkState() == Qt::Unchecked) {
      toggle_item = item;
      if (item->checkState() == Qt::Unchecked) break;
    }
  }
  RequireLayout(wave_plot && wave_channels && toggle_item,
                "wave channel toggle performance probes must exist");
  const Qt::CheckState initial_check = toggle_item->checkState();
  const Qt::CheckState toggled_check =
      initial_check == Qt::Checked ? Qt::Unchecked : Qt::Checked;
  const auto before_wave_plots = wave_plot->findChildren<QwtPlot*>();
  const int wave_toggle_styles = measure("wave-channel-toggle", [&] {
    toggle_item->setCheckState(toggled_check);
    SettleLayout(window);
    const auto after_toggle = wave_plot->findChildren<QwtPlot*>();
    if (toggled_check == Qt::Checked) {
      RequireLayout(
          after_toggle.size() >= before_wave_plots.size() &&
              std::equal(before_wave_plots.begin(), before_wave_plots.end(),
                         after_toggle.begin()),
          "enabling wave channel must reuse existing QwtPlot tracks");
    } else {
      RequireLayout(
          after_toggle.size() <= before_wave_plots.size() &&
              std::equal(after_toggle.begin(), after_toggle.end(),
                         before_wave_plots.begin()),
          "disabling wave channel must keep surviving QwtPlot tracks");
    }
    toggle_item->setCheckState(initial_check);
    SettleLayout(window);
    const auto after_restore = wave_plot->findChildren<QwtPlot*>();
    RequireLayout(
        after_restore == before_wave_plots,
        "restoring wave channel must preserve identical QwtPlot tracks");
  });
  ClickAt(nav, nav->tabRect(device_tab).center());
  SettleLayout(window);
  auto* sections = window.findChild<QButtonGroup*>(u"guideSections"_s);
  auto* mode_open = window.findChild<QPushButton*>(u"spinModeOpen"_s);
  auto* mode_current = window.findChild<QPushButton*>(u"spinModeCurrent"_s);
  auto* mode_outer = window.findChild<QPushButton*>(u"spinModeOuter"_s);
  auto* view_cascade =
      window.findChild<QPushButton*>(u"spinOuterViewCascade"_s);
  auto* view_single = window.findChild<QPushButton*>(u"spinOuterViewSingle"_s);
  auto* view_imp = window.findChild<QPushButton*>(u"spinOuterViewImpedance"_s);
  auto* excite_sine = window.findChild<QPushButton*>(u"spinOuterExciteSine"_s);
  auto* excite_chirp =
      window.findChild<QPushButton*>(u"spinOuterExciteChirp"_s);
  auto* excite_const =
      window.findChild<QPushButton*>(u"spinOuterExciteConst"_s);
  auto* spin_plot = window.findChild<QWidget*>(u"spinWavePlot"_s);
  RequireLayout(sections && mode_open && mode_current && mode_outer &&
                    view_cascade && view_single && view_imp && excite_sine &&
                    excite_chirp && excite_const && spin_plot,
                "spin performance probes must exist");
  sections->button(1)->click();
  SettleLayout(window);
  const auto scope_plots = [&] { return spin_plot->findChildren<QwtPlot*>(); };
  const int spin_clicks_styles = measure("spin-button-clicks", [&] {
    mode_open->click();
    mode_current->click();
    mode_outer->click();
    const auto before_imp = scope_plots();
    view_imp->click();
    const auto on_imp = scope_plots();
    view_single->click();
    view_cascade->click();
    const auto after_cascade = scope_plots();
    RequireLayout(before_imp.size() == 3 && on_imp == before_imp &&
                      after_cascade == before_imp,
                  "switching outer view units must reuse live QwtPlot tracks");
    excite_sine->click();
    excite_chirp->click();
    excite_const->click();
    mode_current->click();
  });
  mode_outer->click();
  view_imp->click();
  SettleLayout(window);
  QSlider* imp_slider = window.findChild<QSlider*>(u"spinImpSlider-kp"_s);
  if (!imp_slider) {
    for (auto* s : window.findChildren<QSlider*>()) {
      if (s->objectName().startsWith(u"spinImpSlider-"_s)) {
        imp_slider = s;
        break;
      }
    }
  }
  RequireLayout(imp_slider, "spin impedance slider probe must exist");
  const int spin_slider_styles = measure("spin-slider-drag", [&] {
    const int min_val = imp_slider->minimum();
    const int max_val = imp_slider->maximum();
    const int orig_val = imp_slider->value();
    imp_slider->setSliderDown(true);
    for (int step = 1; step <= 20; ++step) {
      const int val = min_val + ((max_val - min_val) * step) / 20;
      imp_slider->setValue(val);
      QApplication::processEvents();
    }
    imp_slider->setSliderDown(false);
    imp_slider->setValue(orig_val);
    QApplication::processEvents();
  });
  mode_current->click();
  sections->button(0)->click();
  const int subtab_roundtrip_styles = measure("guide-subtab-roundtrip", [&] {
    for (int i : {1, 2, 0}) {
      sections->button(i)->click();
      QApplication::processEvents();
    }
  });
  const int first_open_tabs_styles = measure("other-tabs-first-open", [&] {
    for (int index : {kToneTab, kMotorsTab, kAppearanceTab, device_tab}) {
      ClickAt(nav, nav->tabRect(index).center());
      QApplication::processEvents();
    }
  });
  const int all_tabs_styles = measure("all-tabs-roundtrip", [&] {
    for (int index :
         {kToneTab, kWaveTab, kMotorsTab, kAppearanceTab, device_tab}) {
      ClickAt(nav, nav->tabRect(index).center());
      QApplication::processEvents();
    }
  });
  ClickAt(nav, nav->tabRect(kAppearanceTab).center());
  SettleLayout(window);
  auto* wheel = window.findChild<QWidget*>(u"appearanceWheel"_s);
  auto* value_slider = window.findChild<QSlider*>(u"appearanceValue"_s);
  auto* undo_btn = window.findChild<QPushButton*>(u"appearanceUndo"_s);
  RequireLayout(wheel && value_slider && undo_btn,
                "appearance wheel drag probes must exist");
  StyleChanges value_styles;
  value_slider->installEventFilter(&value_styles);
  const int appearance_drag_styles = measure("appearance-wheel-drag", [&] {
    const QPointF start(wheel->width() * 0.75, wheel->height() * 0.34);
    auto sendWheelMouse = [&](QEvent::Type type, const QPointF& pos,
                              Qt::MouseButton button,
                              Qt::MouseButtons buttons) {
      QMouseEvent event(type, pos, wheel->mapToGlobal(pos), button, buttons,
                        Qt::NoModifier);
      QApplication::sendEvent(wheel, &event);
    };
    sendWheelMouse(QEvent::MouseButtonPress, start, Qt::LeftButton,
                   Qt::LeftButton);
    for (int step = 1; step <= 15; ++step) {
      const qreal t = step / 15.0;
      const QPointF pos(wheel->width() * (0.75 - 0.04 * t),
                        wheel->height() * (0.34 + 0.32 * t));
      sendWheelMouse(QEvent::MouseMove, pos, Qt::NoButton, Qt::LeftButton);
      QApplication::processEvents();
    }
    const QPointF end(wheel->width() * 0.71, wheel->height() * 0.66);
    sendWheelMouse(QEvent::MouseButtonRelease, end, Qt::LeftButton,
                   Qt::NoButton);
  });
  RequireLayout(value_styles.count == 0,
                "dragging appearance wheel must not restyle value slider QSS");
  undo_btn->click();
  ClickAt(nav, nav->tabRect(device_tab).center());
  SettleLayout(window);
  const int rendered_font = QFontInfo(font_probe->font()).pixelSize();
  std::fprintf(stderr, "performance post-resize-font actual=%d\n",
               rendered_font);
  RequireLayout(
      idle == 0 && labels == 0 && visibility == 0 && same_height_resize == 0 &&
          changing_resize == 0 && fine_resize == 0 && narrow_roundtrip == 0 &&
          refresh_styles == 0 && navigation_styles == 0 &&
          wave_toggle_styles == 0 && spin_clicks_styles == 0 &&
          spin_slider_styles == 0 && subtab_roundtrip_styles == 0 &&
          first_open_tabs_styles == 0 && all_tabs_styles == 0 &&
          appearance_drag_styles == 0,
      "resizing, navigation and content updates must not trigger root QSS "
      "repolish");
  RequireLayout(std::abs(rendered_font - 16) <= 1,
                "fixed logical font size must remain 16px across resizes");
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
  QElapsedTimer startup_timer;
  startup_timer.start();
  Workbench window(Source::Calibrated, settings,
                   temporary.filePath(u"motor-profiles.json"_s));
  window.setAttribute(Qt::WA_DontShowOnScreen);
  window.resize(1280, 800);
  window.show();
  const qint64 construct_ms = startup_timer.elapsed();
  QElapsedTimer initialization;
  initialization.start();
  do {
    QApplication::processEvents(QEventLoop::AllEvents, 20);
  } while (window.session().busy() && initialization.elapsed() < 5000);
  RequireLayout(!window.session().busy(),
                "simulated initial readback must finish");
  const qint64 ready_ms = startup_timer.elapsed();
  if (argc > 1 && QString::fromLocal8Bit(argv[1]) == u"--performance"_s) {
    std::fprintf(
        stderr,
        "performance startup-construct construct-ms=%lld ready-ms=%lld "
        "widgets=%lld\n",
        static_cast<long long>(construct_ms), static_cast<long long>(ready_ms),
        static_cast<long long>(window.findChildren<QWidget*>().size()));
    CheckPerformance(window);
    CheckRamFeedbackLayout(window);
    return 0;
  }
  auto* sections = window.findChild<QButtonGroup*>(u"guideSections"_s);
  auto* guide = window.findChild<HardwareGuidePage*>(u"guidePage"_s);
  RequireLayout(sections && guide && sections->buttons().size() == 3 &&
                    sections->checkedId() == 0,
                "workbench guide must initialize on Calibration with 3 tabs");
  auto* page_nav = window.findChild<QTabBar*>(u"pageNav"_s);
  auto* banner_connection = window.findChild<QWidget*>(u"bannerConnection"_s);
  RequireLayout(
      window.findChild<QPushButton*>(u"motorProfileButton"_s) == nullptr &&
          page_nav && banner_connection && page_nav->count() == 5 &&
          page_nav->tabText(kToneTab) == u"电机音频"_s &&
          page_nav->tabText(kMotorsTab) == u"电机档案"_s &&
          !window.findChild<TonePage*>(),
      "audio and motor profiles must have dedicated tabs without building the "
      "hidden audio page");
  const auto verifyBannerTabsFit = [&](bool expect_connection_visible) {
    SettleLayout(window);
    RequireLayout(
        banner_connection->isVisibleTo(&window) == expect_connection_visible,
        "banner connection indicator must hide below 760px width");
    if (page_nav->tabRect(page_nav->count() - 1).right() >
        page_nav->rect().right()) {
      std::fprintf(
          stderr,
          "banner tabs overflow at %dx%d: lastTabRight=%d navRight=%d\n",
          window.width(), window.height(),
          page_nav->tabRect(page_nav->count() - 1).right(),
          page_nav->rect().right());
      RequireLayout(false,
                    "top-level navigation tabs must fit inside banner bar");
    }
    for (auto* scroller : page_nav->findChildren<QToolButton*>())
      RequireLayout(!scroller->isVisible(),
                    "top-level navigation must not show tab scroll buttons");
  };
  verifyBannerTabsFit(true);
  auto quiet = window.session().simulatedReply(u"status"_s);
  auto active = quiet;
  active.insert(u"tone"_s, 1);
  active.insert(u"state"_s, u"tone"_s);
  active.insert(u"pwm"_s, 1);
  window.session().reply(u"status"_s, active);
  auto* read_ram = window.findChild<QPushButton*>(u"deviceReadRam"_s);
  RequireLayout(
      !window.findChild<TonePage*>() && read_ram && !read_ram->isEnabled(),
      "device actions must respect board audio before the audio page exists");
  window.session().reply(u"status"_s, quiet);
  RequireLayout(read_ram->isEnabled(),
                "confirmed silence must restore device actions");
  window.showTone();
  auto* tone = window.findChild<TonePage*>();
  auto* device_strip = window.findChild<QWidget*>(u"deviceStrip"_s);
  auto* play = window.findChild<QPushButton*>(u"tonePlay"_s);
  auto* stop = window.findChild<QPushButton*>(u"toneStop"_s);
  auto* source = window.findChild<QComboBox*>(u"deviceSource"_s);
  RequireLayout(tone && tone->isVisible() && device_strip &&
                    device_strip->isVisible() && play && stop && source,
                "audio page must share the active device strip");
  auto waitEnabled = [](QWidget* control) {
    QElapsedTimer clock;
    clock.start();
    while (!control->isEnabled() && clock.elapsed() < 2000)
      QApplication::processEvents(QEventLoop::AllEvents, 10);
    return control->isEnabled();
  };
  RequireLayout(waitEnabled(play),
                "simulated device must enable audio after readback");
  play->click();
  RequireLayout(!source->isEnabled() && waitEnabled(stop),
                "audio must keep its device connection while a note is active");
  stop->click();
  RequireLayout(waitEnabled(source),
                "confirmed silence must release the device connection");
  RequireLayout(waitEnabled(window.findChild<QPushButton*>(u"deviceRefresh"_s)),
                "audio status and readiness queries must finish before the "
                "next operation");
  page_nav->setCurrentIndex(kDeviceTab);
  RequireLayout(device_strip->isVisible(),
                "the same device strip must remain on the device page");
  window.resize(640, 480);
  verifyBannerTabsFit(false);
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
      RequireLayout(summary && summary->wordWrap() == (size.width() < 900),
                    "device strip must wrap only below the logical breakpoint");
      const bool wide = size.width() >= 1120;
      const bool tall = size.height() >= 760;
      for (const auto& mode : {u"Open"_s, u"Current"_s, u"Outer"_s}) {
        panel->findChild<QPushButton*>(u"spinMode"_s + mode)->click();
        if (mode == u"Current"_s)
          panel->findChild<QDoubleSpinBox*>(u"spinIqSpin"_s)->setValue(-0.05);
        if (mode == u"Outer"_s)
          panel->findChild<QDoubleSpinBox*>(u"spinPosMoveSpin"_s)
              ->setValue(-0.01);
        SettleLayout(window);
        if (mode == u"Outer"_s) {
          auto* impViewBtn =
              panel->findChild<QPushButton*>(u"spinOuterViewImpedance"_s);
          auto* cascadeViewBtn =
              panel->findChild<QPushButton*>(u"spinOuterViewCascade"_s);
          RequireLayout(impViewBtn && cascadeViewBtn,
                        "outer view sub-buttons must exist");
          impViewBtn->click();
          SettleLayout(window);
          auto* control = panel->findChild<QWidget*>(u"spinControlCard"_s);
          auto* scope = panel->findChild<QWidget*>(u"spinScopePane"_s);
          auto* start = panel->findChild<QPushButton*>(u"spinStartButton"_s);
          auto* stop = panel->findChild<QPushButton*>(u"spinEstopButton"_s);
          RequireLayout(control && scope && start && stop,
                        "impedance layout widgets must exist");
          const auto bottomImp = [panel](QWidget* child) {
            return child->mapTo(panel, child->rect().bottomLeft()).y();
          };
          if (wide && tall &&
              (guide->verticalScrollBar()->maximum() ||
               std::abs(bottomImp(control) - bottomImp(scope)) > 2)) {
            std::fprintf(stderr,
                         "imp layout %dx%d serial=%d: scroll=%d control=%d "
                         "scope=%d\n",
                         size.width(), size.height(), with_serial_controls,
                         guide->verticalScrollBar()->maximum(),
                         bottomImp(control), bottomImp(scope));
            RequireLayout(
                false, "wide impedance page must fit and align both columns");
          }
          for (auto* input : panel->findChildren<QDoubleSpinBox*>()) {
            if (!input->isVisibleTo(panel)) continue;
            auto* text = input->findChild<QLineEdit*>();
            const auto margins = text->textMargins();
            const int available = text->contentsRect().width() -
                                  margins.left() - margins.right() - 4;
            const int required =
                text->fontMetrics().horizontalAdvance(text->displayText());
            RequireLayout(available >= required,
                          "impedance spin box text must not clip");
          }
          cascadeViewBtn->click();
          SettleLayout(window);
        }
        auto* control = panel->findChild<QWidget*>(u"spinControlCard"_s);
        auto* scope = panel->findChild<QWidget*>(u"spinScopePane"_s);
        auto* start = panel->findChild<QPushButton*>(u"spinStartButton"_s);
        auto* stop = panel->findChild<QPushButton*>(u"spinEstopButton"_s);
        RequireLayout(control && scope && start && stop,
                      "spin layout widgets must exist");
        const auto bottom = [panel](QWidget* child) {
          return child->mapTo(panel, child->rect().bottomLeft()).y();
        };
        if (wide && tall &&
            (guide->verticalScrollBar()->maximum() ||
             std::abs(bottom(control) - bottom(scope)) > 2)) {
          std::fprintf(stderr,
                       "layout %dx%d %s serial=%d: scroll=%d control=%d "
                       "scope=%d\n",
                       size.width(), size.height(), qPrintable(mode),
                       with_serial_controls,
                       guide->verticalScrollBar()->maximum(), bottom(control),
                       bottom(scope));
          RequireLayout(false,
                        "wide spin page must fit and align both columns");
        }
        if (wide) {
          RequireLayout(
              control->mapTo(panel, QPoint{}).x() <
                  scope->mapTo(panel, QPoint{}).x(),
              "wide spin page must arrange control card beside scope pane");
        } else {
          RequireLayout(
              scope->mapTo(panel, QPoint{}).y() >= bottom(control),
              "narrow spin page must stack scope pane below control card");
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
              std::abs(QFontInfo(button->font()).pixelSize() - 16) <= 1,
              "button typography must stay at the 16px design size");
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
      if (wide && tall && guide->verticalScrollBar()->maximum() != 0) {
        std::fprintf(stderr,
                     "diagnose %dx%d serial=%d: scroll=%d diagnose=%dx%d "
                     "index=%dx%d steps=%dx%d\n",
                     size.width(), size.height(), with_serial_controls,
                     guide->verticalScrollBar()->maximum(), diagnose->width(),
                     diagnose->height(), index->width(), index->height(),
                     steps->width(), steps->height());
        RequireLayout(false,
                      "wide diagnostic card must fit inside the workbench");
      }
      if (index->mapTo(diagnose, QPoint{}).x() >=
              steps->mapTo(diagnose, QPoint{}).x() ||
          std::abs(index->height() - steps->height()) > 2) {
        std::fprintf(stderr,
                     "diagnose columns %dx%d serial=%d: index=%d,%d %dx%d "
                     "steps=%d,%d %dx%d\n",
                     size.width(), size.height(), with_serial_controls,
                     index->mapTo(diagnose, QPoint{}).x(),
                     index->mapTo(diagnose, QPoint{}).y(), index->width(),
                     index->height(), steps->mapTo(diagnose, QPoint{}).x(),
                     steps->mapTo(diagnose, QPoint{}).y(), steps->width(),
                     steps->height());
        RequireLayout(
            false,
            "diagnostic columns must stay side-by-side with equal height");
      }
      if (argc > 1)
        RequireLayout(
            window.grab().save(QString::fromLocal8Bit(argv[1]) +
                               u"/qt-diagnose%1-%2x%3.png"_s.arg(suffix)
                                   .arg(size.width())
                                   .arg(size.height())),
            "cannot save diagnostic layout screenshot");
    }
  }
  sections->button(2)->click();
  window.resize(700, 500);
  SettleLayout(window);
  {
    auto* diagnose = window.findChild<QWidget*>(u"guideDiagnose"_s);
    auto* index = diagnose->findChild<QWidget*>(u"guideDiagnoseIndex"_s);
    auto* steps = diagnose->findChild<QWidget*>(u"guideDiagnoseSteps"_s);
    RequireLayout(index && steps, "diagnostic columns must exist");
    RequireLayout(
        steps->mapTo(diagnose, QPoint{}).y() >=
            index->mapTo(diagnose, index->rect().bottomLeft()).y(),
        "narrow diagnostic page must stack steps below symptom index");
  }
  page_nav->setCurrentIndex(kMotorsTab);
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
  RequireLayout(window.showWaves({}, {}), "demo waves must load");
  SettleLayout(window);
  auto* analysis_mode = window.findChild<QComboBox*>(u"waveAnalysisMode"_s);
  auto* show_primary = window.findChild<QCheckBox*>(u"waveShowPrimary"_s);
  RequireLayout(analysis_mode && show_primary,
                "wave analysis controls must exist");
  show_primary->setChecked(true);
  analysis_mode->setCurrentIndex(2);
  SettleLayout(window);
  RequireLayout(!window.hasHeightForWidth() && window.heightForWidth(640) == -1,
                "top-level workbench must not adopt child height-for-width");
  window.resize(640, 480);
  SettleLayout(window);
  RequireLayout(window.size() == QSize(640, 480),
                "workbench must shrink to 640x480 during wave analysis");
  page_nav->setCurrentIndex(kMotorsTab);
  SettleLayout(window);
  RequireLayout(!window.hasHeightForWidth() && window.size() == QSize(640, 480),
                "workbench must keep 640x480 when switching to motors tab");
  page_nav->setCurrentIndex(0);
  SettleLayout(window);
  RequireLayout(
      !window.hasHeightForWidth() && window.size() == QSize(640, 480),
      "workbench must keep 640x480 when switching back to device tab");
  analysis_mode->setCurrentIndex(0);
  page_nav->setCurrentIndex(0);
  SettleLayout(window);
  return 0;
}
