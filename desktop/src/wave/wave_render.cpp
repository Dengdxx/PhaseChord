/** @file wave_render.cpp
 *  @brief 为波形画布选择 OpenGL 绘制并在初始化失败时回退。
 */

#include "wave_render.hpp"

#include <qwt_plot.h>
#include <qwt_plot_canvas.h>

#include <QElapsedTimer>
#include <QEvent>
#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLWidget>
#include <QPainter>
#include <QSurfaceFormat>
#include <QTimer>
#include <algorithm>

using namespace Qt::StringLiterals;

namespace {
bool hardware_enabled = true;
constexpr qsizetype kMinimumDenseSamples = 16'384;
constexpr qsizetype kDenseSamplesPerPixel = 8;
constexpr qint64 kRasterFrameBudgetNs = 33'000'000;
constexpr int kMaxRasterBucketWidth = 8;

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
  WaveCanvas(QwtPlot* chart, bool use_hardware)
      : QwtPlotCanvas(chart),
        gl_(use_hardware ? new WaveOpenGLCanvas(chart, this) : nullptr) {
    if (gl_) {
      gl_->setGeometry(rect());
      gl_->installEventFilter(this);
    }
  }

  int recordRasterCurve(qsizetype visible_samples) {
    if (!painting_raster_) {
      return 0;
    }
    drew_raster_curve_ = true;
    const auto minimum = std::max(
        kMinimumDenseSamples, kDenseSamplesPerPixel * contentsRect().width());
    if (visible_samples < minimum) {
      return 0;
    }
    dense_samples_ += visible_samples;
    return bucket_width_;
  }

 public slots:
  // QwtPlot::replot 通过元对象调用画布的同名槽。
  void replot() {
    if (gl_ && gl_->isVisible()) {
      gl_->update();
      if (!gl_->ready()) {
        scheduleOpenGLCheck();
      }
      return;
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
    if (gl_ && gl_->isVisible() && gl_->ready()) {
      return;
    }
    QElapsedTimer timer;
    dense_samples_ = 0;
    drew_raster_curve_ = false;
    painting_raster_ = true;
    timer.start();
    QwtPlotCanvas::paintEvent(event);
    painting_raster_ = false;
    // 复用 Qwt 缓存时不会重画曲线，不计入帧预算。
    if (drew_raster_curve_) {
      finishRasterFrame(timer.nsecsElapsed());
    }
  }

  void resizeEvent(QResizeEvent* event) override {
    QwtPlotCanvas::resizeEvent(event);
    if (gl_) {
      gl_->setGeometry(rect());
    }
  }

 private:
  void finishRasterFrame(qint64 elapsed_ns) {
    // 简化后的快帧不足以判断全量绘制能否跟上。缩小到启动时一半再试全量。
    if (bucket_width_ != 0 && dense_samples_ <= reduction_start_samples_ / 2) {
      bucket_width_ = 0;
      slow_frames_ = 0;
      if (dense_samples_ != 0) {
        invalidateBackingStore();
        update(contentsRect());
      }
      return;
    }
    if (dense_samples_ == 0 || elapsed_ns <= kRasterFrameBudgetNs ||
        bucket_width_ == kMaxRasterBucketWidth) {
      slow_frames_ = 0;
      return;
    }
    if (++slow_frames_ == 2 || elapsed_ns > 2 * kRasterFrameBudgetNs) {
      slow_frames_ = 0;
      if (bucket_width_ == 0) {
        reduction_start_samples_ = dense_samples_;
        bucket_width_ = 1;
      } else {
        bucket_width_ *= 2;
      }
    }
  }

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
  bool painting_raster_ = false;
  bool drew_raster_curve_ = false;
  qsizetype dense_samples_ = 0;
  qsizetype reduction_start_samples_ = 0;
  int bucket_width_ = 0;
  int slow_frames_ = 0;
};
}  // namespace

void setWaveCanvasHardwareEnabled(bool enabled) { hardware_enabled = enabled; }

QWidget* makeWaveCanvas(QwtPlot* chart) {
  const auto hardwareAvailable = [] {
    static const bool hardware = HasHardwareOpenGL();
    return hardware;
  };
  auto* canvas = new WaveCanvas(chart, hardware_enabled && hardwareAvailable());
  canvas->setFrameStyle(QFrame::NoFrame);
  return canvas;
}

int waveRasterBucketWidth(QWidget* canvas, qsizetype visible_samples) {
  auto* wave_canvas = qobject_cast<WaveCanvas*>(canvas);
  return wave_canvas ? wave_canvas->recordRasterCurve(visible_samples) : 0;
}

#include "wave_render.moc"
