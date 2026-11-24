/** @file wave_render_test.cpp
 *  @brief 验证基线进程初始化预算，以及原生 OpenGL 可用时的绘制与游标回退。
 */

#include <qwt_plot.h>
#include <qwt_plot_canvas.h>
#include <qwt_plot_item.h>

#include <QApplication>
#include <QByteArray>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QMouseEvent>
#include <QOpenGLWidget>
#include <QPaintEngine>
#include <QPainter>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTableWidget>
#include <QThread>
#include <QTimer>

#include "wave/wave_plot.hpp"

using namespace Qt::StringLiterals;

namespace {
constexpr int kSkip = 77;
constexpr int kDrawingTimeoutMs = 5000;
// Qt 与驱动初始化发生在绘制等待之前，基线子进程预算须覆盖两部分。
constexpr int kBaselineProcessTimeoutMs = 15000;
constexpr unsigned long kSimulatedInitializationMs = 6000;

class PaintProbe : public QwtPlotItem {
 public:
  void draw(QPainter* painter, const QwtScaleMap&, const QwtScaleMap&,
            const QRectF&) const override {
    const auto engine = painter->paintEngine()->type();
    raster |= engine == QPaintEngine::Raster;
    opengl |= engine == QPaintEngine::OpenGL2;
  }

  mutable bool raster = false;
  mutable bool opengl = false;
};

QOpenGLWidget* OpenGLCanvas(QWidget* canvas) {
  if (auto* opengl = qobject_cast<QOpenGLWidget*>(canvas)) {
    return opengl;
  }
  return canvas->findChild<QOpenGLWidget*>();
}

int VerifyDrawing(bool baseline) {
  QElapsedTimer elapsed;
  elapsed.start();
  WavePlot wave;
  wave.setAttribute(Qt::WA_ShowWithoutActivating);
  wave.resize(640, 480);
  wave.setChannels({{u"Iq"_s, u"A"_s, {{0, 0}, {1, 2}, {2, 0}}, {}}});
  auto* plot = wave.findChild<QwtPlot*>();
  if (!plot || !plot->canvas()) {
    qCritical("The test wave did not create a plot canvas.");
    return 1;
  }

  PaintProbe probe;
  probe.attach(plot);
  const bool opengl_requested = OpenGLCanvas(plot->canvas()) != nullptr;
  if (!opengl_requested) {
    qInfo(
        "Native hardware OpenGL was not selected. Skipping the fallback test.");
    return kSkip;
  }
  wave.show();

  const auto rendered = [&] {
    if (baseline) {
      auto* opengl = OpenGLCanvas(plot->canvas());
      return opengl && opengl->isValid() && probe.opengl;
    }
    return qobject_cast<QwtPlotCanvas*>(plot->canvas()) &&
           !OpenGLCanvas(plot->canvas()) && probe.raster;
  };
  QEventLoop loop;
  QTimer poll;
  QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
    if (rendered()) {
      loop.quit();
    }
  });
  poll.start(10);
  QTimer::singleShot(kDrawingTimeoutMs, &loop, &QEventLoop::quit);
  if (!rendered()) {
    loop.exec();
  }
  if (!rendered()) {
    if (baseline && qobject_cast<QwtPlotCanvas*>(plot->canvas()) &&
        !OpenGLCanvas(plot->canvas()) && probe.raster) {
      qInfo(
          "Native OpenGL could not initialize even without forcing D3D11. "
          "Skipping the fallback test.");
      return kSkip;
    }
    const auto* canvas = plot->canvas();
    const auto* opengl = OpenGLCanvas(plot->canvas());
    qCritical(
        "The %s backend did not draw the test waveform: canvas=%s, "
        "size=%dx%d, OpenGL-valid=%d, GPU-painted=%d, raster-painted=%d, "
        "elapsed=%lld ms.",
        baseline ? "OpenGL" : "raster fallback",
        canvas->metaObject()->className(), canvas->width(), canvas->height(),
        opengl && opengl->isValid(), probe.opengl, probe.raster,
        static_cast<long long>(elapsed.elapsed()));
    return 1;
  }
  if (baseline) {
    qInfo("Confirmed native OpenGL drawing before forcing D3D11.");
    return 0;
  }

  auto* canvas = plot->canvas();
  const QPointF position(plot->transform(QwtPlot::xBottom, 1.0),
                         canvas->height() / 2.0);
  const QPointF global = canvas->mapToGlobal(position);
  QMouseEvent press(QEvent::MouseButtonPress, position, global, Qt::LeftButton,
                    Qt::LeftButton, Qt::NoModifier);
  QApplication::sendEvent(canvas, &press);
  QMouseEvent release(QEvent::MouseButtonRelease, position, global,
                      Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
  QApplication::sendEvent(canvas, &release);
  const auto* readouts = wave.findChild<QTableWidget*>();
  const auto* readout = readouts ? readouts->item(0, 2) : nullptr;
  if (!readout || readout->text() != u"2 A"_s) {
    qCritical(
        "The raster fallback did not preserve the wave cursor: "
        "readout='%s', x=%g, canvas=%dx%d.",
        qPrintable(readout ? readout->text() : u"<missing>"_s), position.x(),
        canvas->width(), canvas->height());
    return 1;
  }
  return 0;
}

int CheckBaselineProcess(const QStringList& arguments) {
  QElapsedTimer elapsed;
  elapsed.start();
  QProcess child;
  auto env = QProcessEnvironment::systemEnvironment();
  env.remove(u"QT_WIDGETS_RHI"_s);
  env.remove(u"QT_WIDGETS_RHI_BACKEND"_s);
  child.setProcessEnvironment(env);
  child.setProcessChannelMode(QProcess::ForwardedChannels);
  child.start(QCoreApplication::applicationFilePath(), arguments);
  const bool started = child.waitForStarted(3000);
  const bool finished =
      started && child.waitForFinished(kBaselineProcessTimeoutMs);
  if (!started || !finished || child.exitStatus() != QProcess::NormalExit) {
    qCritical(
        "Unable to run the baseline process: started=%d, "
        "finished=%d, exit-status=%d, exit-code=%d, elapsed=%lld ms: %s",
        started, finished, static_cast<int>(child.exitStatus()),
        child.exitCode(), static_cast<long long>(elapsed.elapsed()),
        qPrintable(child.errorString()));
    return 1;
  }
  return child.exitCode();
}
}  // namespace

int main(int argc, char** argv) {
  if (argc == 2 && QByteArray(argv[1]) == "--startup-child") {
    QCoreApplication app(argc, argv);
    // 模拟驱动在事件循环开始前耗时初始化，不依赖机器具备原生 OpenGL。
    QThread::msleep(kSimulatedInitializationMs);
    return 0;
  }
  if (argc == 2 && QByteArray(argv[1]) == "--startup-budget") {
    QCoreApplication app(argc, argv);
    return CheckBaselineProcess({u"--startup-child"_s});
  }
  QApplication app(argc, argv);
  if (app.arguments().contains(u"--baseline"_s)) {
    return VerifyDrawing(true);
  }
  if (const int baseline = CheckBaselineProcess({u"--baseline"_s});
      baseline != 0) {
    return baseline;
  }
  return VerifyDrawing(false);
}
