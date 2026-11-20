/** @file wave_xy_plot.cpp
 *  @brief 将同一采样时刻的通道值配对，绘制李萨如图并处理量程交互。
 */

#include "wave_xy_plot.hpp"

#include <qwt_legend.h>
#include <qwt_plot.h>
#include <qwt_plot_curve.h>
#include <qwt_plot_grid.h>
#include <qwt_scale_div.h>
#include <qwt_scale_draw.h>
#include <qwt_scale_map.h>
#include <qwt_scale_widget.h>

#include <QLabel>
#include <QMouseEvent>
#include <QPen>
#include <QScrollArea>
#include <QToolTip>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>

#include "appearance.hpp"
#include "wave_plot.hpp"
#include "wave_render.hpp"

using namespace Qt::StringLiterals;

namespace {
constexpr int kDefaultPlotHeight = 240;
constexpr int kCompactPlotHeight = 164;

class XyScaleDraw : public QwtScaleDraw {
 public:
  explicit XyScaleDraw(int decimals) : decimals_(decimals) {}

  QwtText label(double value) const override {
    return QwtText(QString::number(value, 'f', decimals_));
  }

 private:
  int decimals_;
};

void SetAxisFormat(QwtPlot& chart, QwtAxisId axis, int decimals) {
  chart.setAxisScaleDraw(axis, decimals < 0 ? new QwtScaleDraw : new XyScaleDraw(decimals));
}

using Samples = QVector<QPointF>;
using SampleIterator = Samples::const_iterator;

struct Signal {
  QString name;
  QString unit;
  int color_index;
  bool discrete;

  explicit Signal(const WavePlotChannel& channel)
      : name(channel.name),
        unit(channel.unit),
        color_index(channel.colorIndex),
        discrete(channel.discrete) {}

  bool operator==(const Signal& other) const {
    return name == other.name && unit == other.unit &&
           color_index == other.color_index && discrete == other.discrete;
  }
};

QString WithUnit(const QString& label, const QString& unit) {
  return unit.isEmpty() ? label : u"%1 (%2)"_s.arg(label, unit);
}

bool SameScale(const Signal& first, const Signal& second) {
  return first.unit == second.unit && first.discrete == second.discrete;
}

QString UnitTitle(const Signal& signal) {
  return signal.unit.isEmpty() ? (signal.discrete ? u"离散值"_s : u"无量纲"_s)
                               : signal.unit;
}

QwtText PlotText(const QString& text) {
  QwtText label(text, QwtText::PlainText);
  label.setFont(QFont(u"Microsoft YaHei UI"_s, 9));
  return label;
}

// 加载器在翻转或丢帧后的样点前插入同一时刻的
// NaN。使用真实样点，但在它之前断线。
std::optional<double> ConsumeSample(SampleIterator& point, SampleIterator end,
                                    bool& disconnected) {
  const double time = point->x();
  std::optional<double> value;
  for (; point != end && point->x() == time; ++point) {
    if (std::isfinite(point->y())) {
      value = point->y();
    } else {
      disconnected = true;
    }
  }
  return value;
}

Samples PairSamples(const Samples& x, const Samples& y, double min_s,
                    double max_s) {
  const auto before = [](const QPointF& point, double time) {
    return point.x() < time;
  };
  auto x_point = std::lower_bound(x.cbegin(), x.cend(), min_s, before);
  auto y_point = std::lower_bound(y.cbegin(), y.cend(), min_s, before);
  Samples pairs;
  bool disconnected = false;
  while (x_point != x.cend() && y_point != y.cend() &&
         std::max(x_point->x(), y_point->x()) <= max_s) {
    if (x_point->x() < y_point->x()) {
      ++x_point;
      disconnected = true;
      continue;
    }
    if (x_point->x() > y_point->x()) {
      ++y_point;
      disconnected = true;
      continue;
    }
    const auto x_value = ConsumeSample(x_point, x.cend(), disconnected);
    const auto y_value = ConsumeSample(y_point, y.cend(), disconnected);
    if (!x_value || !y_value) {
      disconnected = true;
      continue;
    }
    if (disconnected && !pairs.isEmpty()) {
      pairs.append(QPointF(0, std::numeric_limits<double>::quiet_NaN()));
    }
    pairs.append(QPointF(*x_value, *y_value));
    disconnected = false;
  }
  return pairs;
}

// Qwt 的曲线复用同一图元，绘制时把缺测标记切成独立线段，不把 NaN 送入坐标变换。
class XyCurve : public QwtPlotCurve {
 public:
  using QwtPlotCurve::QwtPlotCurve;

  void replaceSamples(const Samples& samples) {
    QPointF lower(std::numeric_limits<double>::infinity(),
                  std::numeric_limits<double>::infinity());
    QPointF upper(-lower.x(), -lower.y());
    for (const QPointF& point : samples) {
      if (std::isfinite(point.y())) {
        lower = {std::min(lower.x(), point.x()),
                 std::min(lower.y(), point.y())};
        upper = {std::max(upper.x(), point.x()),
                 std::max(upper.y(), point.y())};
      }
    }
    bounds_ = samples.isEmpty() ? QRectF(1, 1, -2, -2) : QRectF(lower, upper);
    setSamples(samples);
  }

  QRectF boundingRect() const override { return bounds_; }

 protected:
  void drawCurve(QPainter* painter, int style, const QwtScaleMap& x,
                 const QwtScaleMap& y, const QRectF& canvas, int from,
                 int to) const override {
    while (from <= to) {
      if (!std::isfinite(sample(from).y())) {
        ++from;
        continue;
      }
      int end = from + 1;
      while (end <= to && std::isfinite(sample(end).y())) {
        ++end;
      }
      QwtPlotCurve::drawCurve(painter, end == from + 1 ? Dots : style, x, y,
                              canvas, from, end - 1);
      from = end;
    }
  }

 private:
  QRectF bounds_;
};

void ZoomAxis(QwtPlot* chart, QwtAxisId axis, double pixel, double factor) {
  const double anchor = chart->invTransform(axis, pixel);
  const auto& current = chart->axisScaleDiv(axis);
  const double from = anchor + (current.lowerBound() - anchor) * factor;
  const double to = anchor + (current.upperBound() - anchor) * factor;
  if (std::isfinite(from) && std::isfinite(to) && from < to) {
    chart->setAxisScale(axis, from, to);
  }
}

void PanAxis(QwtPlot* chart, QwtAxisId axis, double previous, double pixel) {
  const double offset =
      chart->invTransform(axis, previous) - chart->invTransform(axis, pixel);
  const auto& current = chart->axisScaleDiv(axis);
  chart->setAxisScale(axis, current.lowerBound() + offset,
                      current.upperBound() + offset);
}
}  // namespace

struct WaveXyPlot::State {
  struct Curves {
    qsizetype x_index;
    qsizetype y_index;
    std::array<XyCurve*, 2> sources;
  };
  struct Plot {
    QwtPlot* chart;
    QwtPlotGrid* grid;
    QVector<Curves> series;
  };

  explicit State(WaveXyPlot* owner);
  void rebuild(WaveXyPlot* owner);
  Plot makePlot(WaveXyPlot* owner, const Signal& x, const Signal& y,
                bool shared_x) const;
  void applyAppearance(Plot& plot) const;
  void showReadout(const Plot& plot, const QMouseEvent& event) const;

  QLabel* empty;
  QLabel* gestures;
  QScrollArea* scroll;
  QVBoxLayout* plots_layout;
  AppearanceTheme theme;
  QVector<Signal> x_signals;
  QVector<Signal> y_signals;
  QVector<Plot> plots;
  QwtPlot* panning = nullptr;
  QPointF last_pan_position;
  bool compact = false;
  double line_width = 1.6;
  int x_decimals = -1;
  int y_decimals = -1;
};

WaveXyPlot::State::State(WaveXyPlot* owner) {
  owner->setObjectName(u"waveXyPlot"_s);
  auto* outer = new QVBoxLayout(owner);
  outer->setContentsMargins(0, 0, 0, 0);
  auto* panel = new QWidget(owner);
  panel->setObjectName(u"wavePlotPanel"_s);
  panel->setAttribute(Qt::WA_StyledBackground);
  outer->addWidget(panel);
  auto* layout = new QVBoxLayout(panel);
  layout->setContentsMargins(14, 10, 14, 10);
  layout->setSpacing(8);
  empty = new QLabel(u"选择 X 轴通道及要比较的 Y 轴通道。"_s, owner);
  empty->setObjectName(u"muted"_s);
  empty->setAlignment(Qt::AlignCenter);
  empty->setWordWrap(true);
  layout->addWidget(empty, 1);

  auto* host = new QWidget(owner);
  host->setObjectName(u"wavePlotHost"_s);
  host->setAttribute(Qt::WA_StyledBackground);
  plots_layout = new QVBoxLayout(host);
  plots_layout->setContentsMargins(0, 0, 0, 0);
  plots_layout->setSizeConstraint(QLayout::SetMinimumSize);
  scroll = new QScrollArea(owner);
  scroll->setFrameShape(QFrame::NoFrame);
  scroll->viewport()->setObjectName(u"wavePlotViewport"_s);
  scroll->viewport()->setAttribute(Qt::WA_StyledBackground);
  scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  scroll->setWidgetResizable(true);
  scroll->setWidget(host);
  scroll->hide();
  layout->addWidget(scroll, 1);

  gestures = new QLabel(
      u"滚轮缩放 · 轴上滚轮单轴缩放 · 中键拖动平移 · 双击读取样点"_s, owner);
  gestures->setObjectName(u"waveGestureHint"_s);
  gestures->setWordWrap(true);
  gestures->hide();
  layout->addWidget(gestures);
}

void WaveXyPlot::State::rebuild(WaveXyPlot* owner) {
  panning = nullptr;
  for (const auto& plot : plots) {
    plot.chart->canvas()->removeEventFilter(owner);
    plot.chart->axisWidget(QwtPlot::xBottom)->removeEventFilter(owner);
    plot.chart->axisWidget(QwtPlot::yLeft)->removeEventFilter(owner);
    delete plot.chart;
  }
  plots.clear();
  for (qsizetype xi = 0; xi < x_signals.size(); ++xi) {
    const auto& x = x_signals[xi];
    const bool shared_x = std::count_if(x_signals.cbegin(), x_signals.cend(),
                                        [&x](const Signal& signal) {
                                          return SameScale(signal, x);
                                        }) > 1;
    for (qsizetype yi = 0; yi < y_signals.size(); ++yi) {
      const auto& y = y_signals[yi];
      auto plot =
          std::find_if(plots.begin(), plots.end(), [&](const Plot& current) {
            const auto& first = current.series.front();
            return SameScale(x_signals[first.x_index], x) &&
                   SameScale(y_signals[first.y_index], y);
          });
      if (plot == plots.end()) {
        plots.append(makePlot(owner, x, y, shared_x));
        plot = plots.end() - 1;
      }
      const QString pair = shared_x ? u"%1 × %2"_s.arg(x.name, y.name) : y.name;
      Curves curves{xi, yi, {}};
      for (int run = 0; run < 2; ++run) {
        auto* curve = new XyCurve(
            PlotText(u"%1 · %2"_s.arg(pair, run == 0 ? u"基线"_s : u"候选"_s)));
        curve->setLegendAttribute(QwtPlotCurve::LegendShowLine);
        curve->setLegendIconSize(QSize(19, 8));
        curve->setRenderHint(QwtPlotItem::RenderAntialiased);
        curve->setPaintAttribute(QwtPlotCurve::FilterPoints, false);
        curve->setPaintAttribute(QwtPlotCurve::FilterPointsAggressive, false);
        curve->setPen(Qt::black, line_width, run == 0 ? Qt::SolidLine : Qt::DashLine);
        curve->setItemAttribute(QwtPlotItem::Legend, false);
        curve->attach(plot->chart);
        curves.sources[run] = curve;
      }
      plot->series.append(curves);
    }
  }
  for (auto& plot : plots) {
    applyAppearance(plot);
  }
}

WaveXyPlot::State::Plot WaveXyPlot::State::makePlot(WaveXyPlot* owner,
                                                    const Signal& x,
                                                    const Signal& y,
                                                    bool shared_x) const {
  auto* chart = new QwtPlot(scroll->widget());
  chart->setAutoFillBackground(true);
  chart->setMinimumHeight(compact ? kCompactPlotHeight : kDefaultPlotHeight);
  auto* canvas = makeWaveCanvas(chart);
  chart->setCanvas(canvas);
  chart->setAxisTitle(
      QwtPlot::xBottom,
      PlotText(shared_x ? UnitTitle(x) : WithUnit(x.name, x.unit)));
  chart->setAxisTitle(QwtPlot::yLeft, PlotText(UnitTitle(y)));
  auto* legend = new QwtLegend;
  const QFont font(u"Microsoft YaHei UI"_s, 9);
  legend->setFont(font);
  chart->insertLegend(legend, QwtPlot::BottomLegend);
  canvas->installEventFilter(owner);
  for (const auto axis : {QwtPlot::xBottom, QwtPlot::yLeft}) {
    chart->setAxisFont(axis, font);
    chart->setAxisMaxMinor(axis, 0);
    chart->axisWidget(axis)->installEventFilter(owner);
  }
  SetAxisFormat(*chart, QwtPlot::xBottom, x_decimals);
  SetAxisFormat(*chart, QwtPlot::yLeft, y_decimals);
  auto* grid = new QwtPlotGrid;
  grid->attach(chart);
  plots_layout->addWidget(chart, 1);
  return {chart, grid, {}};
}

void WaveXyPlot::State::applyAppearance(Plot& plot) const {
  auto* chart = plot.chart;
  const QColor canvas = theme.plotCanvas();
  auto palette = chart->palette();
  palette.setColor(QPalette::Window, theme.surface());
  palette.setColor(QPalette::WindowText, theme.panelText(QColor("#524537")));
  chart->setPalette(palette);
  chart->setCanvasBackground(canvas);
  plot.grid->setMajorPen(theme.plotGrid(), 0, Qt::SolidLine);
  const QColor tick_color = theme.panelMuted(QColor("#716456"));
  const QColor annotation = theme.panelMuted(QColor("#65584a"));
  for (auto axis : {QwtPlot::xBottom, QwtPlot::yLeft}) {
    auto* widget = chart->axisWidget(axis);
    auto axis_palette = widget->palette();
    axis_palette.setColor(QPalette::WindowText, tick_color);
    axis_palette.setColor(QPalette::Text, tick_color);
    widget->setPalette(axis_palette);
    QwtText title = widget->title();
    title.setColor(annotation);
    widget->setTitle(title);
  }
  for (const auto& curves : plot.series) {
    const int index = y_signals[curves.y_index].color_index;
    const qsizetype channel_color = index >= 0 ? index : curves.y_index;
    // 保留首个 X 的通道色，后续同轴叠加的 X 使用另一色板位置。
    const qsizetype offset = 3 * (curves.x_index - plot.series.front().x_index);
    const QColor color = theme.semanticInk(
        wavePlotChannelColor(channel_color + offset), canvas, 3.0);
    for (auto* curve : curves.sources) {
      QPen pen = curve->pen();
      pen.setColor(color);
      curve->setPen(pen);
      QwtText title = curve->title();
      title.setColor(annotation);
      curve->setTitle(title);
    }
  }
}

WaveXyPlot::WaveXyPlot(QWidget* parent)
    : QWidget(parent), state_(std::make_unique<State>(this)) {}

WaveXyPlot::~WaveXyPlot() = default;

void WaveXyPlot::setChannels(const WavePlotChannel& x_channel,
                             const QVector<WavePlotChannel>& y_channels,
                             double min_s, double max_s) {
  setChannels(QVector<WavePlotChannel>{x_channel}, y_channels, min_s, max_s);
}

void WaveXyPlot::setChannels(const QVector<WavePlotChannel>& x_channels,
                             const QVector<WavePlotChannel>& y_channels,
                             double min_s, double max_s) {
  auto& state = *state_;
  const auto definitions = [](const QVector<WavePlotChannel>& channels) {
    QVector<Signal> result;
    result.reserve(channels.size());
    for (const auto& channel : channels) {
      result.append(Signal(channel));
    }
    return result;
  };
  auto x_signals = definitions(x_channels);
  auto y_signals = definitions(y_channels);
  if (state.x_signals != x_signals || state.y_signals != y_signals) {
    state.x_signals = std::move(x_signals);
    state.y_signals = std::move(y_signals);
    state.rebuild(this);
  }

  bool has_pairs = false;
  for (const auto& plot : state.plots) {
    bool plot_has_pairs = false;
    for (const auto& curves : plot.series) {
      const auto& x = x_channels[curves.x_index];
      const auto& y = y_channels[curves.y_index];
      for (int run = 0; run < 2; ++run) {
        auto* curve = curves.sources[run];
        const auto pairs =
            PairSamples(run == 0 ? x.baseline : x.candidate,
                        run == 0 ? y.baseline : y.candidate, min_s, max_s);
        const bool valid = !pairs.isEmpty();
        curve->replaceSamples(pairs);
        curve->setVisible(valid);
        curve->setItemAttribute(QwtPlotItem::Legend, valid);
        plot_has_pairs |= valid;
      }
    }
    plot.chart->setVisible(plot_has_pairs);
    if (plot_has_pairs) {
      plot.chart->replot();
      has_pairs = true;
    }
  }
  state.empty->setText(y_channels.isEmpty() || x_channels.isEmpty()
                           ? u"选择 X 轴通道及要比较的 Y 轴通道。"_s
                           : u"当前时间范围内没有可配对的 X、Y 样点。"_s);
  state.empty->setVisible(!has_pairs);
  state.scroll->setVisible(has_pairs);
  state.gestures->setVisible(has_pairs);
}

void WaveXyPlot::setCompact(bool compact) {
  if (state_->compact == compact) {
    return;
  }
  state_->compact = compact;
  for (const auto& plot : state_->plots) {
    plot.chart->setMinimumHeight(compact ? kCompactPlotHeight
                                         : kDefaultPlotHeight);
  }
}

void WaveXyPlot::setAppearance(const AppearanceTheme& theme) {
  state_->theme = theme;
  for (auto& plot : state_->plots) {
    state_->applyAppearance(plot);
    plot.chart->replot();
  }
}

void WaveXyPlot::setPlotFormat(double line_width, int x_decimals, int y_decimals) {
  auto& state = *state_;
  if (line_width == state.line_width && x_decimals == state.x_decimals && y_decimals == state.y_decimals) {
    return;
  }
  for (const auto& plot : state.plots) {
    if (line_width != state.line_width) {
      for (const auto& series : plot.series) {
        for (auto* curve : series.sources) {
          auto pen = curve->pen();
          pen.setWidthF(line_width);
          curve->setPen(pen);
        }
      }
    }
    if (x_decimals != state.x_decimals) {
      SetAxisFormat(*plot.chart, QwtPlot::xBottom, x_decimals);
    }
    if (y_decimals != state.y_decimals) {
      SetAxisFormat(*plot.chart, QwtPlot::yLeft, y_decimals);
    }
    plot.chart->replot();
  }
  state.line_width = line_width;
  state.x_decimals = x_decimals;
  state.y_decimals = y_decimals;
}

void WaveXyPlot::resetView() {
  for (const auto& plot : state_->plots) {
    plot.chart->setAxisAutoScale(QwtPlot::xBottom);
    plot.chart->setAxisAutoScale(QwtPlot::yLeft);
    plot.chart->replot();
  }
}

void WaveXyPlot::State::showReadout(const Plot& plot,
                                    const QMouseEvent& event) const {
  const auto x_map = plot.chart->canvasMap(QwtPlot::xBottom);
  const auto y_map = plot.chart->canvasMap(QwtPlot::yLeft);
  double distance_squared = 12.0 * 12.0;
  QPointF nearest;
  QString source;
  for (const auto& curves : plot.series) {
    for (const auto* curve : curves.sources) {
      for (int index = 0; index < curve->dataSize(); ++index) {
        const QPointF sample = curve->sample(index);
        if (!std::isfinite(sample.y())) {
          continue;
        }
        const double dx = x_map.transform(sample.x()) - event.position().x();
        const double dy = y_map.transform(sample.y()) - event.position().y();
        const double sample_distance = dx * dx + dy * dy;
        if (sample_distance < distance_squared) {
          distance_squared = sample_distance;
          nearest = sample;
          source = curve->title().text();
        }
      }
    }
  }
  if (source.isEmpty()) {
    QToolTip::hideText();
    return;
  }
  const auto& first = plot.series.front();
  QToolTip::showText(
      event.globalPosition().toPoint(),
      u"%1\nX  %2\nY  %3"_s.arg(source,
                                WithUnit(QString::number(nearest.x(), 'g', 8),
                                         x_signals[first.x_index].unit),
                                WithUnit(QString::number(nearest.y(), 'g', 8),
                                         y_signals[first.y_index].unit)),
      plot.chart->canvas());
}

bool WaveXyPlot::eventFilter(QObject* watched, QEvent* event) {
  auto& state = *state_;
  if (event->type() == QEvent::Wheel ||
      event->type() == QEvent::MouseButtonPress ||
      event->type() == QEvent::MouseMove ||
      event->type() == QEvent::MouseButtonRelease ||
      event->type() == QEvent::MouseButtonDblClick) {
    for (const auto& plot : state.plots) {
      auto* chart = plot.chart;
      auto* canvas = chart->canvas();
      const bool on_canvas = watched == canvas;
      const bool on_x = watched == chart->axisWidget(QwtPlot::xBottom);
      const bool on_y = watched == chart->axisWidget(QwtPlot::yLeft);
      if (event->type() == QEvent::Wheel && (on_canvas || on_x || on_y)) {
        const auto* wheel = static_cast<QWheelEvent*>(event);
        const auto* surface = static_cast<QWidget*>(watched);
        const QPointF position =
            canvas->mapFrom(chart, surface->mapTo(chart, wheel->position()));
        const int delta = wheel->angleDelta().y();
        if (delta == 0) {
          return false;
        }
        const double factor = std::pow(1.2, -delta / 120.0);
        if (on_canvas || on_x) {
          ZoomAxis(chart, QwtPlot::xBottom, position.x(), factor);
        }
        if (on_canvas || on_y) {
          ZoomAxis(chart, QwtPlot::yLeft, position.y(), factor);
        }
        chart->replot();
        return true;
      }
      if (!on_canvas || event->type() == QEvent::Wheel) {
        continue;
      }
      const auto& mouse = *static_cast<QMouseEvent*>(event);
      if (event->type() == QEvent::MouseButtonDblClick &&
          mouse.button() == Qt::LeftButton) {
        state.showReadout(plot, mouse);
        return true;
      }
      if (event->type() == QEvent::MouseButtonPress &&
          mouse.button() == Qt::MiddleButton) {
        state.panning = chart;
        state.last_pan_position = mouse.position();
        canvas->setCursor(Qt::SizeAllCursor);
        return true;
      }
      if (state.panning != chart) {
        continue;
      }
      if (event->type() == QEvent::MouseMove &&
          mouse.buttons().testFlag(Qt::MiddleButton)) {
        const QPointF position = mouse.position();
        PanAxis(chart, QwtPlot::xBottom, state.last_pan_position.x(),
                position.x());
        PanAxis(chart, QwtPlot::yLeft, state.last_pan_position.y(),
                position.y());
        state.last_pan_position = position;
        chart->replot();
        return true;
      }
      if (event->type() == QEvent::MouseButtonRelease &&
          mouse.button() == Qt::MiddleButton) {
        state.panning = nullptr;
        canvas->unsetCursor();
        return true;
      }
    }
  }
  return QWidget::eventFilter(watched, event);
}
