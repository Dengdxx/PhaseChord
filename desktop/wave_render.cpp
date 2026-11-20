/** @file wave_render.cpp
 *  @brief 让 Qwt 以 Qt 的 OpenGL 绘制引擎渲染波形。
 */

#include "wave_render.hpp"

#include <qwt_plot.h>
#include <qwt_plot_canvas.h>

#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLWidget>
#include <QPainter>
#include <QSurfaceFormat>

using namespace Qt::StringLiterals;

namespace {
bool hardware_enabled = true;

bool HasHardwareOpenGL() {
  const QString platform = QGuiApplication::platformName();
  if (platform == u"offscreen"_s || platform == u"minimal"_s ||
      QCoreApplication::testAttribute(Qt::AA_UseSoftwareOpenGL)) {
    return false;
  }
  QOpenGLContext context;
  if (!context.create() || context.format().majorVersion() < 2) {
    return false;
  }
  QOffscreenSurface surface;
  surface.setFormat(context.format());
  surface.create();
  if (!surface.isValid() || !context.makeCurrent(&surface)) {
    return false;
  }
  const auto* name = context.functions()->glGetString(GL_RENDERER);
  const QByteArray renderer =
      QByteArray(reinterpret_cast<const char*>(name)).toLower();
  context.doneCurrent();
  // 软件 OpenGL 能建立上下文，但波形绘制仍交给 CPU。
  return !renderer.isEmpty() && !renderer.contains("llvmpipe") &&
         !renderer.contains("softpipe") && !renderer.contains("swiftshader") &&
         !renderer.contains("software") && !renderer.contains("gdi generic") &&
         !renderer.contains("basic render");
}

class WaveOpenGLCanvas : public QOpenGLWidget {
  Q_OBJECT

 public:
  explicit WaveOpenGLCanvas(QwtPlot* chart)
      : QOpenGLWidget(chart), chart_(chart) {}

 public slots:
  // QwtPlot::replot 通过元对象调用画布的同名槽。
  void replot() { update(); }

 protected:
  void paintGL() override {
    QPainter painter(this);
    painter.fillRect(rect(), palette().brush(backgroundRole()));
    painter.setClipRect(contentsRect());
    chart_->drawCanvas(&painter);
  }

 private:
  QwtPlot* chart_;
};
}  // namespace

void setWaveCanvasHardwareEnabled(bool enabled) { hardware_enabled = enabled; }

QWidget* makeWaveCanvas(QwtPlot* chart) {
  if (hardware_enabled) {
    static const bool hardware = HasHardwareOpenGL();
    if (hardware) {
      return new WaveOpenGLCanvas(chart);
    }
  }
  auto* canvas = new QwtPlotCanvas(chart);
  canvas->setFrameStyle(QFrame::NoFrame);
  return canvas;
}

#include "wave_render.moc"
