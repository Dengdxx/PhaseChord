/** @file wave_plot.cpp
 *  @brief Qwt 波形绘制、滚动窗口和游标。
 */

#include "wave_plot.hpp"

#include <qwt_clipper.h>
#include <qwt_legend.h>
#include <qwt_painter.h>
#include <qwt_plot.h>
#include <qwt_plot_canvas.h>
#include <qwt_plot_curve.h>
#include <qwt_plot_grid.h>
#include <qwt_plot_item.h>
#include <qwt_plot_layout.h>
#include <qwt_plot_marker.h>
#include <qwt_scale_draw.h>
#include <qwt_scale_map.h>
#include <qwt_scale_widget.h>
#include <qwt_symbol.h>

#include <QApplication>
#include <QContextMenuEvent>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMap>
#include <QMenu>
#include <QMouseEvent>
#include <QPaintEngine>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QPointer>
#include <QPolygonF>
#include <QPushButton>
#include <QScrollArea>
#include <QStringList>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWidgetAction>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <optional>

#include "appearance/appearance.hpp"
#include "wave_render.hpp"

using namespace Qt::StringLiterals;

namespace {
// 游标 A/B 共用同一套吸附和读数逻辑；Run 表示同一通道的两轮录波，候选可以缺失。
enum Cursor { A, B };
enum Run { Baseline, Candidate };

QString CursorName(qsizetype index) {
  if (index == A) { return u"A"_s; }
  if (index == B) { return u"B"_s; }
  return u"C%1"_s.arg(index - B);
}

// 按通道配色索引取模，同一色板位置可供多个通道复用。
const std::array<QColor, 8> kChannelColors{
    QColor("#7848a9"), QColor("#a23055"), QColor("#755e9e"), QColor("#26725e"),
    QColor("#aa4e22"), QColor("#b43e61"), QColor("#2b6972"), QColor("#3c4a5d")};
// 游标竖线与其顶端的 A/B 标签使用同一颜色。
const std::array<QColor, 2> kCursorColors{QColor("#7f2651"), QColor("#155b41")};
const QColor kAnnotationColor("#65584a");
const QString kPlotGestures = u"单击放置游标 A、B　·　双击样点或游标测量　·　滚轮缩放　·　中键平移"_s;

bool ValidAxisRange(double minimum, double maximum) {
  return minimum < maximum && std::isfinite(maximum - minimum);
}

// 图例与轴标题统一按纯文本处理，避免信号名中的符号被当成富文本解析。
QwtText PlotLabel(const QString& text, const QFont& font, const QColor& color) {
  QwtText label(text, QwtText::PlainText);
  label.setFont(font);
  label.setColor(color);
  return label;
}

// 仅格式化轴标签；内部时间坐标始终使用秒。
class FormattedScaleDraw : public QwtScaleDraw {
 public:
  FormattedScaleDraw(double scale, int decimals) : scale_(scale), decimals_(decimals) {}

  QwtText label(double value) const override {
    const double displayed = value * scale_;
    return QwtText(decimals_ < 0 ? QString::number(displayed, 'g', 7) : QString::number(displayed, 'f', decimals_));
  }

 private:
  double scale_;
  int decimals_;
};

void SetTimeScaleDraw(QwtPlot& plot, bool milliseconds, int decimals) {
  plot.setAxisScaleDraw(QwtPlot::xBottom, new FormattedScaleDraw(milliseconds ? 1000.0 : 1.0, decimals));
  // 时间刻度在图的右侧需要留白，避免窗口收窄时裁切。
  plot.axisWidget(QwtPlot::xBottom)->setMinBorderDist(0, 30);
}

void SetValueScaleDraw(QwtPlot& plot, int decimals) {
  plot.setAxisScaleDraw(QwtPlot::yLeft, decimals < 0 ? new QwtScaleDraw : new FormattedScaleDraw(1.0, decimals));
  plot.axisScaleDraw(QwtPlot::yLeft)->setMinimumExtent(46);
}

// 维持原折线路径，仅合并量化后同向的水平或竖直线段。折返、极值和跨像素边界的线段均保留。
bool ContinuesStraight(const QPointF& first, const QPointF& middle, const QPointF& last) {
  if (first.x() == middle.x() && middle.x() == last.x()) {
    return (middle.y() > first.y()) == (last.y() > middle.y());
  }
  return first.y() == middle.y() && middle.y() == last.y() &&
         (middle.x() > first.x()) == (last.x() > middle.x());
}

double RoundRasterPosition(double value) {
  return value >= 0 ? std::floor(value + 0.5) : std::ceil(value - 0.5);
}

void AppendRasterPoint(QPolygonF& pixels, QPointF point) {
  if (!pixels.isEmpty() && pixels.back().x() == point.x() && pixels.back().y() == point.y()) { return; }
  if (pixels.size() >= 2 && ContinuesStraight(pixels[pixels.size() - 2], pixels.back(), point)) {
    pixels.back() = point;
  } else {
    pixels.append(point);
  }
}

// 每列保留首尾和最小、最大样点，按实际采样顺序出点，避免交换峰谷的先后。
// 调用方只传一个连续段，列归并不会跨过录波断点。
void AppendRasterColumnExtrema(QPolygonF& pixels, const QVector<QPointF>& samples, int from, int to,
                               const QwtScaleMap& x, const QwtScaleMap& y, int bucket_width) {
  for (int first = from; first <= to;) {
    const double column = RoundRasterPosition(x.transform(samples[first].x()));
    const double left = std::floor(column / bucket_width) * bucket_width;
    const double right = left + bucket_width;
    int minimum = first;
    int maximum = first;
    int last = first;
    while (last < to) {
      const double next_column = RoundRasterPosition(x.transform(samples[last + 1].x()));
      if (next_column < left || next_column >= right) { break; }
      ++last;
      if (samples[last].y() < samples[minimum].y()) { minimum = last; }
      if (samples[last].y() > samples[maximum].y()) { maximum = last; }
    }
    std::array<int, 4> indices{first, minimum, maximum, last};
    std::sort(indices.begin(), indices.end());
    const auto end = std::unique(indices.begin(), indices.end());
    for (auto it = indices.begin(); it != end; ++it) {
      const auto& sample = samples[*it];
      AppendRasterPoint(pixels, {RoundRasterPosition(x.transform(sample.x())),
                                 RoundRasterPosition(y.transform(sample.y()))});
    }
    first = last + 1;
  }
}

void DrawRasterPolyline(QPainter* painter, const QPolygonF& pixels) {
  // 同时限制线段数和屏幕走向长度，避免大量长竖边拖慢一次抗锯齿描边。
  constexpr qsizetype kBatchEdges = 16;
  constexpr double kBatchPixels = 1024;
  auto pen = painter->pen();
  const auto pattern = pen.dashPattern();
  const double period = std::accumulate(pattern.cbegin(), pattern.cend(), 0.0);
  double phase = pen.dashOffset();
  for (qsizetype begin = 0; begin + 1 < pixels.size();) {
    const auto end_limit = std::min(begin + kBatchEdges, pixels.size() - 1);
    auto end = begin;
    double budget_used = 0.0;
    double distance = 0.0;
    while (end < end_limit && budget_used < kBatchPixels) {
      const auto delta = pixels[end + 1] - pixels[end];
      budget_used += std::abs(delta.x()) + std::abs(delta.y());
      if (period > 0) { distance += std::hypot(delta.x(), delta.y()); }
      ++end;
    }
    painter->drawPolyline(pixels.constData() + begin, static_cast<int>(end - begin + 1));
    if (period > 0 && end + 1 < pixels.size()) {
      // QPen 的虚线偏移以笔宽为单位。分批时沿原路径推进相位，避免密集候选曲线画成实线。
      phase = std::fmod(phase + distance / pen.widthF(), period);
      pen.setDashOffset(phase);
      painter->setPen(pen);
    }
    begin = end;
  }
}

// 同列的一连串竖直边覆盖同一个区间。合并跨相邻列的等高实色区间，
// 横向或斜向的边仍按原样连接各列的首尾样点。
void DrawDenseSolidRaster(QPainter* painter, const QPolygonF& pixels) {
  const auto pen = painter->pen();
  const auto brush = painter->brush();
  const double width = pen.widthF();
  const double half = width / 2;
  QVector<QRectF> spans;
  QVector<QLineF> joins;
  bool previous_span = false;
  for (qsizetype first = 0; first < pixels.size();) {
    const QPointF start = pixels[first];
    double top = start.y();
    double bottom = start.y();
    qsizetype last = first;
    while (last + 1 < pixels.size() && pixels[last + 1].x() == start.x()) {
      const double value = pixels[++last].y();
      top = std::min(top, value);
      bottom = std::max(bottom, value);
    }
    const QRectF span(start.x() - half, top - half, width,
                      bottom - top + width);
    const bool has_span = last > first;
    const bool merge = has_span && previous_span &&
                       spans.last().top() == span.top() &&
                       spans.last().bottom() == span.bottom() &&
                       spans.last().right() >= span.left();
    if (merge) {
      // 相邻两列已填满同一个区间，列间的线段也落在该区间内。
      spans.last().setRight(span.right());
    } else {
      if (has_span) {
        spans.append(span);
      }
      if (first > 0) {
        joins.append(QLineF(pixels[first - 1], start));
      }
    }
    previous_span = has_span;
    first = last + 1;
  }
  painter->setPen(Qt::NoPen);
  painter->setBrush(pen.brush());
  painter->drawRects(spans);
  painter->setBrush(brush);
  painter->setPen(pen);
  painter->drawLines(joins);
}

// 时间有序，可以只映射画布覆盖的样点。曲线数据本身仍用于完整量程和游标读数。
class TimeCurve : public QwtPlotCurve {
 public:
  using QwtPlotCurve::QwtPlotCurve;

  void drawSeries(QPainter* painter, const QwtScaleMap& x, const QwtScaleMap& y,
                  const QRectF& canvas, int from, int to) const override {
    if (!painter || dataSize() == 0) { return; }
    const int last = static_cast<int>(dataSize() - 1);
    from = std::clamp(from, 0, last);
    to = to < 0 ? last : std::clamp(to, 0, last);
    if (from > to) { std::swap(from, to); }

    // Qwt 会为线宽扩大裁剪矩形。两侧额外保留相邻点，让跨界线段和阶梯分别有完整端点。
    const double padding = QwtPainter::effectivePenWidth(pen()) + 1.0;
    const auto [left, right] = std::minmax({x.invTransform(canvas.left() - padding),
                                           x.invTransform(canvas.right() + padding)});
    const double first_time = sample(from).x();
    const double last_time = sample(to).x();
    if (right < first_time || left > last_time) { return; }

    const int begin = left <= first_time ? from :
        firstAtBoundary(left, from, to + 1, false) - 1;
    const int end = right >= last_time ? to :
        firstAtBoundary(right, begin, to + 1, true);
    QwtPlotCurve::drawSeries(painter, x, y, canvas, begin, end);
  }

 protected:
  void drawLines(QPainter* painter, const QwtScaleMap& x, const QwtScaleMap& y,
                 const QRectF& canvas, int from, int to) const override {
    const auto pen = painter->pen();
    const auto* series = dynamic_cast<const QwtPointSeriesData*>(data());
    const bool raster = painter->isActive() && painter->paintEngine()->type() == QPaintEngine::Raster;
    auto* chart = plot();
    const int bucket_width = raster && chart ? waveRasterBucketWidth(chart->canvas(), to - from + 1) : 0;
    if (to - from < std::max(1024.0, 4 * canvas.width()) || !raster ||
        !QwtPainter::roundingAlignment(painter) || pen.isCosmetic() || !series) {
      QwtPlotCurve::drawLines(painter, x, y, canvas, from, to);
      return;
    }

    // 栅格路径只改变绘制坐标。Qwt 曲线数据仍保留每个样点供测量和分析使用。
    const auto samples = series->samples();
    QPolygonF pixels;
    pixels.reserve(static_cast<qsizetype>(canvas.width()) * (bucket_width ? 4 : 2));
    if (bucket_width != 0) {
      AppendRasterColumnExtrema(pixels, samples, from, to, x, y, bucket_width);
    } else {
      for (int i = from; i <= to; ++i) {
        const auto& value = samples[i];
        AppendRasterPoint(pixels, {RoundRasterPosition(x.transform(value.x())),
                                   RoundRasterPosition(y.transform(value.y()))});
      }
    }

    const double padding = QwtPainter::effectivePenWidth(pen);
    const auto clip = (painter->hasClipping() ? canvas.intersected(painter->clipBoundingRect()) : canvas)
                          .adjusted(-padding, -padding, padding, padding);
    if (testPaintAttribute(ClipPolygons)) { QwtClipper::clipPolygonF(clip, pixels); }

    DrawRasterPolyline(painter, pixels);
  }

 private:
  // 下界包含同一时刻的首点，上界跳过该时刻的所有点，原样保留竖直边和缺测标记。
  int firstAtBoundary(double time, int first, int end, bool after_equal) const {
    while (first < end) {
      const int middle = first + (end - first) / 2;
      const double seconds = sample(middle).x();
      if (seconds < time || (after_equal && seconds == time)) {
        first = middle + 1;
      } else {
        end = middle;
      }
    }
    return first;
  }
};

// 原始样点仍由 Qwt 持有；按有限值区间绘制，避免每个断点创建一个图元。
class TimeSeriesData : public QwtPointSeriesData {
 public:
  struct Segment {
    int start;
    int end;
  };

  explicit TimeSeriesData(
      const QVector<QPointF>& samples,
      std::optional<std::pair<double, double>> live_bounds = std::nullopt)
      : QwtPointSeriesData(samples) {
    QPointF low(std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity());
    QPointF high(-low.x(), -low.y());
    int start = 0;
    for (int i = 0; i < samples.size(); ++i) {
      const auto& point = samples[i];
      if (!std::isfinite(point.y())) {
        if (i > start) {
          segments_.append({start, i});
        }
        start = i + 1;
        continue;
      }
      low = {std::min(low.x(), point.x()), std::min(low.y(), point.y())};
      high = {std::max(high.x(), point.x()), std::max(high.y(), point.y())};
    }
    if (start < samples.size()) {
      segments_.append({start, static_cast<int>(samples.size())});
    }
    bounds_ = std::isfinite(low.y()) ? QRectF(low, high) : QRectF(1, 1, -2, -2);
    // 运行窗口只保留裁剪后的样点，但自动纵轴仍按完整历史范围确定。
    // 横轴由 setTimeRange 显式设置，这里只改写纵轴边界。
    if (live_bounds && std::isfinite(live_bounds->first) &&
        std::isfinite(live_bounds->second) &&
        live_bounds->first <= live_bounds->second && !samples.isEmpty()) {
      bounds_ = QRectF(QPointF(samples.first().x(), live_bounds->first),
                       QPointF(samples.last().x(), live_bounds->second));
    }
  }

  QRectF boundingRect() const override { return bounds_; }
  const QVector<Segment>& segments() const { return segments_; }

 private:
  QVector<Segment> segments_;
  QRectF bounds_;
};

int FirstSampleAt(const WaveLiveSeries& source, double time, int first,
                  int end) {
  while (first < end) {
    const int middle = first + (end - first) / 2;
    if (source.sample(middle).x() < time) {
      first = middle + 1;
    } else {
      end = middle;
    }
  }
  return first;
}

class LiveSeriesData final : public QwtSeriesData<QPointF> {
 public:
  explicit LiveSeriesData(
      std::shared_ptr<const WaveLiveSeries> source,
      std::optional<std::pair<double, double>> live_bounds = std::nullopt)
      : source_(std::move(source)) {
    if (source_->size() == 0) {
      return;
    }
    // 运行窗口只暴露裁剪后的样点，但自动纵轴需保留完整历史范围。
    if (live_bounds && std::isfinite(live_bounds->first) &&
        std::isfinite(live_bounds->second) &&
        live_bounds->first <= live_bounds->second) {
      bounds_ = QRectF(QPointF(source_->sample(0).x(), live_bounds->first),
                       QPointF(source_->sample(source_->size() - 1).x(),
                               live_bounds->second));
      return;
    }
    const auto extrema = source_->extrema(0, source_->size() - 1);
    if (extrema.minimum >= 0) {
      const QPointF low(source_->sample(0).x(),
                        source_->sample(extrema.minimum).y());
      const QPointF high(source_->sample(source_->size() - 1).x(),
                         source_->sample(extrema.maximum).y());
      bounds_ = QRectF(low, high);
    }
  }

  size_t size() const override { return source_->size(); }
  QPointF sample(size_t index) const override {
    return source_->sample(static_cast<int>(index));
  }
  QRectF boundingRect() const override { return bounds_; }
  const WaveLiveSeries& source() const { return *source_; }

 private:
  std::shared_ptr<const WaveLiveSeries> source_;
  QRectF bounds_{1, 1, -2, -2};
};

class SegmentedTimeCurve : public TimeCurve {
 public:
  using TimeCurve::TimeCurve;

  void setTimeSamples(const WavePlotChannel& channel) {
    if (channel.liveSeries) {
      setData(new LiveSeriesData(channel.liveSeries, channel.liveBounds));
    } else {
      setData(new TimeSeriesData(channel.baseline, channel.liveBounds));
    }
  }

 protected:
  void drawCurve(QPainter* painter, int style, const QwtScaleMap& x, const QwtScaleMap& y,
                 const QRectF& canvas, int from, int to) const override {
    if (const auto* live = dynamic_cast<const LiveSeriesData*>(data())) {
      drawLive(painter, style, x, y, canvas, live->source(), from, to);
      return;
    }
    const auto* series = dynamic_cast<const TimeSeriesData*>(data());
    if (!series) {
      QwtPlotCurve::drawCurve(painter, style, x, y, canvas, from, to);
      return;
    }
    const auto& segments = series->segments();
    auto segment = std::lower_bound(
        segments.cbegin(), segments.cend(), from,
        [](const auto& range, int index) { return range.end <= index; });
    for (; segment != segments.cend() && segment->start <= to; ++segment) {
      QwtPlotCurve::drawCurve(painter,
                              segment->end - segment->start == 1 ? Dots : style,
                              x, y, canvas, std::max(from, segment->start),
                              std::min(to, segment->end - 1));
    }
  }

 private:
  void drawLive(QPainter* painter, int style, const QwtScaleMap& x,
                const QwtScaleMap& y, const QRectF& canvas,
                const WaveLiveSeries& source, int from, int to) const {
    if (to - from < std::max(1024.0, 4 * canvas.width())) {
      for (int i = from; i <= to;) {
        if (!std::isfinite(source.sample(i).y())) {
          ++i;
          continue;
        }
        const int first = i++;
        while (i <= to && !source.breakBefore(i) &&
               std::isfinite(source.sample(i).y())) {
          ++i;
        }
        QwtPlotCurve::drawCurve(painter, i - first == 1 ? Dots : style, x, y,
                                canvas, first, i - 1);
      }
      return;
    }

    const double padding = QwtPainter::effectivePenWidth(painter->pen());
    const QRectF clip = canvas.adjusted(-padding, -padding, padding, padding);
    const bool steps = style == Steps;
    const bool raster = painter->paintEngine()->type() == QPaintEngine::Raster;
    const auto pen = painter->pen();
    const bool antialias = painter->testRenderHint(QPainter::Antialiasing);
    QPolygonF pixels;
    pixels.reserve(static_cast<qsizetype>(canvas.width()) * (steps ? 7 : 4));
    auto flush = [&] {
      if (pixels.size() == 1) {
        painter->drawPoint(pixels.front());
      } else if (!pixels.isEmpty()) {
        QwtClipper::clipPolygonF(clip, pixels);
        double vertical_travel = 0;
        if (raster && antialias) {
          for (qsizetype i = 1; i < pixels.size(); ++i) {
            vertical_travel += std::abs(pixels[i].y() - pixels[i - 1].y());
          }
        }
        // 密集往返的长竖边已经覆盖整列像素。跳过边缘平滑，减少栅格描边开销。
        const bool heavy_stroke = vertical_travel > 32 * canvas.width();
        if (heavy_stroke) {
          painter->setRenderHint(QPainter::Antialiasing, false);
        }
        if (heavy_stroke && pen.style() == Qt::SolidLine &&
            pen.brush().isOpaque() && pen.capStyle() == Qt::SquareCap) {
          DrawDenseSolidRaster(painter, pixels);
        } else if (raster) {
          DrawRasterPolyline(painter, pixels);
          painter->setPen(pen);
        } else {
          painter->drawPolyline(pixels);
        }
        if (heavy_stroke) {
          painter->setRenderHint(QPainter::Antialiasing, antialias);
        }
      }
      pixels.clear();
    };
    auto append = [&](const QPointF& sample) {
      QPointF point(RoundRasterPosition(x.transform(sample.x())),
                    RoundRasterPosition(y.transform(sample.y())));
      if (steps && !pixels.isEmpty()) {
        AppendRasterPoint(pixels, {point.x(), pixels.back().y()});
      }
      AppendRasterPoint(pixels, point);
    };
    const auto appendSpan = [&](int first, int last, int minimum, int maximum) {
      std::array<int, 4> points{first, minimum, maximum, last};
      std::sort(points.begin(), points.end());
      for (auto it = points.begin(),
                end = std::unique(points.begin(), points.end());
           it != end; ++it) {
        append(source.sample(*it));
      }
    };

    // 每列按样点顺序连接各连续片段的首尾与极值。仅逐点检查含断点的列。
    for (int first = from; first <= to;) {
      const double column =
          std::floor(x.transform(source.sample(first).x()) + 0.5);
      const int end = FirstSampleAt(source, x.invTransform(column + 0.5),
                                    first + 1, to + 1);
      const auto extrema = source.extrema(first, end - 1);
      if (extrema.minimum < 0) {
        flush();
      } else if (extrema.hasGap) {
        for (int start = first; start < end;) {
          const double start_value = source.sample(start).y();
          if (source.breakBefore(start) || !std::isfinite(start_value)) {
            flush();
          }
          if (!std::isfinite(start_value)) {
            ++start;
            continue;
          }
          int minimum = start;
          int maximum = start;
          double low = start_value;
          double high = start_value;
          int next = start + 1;
          for (; next < end; ++next) {
            const double value = source.sample(next).y();
            if (!std::isfinite(value) || source.breakBefore(next)) {
              break;
            }
            if (value < low) {
              low = value;
              minimum = next;
            }
            if (value > high) {
              high = value;
              maximum = next;
            }
          }
          appendSpan(start, next - 1, minimum, maximum);
          start = next;
        }
      } else {
        appendSpan(first, end - 1, extrema.minimum, extrema.maximum);
      }
      first = end;
    }
    flush();
  }
};

// 紧凑示波器合并图例时，在分图画布左上和右上渲染轨道标题与实时读数，替代独立
// QwtLegend 占用的行高。
class TrackOverlayItem final : public QwtPlotItem {
 public:
  TrackOverlayItem() {
    setItemAttribute(QwtPlotItem::AutoScale, false);
    setZ(60.0);
  }

  void setOverlay(WavePlotTrackOverlay overlay) {
    overlay_ = std::move(overlay);
  }
  const WavePlotTrackOverlay& overlay() const { return overlay_; }

  void setStyle(const QColor& title_color, const QColor& readout_color,
                const QColor& backdrop_color, const QFont& base_font) {
    title_color_ = title_color;
    readout_color_ = readout_color;
    backdrop_color_ = backdrop_color;
    base_font_ = base_font;
  }

  int rtti() const override { return QwtPlotItem::Rtti_PlotUserItem; }

  void draw(QPainter* painter, const QwtScaleMap&, const QwtScaleMap&,
            const QRectF& canvas_rect) const override {
    if (!painter || (overlay_.title.isEmpty() && overlay_.readout.isEmpty())) {
      return;
    }
    painter->save();
    painter->setClipRect(canvas_rect);
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setRenderHint(QPainter::TextAntialiasing, true);

    QFont title_font = base_font_;
    title_font.setPixelSize(11);
    title_font.setWeight(QFont::DemiBold);

    QFont readout_font = base_font_;
    readout_font.setPixelSize(11);
    readout_font.setWeight(QFont::Normal);

    constexpr qreal margin_x = 8.0;
    constexpr qreal margin_y = 4.0;
    constexpr qreal pad_x = 6.0;
    constexpr qreal pad_y = 2.0;
    constexpr qreal radius = 4.0;
    QColor pill = backdrop_color_;
    pill.setAlpha(210);
    QColor outline = readout_color_;
    outline.setAlpha(45);

    auto draw_badge = [&](const QString& text, const QFont& font,
                          const QColor& ink, bool align_right) {
      if (text.isEmpty()) {
        return;
      }
      const QFontMetricsF metrics(font);
      const qreal text_w = metrics.horizontalAdvance(text);
      const qreal text_h = metrics.height();
      const qreal accent_w = !align_right ? 6.0 : 0.0;
      const qreal box_w = text_w + 2.0 * pad_x + accent_w;
      const qreal box_h = text_h + 2.0 * pad_y;
      const qreal x = align_right ? (canvas_rect.right() - margin_x - box_w)
                                  : (canvas_rect.left() + margin_x);
      const qreal y = canvas_rect.top() + margin_y;
      const QRectF box(x, y, box_w, box_h);
      painter->setPen(QPen(outline, 1.0));
      painter->setBrush(pill);
      painter->drawRoundedRect(box, radius, radius);
      if (!align_right) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(title_color_);
        painter->drawRoundedRect(QRectF(x + 3.5, y + 3.0, 2.5, box_h - 6.0),
                                 1.2, 1.2);
      }
      painter->setFont(font);
      painter->setPen(ink);
      painter->drawText(box.adjusted(pad_x + accent_w, pad_y, -pad_x, -pad_y),
                        Qt::AlignLeft | Qt::AlignVCenter, text);
    };

    draw_badge(overlay_.title, title_font, title_color_, false);
    draw_badge(overlay_.readout, readout_font, readout_color_, true);
    painter->restore();
  }

 private:
  WavePlotTrackOverlay overlay_;
  QColor title_color_;
  QColor readout_color_;
  QColor backdrop_color_;
  QFont base_font_;
};

void ConfigureCurve(QwtPlotCurve* curve, const QColor& color, Qt::PenStyle pen_style, bool discrete, double width) {
  curve->setPaintAttribute(QwtPlotCurve::FilterPoints, false);
  curve->setPaintAttribute(QwtPlotCurve::FilterPointsAggressive, false);
  curve->setPen(color, width, pen_style);
  curve->setLegendAttribute(QwtPlotCurve::LegendShowLine);
  curve->setLegendIconSize(QSize(19, 8));
  curve->setRenderHint(QwtPlotItem::RenderAntialiased);
  if (discrete) {
    // 离散量用阶梯线，避免状态码被连成斜线而看不出跳变时刻。
    curve->setStyle(QwtPlotCurve::Steps);
    curve->setCurveAttribute(QwtPlotCurve::Inverted);
  }
}

class SampleView {
 public:
  SampleView(const WavePlotChannel& channel, Run run)
      : samples_(run == Baseline ? channel.baseline : channel.candidate),
        live_(run == Baseline ? channel.liveSeries.get() : nullptr) {}

  int size() const {
    return live_ ? live_->size() : static_cast<int>(samples_.size());
  }
  QPointF sample(int index) const {
    return live_ ? live_->sample(index) : samples_[index];
  }
  bool breakBefore(int index) const {
    return live_ && live_->breakBefore(index);
  }

  int firstAt(double time) const {
    if (live_) {
      return FirstSampleAt(*live_, time, 0, size());
    }
    return static_cast<int>(
        std::lower_bound(samples_.cbegin(), samples_.cend(), time,
                         [](const QPointF& point, double value) {
                           return point.x() < value;
                         }) -
        samples_.cbegin());
  }

 private:
  const QVector<QPointF>& samples_;
  const WaveLiveSeries* live_;
};

// 时间均为秒。游标读数保留缺测点，吸附时则跳过缺测点。
std::optional<QPointF> NearestSample(const SampleView& samples, double time,
                                     bool within_range) {
  const int size = samples.size();
  if (size == 0 || (within_range && (time < samples.sample(0).x() ||
                                     time > samples.sample(size - 1).x()))) {
    return std::nullopt;
  }
  int next = samples.firstAt(time);
  // 离线加载器可在真实样点前插入同一时刻的断点。优先选用该时刻的真实样点。
  while (next + 1 < size && !std::isfinite(samples.sample(next).y()) &&
         samples.sample(next + 1).x() == samples.sample(next).x()) {
    ++next;
  }
  if (!within_range) {
    int previous = next;
    while (next < size && !std::isfinite(samples.sample(next).y())) {
      ++next;
    }
    while (previous > 0) {
      const auto point = samples.sample(--previous);
      if (std::isfinite(point.y())) {
        return next == size ||
                       time - point.x() <= samples.sample(next).x() - time
                   ? point
                   : samples.sample(next);
      }
    }
    return next == size ? std::nullopt : std::optional{samples.sample(next)};
  }
  if (next < size && (next == 0 || samples.sample(next).x() == time)) {
    return samples.sample(next);
  }
  // 游标落在两段之间时显示缺测。断点时刻的真实样点已在上方处理。
  if (next < size && samples.breakBefore(next)) {
    return std::nullopt;
  }
  if (next == size ||
      time - samples.sample(next - 1).x() <= samples.sample(next).x() - time) {
    return samples.sample(next - 1);
  }
  return samples.sample(next);
}

// 读数统一保留 8 位有效数字；带符号值（Δt、Δy）在正数前加 '+'，便于判断增减方向。
QString Format(double value, const QString& unit, bool signed_value = false) {
  QString result = QString::number(value, 'g', 8);
  if (signed_value && value > 0) {
    result.prepend(u'+');
  }
  if (!unit.isEmpty()) {
    result += u' ' + unit;
  }
  return result;
}

// 来源显示名，图例和读数表共用；图例中的拼接规则见 rebuild。
QString RunName(Run run) {
  return run == Baseline ? u"基线"_s : u"候选"_s;
}

// 读数单元格的 tooltip 默认与文本相同；放置游标时补充真实样点时间，
// 因为吸附后的样点时间可能与点击位置不同。
void SetCell(QTableWidget* table, int row, int column, const QString& value,
             const QString& tooltip = {}) {
  auto* item = table->item(row, column);
  if (!item) {
    item = new QTableWidgetItem;
    table->setItem(row, column, item);
  }
  item->setText(value);
  item->setToolTip(tooltip.isEmpty() ? value : tooltip);
}
}  // namespace

// 面板状态。时间量均为秒：full_* 是数据的完整范围，有分图时在 rebuild 中按新数据重算；
QColor wavePlotChannelColor(qsizetype color_index) {
  return kChannelColors[color_index % static_cast<qsizetype>(kChannelColors.size())];
}

// view_* 是当前可见范围，只由 setTimeRange 修改；cursor_time 为空表示对应游标尚未放置。
struct WavePlot::State {
  struct Curve {
    QwtPlotCurve* item;
    qsizetype color_index;
    qsizetype source_index = -1;
  };

  // 一张分图承载同单位、同离散性的全部通道，游标竖线随图创建。
  // 网格、游标、曲线都由所属的 QwtPlot 销毁。
  struct Plot {
    QString unit;
    QString group;
    bool discrete;
    QwtPlot* widget;
    QwtPlotGrid* grid;
    TrackOverlayItem* overlay = nullptr;
    QVector<QwtPlotMarker*> markers;
    std::array<QwtPlotMarker*, 3> measurement_markers{};
    QVector<Curve> curves;
    std::optional<bool> milliseconds;
  };

  struct Measurement {
    std::optional<qsizetype> cursor;
    qsizetype channel = -1;
    Run run = Baseline;
    QPointF sample;
  };

  explicit State(WavePlot* owner);
  QFont annotationFont() const;
  void applyUiMetrics();
  void applyPlotMetrics(const Plot& plot) const;
  void alignPlotCanvases(bool replot_if_changed = true) const;
  void rebuild(WavePlot* owner);
  void applyPlotAppearance(const Plot& plot) const;
  void setTimeRange(double minimum, double maximum);
  void placeCursor(qsizetype cursor, const Plot& plot, double time);
  void removeCursor(qsizetype cursor);
  void syncCursorMarkers(Plot& plot) const;
  void applyCursorAppearance(QwtPlotMarker& marker, qsizetype index) const;
  void refreshReadouts();
  void updateReadouts();
  std::optional<qsizetype> cursorAt(const Plot& plot, double x) const;
  std::optional<Measurement> measurementAt(const Plot& plot, const QPointF& position) const;
  void selectMeasurement(const std::optional<Measurement>& pick);
  void updateMeasurements();
  void showCursorMenu(const Plot& plot, qsizetype cursor, const QPoint& global_position);

  static QString ChannelGroupKey(const WavePlotChannel& channel) {
    return channel.trackGroup.isEmpty() ? channel.unit : channel.trackGroup;
  }

  WavePlot* owner;
  QVBoxLayout* plot_layout;
  QHBoxLayout* cursor_header;
  int plot_spacing = 0;
  int cursor_spacing = 0;
  QScrollArea* plot_scroll;
  QLabel* empty;
  QLabel* interaction;
  QLabel* cursor_times;
  QLabel* measurement_readout;
  QPushButton* clear_cursors;
  QTableWidget* readouts;
  AppearanceTheme appearance;
  QVector<WavePlotChannel> channels;
  QVector<WavePlotTrackOverlay> track_overlays;
  QVector<Plot> plots;
  QMap<std::pair<QString, bool>, std::pair<double, double>> manual_y_ranges;
  QVector<std::optional<double>> cursor_time{std::nullopt, std::nullopt};
  QVector<Measurement> measurements;
  // Qt 先发送第一次按下再发送双击。保留第一次点击之前的游标和命中位置，
  // 这样双击用于测量时不会挪动游标，也不受第一次点击展开读数表的影响。
  QElapsedTimer click_timer;
  const QwtPlot* click_plot = nullptr;
  QPointF click_position;
  QVector<std::optional<double>> click_cursors;
  std::optional<Measurement> click_pick;
  double full_min = 0.0;
  double full_max = 1.0;
  double view_min = 0.0;
  double view_max = 1.0;
  double line_width = 1.6;
  int x_decimals = -1;
  int y_decimals = -1;
  std::function<void()> time_range_changed;
  bool manual_time_range = false;
  bool showing_live = false;
  bool compact = false;
  bool show_legend = true;
  bool live_running = false;
  bool readout_col0_dirty = true;
  Qt::MouseButton drag_button = Qt::NoButton;
  qsizetype drag_cursor = A;
  double drag_origin = 0.0;
  double drag_view_min = 0.0;
  double drag_view_max = 1.0;
};

WavePlot::State::State(WavePlot* owner) : owner(owner) {
  auto* layout = new QVBoxLayout(owner);
  owner->setObjectName(u"wavePlotPanel"_s);
  owner->setAttribute(Qt::WA_StyledBackground);
  layout->setContentsMargins(14, 10, 14, 10);
  layout->setSpacing(8);
  empty = new QLabel(u"选择记录和通道以显示波形。"_s, owner);
  empty->setObjectName(u"muted"_s);
  layout->addWidget(empty);
  auto* plot_host = new QWidget(owner);
  plot_host->setObjectName(u"wavePlotHost"_s);
  plot_host->setAttribute(Qt::WA_StyledBackground);
  plot_layout = new QVBoxLayout(plot_host);
  plot_layout->setContentsMargins(0, 0, 0, 0);
  plot_spacing = plot_layout->spacing();
  plot_layout->setSizeConstraint(QLayout::SetMinimumSize);
  // 各分图有最小高度，容器随分图数量增高，竖向由滚动区域承担；
  // 横向滚动禁用，因为所有分图共享同一时间轴宽度。
  plot_scroll = new QScrollArea(owner);
  plot_scroll->setObjectName(u"wavePlotScroll"_s);
  plot_scroll->viewport()->setObjectName(u"wavePlotViewport"_s);
  plot_scroll->viewport()->setAttribute(Qt::WA_StyledBackground);
  plot_scroll->setFrameShape(QFrame::NoFrame);
  plot_scroll->setWidgetResizable(true);
  plot_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  plot_scroll->setWidget(plot_host);
  layout->addWidget(plot_scroll, 1);

  // 手势提示须与 eventFilter 中各事件分支保持一致。
  interaction = new QLabel(kPlotGestures, owner);
  interaction->setObjectName(u"waveGestureHint"_s);
  interaction->setWordWrap(true);
  interaction->setToolTip(u"按 Shift 调整 B。双击时间轴可继续添加游标，右键游标可编辑或删除。"
                           u"双击两个样点或游标测量差值，选择三个时刻可测占空比，双击空白清除测量。"_s);
  layout->addWidget(interaction);
  cursor_times = new QLabel(owner);
  cursor_times->setObjectName(u"waveCursorTimes"_s);
  cursor_times->setTextFormat(Qt::PlainText);
  cursor_times->setWordWrap(true);
  cursor_header = new QHBoxLayout;
  cursor_header->addWidget(cursor_times, 1);
  clear_cursors = new QPushButton(u"清除游标"_s, owner);
  clear_cursors->setObjectName(u"clearWaveCursors"_s);
  cursor_header->addWidget(clear_cursors);
  layout->addLayout(cursor_header);
  cursor_spacing = cursor_header->spacing();
  QObject::connect(clear_cursors, &QPushButton::clicked, owner, [this] {
    cursor_time = {std::nullopt, std::nullopt};
    measurements.clear();
    refreshReadouts();
  });
  measurement_readout = new QLabel(owner);
  measurement_readout->setObjectName(u"waveMeasurementReadout"_s);
  measurement_readout->setTextFormat(Qt::PlainText);
  measurement_readout->setWordWrap(true);
  layout->addWidget(measurement_readout);
  readouts = new QTableWidget(0, 5, owner);
  readouts->setShowGrid(false);
  readouts->setHorizontalHeaderLabels({u"通道"_s, u"记录"_s, u"A"_s, u"B"_s, u"Δy (B − A)"_s});
  readouts->setAlternatingRowColors(true);
  readouts->setEditTriggers(QAbstractItemView::NoEditTriggers);
  readouts->verticalHeader()->hide();
  readouts->verticalHeader()->setDefaultSectionSize(32);
  readouts->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
  readouts->horizontalHeader()->setSectionResizeMode(0,
                                                     QHeaderView::Interactive);
  readouts->setColumnWidth(0, 96);
  layout->addWidget(readouts);
}

QFont WavePlot::State::annotationFont() const {
  QFont font = owner->font();
  font.setPixelSize(14);
  font.setWeight(QFont::Normal);
  return font;
}

void WavePlot::State::applyPlotMetrics(const Plot& plot) const {
  auto* widget = plot.widget;
  const bool show_time_axis = !compact || widget == plots.last().widget;
  const QFont font = annotationFont();
  widget->setFont(font);
  widget->setMinimumHeight(compact ? (show_time_axis ? 114 : 88) : 260);
  widget->canvas()->setMinimumHeight(compact ? 48 : 170);
  widget->plotLayout()->setSpacing(5);
  widget->plotLayout()->setCanvasMargin(4);
  for (auto axis : {QwtPlot::yLeft, QwtPlot::xBottom}) {
    widget->setAxisFont(axis, font);
    auto* axis_widget = widget->axisWidget(axis);
    axis_widget->setMargin(4);
    axis_widget->setSpacing(2);
    QwtText title = axis_widget->title();
    if (axis == QwtPlot::xBottom) {
      const bool milliseconds =
          plot.milliseconds.value_or(view_max - view_min < 1.0);
      title.setText(show_time_axis
                        ? (milliseconds ? u"时间 (ms)"_s : u"时间 (s)"_s)
                        : QString{});
    } else if (compact && !show_legend) {
      title.setText(QString{});
    }
    title.setFont(font);
    axis_widget->setTitle(title);
    auto* draw = widget->axisScaleDraw(axis);
    draw->setSpacing(4);
    draw->setTickLength(QwtScaleDiv::MinorTick, 4);
    draw->setTickLength(QwtScaleDiv::MediumTick, 6);
    draw->setTickLength(QwtScaleDiv::MajorTick, 8);
    if (axis == QwtPlot::xBottom) {
      // 保留共享时间轴的横向边距，仅省去上方分图的刻度、标签与标题高度。
      for (auto component :
           {QwtAbstractScaleDraw::Backbone, QwtAbstractScaleDraw::Ticks,
            QwtAbstractScaleDraw::Labels})
        draw->enableComponent(component, show_time_axis);
    }
  }
  widget->axisScaleDraw(QwtPlot::yLeft)->setMinimumExtent(46);
  widget->axisWidget(QwtPlot::xBottom)->setMinBorderDist(0, 30);
  if (auto* legend = widget->legend()) legend->setFont(font);
  for (const auto& curve : plot.curves) {
    QwtText title = curve.item->title();
    title.setFont(font);
    curve.item->setTitle(title);
    curve.item->setLegendIconSize(QSize(19, 8));
    auto pen = curve.item->pen();
    pen.setWidthF(line_width);
    curve.item->setPen(pen);
  }
}

void WavePlot::State::applyUiMetrics() {
  const bool tight_scope = compact && !show_legend;
  owner->layout()->setContentsMargins(
      tight_scope ? 8 : 14, tight_scope ? 2 : 10, tight_scope ? 8 : 14,
      tight_scope ? 4 : 10);
  owner->layout()->setSpacing(tight_scope ? 4 : 8);
  plot_layout->setContentsMargins(0, 0, 0, 0);
  plot_layout->setSpacing(tight_scope ? 2 : plot_spacing);
  cursor_header->setSpacing(cursor_spacing);
  readouts->verticalHeader()->setDefaultSectionSize(32);
  for (const auto& plot : plots) {
    applyPlotMetrics(plot);
    applyPlotAppearance(plot);
  }
}

void WavePlot::State::alignPlotCanvases(bool replot_if_changed) const {
  if (plots.size() < 2) return;
  QVector<double> previous;
  QVector<double> extents;
  QVector<int> widths;
  int widest = 0;
  for (const auto& plot : plots) {
    auto* draw = plot.widget->axisScaleDraw(QwtPlot::yLeft);
    previous.append(draw->minimumExtent());
    draw->setMinimumExtent(46);
    const auto font = plot.widget->axisFont(QwtPlot::yLeft);
    extents.append(draw->extent(font));
    const int width = plot.widget->axisWidget(QwtPlot::yLeft)
                          ->dimForLength(plot.widget->height(), font);
    widths.append(width);
    widest = std::max(widest, width);
  }
  // 刻度最小宽度不包含超长数字与单位标题；按完整轴宽补齐后才能共享像素时间坐标。
  bool changed = false;
  for (qsizetype i = 0; i < plots.size(); ++i) {
    const double extent = extents[i] + widest - widths[i];
    plots[i].widget->axisScaleDraw(QwtPlot::yLeft)->setMinimumExtent(extent);
    changed |= extent != previous[i];
  }
  if (changed) {
    for (const auto& plot : plots) {
      // Qwt 的最小刻度宽度不通知布局，须先重排，避免新轴宽沿用旧画布位置。
      plot.widget->updateLayout();
      if (replot_if_changed) {
        plot.widget->replot();
      }
    }
  }
}

WavePlot::WavePlot(QWidget* parent) : QWidget(parent), state_(std::make_unique<State>(this)) {
  state_->rebuild(this);
}

WavePlot::~WavePlot() = default;

void WavePlot::setChannels(QVector<WavePlotChannel> channels, bool reset_view) {
  state_->showing_live = false;
  state_->live_running = false;
  state_->interaction->setText(kPlotGestures);
  state_->channels = std::move(channels);
  state_->measurements.clear();
  if (reset_view) {
    state_->cursor_time = {std::nullopt, std::nullopt};
    state_->manual_time_range = false;
  }
  state_->rebuild(this);
  if (reset_view) {
    state_->setTimeRange(state_->full_min, state_->full_max);
  } else {
    state_->setTimeRange(state_->view_min, state_->view_max);
  }
}

void WavePlot::setLiveWindow(QVector<WavePlotChannel> channels, double start_s, double end_s, bool running) {
  auto& state = *state_;
  const bool same_layout =
      state.showing_live &&
      std::equal(
          channels.cbegin(), channels.cend(), state.channels.cbegin(),
          state.channels.cend(),
          [](const WavePlotChannel& first, const WavePlotChannel& second) {
            return first.colorIndex == second.colorIndex &&
                   first.name == second.name && first.unit == second.unit &&
                   first.discrete == second.discrete &&
                   first.reference == second.reference &&
                   first.trackGroup == second.trackGroup;
          });
  QVector<std::pair<QString, bool>> next_groups;
  QVector<QString> next_units;
  bool same_structure = same_layout;
  if (!same_layout && state.showing_live && !state.plots.isEmpty() &&
      channels.size() == state.channels.size()) {
    QVector<int> group_curve_counts;
    same_structure = true;
    for (qsizetype i = 0; i < channels.size(); ++i) {
      const auto& ch = channels[i];
      if (ch.discrete != state.channels[i].discrete ||
          ch.reference != state.channels[i].reference) {
        same_structure = false;
        break;
      }
      const QString group_key = State::ChannelGroupKey(ch);
      qsizetype plot_idx = -1;
      for (qsizetype p = 0; p < next_groups.size(); ++p) {
        if (next_groups[p].first == group_key &&
            next_groups[p].second == ch.discrete) {
          plot_idx = p;
          break;
        }
      }
      if (plot_idx < 0) {
        plot_idx = next_groups.size();
        if (plot_idx >= state.plots.size() ||
            state.plots[plot_idx].discrete != ch.discrete) {
          same_structure = false;
          break;
        }
        next_groups.append({group_key, ch.discrete});
        next_units.append(ch.unit);
        group_curve_counts.append(0);
      }
      const int curve_idx = group_curve_counts[plot_idx]++;
      if (curve_idx >= state.plots[plot_idx].curves.size() ||
          state.plots[plot_idx].curves[curve_idx].source_index != i) {
        same_structure = false;
        break;
      }
    }
    if (same_structure && next_groups.size() != state.plots.size()) {
      same_structure = false;
    }
  }
  const bool follow = running || state.live_running || !state.showing_live;
  if (follow) { state.manual_time_range = false; }
  if (!state.showing_live || (running && !state.live_running)) {
    state.cursor_time = {std::nullopt, std::nullopt};
    state.click_timer.invalidate();
    state.measurements.clear();
    state.drag_button = Qt::NoButton;
  }
  state.showing_live = true;
  state.live_running = running;
  state.channels = std::move(channels);
  state.interaction->setText(running ? u"暂停跟随后可缩放和测量"_s : kPlotGestures);
  if (!same_structure) {
    state.measurements.clear();
    state.rebuild(this);
  } else {
    if (!same_layout) {
      state.readout_col0_dirty = true;
      state.measurements.clear();
      const QFont annotation_font = state.annotationFont();
      const QColor annotation_color =
          state.appearance.panelMuted(kAnnotationColor);
      const QColor canvas_color = state.appearance.plotCanvas();
      for (qsizetype p = 0; p < state.plots.size(); ++p) {
        auto& plot = state.plots[p];
        const bool group_changed = plot.group != next_groups[p].first;
        const bool unit_changed = plot.unit != next_units[p];
        plot.unit = next_units[p];
        plot.group = next_groups[p].first;
        if (unit_changed && !(state.compact && !state.show_legend)) {
          plot.widget->setAxisTitle(
              QwtPlot::yLeft,
              PlotLabel(plot.discrete ? u"离散状态"_s : plot.unit,
                        annotation_font, annotation_color));
        }
        if (group_changed) {
          const auto manual_range =
              state.manual_y_ranges.constFind({plot.group, plot.discrete});
          if (manual_range != state.manual_y_ranges.constEnd()) {
            plot.widget->setAxisScale(QwtPlot::yLeft, manual_range->first,
                                      manual_range->second);
          } else {
            plot.widget->setAxisAutoScale(QwtPlot::yLeft);
          }
        }
        for (auto& curve : plot.curves) {
          const auto& ch = state.channels[curve.source_index];
          const auto color_index =
              ch.colorIndex >= 0 ? ch.colorIndex : curve.source_index;
          if (curve.item->title().text() != ch.name) {
            curve.item->setTitle(
                PlotLabel(ch.name, annotation_font, annotation_color));
          }
          if (curve.color_index != color_index) {
            curve.color_index = color_index;
            auto pen = curve.item->pen();
            pen.setColor(state.appearance.semanticInk(
                wavePlotChannelColor(color_index), canvas_color, 3.0));
            curve.item->setPen(pen);
          }
          static_cast<SegmentedTimeCurve*>(curve.item)->setTimeSamples(ch);
        }
      }
    } else {
      for (const auto& plot : state.plots) {
        for (const auto& curve : plot.curves) {
          static_cast<SegmentedTimeCurve*>(curve.item)
              ->setTimeSamples(state.channels[curve.source_index]);
        }
      }
    }
    if (follow || !same_layout) {
      state.updateReadouts();
    }
  }
  state.full_min = start_s;
  state.full_max = end_s;
  state.setTimeRange(follow ? start_s : state.view_min, follow ? end_s : state.view_max);
}

void WavePlot::resetView() {
  state_->manual_y_ranges.clear();
  for (const auto& plot : state_->plots) {
    plot.widget->setAxisAutoScale(QwtPlot::yLeft);
  }
  resetTimeRange();
}

void WavePlot::resetTimeRange() {
  state_->manual_time_range = false;
  state_->setTimeRange(state_->full_min, state_->full_max);
  if (state_->time_range_changed) { state_->time_range_changed(); }
}

QVector<WaveRangeAxis> WavePlot::rangeAxes() {
  QVector<WaveRangeAxis> axes;
  const QPointer<WavePlot> owner(this);
  if (!state_->plots.empty() && !state_->live_running) {
    axes.append(WaveRangeAxis{u"时间轴 (s)"_s, state_->view_min, state_->view_max,
        [owner](double minimum, double maximum) {
          if (!owner || !ValidAxisRange(minimum, maximum)) { return false; }
          auto& state = *owner->state_;
          if (state.live_running || state.plots.empty()) { return false; }
          state.manual_time_range = true;
          state.setTimeRange(minimum, maximum);
          if (state.time_range_changed) { state.time_range_changed(); }
          return true;
        }});
  }
  for (const auto& plot : state_->plots) {
    const auto& range = plot.widget->axisScaleDiv(QwtPlot::yLeft);
    const QString rawUnit = plot.discrete         ? u"离散状态"_s
                            : plot.unit.isEmpty() ? u"无量纲"_s
                                                  : plot.unit;
    const QString labelUnit =
        (!plot.discrete && !plot.group.isEmpty() && plot.group != plot.unit)
            ? u"误差 %1"_s.arg(rawUnit)
            : rawUnit;
    axes.append(WaveRangeAxis{
        u"时域纵轴 (%1)"_s.arg(labelUnit), range.lowerBound(),
        range.upperBound(),
        [owner, key = std::make_pair(plot.group, plot.discrete)](
            double minimum, double maximum) {
          if (!owner || !ValidAxisRange(minimum, maximum)) {
            return false;
          }
          auto& state = *owner->state_;
          const auto selected =
              std::find_if(state.plots.cbegin(), state.plots.cend(),
                           [&](const State::Plot& current) {
                             return current.group == key.first &&
                                    current.discrete == key.second;
                           });
          if (selected == state.plots.cend()) {
            return false;
          }
          state.manual_y_ranges.insert(key, {minimum, maximum});
          selected->widget->setAxisScale(QwtPlot::yLeft, minimum, maximum);
          selected->widget->replot();
          return true;
        }});
  }
  return axes;
}

std::pair<double, double> WavePlot::visibleTimeRange() const {
  return {state_->view_min, state_->view_max};
}

void WavePlot::setCompact(bool compact) {
  if (state_->compact == compact) {
    return;
  }
  state_->compact = compact;
  state_->applyUiMetrics();
  for (const auto& plot : state_->plots) {
    plot.widget->setAxisMaxMajor(QwtPlot::yLeft, compact ? 2 : 8);
    plot.widget->replot();
  }
  state_->alignPlotCanvases();
  updateGeometry();
}

void WavePlot::setShowLegend(bool show) {
  if (state_->show_legend == show) {
    return;
  }
  state_->show_legend = show;
  if (state_->plots.empty()) {
    state_->applyUiMetrics();
    return;
  }
  state_->rebuild(this);
  state_->setTimeRange(state_->view_min, state_->view_max);
}

void WavePlot::setTrackOverlays(const QVector<WavePlotTrackOverlay>& overlays,
                                bool replot) {
  state_->track_overlays = overlays;
  for (qsizetype i = 0; i < state_->plots.size(); ++i) {
    const auto& plot = state_->plots[i];
    if (!plot.overlay) {
      continue;
    }
    const auto next = overlays.value(i);
    const auto& previous = plot.overlay->overlay();
    const bool color_changed = previous.colorIndex != next.colorIndex;
    if (!color_changed && previous.title == next.title &&
        previous.readout == next.readout) {
      continue;
    }
    plot.overlay->setOverlay(next);
    if (color_changed) {
      state_->applyPlotAppearance(plot);
    }
    if (replot) {
      plot.widget->replot();
    }
  }
}

bool WavePlot::hasHeightForWidth() const {
  return !state_->compact && QWidget::hasHeightForWidth();
}

double WavePlot::liveDataStart(double start_s, double end_s) const {
  double first = start_s;
  const double padding = std::max(1.0, state_->line_width) + 1.0;
  for (const auto& plot : state_->plots) {
    auto map = plot.widget->canvasMap(QwtPlot::xBottom);
    map.setScaleInterval(start_s, end_s);
    first = std::min(
        first, map.invTransform(plot.widget->canvas()->contentsRect().left() -
                                padding));
  }
  return first;
}

void WavePlot::setTimeRangeChanged(std::function<void()> on_change) {
  state_->time_range_changed = std::move(on_change);
}

void WavePlot::setAppearance(const AppearanceTheme& theme) {
  state_->appearance = theme;
  for (const State::Plot& plot : state_->plots) {
    state_->applyPlotAppearance(plot);
    plot.widget->replot();
  }
}

void WavePlot::setPlotFormat(double line_width, int x_decimals, int y_decimals) {
  auto& state = *state_;
  if (line_width == state.line_width && x_decimals == state.x_decimals && y_decimals == state.y_decimals) {
    return;
  }
  const bool x_changed = x_decimals != state.x_decimals;
  const bool y_changed = y_decimals != state.y_decimals;
  state.line_width = line_width;
  state.x_decimals = x_decimals;
  state.y_decimals = y_decimals;
  for (const State::Plot& plot : state.plots) {
    if (x_changed && plot.milliseconds) {
      SetTimeScaleDraw(*plot.widget, *plot.milliseconds, x_decimals);
    }
    if (y_changed) {
      SetValueScaleDraw(*plot.widget, y_decimals);
    }
    state.applyPlotMetrics(plot);
    plot.widget->replot();
  }
  state.alignPlotCanvases();
}

QVector<double> WavePlot::cursorPositions() const {
  QVector<double> positions;
  positions.reserve(state_->cursor_time.size());
  for (const auto& position : state_->cursor_time) {
    positions.push_back(position.value_or(std::numeric_limits<double>::quiet_NaN()));
  }
  return positions;
}

void WavePlot::restoreCursors(const QVector<double>& positions) {
  state_->cursor_time = {std::nullopt, std::nullopt};
  state_->measurements.clear();
  state_->click_timer.invalidate();
  for (qsizetype i = 0; i < positions.size(); ++i) {
    if (!std::isfinite(positions[i])) { continue; }
    if (i <= B) {
      state_->cursor_time[i] = positions[i];
    } else {
      state_->cursor_time.push_back(positions[i]);
    }
  }
  state_->refreshReadouts();
}

void WavePlot::State::applyCursorAppearance(QwtPlotMarker& marker, qsizetype index) const {
  const QColor color = appearance.semanticInk(kCursorColors[index % kCursorColors.size()], appearance.plotCanvas());
  marker.setLinePen(color, 1.2, Qt::DashLine);
  QwtText label = marker.label();
  label.setColor(color);
  label.setFont(annotationFont());
  marker.setLabel(label);
}

void WavePlot::State::syncCursorMarkers(Plot& plot) const {
  while (plot.markers.size() > cursor_time.size()) {
    delete plot.markers.takeLast();
  }
  while (plot.markers.size() < cursor_time.size()) {
    const qsizetype index = plot.markers.size();
    auto* marker = new QwtPlotMarker;
    marker->setItemAttribute(QwtPlotItem::AutoScale, false);
    marker->setLineStyle(QwtPlotMarker::VLine);
    marker->setLabel(QwtText(CursorName(index)));
    marker->setLabelAlignment(Qt::AlignTop | (index % 2 == 0 ? Qt::AlignLeft : Qt::AlignRight));
    marker->setZ(50.0);
    marker->attach(plot.widget);
    applyCursorAppearance(*marker, index);
    plot.markers.push_back(marker);
  }
  for (qsizetype i = 0; i < cursor_time.size(); ++i) {
    plot.markers[i]->setVisible(cursor_time[i].has_value());
    if (cursor_time[i]) { plot.markers[i]->setXValue(*cursor_time[i]); }
  }
}

void WavePlot::State::applyPlotAppearance(const Plot& plot) const {
  auto* widget = plot.widget;
  auto palette = widget->palette();
  palette.setColor(QPalette::Window, appearance.surface());
  palette.setColor(QPalette::WindowText, appearance.panelText(QColor("#524537")));
  widget->setPalette(palette);

  const QColor canvas = appearance.plotCanvas();
  widget->setCanvasBackground(canvas);
  plot.grid->setMajorPen(appearance.plotGrid(), 0, Qt::SolidLine);
  const QColor tick_color = appearance.panelMuted(QColor("#716456"));
  const QColor annotation_color = appearance.panelMuted(kAnnotationColor);
  for (auto axis : {QwtPlot::yLeft, QwtPlot::xBottom}) {
    auto* axis_widget = widget->axisWidget(axis);
    auto axis_palette = axis_widget->palette();
    axis_palette.setColor(QPalette::WindowText, tick_color);
    axis_palette.setColor(QPalette::Text, tick_color);
    axis_widget->setPalette(axis_palette);
    QwtText title = axis_widget->title();
    title.setColor(annotation_color);
    axis_widget->setTitle(title);
  }
  for (qsizetype i = 0; i < plot.markers.size(); ++i) {
    applyCursorAppearance(*plot.markers[i], i);
  }
  const QColor measurement_color = appearance.semanticInk(kAnnotationColor, canvas);
  for (auto* marker : plot.measurement_markers) {
    marker->setSymbol(new QwtSymbol(QwtSymbol::Ellipse, canvas,
                                    QPen(measurement_color, 2), QSize(9, 9)));
    QwtText label = marker->label();
    label.setColor(measurement_color);
    label.setFont(annotationFont());
    marker->setLabel(label);
  }
  for (const Curve& curve : plot.curves) {
    auto pen = curve.item->pen();
    pen.setColor(appearance.semanticInk(wavePlotChannelColor(curve.color_index), canvas, 3.0));
    curve.item->setPen(pen);
    QwtText label = curve.item->title();
    label.setColor(annotation_color);
    curve.item->setTitle(label);
  }
  if (plot.overlay) {
    const int color_index =
        plot.overlay->overlay().colorIndex >= 0
            ? plot.overlay->overlay().colorIndex
            : (!plot.curves.empty()
                   ? static_cast<int>(plot.curves.front().color_index)
                   : 0);
    const QColor title_color =
        appearance.semanticInk(wavePlotChannelColor(color_index), canvas, 3.0);
    plot.overlay->setStyle(title_color, appearance.panelMuted(kAnnotationColor),
                           canvas, owner->font());
  }
}

void WavePlot::State::rebuild(WavePlot* owner) {
  click_timer.invalidate();
  readout_col0_dirty = true;
  // 复用既有分图控件与 OpenGL 画布，仅重建轻量曲线项，避免切换通道或布局时重建
  // FBO。
  QVector<Plot> reusable = std::move(plots);
  plots.clear();
  for (Plot& plot : reusable) {
    for (const Curve& curve : plot.curves) {
      delete curve.item;
    }
    plot.curves.clear();
  }
  drag_button = Qt::NoButton;
  const QFont annotationFont = this->annotationFont();
  const QColor annotation_color = appearance.panelMuted(kAnnotationColor);
  const QColor canvas_color = appearance.plotCanvas();

  double minimum = std::numeric_limits<double>::infinity();
  double maximum = -minimum;
  for (qsizetype index = 0; index < channels.size(); ++index) {
    const WavePlotChannel& channel = channels[index];
    if (!showing_live && channel.baseline.empty() && channel.candidate.empty()) {
      continue;
    }
    const QString groupKey = ChannelGroupKey(channel);
    auto group = std::find_if(
        plots.begin(), plots.end(), [&channel, &groupKey](const Plot& plot) {
          return plot.group == groupKey && plot.discrete == channel.discrete;
        });
    if (group == plots.end()) {
      const qsizetype plot_index = plots.size();
      if (plot_index < reusable.size()) {
        Plot recycled = reusable[plot_index];
        auto* widget = recycled.widget;
        recycled.unit = channel.unit;
        recycled.group = groupKey;
        recycled.discrete = channel.discrete;
        widget->setAxisMaxMajor(QwtPlot::yLeft, compact ? 2 : 8);
        widget->setAxisTitle(
            QwtPlot::yLeft,
            (compact && !show_legend)
                ? QwtText{}
                : PlotLabel(channel.discrete ? u"离散状态"_s : channel.unit,
                            annotationFont, annotation_color));
        const bool had_legend = widget->legend() != nullptr;
        if (had_legend != show_legend) {
          widget->insertLegend(show_legend ? new QwtLegend : nullptr,
                               QwtPlot::TopLegend);
        }
        const auto manual_range =
            manual_y_ranges.constFind({groupKey, channel.discrete});
        if (manual_range != manual_y_ranges.constEnd()) {
          widget->setAxisScale(QwtPlot::yLeft, manual_range->first,
                               manual_range->second);
        } else {
          widget->setAxisAutoScale(QwtPlot::yLeft);
        }
        if (recycled.overlay) {
          recycled.overlay->setOverlay(plot_index < track_overlays.size()
                                           ? track_overlays[plot_index]
                                           : WavePlotTrackOverlay{});
        }
        applyPlotAppearance(recycled);
        plots.push_back(std::move(recycled));
        group = plots.end() - 1;
      } else {
        auto* widget = new QwtPlot(owner);
        widget->setAutoFillBackground(true);
        auto* canvas = makeWaveCanvas(widget);
        canvas->setMinimumHeight(compact ? 48 : 170);
        widget->setCanvas(canvas);
        for (auto axis : {QwtPlot::yLeft, QwtPlot::xBottom}) {
          widget->setAxisFont(axis, annotationFont);
          widget->setAxisMaxMinor(axis, 0);
        }
        widget->setAxisMaxMajor(QwtPlot::yLeft, compact ? 2 : 8);
        // 离散量没有物理单位，纵轴改称“离散状态”，否则单位为空时轴标题会留白。
        // 紧凑模式下若由外部显示合并图例与轨内标签，则省去 yLeft
        // 竖排标题以留出绘图区。
        if (!(compact && !show_legend)) {
          widget->setAxisTitle(
              QwtPlot::yLeft,
              PlotLabel(channel.discrete ? u"离散状态"_s : channel.unit,
                        annotationFont, annotation_color));
        }
        SetValueScaleDraw(*widget, y_decimals);
        const auto manual_range =
            manual_y_ranges.constFind({groupKey, channel.discrete});
        if (manual_range != manual_y_ranges.constEnd()) {
          widget->setAxisScale(QwtPlot::yLeft, manual_range->first,
                               manual_range->second);
        }
        widget->plotLayout()->setAlignCanvasToScales(true);
        widget->setMinimumHeight(compact ? 114 : 260);
        canvas->installEventFilter(owner);
        widget->axisWidget(QwtPlot::yLeft)->installEventFilter(owner);
        widget->axisWidget(QwtPlot::xBottom)->installEventFilter(owner);
        if (show_legend) {
          widget->insertLegend(new QwtLegend, QwtPlot::TopLegend);
        }
        auto* grid = new QwtPlotGrid;
        grid->attach(widget);
        auto* overlay = new TrackOverlayItem;
        if (plot_index < track_overlays.size()) {
          overlay->setOverlay(track_overlays[plot_index]);
        }
        overlay->attach(widget);

        Plot plot{channel.unit, groupKey, channel.discrete,
                  widget,       grid,     overlay};
        for (qsizetype i = 0;
             i < static_cast<qsizetype>(plot.measurement_markers.size()); ++i) {
          auto* marker = new QwtPlotMarker;
          marker->setItemAttribute(QwtPlotItem::AutoScale, false);
          marker->setLabel(QwtText(QString::number(i + 1)));
          marker->setLabelAlignment(Qt::AlignRight | Qt::AlignTop);
          marker->setZ(51.0);
          marker->setVisible(false);
          marker->attach(widget);
          plot.measurement_markers[i] = marker;
        }
        applyPlotAppearance(plot);
        plot_layout->addWidget(widget);
        plots.push_back(std::move(plot));
        group = plots.end() - 1;
      }
    }

    const auto color_index = channel.colorIndex >= 0 ? channel.colorIndex : index;
    const QColor color = appearance.semanticInk(wavePlotChannelColor(color_index), canvas_color, 3.0);
    if (showing_live) {
      auto* curve = new SegmentedTimeCurve(
          PlotLabel(channel.name, annotationFont, annotation_color));
      ConfigureCurve(curve, color,
                     channel.reference ? Qt::DashLine : Qt::SolidLine,
                     channel.discrete, line_width);
      curve->setTimeSamples(channel);
      curve->attach(group->widget);
      group->curves.push_back({curve, color_index, index});
      continue;
    }
    bool needsLegendEntry = true;
    const bool hasCandidate = std::any_of(channel.candidate.cbegin(), channel.candidate.cend(),
                                          [](const QPointF& point) { return std::isfinite(point.y()); });
    for (Run run : {Baseline, Candidate}) {
      const auto& samples =
          run == Baseline ? channel.baseline : channel.candidate;
      if (samples.empty()) {
        continue;
      }
      minimum = std::min(minimum, samples.front().x());
      maximum = std::max(maximum, samples.back().x());
      auto series = std::make_unique<TimeSeriesData>(samples);
      if (series->segments().isEmpty()) {
        continue;
      }
      // 每个通道只有一个图例项。两轮都有有效样点时用纯通道名，其余情况标注来源。
      const auto name = run == Baseline && hasCandidate
                            ? channel.name
                            : channel.name + u" · "_s + RunName(run);
      auto* curve = new SegmentedTimeCurve(
          PlotLabel(name, annotationFont, annotation_color));
      curve->setItemAttribute(QwtPlotItem::Legend, needsLegendEntry);
      ConfigureCurve(curve, color,
                     run == Baseline ? Qt::SolidLine : Qt::DashLine,
                     channel.discrete, line_width);
      curve->setData(series.release());
      curve->attach(group->widget);
      group->curves.push_back({curve, color_index});
      needsLegendEntry = false;
    }
  }

  for (qsizetype i = plots.size(); i < reusable.size(); ++i) {
    const Plot& surplus = reusable[i];
    surplus.widget->canvas()->removeEventFilter(owner);
    surplus.widget->axisWidget(QwtPlot::yLeft)->removeEventFilter(owner);
    surplus.widget->axisWidget(QwtPlot::xBottom)->removeEventFilter(owner);
    plot_layout->removeWidget(surplus.widget);
    delete surplus.widget;
  }

  if (!plots.empty() && !showing_live) {
    if (minimum == maximum) {
      // 全部样点同一时刻时给一个极小跨度，避免坐标轴零宽和随后的除零。
      minimum -= 0.0005;
      maximum += 0.0005;
    }
    full_min = minimum;
    full_max = maximum;
  }
  empty->setText(showing_live ? u"选择通道以显示实时波形。"_s : u"选择记录和通道以显示波形。"_s);
  empty->setVisible(plots.empty());
  plot_scroll->setVisible(!plots.empty());
  interaction->setVisible(!plots.empty());
  applyUiMetrics();
  updateReadouts();
}

// 统一设置所有分图的时间范围，保持共享时间轴。
// 手动量程保留端点。其他视图的跨度夹在 [min(完整跨度, 1e-6 s), 完整跨度] 内，起点夹在完整范围内。
void WavePlot::State::setTimeRange(double minimum, double maximum) {
  if (manual_time_range) {
    if (!ValidAxisRange(minimum, maximum)) { return; }
    view_min = minimum;
    view_max = maximum;
  } else {
    const double full_span = full_max - full_min;
    const double min_span = std::min(full_span, 1e-6);
    const double span = std::clamp(maximum - minimum, min_span, full_span);
    view_min = std::clamp(minimum, full_min, std::max(full_min, full_max - span));
    view_max = view_min + span;
  }
  for (Plot& plot : plots) {
    // 跨度在 1 s 阈值两侧切换时，刻度单位随之在秒和毫秒之间切换；
    // 刻度绘制器重建后由 Qwt 接管所有权。
    const bool milliseconds = view_max - view_min < 1.0;
    if (plot.milliseconds != milliseconds) {
      plot.milliseconds = milliseconds;
      SetTimeScaleDraw(*plot.widget, milliseconds, x_decimals);
      applyPlotMetrics(plot);
    }
    plot.widget->setAxisScale(QwtPlot::xBottom, view_min, view_max);
    plot.widget->updateAxes();
  }
  alignPlotCanvases(false);
  for (const Plot& plot : plots) {
    plot.widget->replot();
  }
}

// 把游标吸附到该分图（同单位、同离散性）所有通道、两轮录波中最近的有限样点。
// 只记录时间、不记录具体曲线：两轮采样网格可能不同，读数表各按自己的样点取最近值。
// 吸附时间未变化时不重绘，避免拖动经过同一段样点时反复整图渲染。
void WavePlot::State::placeCursor(qsizetype cursor, const Plot& plot, double time) {
  std::optional<QPointF> nearest;
  for (const WavePlotChannel& channel : channels) {
    if (ChannelGroupKey(channel) != plot.group ||
        channel.discrete != plot.discrete) {
      continue;
    }
    for (Run run : {Baseline, Candidate}) {
      const auto point = NearestSample({channel, run}, time, false);
      if (point && std::isfinite(point->y()) &&
          (!nearest || std::abs(point->x() - time) < std::abs(nearest->x() - time))) {
        nearest = point;
      }
    }
  }
  if (!nearest) { return; }
  if (cursor == cursor_time.size()) {
    cursor_time.push_back(nearest->x());
  } else if (cursor_time[cursor] != nearest->x()) {
    cursor_time[cursor] = nearest->x();
  } else {
    return;
  }
  refreshReadouts();
}

void WavePlot::State::removeCursor(qsizetype cursor) {
  if (cursor <= B) {
    cursor_time[cursor].reset();
  } else {
    cursor_time.removeAt(cursor);
    measurements.erase(std::remove_if(measurements.begin(), measurements.end(), [cursor](const Measurement& item) {
                         return item.cursor == cursor;
                       }), measurements.end());
    for (auto& item : measurements) {
      if (item.cursor && *item.cursor > cursor) { --*item.cursor; }
    }
  }
  click_timer.invalidate();
  refreshReadouts();
}

void WavePlot::State::refreshReadouts() {
  updateReadouts();
  for (const Plot& plot : plots) {
    plot.widget->updateAxes();
  }
  alignPlotCanvases(false);
  for (const Plot& plot : plots) {
    plot.widget->replot();
  }
}

std::optional<qsizetype> WavePlot::State::cursorAt(const Plot& plot, double x) const {
  std::optional<qsizetype> result;
  double nearest = 6.0;
  for (qsizetype cursor = 0; cursor < cursor_time.size(); ++cursor) {
    if (!cursor_time[cursor]) {
      continue;
    }
    const double distance = std::abs(plot.widget->transform(QwtPlot::xBottom, *cursor_time[cursor]) - x);
    if (distance < nearest) {
      result = cursor;
      nearest = distance;
    }
  }
  return result;
}

std::optional<WavePlot::State::Measurement> WavePlot::State::measurementAt(
    const Plot& plot, const QPointF& position) const {
  const auto x_map = plot.widget->canvasMap(QwtPlot::xBottom);
  const auto y_map = plot.widget->canvasMap(QwtPlot::yLeft);
  const auto cursor = cursorAt(plot, position.x());
  const double radius = 9.0;
  const double minimum = x_map.invTransform(position.x() - radius);
  const double maximum = x_map.invTransform(position.x() + radius);
  std::optional<Measurement> result;
  double nearest = radius;
  if (cursor) {
    result = Measurement{cursor, -1, Baseline, {*cursor_time[*cursor], std::numeric_limits<double>::quiet_NaN()}};
    nearest = std::numeric_limits<double>::infinity();
  }
  for (qsizetype index = 0; index < channels.size(); ++index) {
    const auto& channel = channels[index];
    if (ChannelGroupKey(channel) != plot.group ||
        channel.discrete != plot.discrete) {
      continue;
    }
    for (Run run : {Baseline, Candidate}) {
      const SampleView samples(channel, run);
      if (cursor) {
        const auto point = NearestSample(samples, *cursor_time[*cursor], true);
        if (point && std::isfinite(point->y())) {
          const double distance = std::abs(y_map.transform(point->y()) - position.y());
          if (distance < nearest) {
            result = Measurement{cursor, index, run, {*cursor_time[*cursor], point->y()}};
            nearest = distance;
          }
        }
        continue;
      }
      for (int i = samples.firstAt(minimum); i < samples.size(); ++i) {
        const auto point = samples.sample(i);
        if (point.x() > maximum) {
          break;
        }
        if (!std::isfinite(point.y())) {
          continue;
        }
        const double distance =
            std::hypot(x_map.transform(point.x()) - position.x(),
                       y_map.transform(point.y()) - position.y());
        if (distance < nearest) {
          result = Measurement{std::nullopt, index, run, point};
          nearest = distance;
        }
      }
    }
  }
  return result;
}

void WavePlot::State::selectMeasurement(const std::optional<Measurement>& pick) {
  if (!pick) {
    measurements.clear();
  } else {
    const auto selected = std::find_if(measurements.begin(), measurements.end(), [&pick](const Measurement& item) {
      return pick->cursor ? item.cursor == pick->cursor
                          : !item.cursor && item.channel == pick->channel && item.run == pick->run &&
                                item.sample == pick->sample;
    });
    if (selected != measurements.end()) {
      measurements.erase(selected);
    } else {
      if (measurements.size() == 3) {
        measurements.clear();
      }
      measurements.push_back(*pick);
    }
  }
  refreshReadouts();
}

void WavePlot::State::updateMeasurements() {
  measurements.erase(std::remove_if(measurements.begin(), measurements.end(), [this](const Measurement& item) {
                       return item.cursor && !cursor_time[*item.cursor];
                     }), measurements.end());
  for (auto& item : measurements) {
    if (item.cursor) {
      item.sample.setX(*cursor_time[*item.cursor]);
      const auto nearest =
          item.channel >= 0 ? NearestSample({channels[item.channel], item.run},
                                            item.sample.x(), true)
                            : std::nullopt;
      item.sample.setY(nearest ? nearest->y() : std::numeric_limits<double>::quiet_NaN());
    }
  }

  for (const Plot& plot : plots) {
    for (qsizetype cursor = 0; cursor < plot.markers.size(); ++cursor) {
      QString text = CursorName(cursor);
      for (qsizetype i = 0; i < measurements.size(); ++i) {
        if (measurements[i].cursor == cursor) {
          text += u" · %1"_s.arg(i + 1);
        }
      }
      auto label = plot.markers[cursor]->label();
      label.setText(text);
      plot.markers[cursor]->setLabel(label);
    }
    for (qsizetype i = 0; i < static_cast<qsizetype>(plot.measurement_markers.size()); ++i) {
      auto* marker = plot.measurement_markers[i];
      marker->hide();
      if (i >= measurements.size() || measurements[i].cursor) {
        continue;
      }
      const auto& item = measurements[i];
      const auto& channel = channels[item.channel];
      if (ChannelGroupKey(channel) == plot.group &&
          channel.discrete == plot.discrete) {
        marker->setValue(item.sample);
        marker->show();
      }
    }
  }

  measurement_readout->setVisible(!measurements.empty());
  if (measurements.size() < 2) {
    measurement_readout->setText(u"已选 1 个测量点，再双击样点或游标选择第 2 个。"_s);
    measurement_readout->setToolTip({});
    return;
  }
  const auto& first = measurements[0];
  const auto& second = measurements[1];
  QString text = u"1 → 2    Δt  %1"_s.arg(Format(second.sample.x() - first.sample.x(), u"s"_s, true));
  const bool comparable = first.channel >= 0 && second.channel >= 0 &&
                          std::isfinite(first.sample.y()) && std::isfinite(second.sample.y()) &&
                          channels[first.channel].unit == channels[second.channel].unit &&
                          channels[first.channel].discrete == channels[second.channel].discrete;
  if (comparable) {
    text += u"    Δy  %1"_s.arg(Format(second.sample.y() - first.sample.y(), channels[first.channel].unit, true));
  }
  if (measurements.size() == 3) {
    // 三个时刻按时间排序，首段为脉宽、首末点跨度为周期。
    std::array<double, 3> times{first.sample.x(), second.sample.x(), measurements[2].sample.x()};
    std::sort(times.begin(), times.end());
    const auto period = times[2] - times[0];
    text += period > 0 ? u"    占空比  %1%"_s.arg(100 * (times[1] - times[0]) / period, 0, 'g', 6)
                       : u"    占空比  —"_s;
  }
  measurement_readout->setText(text);
  QStringList descriptions;
  for (qsizetype i = 0; i < measurements.size(); ++i) {
    const auto& item = measurements[i];
    QString description = item.cursor ? u"游标 %1"_s.arg(CursorName(*item.cursor)) : u"样点"_s;
    if (item.channel >= 0) {
      const auto& channel = channels[item.channel];
      description += u" · %1 · %2"_s.arg(channel.name, showing_live ? u"示波"_s : RunName(item.run));
    }
    descriptions << u"%1  %2 · %3"_s.arg(i + 1).arg(description, Format(item.sample.x(), u"s"_s));
  }
  if (measurements.size() == 3) {
    descriptions << u"占空比按时间排序，以首段为脉宽、首末跨度为周期。"_s;
  }
  measurement_readout->setToolTip(descriptions.join(u'\n'));
}

void WavePlot::State::showCursorMenu(const Plot& plot, qsizetype cursor, const QPoint& global_position) {
  auto* menu = new QMenu(plot.widget);
  menu->setAttribute(Qt::WA_DeleteOnClose);
  menu->addSection(u"游标 %1"_s.arg(CursorName(cursor)));
  auto* edit = new QWidget(menu);
  auto* row = new QHBoxLayout(edit);
  row->setContentsMargins(8, 4, 8, 4);
  auto* time = new QDoubleSpinBox(edit);
  time->setAccessibleName(u"游标时间 (s)"_s);
  time->setDecimals(9);
  time->setRange(full_min, full_max);
  time->setSingleStep((view_max - view_min) / 100.0);
  time->setSuffix(u" s"_s);
  time->setValue(*cursor_time[cursor]);
  row->addWidget(time);
  auto* apply = new QPushButton(u"设置"_s, edit);
  row->addWidget(apply);
  auto* action = new QWidgetAction(menu);
  action->setDefaultWidget(edit);
  menu->addAction(action);
  QObject::connect(apply, &QPushButton::clicked, menu, [this, cursor, time, menu] {
    time->interpretText();
    cursor_time[cursor] = time->value();
    refreshReadouts();
    menu->close();
  });
  menu->addAction(u"移除游标"_s, menu, [this, cursor] { removeCursor(cursor); });
  menu->popup(global_position);
}

// 读数表按“通道 × 轮次”逐行排列。游标落在该轮记录时间范围外、或最近样点缺测时显示“—”，
// 不外推也不沿用相邻值；Δ 只在两个游标都有有效样点时计算。
void WavePlot::State::updateReadouts() {
  for (Plot& plot : plots) { syncCursorMarkers(plot); }
  updateMeasurements();
  const bool has_pair_cursor = cursor_time[A].has_value() || cursor_time[B].has_value();
  const bool has_cursor = has_pair_cursor || cursor_time.size() > 2;
  readouts->setVisible(!plots.empty() && has_pair_cursor);
  cursor_times->setVisible(!plots.empty() && has_pair_cursor);
  clear_cursors->setVisible(!plots.empty() && has_cursor);
  clear_cursors->setEnabled(has_cursor);
  if (!has_pair_cursor) {
    readouts->setRowCount(0);
    cursor_times->clear();
    return;
  }
  const QString missing = u"—"_s;
  const QString time_a = cursor_time[A] ? Format(*cursor_time[A], u"s"_s) : missing;
  const QString time_b = cursor_time[B] ? Format(*cursor_time[B], u"s"_s) : missing;
  const QString delta = cursor_time[A] && cursor_time[B]
                            ? Format(*cursor_time[B] - *cursor_time[A], u"s"_s, true) : missing;
  cursor_times->setText(u"A  %1     B  %2     Δt (B − A)  %3"_s.arg(time_a, time_b, delta));

  int row = 0;
  for (const WavePlotChannel& channel : channels) {
    for (Run run : {Baseline, Candidate}) {
      const SampleView samples(channel, run);
      if (samples.size() == 0) {
        continue;
      }
      if (row == readouts->rowCount()) {
        readouts->insertRow(row);
      }
      SetCell(readouts, row, 0, channel.name);
      SetCell(readouts, row, 1, showing_live ? u"示波"_s : RunName(run));
      std::array<std::optional<QPointF>, 2> points;
      for (Cursor cursor : {A, B}) {
        if (cursor_time[cursor]) {
          points[cursor] = NearestSample(samples, *cursor_time[cursor], true);
          if (points[cursor] && !std::isfinite(points[cursor]->y())) {
            points[cursor].reset();
          }
        }
        const auto& point = points[cursor];
        SetCell(readouts, row, 2 + cursor, point ? Format(point->y(), channel.unit) : missing,
                point ? u"样点时间 %1"_s.arg(Format(point->x(), u"s"_s)) : QString());
      }
      SetCell(readouts, row, 4, points[A] && points[B]
                                    ? Format(points[B]->y() - points[A]->y(), channel.unit, true) : missing);
      ++row;
    }
  }
  readouts->setRowCount(row);
  if (readout_col0_dirty && row > 0) {
    const QFontMetrics fm(readouts->font());
    int width = fm.horizontalAdvance(u"通道"_s) + 28;
    for (int r = 0; r < row; ++r) {
      if (const auto* cell = readouts->item(r, 0)) {
        width = std::max(width, fm.horizontalAdvance(cell->text()) + 28);
      }
    }
    readouts->setColumnWidth(0, std::max(72, width));
    readout_col0_dirty = false;
  }
  // 表格最多展开 4 行后改为内部滚动，避免通道多时挤占波形高度。
  const int shown_rows = std::clamp(readouts->rowCount(), 1, 4);
  readouts->setFixedHeight(
      readouts->horizontalHeader()->sizeHint().height() +
      shown_rows * readouts->verticalHeader()->defaultSectionSize() + 4);
}

bool WavePlot::eventFilter(QObject* watched, QEvent* event) {
  auto& state = *state_;
  if (state.live_running) { return QWidget::eventFilter(watched, event); }
  const auto plot = std::find_if(state.plots.cbegin(), state.plots.cend(), [watched](const State::Plot& group) {
    return group.widget->canvas() == watched || group.widget->axisWidget(QwtPlot::xBottom) == watched ||
           group.widget->axisWidget(QwtPlot::yLeft) == watched;
  });
  if (plot == state.plots.cend()) {
    return QWidget::eventFilter(watched, event);
  }
  if (event->type() == QEvent::Wheel) {
    auto* wheel = static_cast<QWheelEvent*>(event);
    if (wheel->angleDelta().y() == 0) {
      return QWidget::eventFilter(watched, event);
    }
    auto* chart = plot->widget;
    const auto* target = static_cast<QWidget*>(watched);
    const QPointF position = chart->canvas()->mapFrom(target, wheel->position());
    const bool scale_x = watched != chart->axisWidget(QwtPlot::yLeft);
    const bool scale_y = watched != chart->axisWidget(QwtPlot::xBottom);
    const double factor = std::pow(1.25, -wheel->angleDelta().y() / 120.0);
    if (scale_y) {
      const auto& range = chart->axisScaleDiv(QwtPlot::yLeft);
      const double anchor = chart->invTransform(QwtPlot::yLeft, position.y());
      const double minimum = anchor + (range.lowerBound() - anchor) * factor;
      const double maximum = anchor + (range.upperBound() - anchor) * factor;
      if (ValidAxisRange(minimum, maximum)) {
        chart->setAxisScale(QwtPlot::yLeft, minimum, maximum);
        const auto manual_range =
            state.manual_y_ranges.find({plot->group, plot->discrete});
        if (manual_range != state.manual_y_ranges.end()) { *manual_range = {minimum, maximum}; }
      }
    }
    if (scale_x) {
      const double anchor = chart->invTransform(QwtPlot::xBottom, position.x());
      state.setTimeRange(anchor + (state.view_min - anchor) * factor,
                         anchor + (state.view_max - anchor) * factor);
      if (state.time_range_changed) { state.time_range_changed(); }
    } else {
      chart->replot();
    }
    wheel->accept();
    return true;
  }
  if (event->type() == QEvent::MouseButtonDblClick) {
    const auto* mouse = static_cast<QMouseEvent*>(event);
    auto* x_axis = plot->widget->axisWidget(QwtPlot::xBottom);
    if (mouse->button() == Qt::LeftButton && watched == x_axis) {
      const qsizetype cursor = mouse->modifiers().testFlag(Qt::ShiftModifier) ? B
                              : !state.cursor_time[A] ? A
                              : !state.cursor_time[B] ? B : state.cursor_time.size();
      const auto position = plot->widget->canvas()->mapFromGlobal(x_axis->mapToGlobal(mouse->position()));
      state.placeCursor(cursor, *plot, plot->widget->invTransform(QwtPlot::xBottom, position.x()));
      return true;
    }
    if (mouse->button() == Qt::LeftButton && watched == plot->widget->canvas()) {
      const bool first_press_recorded = state.click_plot == plot->widget && state.click_timer.isValid() &&
          !state.click_timer.hasExpired(QApplication::doubleClickInterval()) &&
          (mouse->globalPosition() - state.click_position).manhattanLength() <= QApplication::startDragDistance();
      if (first_press_recorded) {
        state.cursor_time = state.click_cursors;
      }
      state.click_timer.invalidate();
      state.drag_button = Qt::NoButton;
      state.selectMeasurement(first_press_recorded ? state.click_pick : state.measurementAt(*plot, mouse->position()));
      return true;
    }
  }
  if (watched != plot->widget->canvas()) {
    return QWidget::eventFilter(watched, event);
  }
  if (event->type() == QEvent::ContextMenu) {
    const auto* menu = static_cast<QContextMenuEvent*>(event);
    const auto cursor = state.cursorAt(*plot, menu->pos().x());
    if (cursor) {
      state.showCursorMenu(*plot, *cursor, menu->globalPos());
      return true;
    }
  }
  if (event->type() == QEvent::MouseButtonPress) {
    auto* mouse = static_cast<QMouseEvent*>(event);
    if (mouse->button() == Qt::MiddleButton || mouse->button() == Qt::LeftButton) {
      state.drag_button = mouse->button();
      state.drag_origin = mouse->position().x();
      state.drag_view_min = state.view_min;
      state.drag_view_max = state.view_max;
      if (mouse->button() == Qt::LeftButton) {
        state.click_cursors = state.cursor_time;
        state.click_position = mouse->globalPosition();
        state.click_plot = plot->widget;
        state.click_pick = state.measurementAt(*plot, mouse->position());
        state.click_timer.start();
        // 保留 A/B 的单击规则，已有附加游标则可直接拖动。
        if (mouse->modifiers().testFlag(Qt::ShiftModifier)) {
          state.drag_cursor = B;
        } else if (state.click_pick && state.click_pick->cursor && *state.click_pick->cursor > B) {
          state.drag_cursor = *state.click_pick->cursor;
        } else {
          state.drag_cursor = state.cursor_time[A] && !state.cursor_time[B] ? B : A;
        }
        state.placeCursor(state.drag_cursor, *plot,
                          plot->widget->invTransform(QwtPlot::xBottom, state.drag_origin));
      }
      return true;
    }
  }
  if (event->type() == QEvent::MouseMove && state.drag_button != Qt::NoButton) {
    auto* mouse = static_cast<QMouseEvent*>(event);
    if (mouse->buttons().testFlag(state.drag_button)) {
      const double time = plot->widget->invTransform(QwtPlot::xBottom, mouse->position().x());
      if (state.drag_button == Qt::MiddleButton) {
        // 平移量按按下时的视图跨度换算：跨度/画布像素距离（pDist），
        // 使任意缩放级别下拖动的手感与视觉位移一致。
        const double span = state.drag_view_max - state.drag_view_min;
        const double shift = (state.drag_origin - mouse->position().x()) * span /
                             plot->widget->canvasMap(QwtPlot::xBottom).pDist();
        state.setTimeRange(state.drag_view_min + shift, state.drag_view_max + shift);
        if (state.time_range_changed) { state.time_range_changed(); }
      } else {
        if ((mouse->globalPosition() - state.click_position).manhattanLength() > QApplication::startDragDistance()) {
          state.click_timer.invalidate();
        }
        state.placeCursor(state.drag_cursor, *plot, time);
      }
      return true;
    }
  }
  if (event->type() == QEvent::MouseButtonRelease &&
      static_cast<QMouseEvent*>(event)->button() == state.drag_button) {
    state.drag_button = Qt::NoButton;
    return true;
  }
  return QWidget::eventFilter(watched, event);
}
