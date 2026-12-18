/** @file wave_analysis_test.cpp
 *  @brief 验证可见范围、直方图边界、频率与缺测处理。
 */

#include <QColor>
#include <QGuiApplication>
#include <QQuickStyle>
#include <QQuickView>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

#include "appearance/appearance.hpp"
#include "appearance/appearance_model.hpp"
#include "wave/gpu_analysis_item.hpp"

using namespace Qt::StringLiterals;

namespace {

void check(bool condition, const char* message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

bool hasTick(const QVariantList& ticks, const QString& label) {
  for (const auto& t : ticks) {
    if (t.toMap().value(u"label"_s).toString() == label) {
      return true;
    }
  }
  return false;
}

void checkSpectrumPointCounts() {
  WaveAnalysisController analysis;
  analysis.setMode(WaveAnalysisController::Mode::Spectrum);
  const double missing = std::numeric_limits<double>::quiet_NaN();
  constexpr double pi = 3.14159265358979323846;
  for (int count : {32, 64, 512, 4096, 32}) {
    analysis.setFftCount(count);
    WavePlotChannel channel{u"spectrum"_s, u"A"_s, {}, {}};
    const int bin = count / 8;
    for (int block = 0; block < 2; ++block) {
      for (int i = 0; i < count; ++i) {
        const double value =
            0.3 +
            (block == 0 ? 9.0 : 2.0) * std::sin(2 * pi * bin * i / count) +
            0.2 * (i % 2 ? -1 : 1);
        channel.baseline.append({(block * (count + 1) + i) / 8192.0, value});
      }
      if (block == 0) {
        channel.baseline.append({count / 8192.0, missing});
      }
    }
    channel.baseline.append({3.0, 100});
    for (int repeat = 0; repeat < 2; ++repeat) {
      analysis.setChannels({channel}, 0, 3);
      check(analysis.seriesCount() == 1, "Expected one spectrum series");
      const auto pts = analysis.seriesPoints(0);
      check(pts.size() == count / 2 + 1,
            "Changing FFT count must preserve all one-sided bins");
      check(pts[bin].x() == bin * 8192.0 / count &&
                std::abs(pts[bin].y() - 2.0) < 1e-9,
            "FFT must use the latest complete continuous block at every count");
      check(std::abs(pts[0].y() - 0.3) < 1e-9 &&
                std::abs(pts[count / 2].y() - 0.2) < 1e-9,
            "Hann gain and single-sided DC/Nyquist amplitudes must persist");
    }
  }
}

void checkHistogramCacheSemantics() {
  WaveAnalysisController analysis;
  analysis.setMode(WaveAnalysisController::Mode::Histogram);
  const double missing = std::numeric_limits<double>::quiet_NaN();
  WavePlotChannel first{u"a"_s,
                        u"A"_s,
                        {{0, 0}, {1, 1}, {2, 2}, {3, missing}},
                        {{0, 10}, {1, 11}}};
  WavePlotChannel second{u"b"_s, u"A"_s, {{0, 5}, {1, 5.5}}, {}};
  const QVector<WavePlotChannel> data{first, second};

  analysis.setChannels(data, 0, 3);
  check(analysis.seriesCount() == 3,
        "Each run of both channels must keep a histogram");
  const auto cached_pts = analysis.seriesPoints(0);
  const auto rev_after_first = analysis.computeRevision();

  analysis.setChannels(data, 0, 3);
  check(analysis.computeRevision() == rev_after_first &&
            analysis.seriesPoints(0) == cached_pts,
        "Reusing the same histogram source must hit the cache");

  analysis.setHistogramAutoRange(false);
  analysis.setHistogramLower(0.0);
  analysis.setHistogramUpper(12.0);
  analysis.setHistogramBins(6);
  const auto manual_pts = analysis.seriesPoints(0);
  const auto rev_manual = analysis.computeRevision();
  check(rev_manual > rev_after_first,
        "Manual histogram parameter changes must recompute");

  analysis.setChannels(data, 0, 3);
  check(analysis.computeRevision() == rev_manual &&
            analysis.seriesPoints(0) == manual_pts,
        "Manual bins and range must survive a cached refresh");

  const auto range = analysis.rangeAxes();
  check(range.size() == 2 && range.at(0).apply(-1.0, 4.0),
        "Histogram manual x range must still apply");
  analysis.setChannels(data, 0, 3);
  check(analysis.xRange() == std::make_pair(-1.0, 4.0),
        "Cached histogram refresh must keep the manual range");

  const auto rev_before_reset = analysis.computeRevision();
  analysis.resetView();
  check(!analysis.hasManualXRange() && !analysis.hasManualYRange() &&
            analysis.computeRevision() == rev_before_reset,
        "Reset must unlock both axes while reusing cached histogram values");

  first.baseline[1].setY(30);
  analysis.setChannels({first, second}, 0, 3);
  check(analysis.computeRevision() > rev_before_reset &&
            analysis.seriesPoints(0) != manual_pts,
        "Changed source identities must invalidate old histogram results");
}

void checkAnalysisAppearanceUpdates() {
  WaveAnalysisController analysis;
  WavePlotChannel first{u"a"_s, u"A"_s, {{0, 0}, {1, 1}, {2, 2}}, {}};
  analysis.setChannels({first}, 0, 2);

  AppearanceOverrides colors;
  colors.surface = QColor("#282f3a");
  colors.text = QColor("#eef0f2");
  const AppearanceTheme dark(colors);
  analysis.setAppearance(dark);

  const auto dl = analysis.buildDrawList({320, 220});
  check(dl.rects.size() == 1 && dl.rects.front().color != QColor(Qt::black) &&
            dl.canvasBackground == dark.plotCanvas(),
        "Theme must color the existing bar and canvas");
  const QColor themed_color = dl.rects.front().color;
  check(analysis.barLabels().size() == 1 && analysis.barLabels()
                                                    .front()
                                                    .toMap()
                                                    .value(u"valueText"_s)
                                                    .toString() == u"2"_s,
        "Latest value label missing");

  analysis.setAppearance(dark);
  check(analysis.buildDrawList({320, 220}).rects.front().color == themed_color,
        "Repeating the same theme must keep existing appearance");
  analysis.setChannels({first}, 0, 2);
  check(analysis.buildDrawList({320, 220}).rects.front().color == themed_color,
        "Refresh must preserve bar color");

  first.baseline[2].setY(3);
  analysis.setChannels({first}, 0, 2);
  check(analysis.barLabels().front().toMap().value(u"valueText"_s).toString() ==
                u"3"_s &&
            analysis.buildDrawList({320, 220}).rects.front().color ==
                themed_color,
        "Updating the latest value must preserve its theme color");

  WavePlotChannel second{u"b"_s, u"A"_s, {{0, 4}, {1, 5}}, {}};
  analysis.setChannels({first, second}, 0, 2);
  const auto two_dl = analysis.buildDrawList({320, 220});
  check(two_dl.rects.size() == 2 && two_dl.rects[1].color != QColor(Qt::black),
        "A new series must receive the current theme color");

  analysis.setMode(WaveAnalysisController::Mode::Histogram);
  const auto hist_dl = analysis.buildDrawList({320, 220});
  check(!analysis.xTitle().isEmpty() && analysis.yTitle() == u"样点数"_s &&
            hist_dl.polylines.size() == 2 &&
            hist_dl.polylines[0].color == themed_color,
        "A mode change must refresh the axis title without losing theme "
        "colors");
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
    checkSpectrumPointCounts();
    checkHistogramCacheSemantics();
    checkAnalysisAppearanceUpdates();

    WaveAnalysisController analysis;
    const double missing = std::numeric_limits<double>::quiet_NaN();
    WavePlotChannel current{
        u"iq"_s, u"A"_s, {{0, 100}, {1, 0}, {2, 1}, {3, 2}, {4, missing}}, {}};
    analysis.setChannels({current}, 0.5, 3.0);
    check(analysis.hasPlot() && analysis.seriesLatestValue(0) == 2.0,
          "Bar did not use final visible sample");
    analysis.setBaselineValue(-1.0);
    const auto base_dl = analysis.buildDrawList({320, 220});
    check(base_dl.markerLines.size() == 1 && base_dl.markerLines.front().dashed,
          "Bar baseline marker missing");

    const qreal bar_w = base_dl.rects.front().rect.width();
    analysis.setPlotFormat(3.0, 2, 1);
    check(
        analysis.buildDrawList({320, 220}).rects.front().rect.width() == bar_w,
        "Line width adjustment must not change bars");

    const auto bar_axes = analysis.rangeAxes();
    check(bar_axes.size() == 1 && bar_axes.front().label.contains(u"纵轴"_s) &&
              bar_axes.front().apply(-2.75, 3.5),
          "The bar chart must offer only its vertical axis");
    analysis.setChannels({current}, 0.5, 3.0);
    check(analysis.yRange() == std::make_pair(-2.75, 3.5),
          "Refreshing bars must keep the exact manual bounds");
    analysis.resetView();
    check(analysis.yRange().first != -2.75,
          "Reset must restore the computed bar range");

    analysis.setChannels({current}, 0.5, 4.0);
    check(!analysis.hasPlot() && analysis.rangeAxes().isEmpty(),
          "A missing last sample must hide plot and manual ranges");

    analysis.setMode(WaveAnalysisController::Mode::Histogram);
    analysis.setHistogramBins(2);
    const auto hist_dl = analysis.buildDrawList({320, 220});
    const auto hist_pts = analysis.seriesPoints(0);
    check(hist_dl.polylines.front().width == 3.0,
          "Analysis line width did not persist");
    check(hist_pts.size() == 6 && hist_pts[1] == QPointF(0.0, 1.0) &&
              hist_pts[3] == QPointF(1.0, 2.0),
          "Histogram included nonvisible values or omitted its upper boundary");
    const auto hist_axes = analysis.rangeAxes();
    check(hist_axes.size() == 2 && hist_axes.at(0).apply(0.0, 3.0) &&
              hist_axes.at(1).apply(0.0, 3.0) && !hist_axes.at(1).apply(3, 2),
          "Histograms must accept finite ordered bounds on both axes");
    check(hasTick(analysis.xTicks(), u"3.00"_s) &&
              hasTick(analysis.yTicks(), u"3.0"_s),
          "Independent analysis X/Y tick formats did not persist");
    check(hist_axes.at(0).apply(-2.5, 2.75) && hist_axes.at(1).apply(0.0, 20.5),
          "Apply arbitrary histogram bounds");
    analysis.setChannels({current}, 0.5, 4.0);
    check(analysis.xRange() == std::make_pair(-2.5, 2.75) &&
              analysis.yRange() == std::make_pair(0.0, 20.5),
          "Histogram ranges must stay exact on refresh");

    analysis.setMode(WaveAnalysisController::Mode::Spectrum);
    check(!hist_axes.at(0).apply(-2.5, 2.75) &&
              !bar_axes.front().apply(-2.75, 3.5),
          "A stale target must not edit another analysis mode");
    current.baseline.clear();
    for (int i = 0; i < 32; ++i) {
      const double time = i / 64.0;
      current.baseline.append(
          {time,
           0.3 + 2.0 * std::sin(2.0 * 3.14159265358979323846 * 8.0 * time)});
    }
    current.baseline.append({1.0, 100.0});
    analysis.setChannels({current}, 0.0, 1.0);
    check(analysis.hasPlot(),
          "The complete block before an isolated sample was lost");
    const auto fft = analysis.seriesPoints(0);
    check(fft.size() == 17 && fft[4].x() == 8.0 &&
              std::abs(fft[4].y() - 2.0) < 1e-9,
          "Spectrum produced an incorrect bin frequency or amplitude");
    check(std::abs(fft[0].y() - 0.3) < 1e-9,
          "DC must not be doubled in a one-sided spectrum");

    // 频谱游标点击、横轴双击追加、编辑精确位置与删除游标
    const auto spec_x = analysis.xRange();
    const double w = 600.0;
    const auto to_px = [&](double v) {
      return (v - spec_x.first) / (spec_x.second - spec_x.first) * w;
    };
    int cursor = -1;
    int hist_bound = -1;
    analysis.handlePress(to_px(8.0), w, false, cursor, hist_bound);
    check(cursor == 0 && analysis.readout().contains(u"iq=2.0"_s),
          "A spectrum cursor must show the nearest bin amplitude");
    analysis.handleDoubleClickX(to_px(16.0), w, false);
    analysis.handleDoubleClickX(to_px(24.0), w, false);
    check(analysis.readout().contains(u"C1:"_s),
          "Axis double-click did not add a third cursor");
    analysis.setCursorAt(0, 10.25);
    check(analysis.readout().contains(u"A: 10.25"_s),
          "Cursor numeric editor rounded a precise position");
    analysis.removeCursor(0);
    check(!analysis.readout().contains(u"A: "_s) &&
              analysis.readout().contains(u"C1:"_s),
          "Removing a single cursor affected other cursors");

    current.baseline[16].setY(missing);
    analysis.setChannels({current}, 0.0, 1.0);
    check(!analysis.hasPlot(),
          "Spectrum must not stitch across a missing sample");

    current.baseline[16].setY(1.0);
    for (qsizetype i = 16; i < current.baseline.size(); ++i) {
      current.baseline[i].rx() += 1.0 / 64.0;
    }
    analysis.setChannels({current}, 0.0, 1.0);
    check(!analysis.hasPlot(),
          "Spectrum must not stitch across an irregular time interval");

    analysis.setMode(WaveAnalysisController::Mode::Histogram);
    analysis.setHistogramAutoRange(false);
    analysis.setHistogramLower(-1.0);
    analysis.setHistogramUpper(2.0);
    auto ax = analysis.rangeAxes();
    ax[0].apply(-1.5, 2.5);
    const auto hx = analysis.xRange();
    const auto hist_px = [&](double v) {
      return (v - hx.first) / (hx.second - hx.first) * w;
    };
    cursor = -1;
    hist_bound = -1;
    analysis.handlePress(hist_px(-1.0), w, false, cursor, hist_bound);
    check(hist_bound == 0, "Expected hit on lower histogram boundary");
    analysis.handleMoveHistBound(0, hist_px(-0.6), w);
    check(
        std::abs(analysis.histogramLower() + 0.6) < 0.01,
        "Dragging the histogram range did not update the numeric lower bound");

    // 验证 PcAnalysisPlot QML 组件能够正常加载并绑定 controller
    ThemeManager theme;
    ThemeManager::setGlobalInstance(&theme);
    QQuickView view;
    view.setInitialProperties(
        {{u"controller"_s, QVariant::fromValue(&analysis)}});
    view.loadFromModule(u"PhaseChord"_s, u"PcAnalysisPlot"_s);
    check(view.status() == QQuickView::Ready,
          "PcAnalysisPlot QML failed to load");
    ThemeManager::setGlobalInstance(nullptr);
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
  return 0;
}
