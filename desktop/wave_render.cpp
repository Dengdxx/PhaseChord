/** @file wave_render.cpp
 *  @brief 为波形画布选择 OpenGL 绘制并在初始化失败时回退。
 */

#include "wave_render.hpp"

#include <qwt_plot.h>
#include <qwt_plot_canvas.h>

#include <QEvent>
#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLWidget>
#include <QPainter>
#include <QSurfaceFormat>
#include <QTimer>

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
 public:
  WaveOpenGLCanvas(QwtPlot* chart, QWidget* parent)
      : QOpenGLWidget(parent), chart_(chart) {
    setAttribute(Qt::WA_TransparentForMouseEvents);
  }

  bool ready() const {
    return isValid() && context()->isValid() && defaultFramebufferObject() != 0;
  }

 protected:
  void paintGL() override {
    const auto* canvas = chart_->canvas();
    QPainter painter(this);
    painter.fillRect(rect(), canvas->palette().brush(canvas->backgroundRole()));
    painter.setClipRect(canvas->contentsRect());
    chart_->drawCanvas(&painter);
  }

 private:
  QwtPlot* chart_;
};

// 保留 Qwt 画布及其交互过滤器。硬件绘制失败时只撤掉 OpenGL 子控件。
class WaveCanvas : public QwtPlotCanvas {
  Q_OBJECT

 public:
  explicit WaveCanvas(QwtPlot* chart)
      : QwtPlotCanvas(chart), gl_(new WaveOpenGLCanvas(chart, this)) {
    gl_->setGeometry(rect());
    gl_->installEventFilter(this);
  }

 public slots:
  // QwtPlot::replot 通过元对象调用画布的同名槽。
  void replot() {
    if (gl_ && gl_->isVisible()) {
      gl_->update();
      if (gl_->ready()) {
        return;
      }
      scheduleOpenGLCheck();
    }
    QwtPlotCanvas::replot();
  }

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (watched == gl_ &&
        (event->type() == QEvent::Show || event->type() == QEvent::Resize ||
         event->type() == QEvent::Paint) &&
        !gl_->ready()) {
      scheduleOpenGLCheck();
    }
    return QwtPlotCanvas::eventFilter(watched, event);
  }

  void paintEvent(QPaintEvent* event) override {
    if (!gl_ || !gl_->isVisible() || !gl_->ready()) {
      QwtPlotCanvas::paintEvent(event);
    }
  }

  void resizeEvent(QResizeEvent* event) override {
    QwtPlotCanvas::resizeEvent(event);
    if (gl_) {
      gl_->setGeometry(rect());
    }
  }

 private:
  void scheduleOpenGLCheck() {
    if (check_pending_) {
      return;
    }
    check_pending_ = true;
    // Qt 在 Show、Resize 或 Paint
    // 期间初始化资源。回到事件循环再判定，避免误判或当场删除子控件。
    QTimer::singleShot(0, this, [this] {
      check_pending_ = false;
      if (!gl_ || !gl_->isVisible() || gl_->size().isEmpty() || gl_->ready()) {
        return;
      }
      auto* failed = gl_;
      gl_ = nullptr;
      failed->hide();
      failed->deleteLater();
      QwtPlotCanvas::replot();
    });
  }

  WaveOpenGLCanvas* gl_;
  bool check_pending_ = false;
};
}  // namespace

void setWaveCanvasHardwareEnabled(bool enabled) { hardware_enabled = enabled; }

QWidget* makeWaveCanvas(QwtPlot* chart) {
  const auto hardwareAvailable = [] {
    static const bool hardware = HasHardwareOpenGL();
    return hardware;
  };
  QwtPlotCanvas* canvas = hardware_enabled && hardwareAvailable()
                              ? new WaveCanvas(chart)
                              : new QwtPlotCanvas(chart);
  canvas->setFrameStyle(QFrame::NoFrame);
  return canvas;
}

#include "wave_render.moc"
