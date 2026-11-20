/** @file wave_render_test.cpp
 *  @brief 验证原生 OpenGL 可用时切换到不兼容的窗口合成后，波形仍可绘制和测量。
 */

#include <qwt_plot.h>
#include <qwt_plot_canvas.h>
#include <qwt_plot_item.h>

#include <QApplication>
#include <QEventLoop>
#include <QMouseEvent>
#include <QOpenGLWidget>
#include <QPaintEngine>
#include <QPainter>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTableWidget>
#include <QTimer>

#include "wave_plot.hpp"

using namespace Qt::StringLiterals;

namespace {
constexpr int kSkip = 77;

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
  QTimer::singleShot(2000, &loop, &QEventLoop::quit);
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
    qCritical("The %s backend did not draw the test waveform.",
              baseline ? "OpenGL" : "raster fallback");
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
  if (!readouts || !readouts->item(0, 2) ||
      readouts->item(0, 2)->text() != u"2 A"_s) {
    qCritical("The raster fallback did not preserve the wave cursor.");
    return 1;
  }
  return 0;
}

int CheckNativeBaseline() {
  QProcess child;
  auto env = QProcessEnvironment::systemEnvironment();
  env.remove(u"QT_WIDGETS_RHI"_s);
  env.remove(u"QT_WIDGETS_RHI_BACKEND"_s);
  child.setProcessEnvironment(env);
  child.setProcessChannelMode(QProcess::ForwardedChannels);
  child.start(QCoreApplication::applicationFilePath(), {u"--baseline"_s});
  if (!child.waitForStarted(3000) || !child.waitForFinished(4000) ||
      child.exitStatus() != QProcess::NormalExit) {
    qCritical("Unable to run the native OpenGL baseline: %s",
              qPrintable(child.errorString()));
    return 1;
  }
  return child.exitCode();
}
}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  if (app.arguments().contains(u"--baseline"_s)) {
    return VerifyDrawing(true);
  }
  if (const int baseline = CheckNativeBaseline(); baseline != 0) {
    return baseline;
  }
  return VerifyDrawing(false);
}
