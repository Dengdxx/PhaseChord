#include "wave_plot.hpp"

#include <QApplication>
#include <QLabel>
#include <QMouseEvent>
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
    Check(plots.size() == 3, "Units/discrete signals must use separate plots");
    auto* table = plot.findChild<QTableWidget*>();
    Check(table && table->rowCount() == 4, "Expected per-run measurements");
    Check(table->isHidden(), "Unset cursors must leave the measurement table collapsed");
    auto* clear = plot.findChild<QPushButton*>(u"clearWaveCursors"_s);
    auto* scroll = plot.findChild<QScrollArea*>(u"wavePlotScroll"_s);
    Check(clear && !clear->isEnabled() && scroll, "Compact cursor controls are missing");
    plot.resize(1000, 600);
    app.processEvents();
    Check(scroll->verticalScrollBar()->maximum() > 0, "Multiple units must be scrollable at short heights");
    for (QwtPlot* chart : plots) {
      Check(chart->canvas()->height() >= 170, "A unit plot canvas was compressed below readable height");
    }
    const int collapsed_height = scroll->height();
    scroll->ensureWidgetVisible(plots.back()->canvas());
    app.processEvents();
    Check(scroll->viewport()->rect().contains(plots.back()->canvas()->mapTo(
              scroll->viewport(), plots.back()->canvas()->rect().center())),
          "Last unit plot cursor target must be reachable by scrolling");

    Cursor(plots.back(), 0.03, false);
    app.processEvents();
    Check(!table->isHidden() && clear->isEnabled(), "First cursor must expose measurements and clear action");
    Check(scroll->height() < collapsed_height, "Collapsed readout failed to return space to charts");
    scroll->ensureWidgetVisible(plots.back()->canvas());
    app.processEvents();
    Cursor(plots.back(), 3.02, false);
    scroll->verticalScrollBar()->setValue(0);
    app.processEvents();
    Check(Cell(table, 0, 2) == u"0 A"_s && Cell(table, 0, 3) == u"6 A"_s &&
              Cell(table, 0, 4) == u"+6 A"_s, "Cursor snap or signed amplitude is incorrect");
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
    Check(Cell(table, 0, 4) == u"-4 A"_s && Cell(table, 1, 4) == u"-4 A"_s,
          "Reverse cursors must retain signed differences");
    Check(table->item(1, 2)->toolTip().contains(u"3 s"_s),
          "Candidate cursor must report its actual sample time");

    int candidate_segments = 0;
    for (QwtPlotItem* item : plots[0]->itemList(QwtPlotItem::Rtti_PlotCurve)) {
      auto* curve = static_cast<QwtPlotCurve*>(item);
      if (curve->title().text().contains(u"候选"_s)) {
        ++candidate_segments;
        Check(curve->dataSize() == 1, "Curve crossed a missing sample gap");
      }
    }
    Check(candidate_segments == 2, "Missing-data curve must split into real segments");
    for (QwtPlotItem* item : plots[0]->itemList(QwtPlotItem::Rtti_PlotCurve)) {
      Check(!item->title().text().contains(u"基准"_s), "Plot legend must use consistent baseline terminology");
    }

    Zoom(plots[0], 2, 120);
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
    Check(plots[0]->axisScaleDiv(QwtPlot::xBottom).lowerBound() == 0 &&
              plots[0]->axisScaleDiv(QwtPlot::xBottom).upperBound() == 4,
          "Reset failed to restore full range");

    Zoom(plots[0], 2, 120);
    const auto retained_min = plots[0]->axisScaleDiv(QwtPlot::xBottom).lowerBound();
    plot.setChannels({speed}, false);
    plots = plot.findChildren<QwtPlot*>();
    Check(plots.size() == 1 && table->rowCount() == 1, "Channel selection left stale plots/readouts");
    Check(std::abs(plots[0]->axisScaleDiv(QwtPlot::xBottom).lowerBound() - retained_min) < 1e-10,
          "Channel selection lost the time window");
    Check(Cell(table, 0, 4) == u"-20 turns/s"_s, "Channel selection lost cursor times");
    clear->click();
    app.processEvents();
    Check(table->isHidden() && !clear->isEnabled(), "Clear must return to compact cursor presentation");

    current.candidate = {{1.2, 10}, {2.8, 14}};
    plot.setChannels({current});
    plots = plot.findChildren<QwtPlot*>();
    app.processEvents();
    Cursor(plots[0], 2.81, false);
    Cursor(plots[0], 1.21, true);
    Check(Cell(table, 1, 2) == u"14 A"_s && Cell(table, 1, 3) == u"10 A"_s,
          "Cursor failed to snap to a candidate sample with a different time grid");
    Check(table->item(1, 2)->toolTip().contains(u"2.8 s"_s) &&
              table->item(0, 2)->toolTip().contains(u"3 s"_s),
          "Each record must use its real sample time");
    WavePlotChannel short_record{u"短记录"_s, u"A"_s, {{0, 0}, {0.05, 2}, {0.1, 4}}, {}, false};
    plot.setChannels({short_record});
    plots = plot.findChildren<QwtPlot*>();
    app.processEvents();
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
