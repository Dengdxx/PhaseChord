/** @file wave_plot_test.cpp
 *  @brief 覆盖 WavePlot：按单位/离散性分图、共享时间轴、游标吸附与读数、缩放平移及通道替换。
 */

#include "wave/wave_plot.hpp"

#include <qwt_painter.h>
#include <qwt_plot.h>
#include <qwt_plot_canvas.h>
#include <qwt_plot_curve.h>
#include <qwt_scale_div.h>
#include <qwt_scale_draw.h>
#include <qwt_scale_map.h>
#include <qwt_scale_widget.h>
#include <qwt_text.h>

#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QDoubleSpinBox>
#include <QImage>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QTableWidget>
#include <QThread>
#include <QWheelEvent>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

#include "appearance/appearance.hpp"
#include "wave/wave_render.hpp"

using namespace Qt::StringLiterals;

namespace {
void Check(bool condition, const char* message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

void Mouse(QwtPlot* plot, QEvent::Type type, double time, Qt::MouseButton button,
           Qt::MouseButtons buttons, Qt::KeyboardModifiers modifiers = {}) {
  const QPointF position(plot->transform(QwtPlot::xBottom, time), plot->canvas()->height() / 2.0);
  QMouseEvent event(type, position, position, button, buttons, modifiers);
  QApplication::sendEvent(plot->canvas(), &event);
}

void Cursor(QwtPlot* plot, double time, bool b) {
  const auto modifiers = b ? Qt::ShiftModifier : Qt::NoModifier;
  Mouse(plot, QEvent::MouseButtonPress, time, Qt::LeftButton, Qt::LeftButton, modifiers);
  Mouse(plot, QEvent::MouseButtonRelease, time, Qt::LeftButton, Qt::NoButton, modifiers);
}

void Zoom(QwtPlot* plot, double anchor, int delta) {
  const QPointF position(plot->transform(QwtPlot::xBottom, anchor), plot->canvas()->height() / 2.0);
  QWheelEvent event(position, position, {}, QPoint(0, delta), Qt::NoButton, Qt::NoModifier,
                    Qt::NoScrollPhase, false);
  QApplication::sendEvent(plot->canvas(), &event);
}

QString Cell(QTableWidget* table, int row, int column) {
  Check(table->item(row, column), "Missing readout cell");
  return table->item(row, column)->text();
}

void CheckSharedRange(const QList<QwtPlot*>& plots) {
  const auto& first = plots.front()->axisScaleDiv(QwtPlot::xBottom);
  for (QwtPlot* plot : plots) {
    const auto& range = plot->axisScaleDiv(QwtPlot::xBottom);
    Check(std::abs(first.lowerBound() - range.lowerBound()) < 1e-10 &&
              std::abs(first.upperBound() - range.upperBound()) < 1e-10,
          "Time axes diverged");
  }
}

void CheckManualRanges() {
  WavePlot plot;
  Check(plot.rangeAxes().isEmpty(), "An empty time plot offered a manual range");
  WavePlotChannel current{u"电流"_s, u"A"_s, {{0, 0}, {1, 2}, {2, 4}}, {}};
  WavePlotChannel speed{u"转速"_s, u"turns/s"_s, {{0, 0}, {1, 10}, {2, 20}}, {}};
  plot.setChannels({current, speed});
  plot.restoreCursors({1, 2});

  auto axes = plot.rangeAxes();
  Check(axes.size() == 3 && axes[0].label == u"时间轴 (s)"_s && axes[0].minimum == 0 &&
            axes[0].maximum == 2 && axes[1].label == u"时域纵轴 (A)"_s,
        "The time editor did not expose a shared time range and per-group value ranges");
  int changes = 0;
  plot.setTimeRangeChanged([&] { ++changes; });
  const double largest = std::numeric_limits<double>::max();
  Check(!axes[0].apply(1, 1) && !axes[1].apply(2, 1) && !axes[0].apply(-largest, largest) &&
            changes == 0 && plot.visibleTimeRange() == std::make_pair(0.0, 2.0),
        "Invalid manual ranges changed the view");
  Check(axes[0].apply(-0.125, 0.375) && changes == 1 &&
            plot.visibleTimeRange() == std::make_pair(-0.125, 0.375) &&
            plot.cursorPositions() == QVector<double>{1, 2},
        "Setting an exact time range clamped its endpoints or changed the cursors");
  auto charts = plot.findChildren<QwtPlot*>();
  CheckSharedRange(charts);
  Check(charts.front()->axisTitle(QwtPlot::xBottom).text() == u"时间 (ms)"_s,
        "A subsecond manual time range did not switch the displayed unit");
  Check(axes[1].apply(-1.5, 3.75) && charts.back()->axisAutoScale(QwtPlot::yLeft),
        "Setting a manual value range affected another unit");

  // 隐藏后恢复通道仍沿用对应单位的手动纵轴；旧编辑项不能设置当前不存在的轴。
  plot.setChannels({speed}, false);
  Check(!axes[1].apply(-2, 2), "The editor applied a value range to a removed group");
  plot.setChannels({current, speed}, false);
  auto current_chart = plot.findChildren<QwtPlot*>().front();
  Check(current_chart->axisScaleDiv(QwtPlot::yLeft).lowerBound() == -1.5 &&
            current_chart->axisScaleDiv(QwtPlot::yLeft).upperBound() == 3.75 &&
            plot.visibleTimeRange() == std::make_pair(-0.125, 0.375),
        "Rebuilding channel groups lost manual ranges");

  plot.setLiveWindow({current, speed}, 0, 2, true);
  Check(!axes[0].apply(1, 2), "A stale time editor overrode live following");
  axes = plot.rangeAxes();
  Check(axes.size() == 2 && axes[0].label == u"时域纵轴 (A)"_s && axes[0].apply(-2, 2),
        "Live following did not allow setting a manual value range");
  current.baseline = {{1, 0}, {2, 20}, {3, 40}};
  plot.setLiveWindow({current, speed}, 1, 3, true);
  plot.resetTimeRange();
  current_chart = plot.findChildren<QwtPlot*>().front();
  Check(current_chart->axisScaleDiv(QwtPlot::yLeft).lowerBound() == -2 &&
            current_chart->axisScaleDiv(QwtPlot::yLeft).upperBound() == 2 &&
            plot.visibleTimeRange() == std::make_pair(1.0, 3.0),
        "A live sample refresh or time-window reset changed the manual value range");

  plot.resetView();
  Check(current_chart->axisAutoScale(QwtPlot::yLeft) &&
            current_chart->axisScaleDiv(QwtPlot::yLeft).upperBound() >= 40,
        "Automatic range did not clear the manual value range");
}

void CheckReadoutReuse() {
  WavePlot plot;
  WavePlotChannel channel{
      u"电流"_s, u"A"_s, {{0, 1}, {1, 2}, {2, 3}}, {{0, 4}, {1, 5}, {2, 6}}};
  plot.setChannels({channel});
  plot.restoreCursors({0, 1});
  auto* table = plot.findChild<QTableWidget*>();
  const QPersistentModelIndex baseline(table->model()->index(0, 2));
  const QPersistentModelIndex candidate(table->model()->index(1, 3));
  auto* item = table->item(0, 2);
  plot.restoreCursors({1, 2});
  Check(baseline.isValid() && candidate.isValid() && table->item(0, 2) == item,
        "Moving cursors rebuilt the readout rows or cells");
  Check(Cell(table, 0, 2) == u"2 A"_s && Cell(table, 1, 3) == u"6 A"_s &&
            table->item(0, 2)->toolTip().contains(u"1 s"_s),
        "Reused readout cells retained old values or sample times");
  channel.candidate.clear();
  channel.name = u"新通道"_s;
  plot.setChannels({channel}, false);
  Check(table->rowCount() == 1 && Cell(table, 0, 0) == u"新通道"_s &&
            Cell(table, 0, 4) == u"+1 A"_s,
        "Changing the channel/run definition retained stale readout rows");
  plot.restoreCursors({-1, 1});
  Check(Cell(table, 0, 2) == u"—"_s && Cell(table, 0, 4) == u"—"_s &&
            table->item(0, 2)->toolTip() == u"—"_s,
        "A missing reused readout retained a value or tooltip");
}

QImage DrawCurves(const QList<QwtPlotCurve*>& curves, double start, double stop,
                  QSize size = {320, 160}) {
  QImage image(size, QImage::Format_ARGB32_Premultiplied);
  image.fill(Qt::white);
  const QRectF canvas(image.rect());
  QwtScaleMap x;
  x.setScaleInterval(start, stop);
  x.setPaintInterval(canvas.left(), canvas.right());
  QwtScaleMap y;
  y.setScaleInterval(-2, 6);
  y.setPaintInterval(canvas.bottom(), canvas.top());
  QPainter painter(&image);
  painter.setRenderHint(QPainter::Antialiasing);
  for (const auto* curve : curves) {
    curve->drawSeries(&painter, x, y, canvas, 0, -1);
  }
  painter.end();
  return image;
}

class CountedTimeSeries : public QwtSeriesData<QPointF> {
 public:
  size_t size() const override { return 1000000; }
  QRectF boundingRect() const override { return {0, 0, 999999, 4}; }
  QPointF sample(size_t index) const override {
    ++reads;
    return {static_cast<double>(index), static_cast<double>(index % 5)};
  }

  mutable size_t reads = 0;
};

void CheckVisibleCurveRendering() {
  const QVector<QPointF> samples{{0, 0}, {1, 1}, {3, 2}, {3, 5}, {4, 3}, {7, 1},
                                 {7, 4}, {8, 2}, {9, 3}, {14, 0}, {30, 4}};
  WavePlot plot;
  WavePlotChannel signal{u"样点"_s, u"A"_s, {}, samples};
  const auto time_curve = [&plot] {
    const auto items = plot.findChild<QwtPlot*>()->itemList(QwtPlotItem::Rtti_PlotCurve);
    return static_cast<QwtPlotCurve*>(items.front());
  };
  QwtPlotCurve full_curve;
  full_curve.setPaintAttribute(QwtPlotCurve::FilterPoints, false);
  full_curve.setSamples(samples);
  for (bool discrete : {false, true}) {
    signal.discrete = discrete;
    plot.setChannels({signal});
    auto* curve = time_curve();
    full_curve.setPen(curve->pen());
    full_curve.setStyle(curve->style());
    full_curve.setCurveAttribute(QwtPlotCurve::Inverted, discrete);
    Check(DrawCurves({curve}, 3, 7) == DrawCurves({&full_curve}, 3, 7),
          "Curve clipping lost edge samples or altered repeated times");
    Check(DrawCurves({curve}, 1.4, 2.6) == DrawCurves({&full_curve}, 1.4, 2.6),
          "Curve clipping lost a segment crossing a window with no samples");
  }

  signal.candidate.clear();
  signal.discrete = false;
  signal.baseline = {{0, 0}, {1, 0}, {4, std::numeric_limits<double>::quiet_NaN()},
                     {4, 3}, {6, 3}, {10, 1}};
  plot.setLiveWindow({signal}, 0, 10, false);
  auto* live_curve = time_curve();
  QwtPlotCurve before_gap;
  QwtPlotCurve after_gap;
  before_gap.setPen(live_curve->pen());
  after_gap.setPen(live_curve->pen());
  before_gap.setSamples(signal.baseline.first(2));
  after_gap.setSamples(signal.baseline.mid(3));
  Check(DrawCurves({live_curve}, 2, 5) == DrawCurves({&before_gap, &after_gap}, 2, 5),
        "A shared gap timestamp connected live segments inside the window");

  // 用相同的合成百万点分别绘制完整序列和局部序列。读样次数比耗时更适合作为回归判据。
  live_curve->setData(new CountedTimeSeries);
  auto* queried = static_cast<const CountedTimeSeries*>(live_curve->data());
  full_curve.setCurveAttribute(QwtPlotCurve::Inverted, false);
  full_curve.setStyle(QwtPlotCurve::Lines);
  full_curve.setPen(live_curve->pen());
  full_curve.setData(new CountedTimeSeries);
  auto* full = static_cast<const CountedTimeSeries*>(full_curve.data());
  Check(DrawCurves({live_curve}, 500000, 500050) == DrawCurves({&full_curve}, 500000, 500050),
        "The million-point view changed the cropped waveform");
  Check(queried->reads < 256 && full->reads >= full->size(),
        "The narrow view mapped samples outside its interval");
}

void CheckDenseRasterRendering() {
  constexpr int last_sample = 4096;
  constexpr int spike_sample = 1024;
  QVector<QPointF> samples;
  samples.reserve(last_sample + 1);
  for (int i = 0; i <= last_sample; ++i) {
    samples.append({static_cast<double>(i), 0});
  }
  WavePlot plot;
  const auto plotted_curve = [&plot] {
    const auto items = plot.findChild<QwtPlot*>()->itemList(QwtPlotItem::Rtti_PlotCurve);
    return static_cast<QwtPlotCurve*>(items.front());
  };
  QwtPlotCurve reference;
  plot.setChannels({{u"密集波形"_s, u"A"_s, {}, samples}});
  auto* candidate = plotted_curve();
  // 同一条平线的虚线条纹应与只提交两个端点时相同。
  Check(candidate->pen().style() == Qt::DashLine, "The candidate must use a dashed pen");
  reference.setPen(candidate->pen());
  reference.setSamples(QVector<QPointF>{{0, 0}, {last_sample, 0}});
  Check(DrawCurves({candidate}, 0, last_sample) == DrawCurves({&reference}, 0, last_sample),
        "A dense flat candidate lost its visible dash pattern");

  // 前半段跨多个栅格批次，后半段的虚线仍须处于同一条连续路径的相位上。
  auto pulsed = samples;
  for (int i = 128; i <= 2048; i += 128) { pulsed[i].setY(4); }
  plot.setChannels({{u"密集波形"_s, u"A"_s, {}, pulsed}});
  reference.setSamples(pulsed);
  const bool split = QwtPainter::polylineSplitting();
  QwtPainter::setPolylineSplitting(false);
  const auto unsplit = DrawCurves({&reference}, 0, last_sample);
  QwtPainter::setPolylineSplitting(split);
  const auto batched = DrawCurves({plotted_curve()}, 0, last_sample);
  const QRect tail(190, 0, 120, batched.height());
  Check(batched.copy(tail) == unsplit.copy(tail), "The dash phase changed across raster batches");

  // 尖峰及其两侧的样点映射到同一像素列，必须保留原路折返。
  samples[spike_sample].setY(5);
  plot.setChannels({{u"密集波形"_s, u"A"_s, samples, {}}});
  auto* baseline = plotted_curve();
  reference.setPen(baseline->pen());
  reference.setSamples(QVector<QPointF>{{0, 0}, samples[spike_sample - 1], samples[spike_sample],
                                       samples[spike_sample + 1], {last_sample, 0}});
  Check(DrawCurves({baseline}, 0, last_sample) == DrawCurves({&reference}, 0, last_sample),
        "A one-sample spike disappeared from the dense raster curve");
  Check(baseline->dataSize() == static_cast<size_t>(samples.size()) &&
            baseline->sample(spike_sample) == samples[spike_sample],
        "Raster rendering changed the underlying samples");

  // 实时曲线的两段有效样点都走密集绘制路径，缺测区间仍保留断线。
  constexpr int after_gap = 2 * last_sample;
  constexpr int window_end = after_gap + last_sample;
  samples[spike_sample].setY(0);
  samples.append({after_gap, std::numeric_limits<double>::quiet_NaN()});
  for (int i = after_gap; i <= window_end; ++i) {
    samples.append({static_cast<double>(i), 2});
  }
  plot.setLiveWindow({{u"密集波形"_s, u"A"_s, samples, {}}}, 0, window_end, false);
  auto* live = plotted_curve();
  reference.setPen(live->pen());
  reference.setSamples(QVector<QPointF>{{0, 0}, {last_sample, 0}});
  QwtPlotCurve recovered;
  recovered.setPen(live->pen());
  recovered.setSamples(QVector<QPointF>{{after_gap, 2}, {window_end, 2}});
  Check(DrawCurves({live}, 0, window_end) == DrawCurves({&reference, &recovered}, 0, window_end),
        "Dense raster rendering connected live segments across a gap");
}

class IndexedLiveSeries final : public WaveLiveSeries {
 public:
  explicit IndexedLiveSeries(bool switching = false) : switching_(switching) {}

  int size() const override { return 900001; }
  QPointF sample(int index) const override {
    ++reads;
    const double time =
        index * 1.e-5 + (index >= 300000 ? 1. : 0.) +
        (switching_ && index >= 150000 && index < 300000 ? 0.5 : 0.);
    const double value = index == 123456 ? 5. : index == 123458 ? -1. : 0.;
    if (index >= 600000 && index <= 800000) {
      return {time,
              index == 700000 ? 3. : std::numeric_limits<double>::quiet_NaN()};
    }
    if (switching_ && index < 300000) {
      return {time,
              index < 150000 ? (index % 2 ? 3. : 5.) : (index % 2 ? -1. : 0.)};
    }
    return {time, value};
  }
  bool breakBefore(int index) const override { return index == 300000; }
  Extrema extrema(int first, int last) const override {
    if (switching_) {
      Extrema result;
      double low = std::numeric_limits<double>::infinity();
      double high = -low;
      for (int i = first; i <= last; ++i) {
        const double value = sample(i).y();
        result.hasGap |= breakBefore(i) || !std::isfinite(value);
        if (value < low) {
          low = value;
          result.minimum = i;
        }
        if (value > high) {
          high = value;
          result.maximum = i;
        }
      }
      return result;
    }
    const auto contains = [first, last](int i) {
      return first <= i && i <= last;
    };
    const int finite = first < 600000 || first > 800000 ? first
                       : last > 800000                  ? 800001
                       : contains(700000)               ? 700000
                                                        : -1;
    const int maximum = contains(123456)   ? 123456
                        : contains(700000) ? 700000
                                           : finite;
    return {contains(123458) ? 123458 : finite, maximum,
            contains(300000) || (first <= 800000 && last >= 600000)};
  }

  mutable int reads = 0;

 private:
  bool switching_;
};

bool HasInkAt(const QImage& image, double seconds, double value) {
  const int x = qRound(seconds * image.width() / 10);
  const int y = qRound((6 - value) * image.height() / 8);
  for (int py = y - 2; py <= y + 2; ++py) {
    for (int px = x - 2; px <= x + 2; ++px) {
      if (image.pixelColor(px, py) != QColor(Qt::white)) {
        return true;
      }
    }
  }
  return false;
}

void CheckIndexedLiveRendering() {
  WavePlot plot;
  const auto series = std::make_shared<IndexedLiveSeries>();
  WavePlotChannel channel{u"索引波形"_s, u"A"_s};
  channel.liveSeries = series;
  plot.setLiveWindow({channel}, 0, 10, true);
  auto* chart = plot.findChild<QwtPlot*>();
  auto* curve = static_cast<QwtPlotCurve*>(
      chart->itemList(QwtPlotItem::Rtti_PlotCurve).front());

  series->reads = 0;
  const auto image = DrawCurves({curve}, 0, 10);
  const auto inkAt = [&image](double seconds, double value) {
    return HasInkAt(image, seconds, value);
  };
  Check(inkAt(1.23456, 5) && inkAt(1.23458, -1),
        "Dense live rendering discarded an extremum");
  Check(!inkAt(3.5, 0), "Dense live rendering bridged a marked time gap");
  Check(!inkAt(7.5, 1.5) && inkAt(8, 3) && !inkAt(8.5, 1.5),
        "Dense live rendering bridged missing data or discarded an isolated "
        "point");
  Check(series->reads < 25000,
        "Dense drawing traversed the original live samples");
  Check(curve->dataSize() == static_cast<size_t>(series->size()) &&
            curve->sample(123456).y() == 5,
        "Dense rendering replaced original Qwt samples");

  plot.setLiveWindow({channel}, 0, 10, false);
  plot.restoreCursors({series->sample(123456).x(), series->sample(123458).x()});
  auto* table = plot.findChild<QTableWidget*>();
  Check(
      table && Cell(table, 0, 2) == u"5 A"_s && Cell(table, 0, 3) == u"-1 A"_s,
      "Paused live cursors measured reduced display geometry instead of "
      "original samples");
  plot.restoreCursors({3.5, 4.0});
  Check(Cell(table, 0, 2) == u"—"_s && Cell(table, 0, 3) == u"0 A"_s,
        "Paused live cursors must report missing data between runs and the "
        "exact value at the break time");

  channel.liveSeries = std::make_shared<IndexedLiveSeries>(true);
  plot.setLiveWindow({channel}, 0, 10, true);
  const auto switching = DrawCurves({curve}, 0, 10, {320, 640});
  Check(HasInkAt(switching, 0.5, 5) && HasInkAt(switching, 0.5, 3) &&
            HasInkAt(switching, 2.5, 0) && HasInkAt(switching, 2.5, -1),
        "Solid raster spans lost the switching envelope");
  Check(HasInkAt(switching, 1.75, 1.5),
        "Different solid raster spans lost their original diagonal join");
  Check(!HasInkAt(switching, 3.75, 0) && HasInkAt(switching, 8, 3) &&
            !HasInkAt(switching, 7.5, 1.5),
        "Solid raster spans crossed a gap or removed an isolated sample");
}

class SlowRasterFrame : public QwtPlotItem {
 public:
  void draw(QPainter*, const QwtScaleMap&, const QwtScaleMap&, const QRectF&) const override {
    if (reported_samples != 0) {
      bucket_width = waveRasterBucketWidth(plot()->canvas(), reported_samples);
    }
    if (delay_next) {
      delay_next = false;
      // 注入一次可测的慢绘制，避免测试依赖机器实际绘图性能。
      QThread::msleep(80);
    }
  }

  qsizetype reported_samples = 0;
  mutable int bucket_width = 0;
  mutable bool delay_next = false;
};

void CheckAdaptiveRasterDetail() {
  constexpr int last_sample = 32768;
  constexpr int peak_time = last_sample / 4;
  constexpr std::array<double, 7> cluster{0, 5, 1, 4, -1, 3, 0};
  QVector<QPointF> samples;
  samples.reserve(last_sample + 1);
  for (int i = 0; i <= last_sample; ++i) { samples.append({static_cast<double>(i), 0}); }
  for (qsizetype i = 0; i < static_cast<qsizetype>(cluster.size()); ++i) {
    samples[peak_time + i] = {peak_time, cluster[i]};
  }

  WavePlot plot;
  plot.resize(640, 480);
  plot.setChannels({{u"密集候选"_s, u"A"_s, {}, samples}});
  plot.show();
  QApplication::processEvents();
  auto* chart = plot.findChild<QwtPlot*>();
  auto* canvas = qobject_cast<QwtPlotCanvas*>(chart->canvas());
  Check(canvas, "Adaptive detail test requires the raster canvas");
  canvas->setPaintAttribute(QwtPlotCanvas::ImmediatePaint, true);
  chart->setAxisScale(QwtPlot::yLeft, -2, 6);
  auto* curve = static_cast<QwtPlotCurve*>(chart->itemList(QwtPlotItem::Rtti_PlotCurve).front());

  SlowRasterFrame load;
  load.attach(chart);
  const auto redraw = [&] {
    chart->replot();
    return canvas->grab().toImage();
  };
  const auto full = redraw();
  load.delay_next = true;
  chart->replot();
  Check(!load.delay_next, "No real raster paint happened during slow-frame injection");
  const auto reduced = redraw();
  Check(reduced != full, "A slow dense raster frame did not reduce the displayed curve");
  Check(curve->dataSize() == static_cast<size_t>(samples.size()) &&
            curve->sample(peak_time + 2) == samples[peak_time + 2],
        "Reducing raster detail changed a source sample");

  // 同一列仍使用首尾与峰谷。虚线也受折返路径长度影响，可用于比较实际绘制。
  QwtPlotCurve reference;
  reference.setItemAttribute(QwtPlotItem::Legend, false);
  reference.setRenderHint(QwtPlotItem::RenderAntialiased);
  reference.setPen(curve->pen());
  reference.setSamples(QVector<QPointF>{{0, 0}, {peak_time, 0}, {peak_time, 5},
                                       {peak_time, -1}, {peak_time, 0}, {last_sample, 0}});
  curve->hide();
  reference.attach(chart);
  Check(reduced == redraw(), "Reduced raster curve did not retain the first, last, and extreme points");
  reference.detach();
  curve->show();

  // 模拟同一画布上的另一条密集曲线，记录实际慢帧选用的分桶宽度。
  load.reported_samples = samples.size();
  for (const int expected : {1, 2, 4, 8, 8}) {
    load.delay_next = true;
    chart->replot();
    Check(!load.delay_next && load.bucket_width == expected,
          "Sustained slow raster frames did not select or cap the detail tier");
  }
  load.reported_samples = 0;

  // 缩小到稀疏时窗，即使这一帧很慢，再拉宽时也应先恢复完整绘制。
  chart->setAxisScale(QwtPlot::xBottom, 0, last_sample / 8);
  load.delay_next = true;
  chart->replot();
  Check(!load.delay_next, "Sparse slow-frame injection did not run");
  chart->setAxisScale(QwtPlot::xBottom, 0, last_sample);
  Check(full == redraw(), "A slow sparse view left raster reduction enabled when widening again");
}

void DoubleClick(QWidget* target, const QPointF& position) {
  const QPointF global = target->mapToGlobal(position);
  for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease,
                         QEvent::MouseButtonDblClick, QEvent::MouseButtonRelease}) {
    const auto buttons = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
    QMouseEvent event(type, position, global, Qt::LeftButton, buttons, Qt::NoModifier);
    QApplication::sendEvent(target, &event);
  }
}

void CheckMeasurements() {
  WavePlot plot;
  plot.resize(900, 680);
  plot.setChannels({{u"测试角度"_s, u"rad"_s, {{0, 0}, {1, 2}, {2, 4}, {4, 1}}, {}}});
  plot.show();
  QApplication::processEvents();
  auto* chart = plot.findChild<QwtPlot*>();
  auto* result = plot.findChild<QLabel*>(u"waveMeasurementReadout"_s);
  auto* table = plot.findChild<QTableWidget*>();
  auto* canvas = chart->canvas();
  const auto point_position = [chart](double time, double value) {
    return QPointF(chart->transform(QwtPlot::xBottom, time), chart->transform(QwtPlot::yLeft, value));
  };

  DoubleClick(canvas, point_position(1, 2));
  QApplication::processEvents();
  Check(!result->isHidden() && result->text().contains(u"已选 1 个"_s) && table->isHidden(),
        "Double click must pick a sample without moving a cursor");
  DoubleClick(canvas, point_position(2, 4));
  QApplication::processEvents();
  Check(result->text().contains(u"+1 s"_s) && result->text().contains(u"+2 rad"_s),
        "Sample-to-sample delta was incorrect");
  DoubleClick(canvas, point_position(4, 1));
  QApplication::processEvents();
  Check(result->text().contains(u"33.3333%"_s), "Duty cycle must use the interval between three picked times");
  const QPointF blank(chart->transform(QwtPlot::xBottom, 1.5), 1);
  DoubleClick(canvas, blank);
  Check(result->isHidden(), "Double click away from samples must clear measurement selections");

  auto* axis = chart->axisWidget(QwtPlot::xBottom);
  const QPointF cursor_position = axis->mapFromGlobal(canvas->mapToGlobal(point_position(2, 4)));
  DoubleClick(axis, {cursor_position.x(), 3});
  QApplication::processEvents();
  Check(!table->isHidden() && Cell(table, 0, 2) == u"4 rad"_s, "Axis double click did not place cursor A");

  DoubleClick(canvas, point_position(1, 2));
  QApplication::processEvents();
  DoubleClick(canvas, point_position(2, 4));
  Check(result->text().contains(u"+1 s"_s) && result->text().contains(u"+2 rad"_s),
        "Point-to-cursor measurement was incorrect");

  const QPoint right_click = point_position(2, 4).toPoint();
  QContextMenuEvent menu_event(QContextMenuEvent::Mouse, right_click, canvas->mapToGlobal(right_click));
  QApplication::sendEvent(canvas, &menu_event);
  auto* menu = plot.findChild<QMenu*>();
  Check(menu, "Right-clicking a cursor did not expose cursor controls");
  auto* time = menu->findChild<QDoubleSpinBox*>();
  auto* apply = menu->findChild<QPushButton*>();
  Check(time && apply, "The cursor menu must provide exact time entry");
  time->setValue(2.5);
  apply->click();
  QApplication::processEvents();
  Check(result->text().contains(u"+1.5 s"_s), "Changing cursor time must refresh the selected measurement");

  const auto add_cursor = [axis, canvas, &point_position](double seconds) {
    const auto position = axis->mapFromGlobal(canvas->mapToGlobal(point_position(seconds, 1)));
    DoubleClick(axis, {position.x(), 3});
    QApplication::processEvents();
  };
  const double unset = std::numeric_limits<double>::quiet_NaN();
  plot.restoreCursors({unset, 1.0});
  Check(std::isnan(plot.cursorPositions()[0]) && plot.cursorPositions()[1] == 1.0,
        "Restoring cursor positions must preserve missing A and placed B");
  add_cursor(0);
  add_cursor(2);
  add_cursor(4);
  Check(plot.cursorPositions() == QVector<double>{0.0, 1.0, 2.0, 4.0},
        "Double-clicking the axis must add more than two cursors");
  DoubleClick(canvas, point_position(1, 2));
  DoubleClick(canvas, point_position(2, 4));
  DoubleClick(canvas, point_position(4, 1));
  Check(result->text().contains(u"+2 rad"_s) && result->text().contains(u"33.3333%"_s),
        "Additional cursors must participate in amplitude and duty-cycle measurements");

  const QPoint remove_click = point_position(2, 4).toPoint();
  QContextMenuEvent remove_event(QContextMenuEvent::Mouse, remove_click, canvas->mapToGlobal(remove_click));
  QApplication::sendEvent(canvas, &remove_event);
  const auto menus = plot.findChildren<QMenu*>();
  menu = menus.empty() ? nullptr : menus.back();
  Check(menu && menu->actions().back()->text() == u"移除游标"_s, "Additional cursor could not be edited");
  menu->actions().back()->trigger();
  menu->close();
  QApplication::processEvents();
  Check(plot.cursorPositions() == QVector<double>{0.0, 1.0, 4.0} && result->text().contains(u"+3 s"_s),
        "Removing one cursor must retain other cursors and their measurements");
  const auto saved = plot.cursorPositions();
  plot.setChannels({{u"测试角度"_s, u"rad"_s, {{0, 0}, {1, 2}, {2, 4}, {4, 1}}, {}}});
  plot.restoreCursors(saved);
  Check(plot.cursorPositions() == saved && !table->isHidden() && result->isHidden(),
        "Restoring saved cursors must restore the A/B table and clear transient measurements");
}
}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  try {
    CheckReadoutReuse();
    const double missing = std::numeric_limits<double>::quiet_NaN();
    WavePlot plot;
    plot.resize(1000, 900);
    // 电流的候选数据从 1 s 起步、2–3 s 缺测；限幅为离散量，应单独成图。
    WavePlotChannel current{u"电流"_s, u"A"_s,
                            {{0, 0}, {1, 2}, {2, 4}, {3, 6}, {4, 8}},
                            {{1, 10}, {2, missing}, {3, missing}, {3, 14}}, false};
    WavePlotChannel speed{u"速度"_s, u"turns/s"_s,
                          {{0, 0}, {1, 10}, {2, 20}, {3, 30}, {4, 40}}, {}, false};
    WavePlotChannel limited{u"限幅"_s, u""_s,
                            {{0, 0}, {1, 1}, {2, 0}, {3, 1}, {4, 0}}, {}, true};
    plot.setChannels({current, speed, limited});
    plot.show();
    app.processEvents();
    auto plots = plot.findChildren<QwtPlot*>();
    // 三种单位/离散性必须分成三张图；未放游标时测量表折叠。
    Check(plots.size() == 3, "Units/discrete signals must use separate plots");
    auto* table = plot.findChild<QTableWidget*>();
    Check(table && table->isHidden() && table->rowCount() == 0,
          "Unset cursors must leave the measurement table empty and collapsed");
    auto* clear = plot.findChild<QPushButton*>(u"clearWaveCursors"_s);
    auto* scroll = plot.findChild<QScrollArea*>(u"wavePlotScroll"_s);
    Check(clear && !clear->isEnabled() && scroll, "Compact cursor controls are missing");
    plot.resize(1000, 600);
    app.processEvents();
    // 窗口变矮时多图可滚动，且每张画布不低到无法读数。
    Check(scroll->verticalScrollBar()->maximum() > 0, "Multiple units must be scrollable at short heights");
    for (QwtPlot* chart : plots) {
      Check(chart->canvas()->height() >= 170, "A unit plot canvas was compressed below readable height");
    }
    const int collapsed_height = scroll->height();
    scroll->ensureWidgetVisible(plots.back()->canvas());
    app.processEvents();
    // 最后一个单位图必须能滚动到，游标点击目标才可达。
    Check(scroll->viewport()->rect().contains(plots.back()->canvas()->mapTo(
              scroll->viewport(), plots.back()->canvas()->rect().center())),
          "Last unit plot cursor target must be reachable by scrolling");

    Cursor(plots.back(), 0.03, false);
    app.processEvents();
    // 放置 A 游标后显示读数表并腾出图表空间。
    Check(!table->isHidden() && table->rowCount() == 4 && clear->isEnabled(),
          "First cursor must expose per-run measurements and clear action");
    Check(scroll->height() < collapsed_height, "Collapsed readout failed to return space to charts");
    scroll->ensureWidgetVisible(plots.back()->canvas());
    app.processEvents();
    Cursor(plots.back(), 3.02, false);
    scroll->verticalScrollBar()->setValue(0);
    app.processEvents();
    Check(Cell(table, 0, 2) == u"0 A"_s && Cell(table, 0, 3) == u"6 A"_s &&
              Cell(table, 0, 4) == u"+6 A"_s, "Cursor snap or signed amplitude is incorrect");
    // A=0.03 s 吸附到 0 A；候选从 1 s 才开始，B=3.02 s 取最后样点 14 A，A 在候选范围外显示“—”。
    Check(Cell(table, 1, 2) == u"—"_s && Cell(table, 1, 3) == u"14 A"_s &&
              Cell(table, 1, 4) == u"—"_s, "Candidate data was fabricated outside its time range");
    Check(Cell(table, 2, 2) == u"0 turns/s"_s && Cell(table, 2, 3) == u"30 turns/s"_s,
          "Cursor time did not propagate to another unit");
    bool correct_delta_time = false;
    for (QLabel* label : plot.findChildren<QLabel*>()) {
      correct_delta_time |= label->text().contains(u"Δt (B − A)  +3 s"_s);
    }
    Check(correct_delta_time, "Signed cursor time difference is incorrect");

    Cursor(plots[0], 2.01, false);
    Check(Cell(table, 1, 2) == u"—"_s, "Missing candidate value became a number");
    Cursor(plots[0], 3.01, false);
    Cursor(plots[0], 1.01, true);
    // 反向放置游标时差值保留符号；候选单元格 tooltip 报告其实际样点时刻。
    Check(Cell(table, 0, 4) == u"-4 A"_s && Cell(table, 1, 4) == u"-4 A"_s,
          "Reverse cursors must retain signed differences");
    Check(table->item(1, 2)->toolTip().contains(u"3 s"_s),
          "Candidate cursor must report its actual sample time");

    // 单个图元保留缺测标记，两侧的孤立样点仍应分别可见。
    QList<QwtPlotCurve*> candidate_curves;
    for (QwtPlotItem* item : plots[0]->itemList(QwtPlotItem::Rtti_PlotCurve)) {
      auto* curve = static_cast<QwtPlotCurve*>(item);
      if (curve->title().text().contains(u"候选"_s)) {
        candidate_curves.push_back(curve);
      }
    }
    Check(candidate_curves.size() == 1,
          "Missing data must not create additional plot items");
    const auto* candidate_curve = candidate_curves.front();
    Check(candidate_curve->dataSize() == current.candidate.size() &&
              std::isnan(candidate_curve->sample(1).y()) &&
              std::isnan(candidate_curve->sample(2).y()),
          "The candidate curve lost sample or gap markers");
    QwtPlotCurve first_sample;
    QwtPlotCurve last_sample;
    for (auto* curve : {&first_sample, &last_sample}) {
      curve->setStyle(QwtPlotCurve::Dots);
      curve->setPen(candidate_curve->pen());
    }
    first_sample.setSamples(current.candidate.first(1));
    last_sample.setSamples(current.candidate.last(1));
    Check(DrawCurves(candidate_curves, 0, 4) ==
              DrawCurves({&first_sample, &last_sample}, 0, 4),
          "Missing-data curve must draw isolated samples without connecting "
          "them");
    // 有候选时基线图例只写通道名，不混用“基准”旧称。
    for (QwtPlotItem* item : plots[0]->itemList(QwtPlotItem::Rtti_PlotCurve)) {
      Check(!item->title().text().contains(u"基准"_s), "Plot legend must use consistent baseline terminology");
    }

    Zoom(plots[0], 2, 120);
    // 滚轮缩放与中键拖动必须同步所有分图的时间轴。
    CheckSharedRange(plots);
    const double zoom_min = plots[0]->axisScaleDiv(QwtPlot::xBottom).lowerBound();
    const double zoom_max = plots[0]->axisScaleDiv(QwtPlot::xBottom).upperBound();
    Check(zoom_min > 0 && zoom_max < 4, "Wheel failed to zoom time axis");
    Mouse(plots[0], QEvent::MouseButtonPress, 2, Qt::MiddleButton, Qt::MiddleButton);
    Mouse(plots[0], QEvent::MouseMove, 1.9, Qt::NoButton, Qt::MiddleButton);
    Mouse(plots[0], QEvent::MouseButtonRelease, 1.9, Qt::MiddleButton, Qt::NoButton);
    CheckSharedRange(plots);
    Check(plots[0]->axisScaleDiv(QwtPlot::xBottom).lowerBound() > zoom_min,
          "Middle drag failed to pan time axis");
    plot.resetView();
    CheckSharedRange(plots);
    // 复位视图回到完整范围，而不是上一次缩放窗口。
    Check(plots[0]->axisScaleDiv(QwtPlot::xBottom).lowerBound() == 0 &&
              plots[0]->axisScaleDiv(QwtPlot::xBottom).upperBound() == 4,
          "Reset failed to restore full range");

    Zoom(plots[0], 2, 120);
    const QPointer<QwtPlot> first_chart = plots[0];
    const auto default_canvas = first_chart->canvasBackground();
    const auto default_title_color = first_chart->axisTitle(QwtPlot::xBottom).color();
    const auto curve_items = first_chart->itemList(QwtPlotItem::Rtti_PlotCurve);
    auto* first_curve = static_cast<QwtPlotCurve*>(curve_items.front());
    const auto default_pen = first_curve->pen();
    const auto before_theme = first_chart->axisScaleDiv(QwtPlot::xBottom);
    AppearanceOverrides dark_colors;
    dark_colors.surface = QColor("#282f3a");
    dark_colors.text = QColor("#eef0f2");
    const AppearanceTheme dark(dark_colors);
    plot.setAppearance(dark);
    // 切换颜色时保留分图及其曲线、缩放和读数，随后缩放也继续使用当前颜色。
    Check(first_chart && first_chart->itemList(QwtPlotItem::Rtti_PlotCurve) == curve_items,
          "Applying colors recreated the chart or its curves");
    Check(first_chart->axisScaleDiv(QwtPlot::xBottom) == before_theme && Cell(table, 0, 4) == u"-4 A"_s,
          "Applying colors changed the visible range or cursor measurements");
    Check(first_chart->canvasBackground().color() == dark.plotCanvas() &&
              first_chart->canvasBackground() != default_canvas &&
              first_curve->pen().color() != default_pen.color() && first_curve->pen().style() == default_pen.style(),
          "Applying colors did not update the canvas and pen without changing its pattern");
    const auto dark_title_color = first_chart->axisTitle(QwtPlot::xBottom).color();
    Zoom(first_chart, 2, 120);
    Check(dark_title_color != default_title_color && first_chart->axisTitle(QwtPlot::xBottom).color() == dark_title_color,
          "Zoom restored the old axis title color");

    const auto retained_min = plots[0]->axisScaleDiv(QwtPlot::xBottom).lowerBound();
    plot.setChannels({speed}, false);
    plots = plot.findChildren<QwtPlot*>();
    // 只换通道（reset_view=false）保留缩放窗口和游标时刻，读数按新通道重算。
    Check(plots.size() == 1 && table->rowCount() == 1, "Channel selection left stale plots/readouts");
    Check(std::abs(plots[0]->axisScaleDiv(QwtPlot::xBottom).lowerBound() - retained_min) < 1e-10,
          "Channel selection lost the time window");
    Check(Cell(table, 0, 4) == u"-20 turns/s"_s, "Channel selection lost cursor times");
    Check(plots[0]->canvasBackground().color() == dark.plotCanvas(), "New chart ignored the current theme");
    plot.setAppearance(AppearanceTheme{});
    Check(plots[0]->canvasBackground() == default_canvas &&
              plots[0]->axisTitle(QwtPlot::xBottom).color() == default_title_color,
          "Restoring defaults left custom plot colors behind");
    clear->click();
    app.processEvents();
    Check(table->isHidden() && !clear->isEnabled(), "Clear must return to compact cursor presentation");

    current.candidate = {{1.2, 10}, {2.8, 14}};
    plot.setChannels({current});
    plots = plot.findChildren<QwtPlot*>();
    app.processEvents();
    Cursor(plots[0], 2.81, false);
    Cursor(plots[0], 1.21, true);
    // 游标 A=2.81 s 在基线与候选中分别吸附到 3 s 和 2.8 s。
    Check(Cell(table, 1, 2) == u"14 A"_s && Cell(table, 1, 3) == u"10 A"_s,
          "Cursor failed to snap to a candidate sample with a different time grid");
    Check(table->item(1, 2)->toolTip().contains(u"2.8 s"_s) &&
              table->item(0, 2)->toolTip().contains(u"3 s"_s),
          "Each record must use its real sample time");
    WavePlotChannel short_record{u"短记录"_s, u"A"_s, {{0, 0}, {0.05, 2}, {0.1, 4}}, {}, false};
    plot.setChannels({short_record});
    plots = plot.findChildren<QwtPlot*>();
    app.processEvents();
    // 跨度小于 1 s 时刻度与轴标题切换到 ms，但内部坐标与游标仍按秒。
    Check(plots[0]->axisTitle(QwtPlot::xBottom).text() == u"时间 (ms)"_s &&
              plots[0]->axisScaleDraw(QwtPlot::xBottom)->label(0.05).text() == u"50"_s,
          "Subsecond time labels and axis title must both use milliseconds");
    Cursor(plots[0], 0.049, false);
    Cursor(plots[0], 0.099, false);
    Check(Cell(table, 0, 2) == u"2 A"_s && Cell(table, 0, 3) == u"4 A"_s,
          "Millisecond display changed cursor time coordinates");

    const auto automatic_y = plots[0]->axisScaleDraw(QwtPlot::yLeft)->label(2).text();
    plot.setPlotFormat(3.25, 2, 1);
    const auto plot_curves = plots[0]->itemList(QwtPlotItem::Rtti_PlotCurve);
    Check(static_cast<QwtPlotCurve*>(plot_curves.front())->pen().widthF() == 3.25 &&
              plots[0]->axisScaleDraw(QwtPlot::xBottom)->label(0.05).text() == u"50.00"_s &&
              plots[0]->axisScaleDraw(QwtPlot::yLeft)->label(2).text() == u"2.0"_s &&
              Cell(table, 0, 2) == u"2 A"_s,
          "Line width and fixed digits must update the current plot without altering measurements");
    plot.setChannels({current});
    plots = plot.findChildren<QwtPlot*>();
    const auto updated_curves = plots[0]->itemList(QwtPlotItem::Rtti_PlotCurve);
    Check(static_cast<QwtPlotCurve*>(updated_curves.back())->pen().widthF() == 3.25 &&
              static_cast<QwtPlotCurve*>(updated_curves.back())->pen().style() == Qt::DashLine &&
              plots[0]->axisScaleDraw(QwtPlot::xBottom)->label(2).text() == u"2.00"_s &&
              plots[0]->axisScaleDraw(QwtPlot::yLeft)->label(2).text() == u"2.0"_s,
          "New time plots must retain the format, units, and candidate line pattern");
    plot.setPlotFormat(1.6, -1, -1);
    Check(plots[0]->axisScaleDraw(QwtPlot::xBottom)->label(2).text() == u"2"_s &&
              plots[0]->axisScaleDraw(QwtPlot::yLeft)->label(2).text() == automatic_y &&
              static_cast<QwtPlotCurve*>(updated_curves.back())->pen().widthF() == 1.6,
          "Returning to the default plot format must restore automatic tick text");
    plot.setChannels({});
    Check(plot.findChildren<QwtPlot*>().empty() && table->isHidden(), "Empty channel selection failed");
    CheckManualRanges();
    CheckMeasurements();
    CheckVisibleCurveRendering();
    CheckDenseRasterRendering();
    CheckIndexedLiveRendering();
    CheckAdaptiveRasterDetail();

    // trackGroup
    // 允许相同物理单位的误差通道独立分图、保持各自纵轴量程且共享时间轴。
    {
      WavePlot groupedPlot;
      WavePlotChannel posCh{
          u"实测位置"_s, u"rev"_s, {{0, 0}, {1, 2}, {2, 4}}, {}};
      WavePlotChannel errCh{u"位置误差"_s,
                            u"rev"_s,
                            {{0, 0}, {1, -0.05}, {2, 0.04}},
                            {},
                            false,
                            5,
                            false,
                            {},
                            u"error"_s};
      groupedPlot.setLiveWindow({posCh, errCh}, 0, 2, false);
      const auto groupPlots = groupedPlot.findChildren<QwtPlot*>();
      const auto groupAxes = groupedPlot.rangeAxes();
      Check(groupPlots.size() == 2,
            "Distinct trackGroup must create separate subplots for identical "
            "units");
      CheckSharedRange(groupPlots);
      Check(groupAxes.size() == 3 &&
                groupAxes[1].label == u"时域纵轴 (rev)"_s &&
                groupAxes[2].label == u"时域纵轴 (误差 rev)"_s,
            "Distinct trackGroup axes must retain distinct range entries");
      Check(groupAxes[1].apply(-1.0, 5.0) && groupAxes[2].apply(-0.1, 0.1),
            "Setting independent y ranges for same-unit trackGroups must "
            "succeed");
      Check(groupPlots[0]->axisScaleDiv(QwtPlot::yLeft).upperBound() == 5.0 &&
                groupPlots[1]->axisScaleDiv(QwtPlot::yLeft).upperBound() == 0.1,
            "Independent trackGroups must preserve distinct vertical scales");
    }

    std::cout << "wave_plot_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
