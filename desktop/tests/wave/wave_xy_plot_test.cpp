/** @file wave_xy_plot_test.cpp
 *  @brief 验证李萨如图的时间配对、断线、量程保留和坐标测量。
 */

#include "wave/wave_xy_plot.hpp"

#include <qwt_plot.h>
#include <qwt_plot_curve.h>
#include <qwt_plot_marker.h>
#include <qwt_scale_draw.h>
#include <qwt_scale_widget.h>

#include <QApplication>
#include <QLabel>
#include <QMouseEvent>
#include <QPen>
#include <QWheelEvent>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

#include "appearance/appearance.hpp"
#include "wave/wave_plot.hpp"

using namespace Qt::StringLiterals;

namespace {
void Check(bool condition, const char* message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

QwtPlotCurve* Curve(QwtPlot* chart, Qt::PenStyle style) {
  for (auto* item : chart->itemList(QwtPlotItem::Rtti_PlotCurve)) {
    auto* curve = static_cast<QwtPlotCurve*>(item);
    if (curve->pen().style() == style) {
      return curve;
    }
  }
  throw std::runtime_error("Missing X–Y curve");
}

void Zoom(QWidget* target) {
  const QPointF center(target->rect().center());
  QWheelEvent event(center, target->mapToGlobal(center), {}, QPoint(0, 120),
                    Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
  QApplication::sendEvent(target, &event);
}

void DoubleClickPoint(QwtPlot* chart, QPointF value) {
  auto* canvas = chart->canvas();
  const QPointF pixel(chart->transform(QwtPlot::xBottom, value.x()),
                      chart->transform(QwtPlot::yLeft, value.y()));
  QMouseEvent event(QEvent::MouseButtonDblClick, pixel,
                    canvas->mapToGlobal(pixel), Qt::LeftButton, Qt::LeftButton,
                    Qt::NoModifier);
  QApplication::sendEvent(canvas, &event);
}

QList<QPointF> VisibleMarkers(QwtPlot* chart) {
  QList<QPointF> points;
  for (const auto* item : chart->itemList(QwtPlotItem::Rtti_PlotMarker)) {
    if (item->isVisible()) {
      points.append(static_cast<const QwtPlotMarker*>(item)->value());
    }
  }
  return points;
}
}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  try {
    const double missing = std::numeric_limits<double>::quiet_NaN();
    WavePlotChannel x{u"位置"_s,
                      u"turn"_s,
                      {{0, 4},
                       {1, 5},
                       {1.5, 211},
                       {2, missing},
                       {2, 60},
                       {2, 6},
                       {3, 7},
                       {4, 8}},
                      {{1, 8}, {2, 9}},
                      false,
                      8};
    WavePlotChannel y{u"电流"_s,
                      u"A"_s,
                      {{0, 10}, {1, 20}, {2, 30}, {3, missing}, {4, 50}},
                      {{0, 88}, {1, 90}, {2, 100}, {3, 101}},
                      false,
                      3};
    WavePlotChannel second_y{u"速度"_s, u"turn/s"_s, {{1, 10}, {2, 20}},
                             {},        false,       9};
    WaveXyPlot xy;
    xy.resize(900, 600);
    xy.setChannels(x, {y, second_y}, 0.5, 4.0);
    xy.show();
    app.processEvents();

    const auto plots = xy.findChildren<QwtPlot*>();
    Check(plots.size() == 2, "Y axes must split different units");
    auto* current = plots.front();
    auto* baseline = Curve(current, Qt::SolidLine);
    auto* candidate = Curve(current, Qt::DashLine);
    Check(baseline->dataSize() == 5,
          "Window must contain three pairs and two breaks");
    Check(
        baseline->sample(0) == QPointF(5, 20) &&
            baseline->sample(2) == QPointF(6, 30) &&
            baseline->sample(4) == QPointF(8, 50),
        "Baseline coordinates must use the last finite value at common times");
    Check(baseline->boundingRect() == QRectF(QPointF(5, 20), QPointF(8, 50)),
          "XY bounds must account only for paired points in the closed time "
          "window");
    Check(std::isnan(baseline->sample(1).y()) &&
              std::isnan(baseline->sample(3).y()),
          "Unmatched or missing points must break the line");
    Check(candidate->dataSize() == 2 &&
              candidate->sample(0) == QPointF(8, 90) &&
              candidate->sample(1) == QPointF(9, 100),
          "Candidate values must pair independently from the baseline");

    const auto* baseline_data = baseline->data();
    const auto* candidate_data = candidate->data();
    xy.setChannels(x, {y, second_y}, 0.5, 4.0);
    Check(baseline->data() == baseline_data &&
              candidate->data() == candidate_data,
          "An unchanged source and window must retain the paired series");
    {
      auto updated_x = x;
      updated_x.baseline[1].setY(55);
      xy.setChannels(updated_x, {y, second_y}, 0.5, 4.0);
      Check(baseline->sample(0) == QPointF(55, 20) &&
                candidate->data() == candidate_data,
            "A detached baseline must refresh only its own paired series");
      auto updated_y = y;
      updated_y.candidate[1].setY(990);
      xy.setChannels(updated_x, {updated_y, second_y}, 0.5, 4.0);
      Check(candidate->sample(0) == QPointF(8, 990) &&
                baseline->sample(0) == QPointF(55, 20),
            "A detached Y source must invalidate the candidate pairing");
      updated_x.baseline[1].setY(56);
      xy.setChannels(updated_x, {updated_y, second_y}, 0.5, 4.0);
      Check(baseline->sample(0) == QPointF(56, 20),
            "Editing a previously supplied source must invalidate its pairing");
    }
    xy.setChannels(x, {y, second_y}, 0.5, 4.0);
    Check(baseline->sample(0) == QPointF(5, 20) &&
              candidate->sample(0) == QPointF(8, 90),
          "Returning to the original source must restore both paired series");

    auto* measurement = xy.findChild<QLabel*>(u"waveGestureHint"_s);
    Check(measurement != nullptr, "Missing X–Y measurement readout");
    const QPointF first_point(5, 20);
    const QPointF second_point(6, 30);
    DoubleClickPoint(current, first_point);
    Check(VisibleMarkers(current) == QList<QPointF>{first_point} &&
              measurement->text().contains(u"5 turn"_s) &&
              measurement->toolTip().contains(u"基线"_s),
          "A selected sample must show coordinates and identify its source");
    DoubleClickPoint(current, second_point);
    Check(VisibleMarkers(current).size() == 2 &&
              measurement->text().contains(u"ΔX  +1 turn"_s) &&
              measurement->text().contains(u"ΔY  +10 A"_s),
          "Two selected samples must show signed coordinate differences");
    DoubleClickPoint(current, {5.5, 25});
    Check(VisibleMarkers(current).empty() &&
              !measurement->text().contains(u"ΔX"_s),
          "A click on the line break must clear measurements instead of "
          "interpolating a sample");
    DoubleClickPoint(current, first_point);
    DoubleClickPoint(plots.back(), {5, 10});
    Check(VisibleMarkers(current).empty() &&
              VisibleMarkers(plots.back()).size() == 1 &&
              measurement->text().contains(u"10 turn/s"_s),
          "Changing plots must start a measurement with the new axis units");
    DoubleClickPoint(current, first_point);
    DoubleClickPoint(current, second_point);

    const double y_span = current->axisScaleDiv(QwtPlot::yLeft).range();
    const double x_span = current->axisScaleDiv(QwtPlot::xBottom).range();
    Zoom(current->axisWidget(QwtPlot::xBottom));
    const double zoomed_span = current->axisScaleDiv(QwtPlot::xBottom).range();
    Check(zoomed_span < x_span &&
              current->axisScaleDiv(QwtPlot::yLeft).range() == y_span,
          "A wheel action on the X axis must zoom X only");
    Zoom(current->canvas());
    Check(current->axisScaleDiv(QwtPlot::xBottom).range() < zoomed_span &&
              current->axisScaleDiv(QwtPlot::yLeft).range() < y_span,
          "Canvas zoom must scale both axes");
    Check(VisibleMarkers(current).size() == 2 &&
              measurement->text().contains(u"ΔY  +10 A"_s),
          "Zoom must not change the measured coordinates");
    const double retained_span =
        current->axisScaleDiv(QwtPlot::xBottom).range();
    const auto auto_x = current->axisScaleDraw(QwtPlot::xBottom)->label(5).text();
    const auto auto_y = current->axisScaleDraw(QwtPlot::yLeft)->label(20).text();
    xy.setPlotFormat(3.25, 2, 1);
    Check(baseline->pen().widthF() == 3.25 && candidate->pen().widthF() == 3.25 &&
              candidate->pen().style() == Qt::DashLine &&
              current->axisScaleDraw(QwtPlot::xBottom)->label(5).text() == u"5.00"_s &&
              current->axisScaleDraw(QwtPlot::yLeft)->label(20).text() == u"20.0"_s &&
              current->axisScaleDiv(QwtPlot::xBottom).range() == retained_span,
          "XY formatting must keep the manual scale and curve styles");
    xy.setChannels(x, {y, second_y}, 2.0, 4.0);
    Check(xy.findChildren<QwtPlot*>().front() == current &&
              Curve(current, Qt::SolidLine) == baseline &&
              current->axisScaleDiv(QwtPlot::xBottom).range() == retained_span,
          "Sample refresh must reuse curves and keep manual scales");
    Check(VisibleMarkers(current) == QList<QPointF>{second_point} &&
              !measurement->text().contains(u"ΔX"_s),
          "Refresh must remove expired samples and retain matching points");
    xy.resetView();
    Check(current->axisAutoScale(QwtPlot::xBottom) &&
              current->axisAutoScale(QwtPlot::yLeft) &&
              current->axisScaleDiv(QwtPlot::xBottom).contains(8.0),
          "Reset must restore automatic fitting of the current samples");
    const auto ranges = xy.rangeAxes();
    Check(ranges.size() == 4 && ranges.at(0).label.contains(u"turn"_s) &&
              ranges.at(3).label.contains(u"turn/s"_s),
          "Range targets must identify the axes of each nonempty chart");
    Check(ranges.at(0).apply(-2.5, 10.25) &&
              ranges.at(1).apply(4.5, 105.25) &&
              !ranges.at(1).apply(8, 8),
          "Manual XY bounds must accept valid input and reject equal limits");
    xy.setChannels(x, {y, second_y}, 1.0, 4.0);
    Check(current->axisScaleDiv(QwtPlot::xBottom).lowerBound() == -2.5 &&
              current->axisScaleDiv(QwtPlot::xBottom).upperBound() == 10.25 &&
              current->axisScaleDiv(QwtPlot::yLeft).lowerBound() == 4.5 &&
              current->axisScaleDiv(QwtPlot::yLeft).upperBound() == 105.25 &&
              plots.back()->axisAutoScale(QwtPlot::yLeft),
          "Manual XY bounds must stay exact on refresh and affect one chart");
    const auto* manually_scaled_data = baseline->data();
    const AppearanceTheme dark_theme({QColor("#202020"), QColor("#303030"),
                                       QColor("#efefef"), QColor("#d08040")});
    xy.setAppearance(dark_theme);
    xy.setChannels(x, {y, second_y}, 1.0, 4.0);
    Check(baseline->data() == manually_scaled_data &&
              current->canvasBackground().color() == dark_theme.plotCanvas() &&
              current->axisScaleDiv(QwtPlot::xBottom).lowerBound() == -2.5 &&
              current->axisScaleDiv(QwtPlot::xBottom).upperBound() == 10.25 &&
              current->axisScaleDiv(QwtPlot::yLeft).lowerBound() == 4.5 &&
              current->axisScaleDiv(QwtPlot::yLeft).upperBound() == 105.25,
          "An appearance update and cached refresh must preserve manual bounds");
    xy.setAppearance(AppearanceTheme{});
    xy.resetView();
    Check(current->axisAutoScale(QwtPlot::xBottom) &&
              current->axisAutoScale(QwtPlot::yLeft),
          "Reset must unlock both manually configured XY axes");
    xy.setChannels(x, {y, second_y}, 3.5, 3.9);
    Check(current->isHidden(),
          "A time window without paired samples must hide empty plots");
    Check(xy.rangeAxes().isEmpty() && !ranges.at(0).apply(0, 1),
          "Empty XY charts must not offer or accept manual ranges");
    Check(VisibleMarkers(current).empty(),
          "An empty window must clear its markers");

    const WavePlotChannel position_ref{
        u"参考位置"_s, u"turn"_s, {{0, 14}, {1, 15}}, {}, false, 10};
    const WavePlotChannel duty{u"占空比"_s, {},    {{0, 0.2}, {1, 0.3}},
                               {},          false, 5};
    xy.setCompact(true);
    xy.setChannels({x, position_ref, duty}, {y, second_y}, 0.0, 4.0);
    const auto multi_x = xy.findChildren<QwtPlot*>();
    Check(!ranges.at(0).apply(0, 1),
          "A stale range target must not edit a rebuilt XY chart");
    Check(multi_x.size() == 4,
          "Only X/Y pairs with the same axis units should share a plot");
    auto* shared_current = multi_x.front();
    Check(Curve(shared_current, Qt::SolidLine)->pen().widthF() == 3.25 &&
              shared_current->axisScaleDraw(QwtPlot::xBottom)->label(5).text() == u"5.00"_s &&
              shared_current->axisScaleDraw(QwtPlot::yLeft)->label(20).text() == u"20.0"_s,
          "New XY plots must apply the selected formatting");
    xy.setPlotFormat(1.6, -1, -1);
    Check(Curve(shared_current, Qt::SolidLine)->pen().widthF() == 1.6 &&
              shared_current->axisScaleDraw(QwtPlot::xBottom)->label(5).text() == auto_x &&
              shared_current->axisScaleDraw(QwtPlot::yLeft)->label(20).text() == auto_y,
          "XY axes must return to automatic formatting");
    Check(shared_current->minimumHeight() == 164 &&
              shared_current->axisTitle(QwtPlot::xBottom).text() == u"turn"_s,
          "The compact shared chart must label the common X-axis unit");
    int compared = 0;
    for (const auto* item :
         shared_current->itemList(QwtPlotItem::Rtti_PlotCurve)) {
      const auto* curve = static_cast<const QwtPlotCurve*>(item);
      if (!curve->isVisible() || curve->pen().style() != Qt::SolidLine) {
        continue;
      }
      ++compared;
      const bool primary = curve->title().text().startsWith(u"位置 × 电流"_s);
      const bool reference =
          curve->title().text().startsWith(u"参考位置 × 电流"_s);
      Check((primary && curve->sample(0) == QPointF(4, 10)) ||
                (reference && curve->sample(0) == QPointF(14, 10)),
            "Each pair must retain its own mapped data and identify both axes");
    }
    Check(compared == 2, "Both X channels must draw against the chosen Y");
    xy.setCompact(false);
    Check(shared_current->minimumHeight() == 240,
          "Leaving split display must restore the full chart height");
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
  return 0;
}
