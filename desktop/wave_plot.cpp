#include "wave_plot.hpp"

#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollArea>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <qwt_legend.h>
#include <qwt_plot.h>
#include <qwt_plot_canvas.h>
#include <qwt_plot_curve.h>
#include <qwt_plot_grid.h>
#include <qwt_plot_layout.h>
#include <qwt_plot_marker.h>
#include <qwt_scale_draw.h>
#include <qwt_scale_map.h>
#include <qwt_scale_widget.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>

using namespace Qt::StringLiterals;

namespace {
enum Cursor { A, B };
enum Run { Baseline, Candidate };

const std::array<QColor, 8> kChannelColors{
    QColor("#7848a9"), QColor("#a23055"), QColor("#755e9e"), QColor("#26725e"),
    QColor("#aa4e22"), QColor("#b43e61"), QColor("#2b6972"), QColor("#3c4a5d")};
const std::array<QColor, 2> kCursorColors{QColor("#7f2651"), QColor("#155b41")};

QwtText PlotLabel(const QString& text, const QFont& font) {
  QwtText label(text, QwtText::PlainText);
  label.setFont(font);
  label.setColor(QColor("#65584a"));
  return label;
}

class TimeScaleDraw : public QwtScaleDraw {
 public:
  explicit TimeScaleDraw(bool milliseconds) : milliseconds_(milliseconds) {}

  QwtText label(double seconds) const override {
    return QwtText(QString::number(seconds * (milliseconds_ ? 1000.0 : 1.0), 'g', 7));
  }

 private:
  bool milliseconds_;
};

const QPointF* NearestSample(const QVector<QPointF>& samples, double time, bool within_range) {
  if (samples.empty() || (within_range && (time < samples.front().x() || time > samples.back().x()))) {
    return nullptr;
  }
  auto next = std::lower_bound(samples.cbegin(), samples.cend(), time,
                                     [](const QPointF& sample, double value) { return sample.x() < value; });
  while (next != samples.cend() && !std::isfinite(next->y()) && next + 1 != samples.cend() &&
         (next + 1)->x() == next->x()) {
    ++next;
  }
  if (!within_range) {
    auto previous = next;
    while (next != samples.cend() && !std::isfinite(next->y())) {
      ++next;
    }
    while (previous != samples.cbegin()) {
      --previous;
      if (std::isfinite(previous->y())) {
        return next == samples.cend() || time - previous->x() <= next->x() - time
                   ? &*previous : &*next;
      }
    }
    return next == samples.cend() ? nullptr : &*next;
  }
  if (next != samples.cend() && next->x() == time) {
    return &*next;
  }
  if (next == samples.cbegin()) {
    return &*next;
  }
  if (next == samples.cend() || time - (next - 1)->x() <= next->x() - time) {
    return &*(next - 1);
  }
  return &*next;
}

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

QString RunName(Run run) {
  return run == Baseline ? u"基线"_s : u"候选"_s;
}

const QVector<QPointF>& Samples(const WavePlotChannel& channel, Run run) {
  return run == Baseline ? channel.baseline : channel.candidate;
}

void SetCell(QTableWidget* table, int row, int column, const QString& value,
             const QString& tooltip = {}) {
  auto* item = new QTableWidgetItem(value);
  item->setToolTip(tooltip.isEmpty() ? value : tooltip);
  table->setItem(row, column, item);
}
}  // namespace

struct WavePlot::State {
  struct Plot {
    QString unit;
    bool discrete;
    QwtPlot* widget;
    std::array<QwtPlotMarker*, 2> markers;
  };

  explicit State(WavePlot* owner);
  void rebuild(WavePlot* owner);
  void setTimeRange(double minimum, double maximum);
  void placeCursor(Cursor cursor, const Plot& plot, double time);
  void updateReadouts();

  QVBoxLayout* plot_layout;
  QScrollArea* plot_scroll;
  QLabel* empty;
  QLabel* interaction;
  QLabel* cursor_times;
  QPushButton* clear_cursors;
  QTableWidget* readouts;
  QVector<WavePlotChannel> channels;
  QVector<Plot> plots;
  std::array<std::optional<double>, 2> cursor_time{};
  double full_min = 0.0;
  double full_max = 1.0;
  double view_min = 0.0;
  double view_max = 1.0;
  Qt::MouseButton drag_button = Qt::NoButton;
  Cursor drag_cursor = A;
  double drag_origin = 0.0;
  double drag_view_min = 0.0;
  double drag_view_max = 1.0;
};

WavePlot::State::State(WavePlot* owner) {
  auto* layout = new QVBoxLayout(owner);
  owner->setObjectName(u"wavePlotPanel"_s);
  owner->setAttribute(Qt::WA_StyledBackground);
  layout->setContentsMargins(14, 10, 14, 10);
  layout->setSpacing(8);
  empty = new QLabel(u"选择记录和通道以显示波形。"_s, owner);
  empty->setObjectName(u"muted"_s);
  layout->addWidget(empty);
  auto* plot_host = new QWidget(owner);
  plot_layout = new QVBoxLayout(plot_host);
  plot_layout->setContentsMargins(0, 0, 0, 0);
  plot_layout->setSizeConstraint(QLayout::SetMinimumSize);
  plot_scroll = new QScrollArea(owner);
  plot_scroll->setObjectName(u"wavePlotScroll"_s);
  plot_scroll->setFrameShape(QFrame::NoFrame);
  plot_scroll->setWidgetResizable(true);
  plot_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  plot_scroll->setWidget(plot_host);
  layout->addWidget(plot_scroll, 1);

  interaction = new QLabel(u"单击设置游标 A、B　·　Shift + 单击调整 B　·　滚轮缩放　·　中键拖动平移"_s, owner);
  interaction->setObjectName(u"waveGestureHint"_s);
  interaction->setWordWrap(true);
  layout->addWidget(interaction);
  cursor_times = new QLabel(owner);
  cursor_times->setObjectName(u"waveCursorTimes"_s);
  cursor_times->setTextFormat(Qt::PlainText);
  cursor_times->setWordWrap(true);
  auto* cursor_header = new QHBoxLayout;
  cursor_header->addWidget(cursor_times, 1);
  clear_cursors = new QPushButton(u"清除游标"_s, owner);
  clear_cursors->setObjectName(u"clearWaveCursors"_s);
  cursor_header->addWidget(clear_cursors);
  layout->addLayout(cursor_header);
  QObject::connect(clear_cursors, &QPushButton::clicked, owner, [this] {
    cursor_time = {};
    updateReadouts();
    for (const Plot& plot : plots) {
      plot.widget->replot();
    }
  });
  readouts = new QTableWidget(0, 5, owner);
  readouts->setShowGrid(false);
  readouts->setHorizontalHeaderLabels({u"通道"_s, u"记录"_s, u"A"_s, u"B"_s, u"Δy (B − A)"_s});
  readouts->setAlternatingRowColors(true);
  readouts->setEditTriggers(QAbstractItemView::NoEditTriggers);
  readouts->verticalHeader()->hide();
  readouts->verticalHeader()->setDefaultSectionSize(28);
  readouts->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
  readouts->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
  layout->addWidget(readouts);
}

WavePlot::WavePlot(QWidget* parent) : QWidget(parent), state_(std::make_unique<State>(this)) {
  state_->rebuild(this);
}

WavePlot::~WavePlot() = default;

void WavePlot::setChannels(QVector<WavePlotChannel> channels, bool reset_view) {
  state_->channels = std::move(channels);
  if (reset_view) {
    state_->cursor_time = {};
  }
  state_->rebuild(this);
  if (reset_view) {
    resetView();
  } else {
    state_->setTimeRange(state_->view_min, state_->view_max);
  }
}

void WavePlot::resetView() {
  state_->setTimeRange(state_->full_min, state_->full_max);
}

void WavePlot::State::rebuild(WavePlot* owner) {
  for (const Plot& plot : plots) {
    plot.widget->canvas()->removeEventFilter(owner);
    delete plot.widget;
  }
  plots.clear();
  drag_button = Qt::NoButton;
  QFont annotationFont = owner->font();
  annotationFont.setPointSizeF(9);
  annotationFont.setWeight(QFont::Normal);

  double minimum = std::numeric_limits<double>::infinity();
  double maximum = -minimum;
  for (qsizetype index = 0; index < channels.size(); ++index) {
    const WavePlotChannel& channel = channels[index];
    if (channel.baseline.empty() && channel.candidate.empty()) {
      continue;
    }
    auto group = std::find_if(plots.begin(), plots.end(), [&channel](const Plot& plot) {
      return plot.unit == channel.unit && plot.discrete == channel.discrete;
    });
    if (group == plots.end()) {
      auto* widget = new QwtPlot(owner);
      widget->setAutoFillBackground(true);
      QPalette palette = widget->palette();
      palette.setColor(QPalette::Window, QColor("#fffcf7"));
      palette.setColor(QPalette::WindowText, QColor("#524537"));
      widget->setPalette(palette);
      auto* canvas = new QwtPlotCanvas(widget);
      canvas->setFrameStyle(QFrame::NoFrame);
      canvas->setMinimumHeight(170);
      widget->setCanvas(canvas);
      widget->setCanvasBackground(QColor("#fffaf1"));
      for (auto axis : {QwtPlot::yLeft, QwtPlot::xBottom}) {
        widget->setAxisFont(axis, annotationFont);
        widget->setAxisMaxMinor(axis, 0);
        auto* axisWidget = widget->axisWidget(axis);
        auto axisPalette = axisWidget->palette();
        axisPalette.setColor(QPalette::WindowText, QColor("#716456"));
        axisPalette.setColor(QPalette::Text, QColor("#716456"));
        axisWidget->setPalette(axisPalette);
      }
      widget->setAxisTitle(QwtPlot::yLeft, PlotLabel(channel.discrete ? u"离散状态"_s : channel.unit, annotationFont));
      widget->axisScaleDraw(QwtPlot::yLeft)->setMinimumExtent(46);
      widget->axisWidget(QwtPlot::xBottom)->setMinBorderDist(0, 30);
      widget->plotLayout()->setAlignCanvasToScales(true);
      widget->setMinimumHeight(260);
      canvas->installEventFilter(owner);
      widget->insertLegend(new QwtLegend, QwtPlot::TopLegend);
      auto* grid = new QwtPlotGrid;
      grid->setMajorPen(QColor("#e7decd"), 0, Qt::SolidLine);
      grid->attach(widget);

      Plot plot{channel.unit, channel.discrete, widget, {}};
      for (Cursor cursor : {A, B}) {
        auto* marker = new QwtPlotMarker;
        marker->setLineStyle(QwtPlotMarker::VLine);
        marker->setLinePen(kCursorColors[cursor], 1.2, Qt::DashLine);
        QwtText label(cursor == A ? u"A"_s : u"B"_s);
        label.setColor(kCursorColors[cursor]);
        marker->setLabel(label);
        marker->setLabelAlignment(Qt::AlignTop | (cursor == A ? Qt::AlignLeft : Qt::AlignRight));
        marker->setZ(50.0);
        marker->setVisible(false);
        marker->attach(widget);
        plot.markers[cursor] = marker;
      }
      plot_layout->addWidget(widget);
      plots.push_back(plot);
      group = plots.end() - 1;
    }

    bool needsLegendEntry = true;
    const bool hasCandidate = std::any_of(channel.candidate.cbegin(), channel.candidate.cend(),
                                          [](const QPointF& point) { return std::isfinite(point.y()); });
    for (Run run : {Baseline, Candidate}) {
      const auto& samples = Samples(channel, run);
      if (samples.empty()) {
        continue;
      }
      minimum = std::min(minimum, samples.front().x());
      maximum = std::max(maximum, samples.back().x());
      const auto color_index = channel.colorIndex >= 0 ? channel.colorIndex : index;
      const QColor color = kChannelColors[color_index % kChannelColors.size()];
      qsizetype begin = 0;
      while (begin < samples.size()) {
        while (begin < samples.size() && !std::isfinite(samples[begin].y())) {
          ++begin;
        }
        qsizetype end = begin;
        while (end < samples.size() && std::isfinite(samples[end].y())) {
          ++end;
        }
        if (end > begin) {
          const auto name = run == Baseline && hasCandidate ? channel.name
                                                            : channel.name + u" · "_s + RunName(run);
          auto* curve = new QwtPlotCurve(PlotLabel(name, annotationFont));
          curve->setItemAttribute(QwtPlotItem::Legend, needsLegendEntry);
          curve->setPen(color, 1.6, run == Baseline ? Qt::SolidLine : Qt::DashLine);
          curve->setLegendAttribute(QwtPlotCurve::LegendShowLine);
          curve->setLegendIconSize(QSize(19, 8));
          curve->setRenderHint(QwtPlotItem::RenderAntialiased);
          if (channel.discrete) {
            curve->setStyle(QwtPlotCurve::Steps);
            curve->setCurveAttribute(QwtPlotCurve::Inverted);
          }
          if (end - begin == 1) {
            curve->setStyle(QwtPlotCurve::Dots);
          }
          curve->setSamples(samples.mid(begin, end - begin));
          curve->attach(group->widget);
          needsLegendEntry = false;
        }
        begin = end;
      }
    }
  }

  if (!plots.empty()) {
    if (minimum == maximum) {
      minimum -= 0.0005;
      maximum += 0.0005;
    }
    full_min = minimum;
    full_max = maximum;
  }
  empty->setVisible(plots.empty());
  plot_scroll->setVisible(!plots.empty());
  interaction->setVisible(!plots.empty());
  updateReadouts();
}

void WavePlot::State::setTimeRange(double minimum, double maximum) {
  const double full_span = full_max - full_min;
  const double min_span = std::min(full_span, 1e-6);
  const double span = std::clamp(maximum - minimum, min_span, full_span);
  view_min = std::clamp(minimum, full_min, std::max(full_min, full_max - span));
  view_max = view_min + span;
  for (const Plot& plot : plots) {
    const bool milliseconds = span < 1.0;
    plot.widget->setAxisScaleDraw(QwtPlot::xBottom, new TimeScaleDraw(milliseconds));
    plot.widget->axisWidget(QwtPlot::xBottom)->setMinBorderDist(0, 30);
    plot.widget->setAxisTitle(QwtPlot::xBottom, PlotLabel(milliseconds ? u"时间 (ms)"_s : u"时间 (s)"_s,
                                                         plot.widget->axisFont(QwtPlot::xBottom)));
    plot.widget->setAxisScale(QwtPlot::xBottom, view_min, view_max);
    plot.widget->replot();
  }
}

void WavePlot::State::placeCursor(Cursor cursor, const Plot& plot, double time) {
  const QPointF* nearest = nullptr;
  for (const WavePlotChannel& channel : channels) {
    if (channel.unit != plot.unit || channel.discrete != plot.discrete) {
      continue;
    }
    for (Run run : {Baseline, Candidate}) {
      const QPointF* point = NearestSample(Samples(channel, run), time, false);
      if (point && std::isfinite(point->y()) &&
          (!nearest || std::abs(point->x() - time) < std::abs(nearest->x() - time))) {
        nearest = point;
      }
    }
  }
  if (nearest && cursor_time[cursor] != nearest->x()) {
    cursor_time[cursor] = nearest->x();
    updateReadouts();
    for (const Plot& group : plots) {
      group.widget->replot();
    }
  }
}

void WavePlot::State::updateReadouts() {
  const bool has_cursor = cursor_time[A].has_value() || cursor_time[B].has_value();
  readouts->setVisible(!plots.empty() && has_cursor);
  cursor_times->setVisible(!plots.empty() && has_cursor);
  clear_cursors->setVisible(!plots.empty() && has_cursor);
  clear_cursors->setEnabled(has_cursor);
  for (const Plot& plot : plots) {
    for (Cursor cursor : {A, B}) {
      plot.markers[cursor]->setVisible(cursor_time[cursor].has_value());
      if (cursor_time[cursor]) {
        plot.markers[cursor]->setXValue(*cursor_time[cursor]);
      }
    }
  }
  const QString missing = u"—"_s;
  const QString time_a = cursor_time[A] ? Format(*cursor_time[A], u"s"_s) : missing;
  const QString time_b = cursor_time[B] ? Format(*cursor_time[B], u"s"_s) : missing;
  const QString delta = cursor_time[A] && cursor_time[B]
                            ? Format(*cursor_time[B] - *cursor_time[A], u"s"_s, true) : missing;
  cursor_times->setText(u"A  %1     B  %2     Δt (B − A)  %3"_s.arg(time_a, time_b, delta));

  readouts->setRowCount(0);
  for (const WavePlotChannel& channel : channels) {
    for (Run run : {Baseline, Candidate}) {
      const auto& samples = Samples(channel, run);
      if (samples.empty()) {
        continue;
      }
      const int row = readouts->rowCount();
      readouts->insertRow(row);
      SetCell(readouts, row, 0, channel.name);
      SetCell(readouts, row, 1, RunName(run));
      std::array<const QPointF*, 2> points{};
      for (Cursor cursor : {A, B}) {
        if (cursor_time[cursor]) {
          points[cursor] = NearestSample(samples, *cursor_time[cursor], true);
          if (points[cursor] && !std::isfinite(points[cursor]->y())) {
            points[cursor] = nullptr;
          }
        }
        const QPointF* point = points[cursor];
        SetCell(readouts, row, 2 + cursor, point ? Format(point->y(), channel.unit) : missing,
                point ? u"样点时间 %1"_s.arg(Format(point->x(), u"s"_s)) : QString());
      }
      SetCell(readouts, row, 4, points[A] && points[B]
                                    ? Format(points[B]->y() - points[A]->y(), channel.unit, true) : missing);
    }
  }
  const int shown_rows = std::clamp(readouts->rowCount(), 1, 4);
  readouts->setFixedHeight(readouts->horizontalHeader()->sizeHint().height() +
                           shown_rows * readouts->verticalHeader()->defaultSectionSize() + 4);
}

bool WavePlot::eventFilter(QObject* watched, QEvent* event) {
  auto& state = *state_;
  const auto plot = std::find_if(state.plots.cbegin(), state.plots.cend(), [watched](const State::Plot& group) {
    return group.widget->canvas() == watched;
  });
  if (plot == state.plots.cend()) {
    return QWidget::eventFilter(watched, event);
  }
  if (event->type() == QEvent::Wheel) {
    auto* wheel = static_cast<QWheelEvent*>(event);
    if (wheel->angleDelta().y() == 0) {
      return QWidget::eventFilter(watched, event);
    }
    const double anchor = plot->widget->invTransform(QwtPlot::xBottom, wheel->position().x());
    const double factor = std::pow(1.25, -wheel->angleDelta().y() / 120.0);
    state.setTimeRange(anchor + (state.view_min - anchor) * factor,
                       anchor + (state.view_max - anchor) * factor);
    wheel->accept();
    return true;
  }
  if (event->type() == QEvent::MouseButtonPress) {
    auto* mouse = static_cast<QMouseEvent*>(event);
    if (mouse->button() == Qt::MiddleButton || mouse->button() == Qt::LeftButton) {
      state.drag_button = mouse->button();
      state.drag_origin = mouse->position().x();
      state.drag_view_min = state.view_min;
      state.drag_view_max = state.view_max;
      if (mouse->button() == Qt::LeftButton) {
        state.drag_cursor = mouse->modifiers().testFlag(Qt::ShiftModifier) ||
                                    (state.cursor_time[A] && !state.cursor_time[B]) ? B : A;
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
        const double span = state.drag_view_max - state.drag_view_min;
        const double shift = (state.drag_origin - mouse->position().x()) * span /
                             plot->widget->canvasMap(QwtPlot::xBottom).pDist();
        state.setTimeRange(state.drag_view_min + shift, state.drag_view_max + shift);
      } else {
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
