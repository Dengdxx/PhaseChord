/** @file main.cpp
 *  @brief PhaseChord 工作台入口，分发 CLI 子命令与 Qt Quick 桌面壳层。
 */

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFont>
#include <QGuiApplication>
#include <QIcon>
#include <QImage>
#include <QList>
#include <QMetaObject>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QScreen>
#include <QSettings>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>
#include <cstdio>
#include <memory>
#include <string_view>

#include "appearance/appearance_model.hpp"
#include "cli/cli.hpp"
#include "device/serial_session.hpp"
#include "shell/win_frameless_helper.hpp"
#include "shell/workbench_app.hpp"
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

using namespace Qt::StringLiterals;

namespace {

QIcon BrandMark() {
  // 三条弦互成 120°，外端落在半径 48 的圆上。形状与
  // packaging/org.phasechord.Workbench.svg 一致，改动时同步更新。
  QPainterPath chord;
  chord.moveTo(-11.7, -23.4);
  chord.lineTo(41.91, -23.4);
  chord.arcTo(-48, -48, 96, 96, 29.18, -22.48);
  chord.lineTo(-1.42, -5.6);
  chord.closeSubpath();

  QIcon icon;
  // 逐个尺寸绘制：横条上缘在 96 格的第 24 格，这些尺寸下都落在整像素上。
  for (const int size : {16, 20, 24, 32, 48, 128}) {
    QPixmap pixmap(size, size);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.scale(size / 96.0, size / 96.0);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor("#ba5332"));
    painter.drawRoundedRect(QRectF(0, 0, 96, 96), 21, 21);
    painter.setBrush(QColor("#faf9f5"));
    painter.translate(45, 43.66);
    painter.scale(0.84, 0.84);
    for (int i = 0; i < 3; ++i) {
      painter.drawPath(chord);
      painter.rotate(120);
    }
    painter.end();
    icon.addPixmap(pixmap);
  }
  return icon;
}

}  // namespace

int main(int argc, char** argv) {
  // 只认第一个参数：CLI 模式不需要 QGuiApplication，也不初始化窗口系统。
  if (argc > 1 && std::string_view(argv[1]) == "--cli") {
    QCoreApplication app(argc, argv);
    return bench::runCli(app.arguments().mid(2));
  }
#ifdef Q_OS_WIN
  // 旧版 Windows 从资源管理器启动时可能分配私有控制台。仅在当前进程独占时释放。
  DWORD process_id;
  if (GetConsoleProcessList(&process_id, 1) == 1 &&
      process_id == GetCurrentProcessId()) {
    FreeConsole();
  }
  // Windows 高 DPI 下统一使用 FreeType
  // 字体栅格化，保留显式指定的测试或平台后端。
  if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
    qputenv("QT_QPA_PLATFORM", "windows:fontengine=freetype");
  }
#endif

  QGuiApplication app(argc, argv);
  app.setOrganizationName(u"PhaseChord"_s);
  app.setApplicationName(u"Workbench"_s);
  app.setDesktopFileName(u"org.phasechord.Workbench"_s);
  QQuickStyle::setStyle(u"Basic"_s);
  QFont workbench_font(u"Microsoft YaHei UI"_s);
  workbench_font.setFamilies({u"Microsoft YaHei UI"_s, u"Microsoft YaHei"_s,
                              u"Noto Sans CJK SC"_s, u"sans-serif"_s});
  workbench_font.setPixelSize(14);
  app.setFont(workbench_font);

  QCommandLineParser parser;
  parser.setApplicationDescription(
      u"PhaseChord workbench. Use --cli [command ...] for bench commands."_s);
  parser.addHelpOption();
  const QCommandLineOption gui(
      u"gui"_s,
      u"Open one workbench page (device by default). The guide alias opens device."_s);
  parser.addOption(gui);
  parser.addPositionalArgument(u"page"_s, u"Page to open with --gui."_s,
                               u"[device|calibration|spin|tone|diagnose|wave|"
                               u"motors|appearance|guide]"_s);
  const QCommandLineOption demo(u"demo"_s,
                                u"Start in simulated mode (calibrated)."_s,
                                u"scene"_s, u"calibrated"_s);
  const QCommandLineOption screenshot(
      u"screenshot"_s, u"Save a demo PNG and exit."_s, u"file"_s);
  const QCommandLineOption wave(
      u"wave"_s, u"Open the waveform view (motor model demo by default)."_s);
  const QCommandLineOption baseline({u"trace"_s, u"baseline"_s},
                                    u"Baseline CSV or CLI trial directory."_s,
                                    u"path"_s);
  const QCommandLineOption candidate(
      u"candidate"_s, u"Overlay a candidate CSV or trial directory."_s,
      u"path"_s);
  parser.addOptions({wave, baseline, candidate});
  parser.addOption(demo);
  parser.addOption(screenshot);
  parser.process(app);

  const auto pages = parser.positionalArguments();
  const auto page = pages.value(0);
  const bool open_appearance = page == u"appearance"_s;
  const bool open_motors = page == u"motors"_s;
  const bool open_guide = page == u"guide"_s;
  const bool open_tone = page == u"tone"_s;
  const int guide_tab = page == u"calibration"_s ? WorkbenchApp::CalibrationTab
                        : page == u"spin"_s      ? WorkbenchApp::SpinTab
                        : page == u"diagnose"_s  ? WorkbenchApp::DiagnoseTab
                                                 : -1;
  // 位置参数只允许与 --gui 搭配，且只能取已知页面名。
  if (pages.size() > 1 ||
      (!pages.isEmpty() &&
       (!parser.isSet(gui) ||
        (page != u"device"_s && page != u"wave"_s && !open_motors &&
         !open_appearance && !open_guide && !open_tone && guide_tab < 0)))) {
    std::fputs(
        "Usage: --gui [device|calibration|spin|tone|diagnose|wave|motors|"
        "appearance|guide] or --cli [command ...]\n",
        stderr);
    return 2;
  }

  SerialSession::Source initial = SerialSession::Source::Serial;
  if (parser.isSet(demo)) {
    const auto scene = parser.value(demo);
    if (scene != u"calibrated"_s) {
      parser.showHelp(2);
    }
    initial = SerialSession::Source::Calibrated;
  }

  const bool is_screenshot = parser.isSet(screenshot);
  if (is_screenshot && QGuiApplication::platformName() == u"offscreen"_s) {
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
  }

  QSettings settings(u"PhaseChord"_s, u"Workbench"_s);
  settings.setFallbacksEnabled(false);
  WorkbenchApp workbench(initial, settings);
  WinFramelessHelper chrome;

  if (parser.isSet(candidate) && !parser.isSet(baseline)) {
    parser.showHelp(2);
  }
  // 打开波形的选项与其他页面互斥，避免参数被静默忽略。
  const bool open_wave =
      page == u"wave"_s || parser.isSet(wave) || parser.isSet(baseline);
  if ((page == u"device"_s || open_motors || open_appearance || open_guide ||
       open_tone || guide_tab >= 0) &&
      open_wave) {
    std::fputs("Waveform options require the wave page.\n", stderr);
    return 2;
  }
  const bool wave_ok =
      !open_wave ||
      workbench.showWaves(parser.value(baseline), parser.value(candidate));
  // 波形加载失败时普通启动仍继续显示窗口；截图则视为失败，避免留下误导性的图片。
  if (!wave_ok && is_screenshot) {
    return 2;
  }
  if (open_motors) {
    workbench.showMotorProfiles();
  }
  if (open_appearance) {
    workbench.showAppearance();
  }
  if (open_tone) {
    workbench.showTone();
  }
  if (guide_tab >= 0) {
    workbench.selectTab(guide_tab);
  }
  if (open_guide && !workbench.showHardwareGuide(is_screenshot)) {
    return 2;
  }

  QQmlApplicationEngine engine;
  QObject::connect(&engine, &QQmlEngine::warnings, &app,
                   [](const QList<QQmlError>& warnings) {
                     for (const auto& warning : warnings) {
                       const QByteArray text = warning.toString().toUtf8();
                       std::fprintf(stderr, "%s\n", text.constData());
                     }
                   });
  engine.setInitialProperties({
      {u"app"_s, QVariant::fromValue(&workbench)},
      {u"chrome"_s, QVariant::fromValue(&chrome)},
  });
  engine.loadFromModule(u"PhaseChord"_s, u"Main"_s);
  if (engine.rootObjects().isEmpty()) {
    std::fputs("Failed to load PhaseChord Main QML scene.\n", stderr);
    return 1;
  }
  auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
  if (!window) {
    std::fputs("PhaseChord Main QML root is not a Window.\n", stderr);
    return 1;
  }

  window->setIcon(BrandMark());
  chrome.attach(window);
  chrome.setFrameBorderColor(workbench.themeManager()->frameBorderColor());
  QObject::connect(workbench.themeManager(), &ThemeManager::changed, window,
                   [&chrome, &workbench] {
                     chrome.setFrameBorderColor(
                         workbench.themeManager()->frameBorderColor());
                   });

  QSize size(1280, 800);
  if (const auto* screen = window->screen()) {
    // 为原生窗口边框预留空间，使窗口完整落在可用桌面内。
    size = size.boundedTo(screen->availableGeometry().size() - QSize(24, 56));
  }
  window->resize(size);
  window->show();

  if (!is_screenshot) {
    QTimer::singleShot(0, &workbench, [&workbench] {
      if (!workbench.startGuiProxy()) {
        std::fputs(
            "Warning: default GUI proxy endpoint is already in use; "
            "--via-gui will not attach to this instance.\n",
            stderr);
      }
    });
  } else {
    const QString out_path = parser.value(screenshot);
    auto captured = std::make_shared<bool>(false);
    auto capture = [&app, window, out_path, captured] {
      if (*captured) {
        return;
      }
      *captured = true;
      QTimer::singleShot(80, window, [&app, window, out_path] {
        const QImage frame = window->grabWindow();
        if (frame.isNull() || frame.width() < 640 || frame.height() < 400) {
          std::fputs("Screenshot capture is empty or smaller than 640x400.\n",
                     stderr);
          app.exit(1);
          return;
        }
        bool has_multiple_colors = false;
        const QRgb first = frame.pixel(0, 0);
        for (int gy = 0; gy < 12 && !has_multiple_colors; ++gy) {
          const int y = (gy * (frame.height() - 1)) / 11;
          for (int gx = 0; gx < 16; ++gx) {
            const int x = (gx * (frame.width() - 1)) / 15;
            if (frame.pixel(x, y) != first) {
              has_multiple_colors = true;
              break;
            }
          }
        }
        if (!has_multiple_colors) {
          std::fputs("Screenshot capture appears blank or single-colored.\n",
                     stderr);
          app.exit(1);
          return;
        }
        app.exit(frame.save(out_path, "PNG") ? 0 : 1);
      });
    };
    if (open_wave || open_motors || open_appearance ||
        !workbench.session().busy()) {
      QTimer::singleShot(0, window, capture);
    } else {
      QObject::connect(&workbench.session(), &SerialSession::busyChanged,
                       window, [&workbench, capture](bool busy) {
                         if (!busy && !workbench.session().busy()) {
                           capture();
                         }
                       });
    }
  }
  return app.exec();
}
