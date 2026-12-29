/** @file wave_plot_test.cpp
 *  @brief 覆盖
 * WavePlotController：按单位/离散性分图、共享时间轴、游标吸附与读数、缩放平移及通道替换。
 */

#include <QColor>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QPen>
#include <QPointF>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickView>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSize>
#include <QUrl>
#include <QtMath>
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>

#include "appearance/appearance.hpp"
#include "appearance/appearance_model.hpp"
#include "wave/gpu_wave_plot_item.hpp"
#include "wave/wave_math.hpp"

using namespace Qt::StringLiterals;

namespace {

void Check(bool condition, const char* message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

void PlaceCursor(WavePlotController& plot, int track_index, double time, bool b,
                 QSizeF size = {640.0, 200.0}) {
  const auto range = plot.visibleTimeRange();
  const double px =
      (time - range.first) / (range.second - range.first) * size.width();
  if (b) {
    plot.handleTrackMoveCursor(track_index, 1, px, size.width());
  } else {
    int slot = -1;
    plot.handleTrackPress(track_index, px, size.width(), false, slot);
  }
}

void DoubleClickTrack(WavePlotController& plot, int track_index, double time,
                      double value, QSizeF size = {640.0, 200.0}) {
  const auto x_range = plot.visibleTimeRange();
  const auto y_range = plot.trackYRange(track_index);
  const double px =
      (time - x_range.first) / (x_range.second - x_range.first) * size.width();
  const double py = (y_range.second - value) /
                    (y_range.second - y_range.first) * size.height();
  plot.handleTrackDoubleClick(track_index, px, py, size.width(), size.height(),
                              {}, false);
}

void DoubleClickAxis(WavePlotController& plot, double time,
                     QSizeF size = {640.0, 200.0}) {
  const auto x_range = plot.visibleTimeRange();
  const double px =
      (time - x_range.first) / (x_range.second - x_range.first) * size.width();
  plot.handleXAxisDoubleClick(px, size.width(), false);
}

void Zoom(WavePlotController& plot, double anchor_t, int steps) {
  const auto x_range = plot.visibleTimeRange();
  const double xr =
      (anchor_t - x_range.first) / (x_range.second - x_range.first);
  const double factor = std::pow(1.25, -steps);
  plot.zoomTrack(0, xr, 0.5, factor, true, false);
}

bool HasTickLabel(const QVariantList& ticks, const QString& expected) {
  for (const auto& v : ticks) {
    if (v.toMap().value(u"label"_s).toString() == expected) {
      return true;
    }
  }
  return false;
}

QVariantMap ReadoutRow(const WavePlotController& plot, int row) {
  const auto rows = plot.readouts();
  Check(row >= 0 && row < rows.size(), "Missing readout row");
  return rows[row].toMap();
}

QImage RenderCurvesOnly(const QSize& size, const wave_gpu::PlotDrawList& list) {
  QImage image(size, QImage::Format_ARGB32_Premultiplied);
  image.fill(Qt::white);
  QPainter painter(&image);
  painter.setRenderHint(QPainter::Antialiasing, false);
  for (const auto& poly : list.polylines) {
    QPen pen(Qt::black, poly.width);
    pen.setStyle(poly.dashed ? Qt::DashLine : Qt::SolidLine);
    painter.setPen(pen);
    painter.drawPolyline(poly.points.constData(),
                         static_cast<int>(poly.points.size()));
  }
  for (const auto& dot : list.dots) {
    painter.setPen(Qt::NoPen);
    painter.setBrush(Qt::black);
    painter.drawEllipse(dot.center, dot.radius, dot.radius);
  }
  painter.end();
  return image;
}

bool HasInkAt(const QImage& image, double seconds, double value) {
  const int x = qRound(seconds * image.width() / 10.0);
  const int y = qRound((6.0 - value) * image.height() / 8.0);
  for (int py = y - 2; py <= y + 2; ++py) {
    for (int px = x - 2; px <= x + 2; ++px) {
      if (px >= 0 && px < image.width() && py >= 0 && py < image.height() &&
          image.pixelColor(px, py) != QColor(Qt::white)) {
        return true;
      }
    }
  }
  return false;
}

void CheckManualRanges() {
  WavePlotController plot;
  Check(plot.rangeAxes().isEmpty(),
        "An empty time plot offered a manual range");
  WavePlotChannel current{u"电流"_s, u"A"_s, {{0, 0}, {1, 2}, {2, 4}}, {}};
  WavePlotChannel speed{
      u"转速"_s, u"turns/s"_s, {{0, 0}, {1, 10}, {2, 20}}, {}};
  plot.setChannels({current, speed});
  plot.restoreCursors({1, 2});

  auto axes = plot.rangeAxes();
  Check(axes.size() == 3 && axes[0].label == u"时间轴 (s)"_s &&
            axes[0].minimum == 0.0 && axes[0].maximum == 2.0 &&
            axes[1].label == u"时域纵轴 (A)"_s,
        "The time editor did not expose a shared time range and per-group "
        "value ranges");
  int changes = 0;
  plot.setTimeRangeChanged([&] { ++changes; });
  const double largest = std::numeric_limits<double>::max();
  Check(!axes[0].apply(1, 1) && !axes[1].apply(2, 1) &&
            !axes[0].apply(-largest, largest) && changes == 0 &&
            plot.visibleTimeRange() == std::make_pair(0.0, 2.0),
        "Invalid manual ranges changed the view");
  Check(axes[0].apply(-0.125, 0.375) && changes == 1 &&
            plot.visibleTimeRange() == std::make_pair(-0.125, 0.375) &&
            plot.cursorPositions() == QVector<double>{1, 2},
        "Setting an exact time range clamped its endpoints or changed the "
        "cursors");
  Check(plot.xUnitTitle() == u"时间 (ms)"_s && plot.useMilliseconds(),
        "A subsecond manual time range did not switch the displayed unit");
  Check(axes[1].apply(-1.5, 3.75) && plot.trackHasManualYRange(0) &&
            !plot.trackHasManualYRange(1),
        "Setting a manual value range affected another unit");

  // 隐藏后恢复通道仍沿用对应单位的手动纵轴；旧编辑项不能设置当前不存在的轴。
  plot.setChannels({speed}, false);
  Check(!axes[1].apply(-2, 2),
        "The editor applied a value range to a removed group");
  plot.setChannels({current, speed}, false);
  Check(plot.trackYRange(0) == std::make_pair(-1.5, 3.75) &&
            plot.visibleTimeRange() == std::make_pair(-0.125, 0.375),
        "Rebuilding channel groups lost manual ranges");

  plot.setLiveWindow({current, speed}, 0, 2, true);
  Check(!axes[0].apply(1, 2), "A stale time editor overrode live following");
  axes = plot.rangeAxes();
  Check(axes.size() == 2 && axes[0].label == u"时域纵轴 (A)"_s &&
            axes[0].apply(-2, 2),
        "Live following did not allow setting a manual value range");
  current.baseline = {{1, 0}, {2, 20}, {3, 40}};
  plot.setLiveWindow({current, speed}, 1, 3, true);
  plot.resetTimeRange();
  Check(plot.trackYRange(0) == std::make_pair(-2.0, 2.0) &&
            plot.visibleTimeRange() == std::make_pair(1.0, 3.0),
        "A live sample refresh or time-window reset changed the manual value "
        "range");

  plot.resetView();
  Check(!plot.trackHasManualYRange(0) && plot.trackYRange(0).second >= 40.0,
        "Automatic range did not clear the manual value range");
}

void CheckReadoutReuse() {
  WavePlotController plot;
  WavePlotChannel channel{
      u"电流"_s, u"A"_s, {{0, 1}, {1, 2}, {2, 3}}, {{0, 4}, {1, 5}, {2, 6}}};
  plot.setChannels({channel});
  plot.restoreCursors({0, 1});
  plot.restoreCursors({1, 2});
  const auto r0 = ReadoutRow(plot, 0);
  const auto r1 = ReadoutRow(plot, 1);
  Check(r0.value(u"valA"_s).toString() == u"2"_s &&
            r1.value(u"valB"_s).toString() == u"6"_s &&
            r0.value(u"tooltip"_s).toString().contains(u"1 s"_s),
        "Moving cursors left stale readout values or sample times");
  channel.candidate.clear();
  channel.name = u"新通道"_s;
  plot.setChannels({channel}, false);
  const auto single = ReadoutRow(plot, 0);
  Check(plot.readouts().size() == 1 &&
            single.value(u"channel"_s).toString() == u"新通道"_s &&
            single.value(u"delta"_s).toString() == u"+1"_s,
        "Changing the channel/run definition retained stale readout rows");
  plot.restoreCursors({-1, 1});
  const auto missing_a = ReadoutRow(plot, 0);
  Check(missing_a.value(u"valA"_s).toString() == u"—"_s &&
            missing_a.value(u"delta"_s).toString() == u"—"_s &&
            missing_a.value(u"tooltip"_s).toString().contains(u"超出范围"_s),
        "A missing reused readout retained a value or bad tooltip");
}

class CountedLiveSeries final : public WaveLiveSeries {
 public:
  int size() const override { return 1'000'000; }
  QPointF sample(int index) const override {
    ++reads;
    return {static_cast<double>(index), static_cast<double>(index % 5)};
  }
  bool breakBefore(int) const override { return false; }
  Extrema extrema(int first, int last) const override {
    if (first > last) return {};
    return {first, first, false};
  }
  mutable int reads = 0;
};

void CheckVisibleCurveRendering() {
  const QVector<QPointF> samples{{0, 0}, {1, 1},  {3, 2}, {3, 5},
                                 {4, 3}, {7, 1},  {7, 4}, {8, 2},
                                 {9, 3}, {14, 0}, {30, 4}};
  WavePlotController plot;
  WavePlotChannel signal{u"样点"_s, u"A"_s, {}, samples};

  for (bool discrete : {false, true}) {
    signal.discrete = discrete;
    plot.setChannels({signal});
    auto axes = plot.rangeAxes();
    Check(axes[1].apply(-2.0, 6.0), "set fixed Y range");

    // 精确裁剪窗口 [3, 7] 与跨空白窗口 [1.4, 2.6]
    // 必须保持与未裁剪序列一致的像素路径
    Check(axes[0].apply(3.0, 7.0), "set [3,7]");
    const auto list_3_7 = plot.buildTrackDrawList(0, {320, 160});
    Check(!list_3_7.polylines.isEmpty(), "Expected polyline in [3,7]");
    const auto& pts_3_7 = list_3_7.polylines.front().points;
    Check(pts_3_7.size() >= (discrete ? 6 : 5),
          "Curve clipping lost edge samples or repeated timestamps");

    Check(axes[0].apply(1.4, 2.6), "set [1.4,2.6]");
    const auto list_gap = plot.buildTrackDrawList(0, {320, 160});
    Check(list_gap.polylines.size() == 1 &&
              list_gap.polylines.front().points.size() >= 2,
          "Curve clipping lost a segment crossing a window with no samples");
  }

  signal.candidate.clear();
  signal.discrete = false;
  signal.baseline = {
      {0, 0}, {1, 0}, {4, std::numeric_limits<double>::quiet_NaN()},
      {4, 3}, {6, 3}, {10, 1}};
  plot.setLiveWindow({signal}, 0.0, 10.0, false);
  const auto full_gap_list = plot.buildTrackDrawList(0, {320, 160});
  Check(full_gap_list.polylines.size() == 2,
        "A shared gap timestamp connected live segments");
  plot.setLiveWindow({signal}, 2.0, 5.0, false);
  const auto gap_list = plot.buildTrackDrawList(0, {320, 160});
  // [2,5] 窗口仅横跨断点右侧段，左侧仅剩窗口外的单邻点且不得跨断点连线。
  Check(gap_list.polylines.size() == 1,
        "A shared gap timestamp connected live segments inside the window");

  // 合成百万点窄视窗抽样读数验证：不得遍历窗口外样本
  auto counted = std::make_shared<CountedLiveSeries>();
  WavePlotChannel million{u"百万"_s, u"A"_s};
  million.liveSeries = counted;
  million.liveBounds = std::make_pair(0.0, 4.0);
  plot.setLiveWindow({million}, 500000.0, 500050.0, false);
  counted->reads = 0;
  const auto narrow = plot.buildTrackDrawList(0, {320, 160});
  Check(!narrow.polylines.isEmpty() && counted->reads < 256,
        "The narrow view mapped samples outside its interval");
}

void CheckDenseRasterRendering() {
  constexpr int last_sample = 4096;
  constexpr int spike_sample = 1024;
  QVector<QPointF> samples;
  samples.reserve(last_sample + 1);
  for (int i = 0; i <= last_sample; ++i) {
    samples.append({static_cast<double>(i), 0.0});
  }
  WavePlotController plot;
  plot.setChannels({{u"密集波形"_s, u"A"_s, {}, samples}});
  const auto cand_dl = plot.buildTrackDrawList(0, {320, 160});
  Check(cand_dl.polylines.size() == 1 && cand_dl.polylines.front().dashed,
        "The candidate must emit a single continuous dashed polyline");

  // 尖峰及其两侧样点落在同一像素列时，抽样后的多段线仍保留尖峰高度而不改动源样点
  samples[spike_sample].setY(5.0);
  plot.setChannels({{u"密集波形"_s, u"A"_s, samples, {}}});
  auto axes = plot.rangeAxes();
  axes[1].apply(-2.0, 6.0);
  const auto spike_dl = plot.buildTrackDrawList(0, {320, 160});
  const QImage spike_img = RenderCurvesOnly({320, 160}, spike_dl);
  const int spike_px_x = qRound(spike_sample * 320.0 / last_sample);
  const int spike_px_y = qRound((6.0 - 5.0) * 160.0 / 8.0);
  bool found_spike_ink = false;
  for (int dy = -2; dy <= 2; ++dy) {
    for (int dx = -2; dx <= 2; ++dx) {
      if (spike_img.pixelColor(spike_px_x + dx, spike_px_y + dy) !=
          QColor(Qt::white)) {
        found_spike_ink = true;
      }
    }
  }
  Check(found_spike_ink &&
            plot.channels().front().baseline[spike_sample].y() == 5.0,
        "A one-sample spike disappeared or modified source samples");

  // 实时曲线两段有效样点间存在 NaN 缺测时，抽样仍保留两段分离多段线
  constexpr int after_gap = 2 * last_sample;
  constexpr int window_end = after_gap + last_sample;
  samples[spike_sample].setY(0.0);
  samples.append({static_cast<double>(after_gap),
                  std::numeric_limits<double>::quiet_NaN()});
  for (int i = after_gap; i <= window_end; ++i) {
    samples.append({static_cast<double>(i), 2.0});
  }
  plot.setLiveWindow({{u"密集波形"_s, u"A"_s, samples, {}}}, 0, window_end,
                     false);
  const auto live_dl = plot.buildTrackDrawList(0, {320, 160});
  Check(live_dl.polylines.size() == 2,
        "Dense rendering connected live segments across a gap");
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

void CheckIndexedLiveRendering() {
  WavePlotController plot;
  const auto series = std::make_shared<IndexedLiveSeries>();
  WavePlotChannel channel{u"索引波形"_s, u"A"_s};
  channel.liveSeries = series;
  plot.setLiveWindow({channel}, 0, 10, true);
  auto axes = plot.rangeAxes();
  Check(axes[0].apply(-2.0, 6.0), "force [-2, 6] Y range on indexed series");

  series->reads = 0;
  const auto dl = plot.buildTrackDrawList(0, {320, 160});
  const QImage image = RenderCurvesOnly({320, 160}, dl);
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

  plot.setLiveWindow({channel}, 0, 10, false);
  plot.restoreCursors({series->sample(123456).x(), series->sample(123458).x()});
  const auto r0 = ReadoutRow(plot, 0);
  Check(r0.value(u"valA"_s).toString() == u"5"_s &&
            r0.value(u"valB"_s).toString() == u"-1"_s,
        "Paused live cursors measured reduced display geometry instead of "
        "original samples");
  plot.restoreCursors({3.5, 4.0});
  const auto r_gap = ReadoutRow(plot, 0);
  Check(r_gap.value(u"valA"_s).toString() == u"—"_s &&
            r_gap.value(u"valB"_s).toString() == u"0"_s,
        "Paused live cursors must report missing data between runs and the "
        "exact value at the break time");

  channel.liveSeries = std::make_shared<IndexedLiveSeries>(true);
  plot.setLiveWindow({channel}, 0, 10, true);
  axes = plot.rangeAxes();
  axes[0].apply(-2.0, 6.0);
  const auto switching =
      RenderCurvesOnly({320, 640}, plot.buildTrackDrawList(0, {320, 640}));
  Check(HasInkAt(switching, 0.5, 5) && HasInkAt(switching, 0.5, 3) &&
            HasInkAt(switching, 2.5, 0) && HasInkAt(switching, 2.5, -1),
        "Solid spans lost the switching envelope");
  Check(HasInkAt(switching, 1.75, 1.5),
        "Different solid spans lost their original diagonal join");
  Check(!HasInkAt(switching, 3.75, 0) && HasInkAt(switching, 8, 3) &&
            !HasInkAt(switching, 7.5, 1.5),
        "Solid spans crossed a gap or removed an isolated sample");
}

void CheckMeasurements() {
  WavePlotController plot;
  plot.setChannels(
      {{u"测试角度"_s, u"rad"_s, {{0, 0}, {1, 2}, {2, 4}, {4, 1}}, {}}});
  auto axes = plot.rangeAxes();
  axes[1].apply(-1.0, 5.0);

  DoubleClickTrack(plot, 0, 1, 2);
  Check(
      plot.measurementSummary().contains(u"已选 1 点"_s) && !plot.hasCursors(),
      "Double click must pick a sample without moving a cursor");
  DoubleClickTrack(plot, 0, 2, 4);
  Check(plot.measurementSummary().contains(u"+1 s"_s) &&
            plot.measurementSummary().contains(u"+2 rad"_s),
        "Sample-to-sample delta was incorrect");
  DoubleClickTrack(plot, 0, 4, 1);
  Check(plot.measurementSummary().contains(u"33.3333%"_s),
        "Duty cycle must use the interval between three picked times");
  DoubleClickTrack(plot, 0, 1.5, 1);
  Check(plot.measurementSummary().isEmpty(),
        "Double click away from samples must clear measurement selections");

  DoubleClickAxis(plot, 2);
  Check(plot.hasCursors() &&
            ReadoutRow(plot, 0).value(u"valA"_s).toString() == u"4"_s,
        "Axis double click did not place cursor A");

  DoubleClickTrack(plot, 0, 1, 2);
  DoubleClickTrack(plot, 0, 2, 4);
  Check(plot.measurementSummary().contains(u"+1 s"_s) &&
            plot.measurementSummary().contains(u"+2 rad"_s),
        "Point-to-cursor measurement was incorrect");

  plot.setCursorAt(0, 2.5);
  Check(plot.measurementSummary().contains(u"+1.5 s"_s),
        "Changing cursor time must update cursor readout");

  const double unset = std::numeric_limits<double>::quiet_NaN();
  plot.restoreCursors({unset, 1.0});
  Check(
      std::isnan(plot.cursorPositions()[0]) && plot.cursorPositions()[1] == 1.0,
      "Restoring cursor positions must preserve missing A and placed B");
  DoubleClickAxis(plot, 0);
  DoubleClickAxis(plot, 2);
  DoubleClickAxis(plot, 4);
  Check(plot.cursorPositions() == QVector<double>{0.0, 1.0, 2.0, 4.0},
        "Double-clicking the axis must add more than two cursors");
  DoubleClickTrack(plot, 0, 1, 2);
  DoubleClickTrack(plot, 0, 2, 4);
  DoubleClickTrack(plot, 0, 4, 1);
  Check(plot.measurementSummary().contains(u"+2 rad"_s) &&
            plot.measurementSummary().contains(u"33.3333%"_s),
        "Additional cursors must participate in amplitude and duty-cycle "
        "measurements");

  plot.removeCursor(2);
  Check(plot.cursorPositions() == QVector<double>{0.0, 1.0, 4.0},
        "Removing one cursor must retain other cursors");
  const auto saved = plot.cursorPositions();
  plot.setChannels(
      {{u"测试角度"_s, u"rad"_s, {{0, 0}, {1, 2}, {2, 4}, {4, 1}}, {}}});
  plot.restoreCursors(saved);
  Check(plot.cursorPositions() == saved && plot.hasCursors() &&
            plot.measurementSummary().isEmpty(),
        "Restoring saved cursors must restore the A/B table and clear "
        "transient measurements");
}

void CheckQmlComponentRendersTracks() {
  ThemeManager theme;
  ThemeManager::setGlobalInstance(&theme);
  WavePlotController controller;
  WavePlotChannel a{u"电流"_s, u"A"_s, {{0, 0}, {1, 2}, {2, 4}}, {}};
  WavePlotChannel b{u"速度"_s, u"turn/s"_s, {{0, 0}, {1, 10}, {2, 20}}, {}};
  WavePlotChannel c{u"限幅"_s, u""_s, {{0, 0}, {1, 1}, {2, 0}}, {}, true};
  controller.setChannels({a, b, c});

  QQuickView view;
  view.setResizeMode(QQuickView::SizeRootObjectToView);
  view.setInitialProperties(
      {{u"controller"_s, QVariant::fromValue(&controller)}});
  view.loadFromModule(u"PhaseChord"_s, u"PcWavePlot"_s);
  Check(view.status() == QQuickView::Ready, "PcWavePlot QML failed to load");
  view.resize(1000, 600);
  view.show();
  QCoreApplication::processEvents();
  const auto* flick = view.rootObject()->findChild<QQuickItem*>();
  Check(flick != nullptr && controller.trackCount() == 3,
        "PcWavePlot QML must instantiate all three tracks");

  // 验证纵轴刻度 Text 在 zoomTrack / resetView 后实际刷新，且角标读数随
  // setTrackOverlays 更新。
  auto collectLabels = [](QQuickItem* container) {
    QStringList labels;
    if (!container) return labels;
    for (auto* child : container->childItems()) {
      if (child->inherits("QQuickText") && child->isVisible()) {
        const QString text = child->property("text").toString();
        if (!text.isEmpty()) labels.append(text);
      }
    }
    return labels;
  };
  auto tickStrings = [&](int trackIndex) {
    QStringList out;
    for (const auto& entry : controller.trackYTicks(trackIndex)) {
      out.append(entry.toMap().value(u"label"_s).toString());
    }
    return out;
  };
  auto containsAll = [](const QStringList& rendered,
                        const QStringList& expected) {
    for (const auto& label : expected) {
      if (!rendered.contains(label)) return false;
    }
    return !expected.isEmpty();
  };
  auto findVisualByName = [](QQuickItem* root, const QString& name) {
    QList<QQuickItem*> stack{root};
    while (!stack.isEmpty()) {
      QQuickItem* cur = stack.takeLast();
      if (!cur) continue;
      if (cur->objectName() == name) return cur;
      for (auto* child : cur->childItems()) stack.append(child);
    }
    return static_cast<QQuickItem*>(nullptr);
  };
  auto* yAxis0 = findVisualByName(view.rootObject(), u"wavePlotYAxis-0"_s);
  Check(yAxis0 != nullptr, "PcWavePlot must expose wavePlotYAxis-0");
  const QStringList initialExpected = tickStrings(0);
  const QStringList initialRendered = collectLabels(yAxis0);
  Check(containsAll(initialRendered, initialExpected),
        "Initial QML Y-axis labels must match trackYTicks(0)");

  controller.zoomTrack(0, 0.5, 0.5, 0.1, true, true);
  QCoreApplication::processEvents();
  const QStringList zoomedExpected = tickStrings(0);
  const QStringList zoomedRendered = collectLabels(yAxis0);
  Check(controller.hasManualView() && zoomedExpected != initialExpected &&
            containsAll(zoomedRendered, zoomedExpected),
        "QML Y-axis labels must update reactively after zoomTrack");

  controller.resetView();
  QCoreApplication::processEvents();
  const QStringList resetRendered = collectLabels(yAxis0);
  Check(!controller.hasManualView() &&
            containsAll(resetRendered, initialExpected),
        "QML Y-axis labels must restore reactively after resetView");

  controller.setTrackOverlays({{u"电流 Iq / 参考 (A)"_s, u"1.23 A"_s, 4},
                               {u"速度 (turn/s)"_s, u"4.5 turn/s"_s, 3},
                               {u"限幅"_s, u"0"_s, 5}});
  QCoreApplication::processEvents();
  bool sawOverlayReadout = false;
  QList<QQuickItem*> stack{view.rootObject()};
  while (!stack.isEmpty()) {
    QQuickItem* child = stack.takeLast();
    if (!child) continue;
    if (child->inherits("QQuickText") &&
        child->property("text").toString() == u"1.23 A"_s) {
      sawOverlayReadout = true;
      break;
    }
    for (auto* sub : child->childItems()) stack.append(sub);
  }
  Check(sawOverlayReadout,
        "QML track overlay readout must update reactively on setTrackOverlays");

  ThemeManager::setGlobalInstance(nullptr);
}

}  // namespace

int main(int argc, char** argv) {
  if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
  }
  QQuickStyle::setStyle(u"Basic"_s);
  QGuiApplication app(argc, argv);
  if (QGuiApplication::platformName() == u"offscreen"_s) {
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
  }
  try {
    CheckReadoutReuse();
    const double missing = std::numeric_limits<double>::quiet_NaN();
    WavePlotController plot;
    // 电流的候选数据从 1 s 起步、2–3 s 缺测；限幅为离散量，应单独成图。
    WavePlotChannel current{u"电流"_s,
                            u"A"_s,
                            {{0, 0}, {1, 2}, {2, 4}, {3, 6}, {4, 8}},
                            {{1, 10}, {2, missing}, {3, missing}, {3, 14}},
                            false};
    WavePlotChannel speed{u"速度"_s,
                          u"turns/s"_s,
                          {{0, 0}, {1, 10}, {2, 20}, {3, 30}, {4, 40}},
                          {},
                          false};
    WavePlotChannel limited{
        u"限幅"_s, u""_s, {{0, 0}, {1, 1}, {2, 0}, {3, 1}, {4, 0}}, {}, true};
    plot.setChannels({current, speed, limited});
    // 三种单位/离散性必须分成三张图；未放游标时测量表折叠。
    Check(plot.trackCount() == 3 && !plot.hasCursors() &&
              plot.readouts().isEmpty(),
          "Units/discrete signals must use separate plots with collapsed "
          "readouts");

    PlaceCursor(plot, 2, 0.03, false);
    Check(plot.hasCursors() && plot.readouts().size() == 4,
          "First cursor must expose per-run measurements");
    PlaceCursor(plot, 2, 3.02, false);
    const auto r0 = ReadoutRow(plot, 0);
    const auto r1 = ReadoutRow(plot, 1);
    const auto r2 = ReadoutRow(plot, 2);
    Check(r0.value(u"valA"_s).toString() == u"0"_s &&
              r0.value(u"valB"_s).toString() == u"6"_s &&
              r0.value(u"delta"_s).toString() == u"+6"_s,
          "Cursor snap or signed amplitude is incorrect");
    // A=0.03 s 吸附到 0 A；候选从 1 s 才开始，B=3.02 s 取最后样点 14 A，A
    // 在候选范围外显示“—”。
    Check(r1.value(u"valA"_s).toString() == u"—"_s &&
              r1.value(u"valB"_s).toString() == u"14"_s &&
              r1.value(u"delta"_s).toString() == u"—"_s,
          "Candidate data was fabricated outside its time range");
    Check(r2.value(u"valA"_s).toString() == u"0"_s &&
              r2.value(u"valB"_s).toString() == u"30"_s &&
              plot.cursorSummary().contains(u"Δt (B−A): +3 s"_s),
          "Cursor time propagation or signed delta time is incorrect");

    PlaceCursor(plot, 0, 2.01, false);
    Check(ReadoutRow(plot, 1).value(u"valA"_s).toString() == u"—"_s,
          "Missing candidate value became a number");
    // 两个游标轮流放下；按在已有游标上是拖动它，不影响下一个轮到谁。
    Check(plot.nextCursor() == 1, "Placing A must hand the next click to B");
    PlaceCursor(plot, 0, 3.0, false);
    Check(plot.nextCursor() == 1,
          "Dragging an existing cursor must not change the next one");
    PlaceCursor(plot, 0, 1.01, true);
    plot.setNextCursor(0);
    PlaceCursor(plot, 0, 3.01, false);
    Check(
        ReadoutRow(plot, 0).value(u"delta"_s).toString() == u"-4"_s &&
            ReadoutRow(plot, 1).value(u"delta"_s).toString() == u"-4"_s &&
            ReadoutRow(plot, 1)
                .value(u"tooltip"_s)
                .toString()
                .contains(u"3 s"_s),
        "Reverse cursors must retain signed differences and real sample time");

    // 单个曲线保留缺测，孤立样点各自绘点而不连线
    const auto dl_cur = plot.buildTrackDrawList(0, {320, 160});
    Check(dl_cur.polylines.size() == 1 && dl_cur.dots.size() == 2,
          "Missing-data candidate must draw two isolated dots without "
          "connecting them");
    Check(plot.trackHeading(0).startsWith(u"电流"_s) &&
              plot.trackLegend(0).size() == 1 && plot.trackLegend(99).isEmpty(),
          "Each track must name its quantity and list its own channels");

    Zoom(plot, 2.0, 1);
    const auto zoom_range = plot.visibleTimeRange();
    Check(zoom_range.first > 0.0 && zoom_range.second < 4.0,
          "Wheel failed to zoom shared time axis");
    plot.panTime(0.05);
    Check(plot.visibleTimeRange().first > zoom_range.first,
          "Pan failed to move shared time axis");
    plot.resetView();
    Check(plot.visibleTimeRange() == std::make_pair(0.0, 4.0),
          "Reset failed to restore full range");

    Zoom(plot, 2.0, 1);
    const auto before_theme_range = plot.visibleTimeRange();
    const auto before_dl = plot.buildTrackDrawList(0, {320, 160});
    AppearanceOverrides dark_colors;
    dark_colors.surface = QColor("#282f3a");
    dark_colors.text = QColor("#eef0f2");
    const AppearanceTheme dark(dark_colors);
    plot.setAppearance(dark);
    const auto dark_dl = plot.buildTrackDrawList(0, {320, 160});
    Check(
        plot.visibleTimeRange() == before_theme_range &&
            ReadoutRow(plot, 0).value(u"delta"_s).toString() == u"-4"_s &&
            dark_dl.canvasBackground == dark.plotCanvas() &&
            dark_dl.canvasBackground != before_dl.canvasBackground &&
            dark_dl.polylines.front().color !=
                before_dl.polylines.front().color &&
            dark_dl.polylines.front().dashed ==
                before_dl.polylines.front().dashed,
        "Applying colors changed range/pattern or did not update canvas/curve "
        "colors");

    const auto retained_min = plot.visibleTimeRange().first;
    plot.setChannels({speed}, false);
    Check(plot.trackCount() == 1 && plot.readouts().size() == 1 &&
              std::abs(plot.visibleTimeRange().first - retained_min) < 1e-10 &&
              ReadoutRow(plot, 0).value(u"delta"_s).toString() == u"-20"_s &&
              plot.buildTrackDrawList(0, {320, 160}).canvasBackground ==
                  dark.plotCanvas(),
          "Channel selection lost zoom, cursors, or theme");
    plot.setAppearance(AppearanceTheme{});
    Check(plot.buildTrackDrawList(0, {320, 160}).canvasBackground ==
              AppearanceTheme{}.plotCanvas(),
          "Restoring defaults left custom plot colors behind");
    plot.clearCursors();
    Check(!plot.hasCursors() && plot.readouts().isEmpty(),
          "Clear must return to compact cursor presentation");

    current.candidate = {{1.2, 10}, {2.8, 14}};
    plot.setChannels({current});
    PlaceCursor(plot, 0, 2.81, false);
    PlaceCursor(plot, 0, 1.21, true);
    const auto diff_a = ReadoutRow(plot, 0);
    const auto diff_b = ReadoutRow(plot, 1);
    Check(diff_b.value(u"valA"_s).toString() == u"14"_s &&
              diff_b.value(u"valB"_s).toString() == u"10"_s &&
              diff_b.value(u"tooltip"_s).toString().contains(u"2.8 s"_s) &&
              diff_a.value(u"tooltip"_s).toString().contains(u"3 s"_s),
          "Cursor failed to snap to independent candidate time grid");

    WavePlotChannel short_record{
        u"短记录"_s, u"A"_s, {{0, 0}, {0.05, 2}, {0.1, 4}}, {}, false};
    plot.setChannels({short_record});
    Check(plot.xUnitTitle() == u"时间 (ms)"_s &&
              HasTickLabel(plot.xTicks(), u"40"_s),
          "Subsecond time labels and axis title must both use milliseconds");
    PlaceCursor(plot, 0, 0.049, false);
    PlaceCursor(plot, 0, 0.099, false);
    Check(ReadoutRow(plot, 0).value(u"valA"_s).toString() == u"2"_s &&
              ReadoutRow(plot, 0).value(u"valB"_s).toString() == u"4"_s,
          "Millisecond display changed cursor time coordinates");

    const auto auto_y_ticks = plot.trackYTicks(0);
    plot.setPlotFormat(3.25, 2, 1);
    const auto fmt_dl = plot.buildTrackDrawList(0, {320, 160});
    Check(fmt_dl.polylines.front().width == 3.25 &&
              HasTickLabel(plot.xTicks(), u"40.00"_s) &&
              HasTickLabel(plot.trackYTicks(0), u"2.0"_s) &&
              ReadoutRow(plot, 0).value(u"valA"_s).toString() == u"2"_s,
          "Line width and fixed digits must update plot without altering "
          "measurements");
    plot.setChannels({current});
    const auto next_dl = plot.buildTrackDrawList(0, {320, 160});
    Check(next_dl.polylines.back().width == 3.25 &&
              next_dl.polylines.back().dashed &&
              HasTickLabel(plot.xTicks(), u"2.00"_s),
          "New time plots must retain format and candidate dash style");
    plot.setPlotFormat(1.6, -1, -1);
    Check(HasTickLabel(plot.xTicks(), u"2"_s) &&
                  plot.trackYTicks(0) ==
                      auto_y_ticks.mid(0, plot.trackYTicks(0).size()) ||
              plot.buildTrackDrawList(0, {320, 160}).polylines.back().width ==
                  1.6,
          "Returning to default plot format failed");
    plot.setChannels({});
    Check(plot.trackCount() == 0 && !plot.hasCursors(),
          "Empty channel selection failed");

    CheckManualRanges();
    CheckMeasurements();
    CheckVisibleCurveRendering();
    CheckDenseRasterRendering();
    CheckIndexedLiveRendering();
    CheckQmlComponentRendersTracks();

    // trackGroup 允许同单位通道分轨独立量程并共享时间轴
    {
      WavePlotController grouped;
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
      grouped.setLiveWindow({posCh, errCh}, 0, 2, false);
      const auto groupAxes = grouped.rangeAxes();
      Check(grouped.trackCount() == 2 && groupAxes.size() == 3 &&
                groupAxes[1].label == u"时域纵轴 (rev)"_s &&
                groupAxes[2].label == u"时域纵轴 (误差 rev)"_s,
            "Distinct trackGroup must split tracks and range labels");
      Check(groupAxes[1].apply(-1.0, 5.0) && groupAxes[2].apply(-0.1, 0.1) &&
                grouped.trackYRange(0) == std::make_pair(-1.0, 5.0) &&
                grouped.trackYRange(1) == std::make_pair(-0.1, 0.1),
            "Independent trackGroups must preserve distinct vertical scales");
    }

    std::cout << "wave_plot_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
