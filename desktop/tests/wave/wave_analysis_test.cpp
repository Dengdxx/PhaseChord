/** @file wave_analysis_test.cpp
 *  @brief 验证可见范围、直方图边界、频率与缺测处理。
 */

#include "wave/wave_analysis.hpp"

#include <qwt_plot.h>
#include <qwt_plot_curve.h>
#include <qwt_plot_marker.h>
#include <qwt_scale_draw.h>
#include <qwt_scale_widget.h>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPen>
#include <QPushButton>
#include <QSpinBox>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

#include "appearance/appearance.hpp"
#include "wave/wave_plot.hpp"

namespace {
void check(bool condition, const char* message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

const QwtPlotCurve& onlyCurve(const QwtPlot& plot) {
  const auto curves = plot.itemList(QwtPlotItem::Rtti_PlotCurve);
  check(curves.size() == 1, "Expected one analysis series");
  return *static_cast<const QwtPlotCurve*>(curves.front());
}

void checkSpectrumPointCounts() {
  WaveAnalysis analysis;
  analysis.setMode(WaveAnalysis::Mode::Spectrum);
  auto* plot = analysis.findChild<QwtPlot*>("waveAnalysisPlot");
  auto* fft = analysis.findChild<QComboBox*>("waveFftCount");
  const double missing = std::numeric_limits<double>::quiet_NaN();
  constexpr double pi = 3.14159265358979323846;
  for (int count : {32, 64, 512, 4096, 32}) {
    fft->setCurrentIndex(fft->findData(count));
    WavePlotChannel channel{"spectrum", "A", {}, {}};
    const int bin = count / 8;
    for (int block = 0; block < 2; ++block) {
      for (int i = 0; i < count; ++i) {
        const double value =
            0.3 +
            (block == 0 ? 9.0 : 2.0) * std::sin(2 * pi * bin * i / count) +
            0.2 * (i % 2 ? -1 : 1);
        channel.baseline.append({(block * (count + 1) + i) / 8192.0, value});
      }
      if (block == 0) channel.baseline.append({count / 8192.0, missing});
    }
    channel.baseline.append({3.0, 100});
    for (int repeat = 0; repeat < 2; ++repeat) {
      analysis.setChannels({channel}, 0, 3);
      const auto& curve = onlyCurve(*plot);
      check(curve.dataSize() == static_cast<size_t>(count / 2 + 1),
            "Changing FFT count must preserve all one-sided bins");
      check(curve.sample(bin).x() == bin * 8192.0 / count &&
                std::abs(curve.sample(bin).y() - 2.0) < 1e-9,
            "FFT must use the latest complete continuous block at every count");
      check(std::abs(curve.sample(0).y() - 0.3) < 1e-9 &&
                std::abs(curve.sample(count / 2).y() - 0.2) < 1e-9,
            "Hann gain and single-sided DC/Nyquist amplitudes must persist");
    }
  }
}

QVector<QVector<QPointF>> seriesSamples(const QwtPlot& plot) {
  QVector<QVector<QPointF>> result;
  for (const auto* item : plot.itemList(QwtPlotItem::Rtti_PlotCurve)) {
    const auto* curve = static_cast<const QwtPlotCurve*>(item);
    QVector<QPointF> points;
    for (size_t i = 0; i < curve->dataSize(); ++i) {
      points.append(curve->sample(i));
    }
    result.append(points);
  }
  return result;
}

void checkHistogramCacheSemantics() {
  WaveAnalysis analysis;
  analysis.setMode(WaveAnalysis::Mode::Histogram);
  auto* plot = analysis.findChild<QwtPlot*>("waveAnalysisPlot");
  auto* bins = analysis.findChild<QSpinBox*>("waveHistogramBins");
  auto* automatic = analysis.findChild<QCheckBox*>();
  check(plot && bins && automatic, "Histogram controls missing");
  const double missing = std::numeric_limits<double>::quiet_NaN();
  WavePlotChannel first{
      "a", "A", {{0, 0}, {1, 1}, {2, 2}, {3, missing}}, {{0, 10}, {1, 11}}};
  WavePlotChannel second{"b", "A", {{0, 5}, {1, 5.5}}, {}};
  const QVector<WavePlotChannel> data{first, second};
  analysis.setChannels(data, 0, 3);
  const auto cached = seriesSamples(*plot);
  check(cached.size() == 3, "Each run of both channels must keep a histogram");
  analysis.setChannels(data, 0, 3);
  check(seriesSamples(*plot) == cached,
        "Reusing the same histogram source must keep identical counts");

  automatic->setChecked(false);
  QCoreApplication::processEvents();
  auto* lower = analysis.findChild<QDoubleSpinBox*>("waveHistogramLower");
  auto* upper = analysis.findChild<QDoubleSpinBox*>("waveHistogramUpper");
  check(lower && upper, "Manual histogram range controls missing");
  lower->setValue(0);
  upper->setValue(12);
  bins->setValue(6);
  const auto manual = seriesSamples(*plot);
  analysis.setChannels(data, 0, 3);
  check(seriesSamples(*plot) == manual,
        "Manual bins and range must survive a cached refresh");
  const auto range = analysis.rangeAxes();
  check(range.size() == 2 && range.at(0).apply(-1.0, 4.0),
        "Histogram manual x range must still apply");
  analysis.setChannels(data, 0, 3);
  check(plot->axisScaleDiv(QwtPlot::xBottom).lowerBound() == -1.0 &&
            plot->axisScaleDiv(QwtPlot::xBottom).upperBound() == 4.0,
        "Cached histogram refresh must keep the manual range");
  analysis.resetView();
  check(plot->axisAutoScale(QwtPlot::xBottom) &&
            plot->axisAutoScale(QwtPlot::yLeft),
        "Reset must unlock both axes while reusing cached histogram values");

  first.baseline[1].setY(30);
  analysis.setChannels({first, second}, 0, 3);
  check(seriesSamples(*plot) != manual,
        "Changed source identities must invalidate old histogram results");
}

void checkAnalysisAppearanceUpdates() {
  WaveAnalysis analysis;
  auto* plot = analysis.findChild<QwtPlot*>("waveAnalysisPlot");
  check(plot, "Analysis chart missing");
  WavePlotChannel first{"a", "A", {{0, 0}, {1, 1}, {2, 2}}, {}};
  analysis.setChannels({first}, 0, 2);
  AppearanceOverrides colors;
  colors.surface = QColor("#282f3a");
  colors.text = QColor("#eef0f2");
  const AppearanceTheme dark(colors);
  analysis.setAppearance(dark);
  const auto dark_ink = dark.panelMuted(QColor("#65584a"));
  auto penColors = [&] {
    QVector<QColor> result;
    for (const auto* item : plot->itemList(QwtPlotItem::Rtti_PlotCurve)) {
      result.append(static_cast<const QwtPlotCurve*>(item)->pen().color());
    }
    return result;
  };
  const auto themed = penColors();
  check(themed.size() == 1 && themed.front() != QColor(Qt::black) &&
            plot->axisTitle(QwtPlot::yLeft).color() == dark_ink,
        "Theme must color the existing curve and axis title");
  QwtPlotMarker* latest_label = nullptr;
  for (auto* item : plot->itemList(QwtPlotItem::Rtti_PlotMarker)) {
    auto* marker = static_cast<QwtPlotMarker*>(item);
    if (marker->label().text() == QStringLiteral("2")) {
      latest_label = marker;
    }
  }
  check(latest_label && latest_label->label().color() == dark_ink &&
            latest_label->label().font().pointSizeF() == 9,
        "Theme must color and size the latest value label");
  const QFont label_font = latest_label->label().font();
  analysis.setAppearance(dark);
  check(penColors() == themed &&
            plot->axisTitle(QwtPlot::yLeft).color() == dark_ink,
        "Repeating the same theme must keep existing appearance");
  analysis.setChannels({first}, 0, 2);
  check(penColors() == themed &&
            plot->axisTitle(QwtPlot::yLeft).color() == dark_ink,
        "Cached series refresh must not reset pen or title colors");
  check(latest_label->label().color() == dark_ink &&
            latest_label->label().font() == label_font,
        "Cached series refresh must preserve latest label color and font");
  first.baseline[2].setY(3);
  analysis.setChannels({first}, 0, 2);
  check(latest_label->label().text() == QStringLiteral("3") &&
            latest_label->label().color() == dark_ink &&
            latest_label->label().font() == label_font,
        "Updating the latest value must preserve its label appearance");
  WavePlotChannel second{"b", "A", {{0, 4}, {1, 5}}, {}};
  analysis.setChannels({first, second}, 0, 2);
  const auto both = penColors();
  check(both.size() == 2 && both.at(1) != QColor(Qt::black),
        "A new curve must receive the current theme color");
  analysis.setMode(WaveAnalysis::Mode::Histogram);
  check(
      plot->axisTitle(QwtPlot::xBottom)
              .text()
              .startsWith(QStringLiteral("数值")) &&
          plot->axisTitle(QwtPlot::xBottom).color() == dark_ink &&
          penColors() == both,
      "A mode change must refresh the axis title without losing theme colors");
}

void mouse(QWidget* target, QEvent::Type type, const QPoint& point,
           Qt::MouseButton button, Qt::MouseButtons buttons) {
  QMouseEvent event(type, point, target->mapToGlobal(point), button, buttons,
                    Qt::NoModifier);
  QApplication::sendEvent(target, &event);
}

QMenu* cursorMenu(WaveAnalysis& analysis, QwtPlot* plot, double value) {
  const QPoint point(qRound(plot->transform(QwtPlot::xBottom, value)), 40);
  QContextMenuEvent event(QContextMenuEvent::Mouse, point,
                          plot->canvas()->mapToGlobal(point));
  QApplication::sendEvent(plot->canvas(), &event);
  auto* menu = analysis.findChild<QMenu*>("waveAnalysisCursorMenu");
  check(menu && menu->isVisible(), "Cursor context menu was not opened");
  return menu;
}
}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  try {
    checkSpectrumPointCounts();
    checkHistogramCacheSemantics();
    checkAnalysisAppearanceUpdates();
    WaveAnalysis analysis;
    auto* plot = analysis.findChild<QwtPlot*>("waveAnalysisPlot");
    check(plot, "Analysis chart missing");
    const double missing = std::numeric_limits<double>::quiet_NaN();
    WavePlotChannel current{
        "iq", "A", {{0, 100}, {1, 0}, {2, 1}, {3, 2}, {4, missing}}, {}};
    analysis.setChannels({current}, 0.5, 3.0);
    check(onlyCurve(*plot).sample(0).y() == 2.0,
          "Bar did not use final visible sample");
    auto* baseline =
        analysis.findChild<QDoubleSpinBox*>("waveAnalysisBaseline");
    check(baseline, "Bar baseline control missing");
    baseline->setValue(-1.0);
    check(onlyCurve(*plot).baseline() == -1.0, "Bar baseline did not update");
    const double bar_width = onlyCurve(*plot).pen().widthF();
    analysis.setPlotFormat(3.0, 2, 1);
    check(onlyCurve(*plot).pen().widthF() == bar_width,
          "Line width adjustment must not change bars");
    const auto bar_axes = analysis.rangeAxes();
    check(bar_axes.size() == 1 && bar_axes.front().label.contains("A") &&
              bar_axes.front().apply(-2.75, 3.5),
          "The bar chart must offer only its numeric vertical axis");
    analysis.setChannels({current}, 0.5, 3.0);
    check(plot->axisScaleDiv(QwtPlot::yLeft).lowerBound() == -2.75 &&
              plot->axisScaleDiv(QwtPlot::yLeft).upperBound() == 3.5,
          "Refreshing bars must keep the exact manual bounds");
    analysis.resetView();
    check(plot->axisScaleDiv(QwtPlot::yLeft).lowerBound() != -2.75,
          "Reset must restore the computed bar range");
    analysis.setChannels({current}, 0.5, 4.0);
    check(plot->isHidden(),
          "A missing last sample must not be shown as its previous value");
    check(analysis.rangeAxes().isEmpty(),
          "Empty analysis charts must not offer manual ranges");

    analysis.setMode(WaveAnalysis::Mode::Histogram);
    auto* bins = analysis.findChild<QSpinBox*>("waveHistogramBins");
    check(bins, "Histogram bin count control missing");
    bins->setValue(2);
    const auto& hist = onlyCurve(*plot);
    check(
        hist.pen().widthF() == 3.0 &&
            plot->axisScaleDraw(QwtPlot::xBottom)->label(3).text() == "3.00" &&
            plot->axisScaleDraw(QwtPlot::yLeft)->label(3).text() == "3.0",
        "Analysis line width and independent axis formats did not persist");
    check(hist.dataSize() == 6 && hist.sample(1) == QPointF(0.0, 1.0) &&
              hist.sample(3) == QPointF(1.0, 2.0),
          "Histogram included nonvisible values or omitted its upper boundary");
    const auto hist_axes = analysis.rangeAxes();
    check(hist_axes.size() == 2 && hist_axes.at(0).apply(-2.5, 2.75) &&
              hist_axes.at(1).apply(0, 20.5) &&
              !hist_axes.at(1).apply(3, 2),
          "Histograms must accept finite ordered bounds on both axes");
    analysis.setChannels({current}, 0.5, 4.0);
    check(plot->axisScaleDiv(QwtPlot::xBottom).lowerBound() == -2.5 &&
              plot->axisScaleDiv(QwtPlot::xBottom).upperBound() == 2.75 &&
              plot->axisScaleDiv(QwtPlot::yLeft).lowerBound() == 0 &&
              plot->axisScaleDiv(QwtPlot::yLeft).upperBound() == 20.5,
          "Histogram ranges must stay exact on refresh");

    analysis.setMode(WaveAnalysis::Mode::Spectrum);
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
    check(!plot->isHidden(),
          "The complete block before an isolated sample was lost");
    const auto& fft = onlyCurve(*plot);
    check(fft.dataSize() == 17 && fft.sample(4).x() == 8.0 &&
              std::abs(fft.sample(4).y() - 2.0) < 1e-9,
          "Spectrum produced an incorrect bin frequency or amplitude");
    check(std::abs(fft.sample(0).y() - 0.3) < 1e-9,
          "DC must not be doubled in a one-sided spectrum");
    analysis.resize(680, 420);
    analysis.show();
    app.processEvents();
    const QPointF position(plot->transform(QwtPlot::xBottom, 8.0), 40.0);
    QMouseEvent click(QEvent::MouseButtonPress, position, position,
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(plot->canvas(), &click);
    const auto* readout = analysis.findChild<QLabel*>("waveAnalysisReadout");
    check(readout && readout->text().contains("iq  2"),
          "A spectrum cursor must show the nearest bin amplitude");
    auto* axis = plot->axisWidget(QwtPlot::xBottom);
    for (double frequency : {16.0, 24.0}) {
      const QPoint point(qRound(plot->transform(QwtPlot::xBottom, frequency)),
                         10);
      const QPoint at_axis =
          axis->mapFromGlobal(plot->canvas()->mapToGlobal(point));
      mouse(axis, QEvent::MouseButtonDblClick, at_axis, Qt::LeftButton,
            Qt::LeftButton);
    }
    check(readout->toolTip().contains("C  "),
          "Axis double-click did not add a third cursor");
    auto* menu = cursorMenu(analysis, plot, 8.0);
    auto* position_box =
        menu->findChild<QDoubleSpinBox*>("waveAnalysisCursorPosition");
    check(position_box, "Cursor numeric editor missing");
    position_box->setValue(10.25);
    menu->findChild<QPushButton*>()->click();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    check(readout->text().contains("A  10.25 Hz"),
          "Cursor numeric editor rounded a precise position");
    menu = cursorMenu(analysis, plot, 10.25);
    menu->actions().constLast()->trigger();
    menu->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    check(!readout->toolTip().contains("A  ") &&
              readout->toolTip().contains("C  "),
          "Removing a single cursor affected other cursors");
    current.baseline[16].setY(missing);
    analysis.setChannels({current}, 0.0, 1.0);
    check(plot->isHidden(), "Spectrum must not stitch across a missing sample");

    current.baseline[16].setY(1.0);
    for (qsizetype i = 16; i < current.baseline.size(); ++i) {
      current.baseline[i].rx() += 1.0 / 64.0;
    }
    analysis.setChannels({current}, 0.0, 1.0);
    check(plot->isHidden(),
          "Spectrum must not stitch across an irregular time interval");

    analysis.setMode(WaveAnalysis::Mode::Histogram);
    analysis.findChild<QCheckBox*>()->setChecked(false);
    app.processEvents();
    auto* lower = analysis.findChild<QDoubleSpinBox*>("waveHistogramLower");
    auto* canvas = plot->canvas();
    const QPoint edge(qRound(plot->transform(QwtPlot::xBottom, -1.0)), 50);
    const QPoint movement(qRound(plot->transform(QwtPlot::xBottom, -0.6)), 50);
    mouse(canvas, QEvent::MouseButtonPress, edge, Qt::LeftButton,
          Qt::LeftButton);
    mouse(canvas, QEvent::MouseMove, movement, Qt::NoButton, Qt::LeftButton);
    mouse(canvas, QEvent::MouseButtonRelease, movement, Qt::LeftButton,
          Qt::NoButton);
    check(
        lower && std::abs(lower->value() + 0.6) < 0.01,
        "Dragging the histogram range did not update the numeric lower bound");
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
  return 0;
}
