/** @file wave_plot_test.cpp
 *  @brief 覆盖 WavePlot：按单位/离散性分图、共享时间轴、游标吸附与读数、缩放平移及通道替换。
 */

#include "wave_plot.hpp"

#include "appearance.hpp"

#include <QApplication>
#include <QLabel>
#include <QMouseEvent>
#include <QPen>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QTableWidget>
#include <QWheelEvent>

#include <qwt_plot.h>
#include <qwt_plot_curve.h>
#include <qwt_scale_div.h>
#include <qwt_scale_draw.h>
#include <qwt_text.h>

#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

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
}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  try {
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
    Check(table && table->rowCount() == 4, "Expected per-run measurements");
    Check(table->isHidden(), "Unset cursors must leave the measurement table collapsed");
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
    Check(!table->isHidden() && clear->isEnabled(), "First cursor must expose measurements and clear action");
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

    int candidate_segments = 0;
    // 缺测把候选曲线切成两段单点，不能用直线跨越未知区间。
    for (QwtPlotItem* item : plots[0]->itemList(QwtPlotItem::Rtti_PlotCurve)) {
      auto* curve = static_cast<QwtPlotCurve*>(item);
      if (curve->title().text().contains(u"候选"_s)) {
        ++candidate_segments;
        Check(curve->dataSize() == 1, "Curve crossed a missing sample gap");
      }
    }
    Check(candidate_segments == 2, "Missing-data curve must split into real segments");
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
    plot.setChannels({});
    Check(plot.findChildren<QwtPlot*>().empty() && table->isHidden(), "Empty channel selection failed");
    std::cout << "wave_plot_test passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
