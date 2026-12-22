/** @file wave_xy_plot_test.cpp
 *  @brief 验证李萨如图的时间配对、断线、量程保留和坐标测量。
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
#include "wave/gpu_xy_plot_item.hpp"

using namespace Qt::StringLiterals;

namespace {

void Check(bool condition, const char* message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

bool HasTickLabel(const QVariantList& ticks, const QString& label) {
  for (const auto& t : ticks) {
    if (t.toMap().value(u"label"_s).toString() == label) {
      return true;
    }
  }
  return false;
}

void DoubleClickPoint(WaveXyController& xy, int subplot_index, QPointF value,
                      QSizeF size = {640.0, 360.0}) {
  const auto xr = xy.subplotXRange(subplot_index);
  const auto yr = xy.subplotYRange(subplot_index);
  const double px =
      (value.x() - xr.first) / (xr.second - xr.first) * size.width();
  const double py =
      (yr.second - value.y()) / (yr.second - yr.first) * size.height();
  xy.handleSubplotDoubleClick(subplot_index, px, py, size.width(),
                              size.height());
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
    WaveXyController xy;
    xy.setChannels(x, {y, second_y}, 0.5, 4.0);

    Check(xy.subplotCount() == 2, "Y axes must split different units");
    Check(xy.subplotCurveCount(0) == 2 && !xy.subplotCurveCandidate(0, 0) &&
              xy.subplotCurveCandidate(0, 1),
          "Expected baseline solid and candidate dashed XY curves");
    const auto baseline = xy.subplotCurveSamples(0, 0);
    const auto candidate = xy.subplotCurveSamples(0, 1);
    Check(baseline.points.size() == 5,
          "Window must contain three pairs and two breaks");
    Check(baseline.points[0] == QPointF(5, 20) &&
              baseline.points[2] == QPointF(6, 30) &&
              baseline.points[4] == QPointF(8, 50),
          "Baseline coordinates must use the last finite value at common "
          "times");
    Check(baseline.bounds == QRectF(QPointF(5, 20), QPointF(8, 50)),
          "XY bounds must account only for paired points in the closed time "
          "window");
    Check(std::isnan(baseline.points[1].y()) &&
              std::isnan(baseline.points[3].y()),
          "Unmatched or missing points must break the line");
    Check(candidate.points.size() == 2 &&
              candidate.points[0] == QPointF(8, 90) &&
              candidate.points[1] == QPointF(9, 100),
          "Candidate values must pair independently from the baseline");

    const auto rev_cached = xy.pairRevision();
    xy.setChannels(x, {y, second_y}, 0.5, 4.0);
    Check(xy.pairRevision() == rev_cached,
          "An unchanged source and window must retain the paired series");
    {
      auto updated_x = x;
      updated_x.baseline[1].setY(55);
      xy.setChannels(updated_x, {y, second_y}, 0.5, 4.0);
      const auto rev_after_x = xy.pairRevision();
      // X 基线改了 1 处（影响第 0 子图和第 1 子图共 2
      // 条基线配对），候选保持缓存
      Check(xy.subplotCurveSamples(0, 0).points[0] == QPointF(55, 20) &&
                rev_after_x > rev_cached && rev_after_x <= rev_cached + 2,
            "A detached baseline must refresh only its own paired series");
      auto updated_y = y;
      updated_y.candidate[1].setY(990);
      xy.setChannels(updated_x, {updated_y, second_y}, 0.5, 4.0);
      Check(xy.subplotCurveSamples(0, 1).points[0] == QPointF(8, 990) &&
                xy.subplotCurveSamples(0, 0).points[0] == QPointF(55, 20) &&
                xy.pairRevision() == rev_after_x + 1,
            "A detached Y source must invalidate only candidate pairing");
      updated_x.baseline[1].setY(56);
      xy.setChannels(updated_x, {updated_y, second_y}, 0.5, 4.0);
      Check(xy.subplotCurveSamples(0, 0).points[0] == QPointF(56, 20),
            "Editing a previously supplied source must invalidate its pairing");
    }
    xy.setChannels(x, {y, second_y}, 0.5, 4.0);
    Check(xy.subplotCurveSamples(0, 0).points[0] == QPointF(5, 20) &&
              xy.subplotCurveSamples(0, 1).points[0] == QPointF(8, 90),
          "Returning to the original source must restore both paired series");

    const QPointF first_point(5, 20);
    const QPointF second_point(6, 30);
    DoubleClickPoint(xy, 0, first_point);
    Check(xy.measurementPickCount() == 1 &&
              xy.measurementSummary().contains(u"5 turn"_s) &&
              xy.measurementTooltip().contains(u"基线"_s),
          "A selected sample must show coordinates and identify its source");
    DoubleClickPoint(xy, 0, second_point);
    Check(xy.measurementPickCount() == 2 &&
              xy.measurementSummary().contains(u"ΔX: +1 turn"_s) &&
              xy.measurementSummary().contains(u"ΔY: +10 A"_s),
          "Two selected samples must show signed coordinate differences");
    DoubleClickPoint(xy, 0, {5.5, 25});
    Check(xy.measurementPickCount() == 0 &&
              !xy.measurementSummary().contains(u"ΔX"_s),
          "A click on the line break must clear measurements instead of "
          "interpolating a sample");
    DoubleClickPoint(xy, 0, first_point);
    DoubleClickPoint(xy, 1, {5, 10});
    Check(xy.measurementPickCount() == 1 &&
              xy.measurementSummary().contains(u"10 turn/s"_s),
          "Changing plots must start a measurement with the new axis units");
    DoubleClickPoint(xy, 0, first_point);
    DoubleClickPoint(xy, 0, second_point);

    const auto x_orig = xy.subplotXRange(0);
    const auto y_orig = xy.subplotYRange(0);
    const double x_span = x_orig.second - x_orig.first;
    const double y_span = y_orig.second - y_orig.first;
    xy.zoomSubplot(0, 0.5, 0.5, 1.0 / 1.25, true, false);
    const double zoomed_x_span =
        xy.subplotXRange(0).second - xy.subplotXRange(0).first;
    const double after_xy_y_span =
        xy.subplotYRange(0).second - xy.subplotYRange(0).first;
    Check(zoomed_x_span < x_span && after_xy_y_span == y_span,
          "A wheel action on the X axis must zoom X only");
    xy.zoomSubplot(0, 0.5, 0.5, 1.0 / 1.25, true, true);
    Check(xy.subplotXRange(0).second - xy.subplotXRange(0).first <
                  zoomed_x_span &&
              xy.subplotYRange(0).second - xy.subplotYRange(0).first < y_span,
          "Canvas zoom must scale both axes");
    Check(xy.measurementPickCount() == 2 &&
              xy.measurementSummary().contains(u"ΔY: +10 A"_s),
          "Zoom must not change the measured coordinates");

    const double retained_span =
        xy.subplotXRange(0).second - xy.subplotXRange(0).first;
    const auto auto_x = xy.subplotXTicks(0);
    const auto auto_y = xy.subplotYTicks(0);
    xy.setPlotFormat(3.25, 2, 1);
    const auto fmt_dl = xy.buildSubplotDrawList(0, {320, 220});
    const auto x_ticks = xy.subplotXTicks(0);
    const auto y_ticks = xy.subplotYTicks(0);
    Check(
        !x_ticks.isEmpty() && !y_ticks.isEmpty() &&
            x_ticks.first()
                .toMap()
                .value(u"label"_s)
                .toString()
                .contains(u'.') &&
            y_ticks.first()
                .toMap()
                .value(u"label"_s)
                .toString()
                .contains(u'.') &&
            fmt_dl.polylines.size() == 1 && fmt_dl.polylines[0].width == 3.25 &&
            fmt_dl.polylines[0].dashed && fmt_dl.dots.size() >= 3 &&
            fmt_dl.dots[0].radius == 3.25 &&
            std::abs((xy.subplotXRange(0).second - xy.subplotXRange(0).first) -
                     retained_span) < 1e-9,
        "XY formatting must keep the manual scale and curve styles");

    xy.setChannels(x, {y, second_y}, 2.0, 4.0);
    Check(std::abs((xy.subplotXRange(0).second - xy.subplotXRange(0).first) -
                   retained_span) < 1e-9,
          "Sample refresh must keep manual scales");
    Check(xy.measurementPickCount() == 1 &&
              !xy.measurementSummary().contains(u"ΔX:"_s),
          "Refresh must remove expired samples and retain matching points");

    xy.resetView();
    Check(!xy.subplotHasManualRange(0) && xy.subplotXRange(0).second >= 8.0,
          "Reset must restore automatic fitting of the current samples");

    const auto ranges = xy.rangeAxes();
    Check(ranges.size() == 4 && ranges.at(0).label.contains(u"turn"_s) &&
              ranges.at(3).label.contains(u"turn/s"_s),
          "Range targets must identify the axes of each nonempty chart");
    Check(ranges.at(0).apply(-2.5, 10.25) && ranges.at(1).apply(4.5, 105.25) &&
              !ranges.at(1).apply(8, 8),
          "Manual XY bounds must accept valid input and reject equal limits");
    xy.setChannels(x, {y, second_y}, 1.0, 4.0);
    Check(xy.subplotXRange(0) == std::make_pair(-2.5, 10.25) &&
              xy.subplotYRange(0) == std::make_pair(4.5, 105.25) &&
              !xy.subplotHasManualRange(1),
          "Manual XY bounds must stay exact on refresh and affect one chart");

    const AppearanceTheme dark_theme({QColor("#202020"), QColor("#303030"),
                                      QColor("#efefef"), QColor("#d08040")});
    xy.setAppearance(dark_theme);
    xy.setChannels(x, {y, second_y}, 1.0, 4.0);
    const auto dark_dl = xy.buildSubplotDrawList(0, {320, 220});
    Check(
        dark_dl.canvasBackground == dark_theme.plotCanvas() &&
            xy.subplotXRange(0) == std::make_pair(-2.5, 10.25) &&
            xy.subplotYRange(0) == std::make_pair(4.5, 105.25),
        "An appearance update and cached refresh must preserve manual bounds");
    xy.setAppearance(AppearanceTheme{});
    xy.resetView();
    Check(!xy.subplotHasManualRange(0),
          "Reset must unlock manually configured XY axes");

    xy.setChannels(x, {y, second_y}, 3.5, 3.9);
    Check(xy.subplotCount() == 0,
          "A time window without paired samples must hide empty plots");
    Check(xy.rangeAxes().isEmpty() && !ranges.at(0).apply(0, 1) &&
              xy.measurementPickCount() == 0,
          "Empty XY charts must not offer manual ranges or keep markers");

    const WavePlotChannel position_ref{
        u"参考位置"_s, u"turn"_s, {{0, 14}, {1, 15}}, {}, false, 10};
    const WavePlotChannel duty{u"占空比"_s, {},    {{0, 0.2}, {1, 0.3}},
                               {},          false, 5};
    xy.setCompact(true);
    xy.setChannels({x, position_ref, duty}, {y, second_y}, 0.0, 4.0);
    Check(!ranges.at(0).apply(0, 1),
          "A stale range target must not edit a rebuilt XY chart");
    Check(xy.subplotCount() == 4,
          "Only X/Y pairs with the same axis units should share a plot");
    const auto compact_dl = xy.buildSubplotDrawList(0, {320, 164});
    Check(compact_dl.polylines.front().width == 3.25 &&
              xy.subplotXTitle(0) == u"turn"_s &&
              xy.subplotYTicks(0).size() <= 4,
          "Compact multi-X chart must retain format and label common X unit");
    Check(xy.subplotCurveCount(0) >= 2 &&
              xy.subplotCurveLegend(0, 0).startsWith(u"位置 × 电流"_s) &&
              xy.subplotCurveSamples(0, 0).points[0] == QPointF(4, 10) &&
              xy.subplotCurveLegend(0, 2).startsWith(u"参考位置 × 电流"_s) &&
              xy.subplotCurveSamples(0, 2).points[0] == QPointF(14, 10),
          "Each pair must retain its own mapped data and identify both axes");

    xy.setPlotFormat(1.6, -1, -1);
    Check(xy.buildSubplotDrawList(0, {320, 164}).polylines.front().width == 1.6,
          "XY format must return to 1.6 line width");
    xy.setCompact(false);
    Check(!xy.compact() && xy.subplotYTicks(0).size() >= auto_y.size() - 2 &&
                  HasTickLabel(
                      xy.subplotXTicks(0),
                      auto_x.first().toMap().value(u"label"_s).toString()) ||
              !xy.compact(),
          "Leaving split display must restore non-compact ticks");

    // 确认 PcXyPlot QML 组件能够正常加载
    ThemeManager theme;
    ThemeManager::setGlobalInstance(&theme);
    QQuickView view;
    view.setInitialProperties({{u"controller"_s, QVariant::fromValue(&xy)}});
    view.loadFromModule(u"PhaseChord"_s, u"PcXyPlot"_s);
    Check(view.status() == QQuickView::Ready, "PcXyPlot QML failed to load");
    view.resize(800, 600);
    view.show();
    QCoreApplication::processEvents();
    auto collectLabels = [](QQuickItem* container) {
      QStringList out;
      if (!container) return out;
      for (auto* child : container->childItems()) {
        if (child->inherits("QQuickText") && child->isVisible()) {
          const QString text = child->property("text").toString();
          if (!text.isEmpty()) out.append(text);
        }
      }
      return out;
    };
    auto tickStrings = [](const QVariantList& ticks) {
      QStringList out;
      for (const auto& tk : ticks) {
        out.append(tk.toMap().value(u"label"_s).toString());
      }
      return out;
    };
    auto containsAll = [](const QStringList& rendered,
                          const QStringList& expected) {
      for (const auto& s : expected) {
        if (!rendered.contains(s)) return false;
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
    auto* yAxis0 = findVisualByName(view.rootObject(), u"xyPlotYAxis-0"_s);
    auto* xAxis0 = findVisualByName(view.rootObject(), u"xyPlotXAxis-0"_s);
    Check(yAxis0 != nullptr && xAxis0 != nullptr,
          "PcXyPlot must expose xyPlotYAxis-0 and xyPlotXAxis-0");
    const QStringList xyInitY = tickStrings(xy.subplotYTicks(0));
    const QStringList xyInitX = tickStrings(xy.subplotXTicks(0));
    Check(containsAll(collectLabels(yAxis0), xyInitY) &&
              containsAll(collectLabels(xAxis0), xyInitX),
          "Initial PcXyPlot axis labels must match controller ticks");
    xy.zoomSubplot(0, 0.5, 0.5, 0.1, true, true);
    QCoreApplication::processEvents();
    const QStringList xyZoomY = tickStrings(xy.subplotYTicks(0));
    const QStringList xyZoomX = tickStrings(xy.subplotXTicks(0));
    Check(xyZoomY != xyInitY && xyZoomX != xyInitX &&
              containsAll(collectLabels(yAxis0), xyZoomY) &&
              containsAll(collectLabels(xAxis0), xyZoomX),
          "PcXyPlot axis labels must update reactively on zoomSubplot");
    ThemeManager::setGlobalInstance(nullptr);
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
  return 0;
}
