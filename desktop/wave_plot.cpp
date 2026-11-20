/** @file wave_plot.cpp
 *  @brief Qwt 波形绘制、滚动窗口和游标。
 */

#include "wave_plot.hpp"

#include "appearance.hpp"

#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPalette>
#include <QPen>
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
// 游标 A/B 共用同一套吸附和读数逻辑；Run 表示同一通道的两轮录波，候选可以缺失。
enum Cursor { A, B };
enum Run { Baseline, Candidate };

// 按通道配色索引取模，同一色板位置可供多个通道复用。
const std::array<QColor, 8> kChannelColors{
    QColor("#7848a9"), QColor("#a23055"), QColor("#755e9e"), QColor("#26725e"),
    QColor("#aa4e22"), QColor("#b43e61"), QColor("#2b6972"), QColor("#3c4a5d")};
// 游标竖线与其顶端的 A/B 标签使用同一颜色。
const std::array<QColor, 2> kCursorColors{QColor("#7f2651"), QColor("#155b41")};
const QColor kAnnotationColor("#65584a");
const QString kPlotGestures = u"单击设置游标 A、B　·　Shift + 单击调整 B　·　滚轮缩放　·　中键拖动平移"_s;

// 图例与轴标题统一按纯文本处理，避免信号名中的符号被当成富文本解析。
QwtText PlotLabel(const QString& text, const QFont& font, const QColor& color) {
  QwtText label(text, QwtText::PlainText);
  label.setFont(font);
  label.setColor(color);
  return label;
}

// 时间轴刻度按秒数值换算显示；毫秒模式只改变刻度文字，内部坐标、游标和缩放仍以秒为单位。
class TimeScaleDraw : public QwtScaleDraw {
 public:
  explicit TimeScaleDraw(bool milliseconds) : milliseconds_(milliseconds) {}

  QwtText label(double seconds) const override {
    return QwtText(QString::number(seconds * (milliseconds_ ? 1000.0 : 1.0), 'g', 7));
  }

 private:
  bool milliseconds_;
};

// 实时曲线常跨过丢帧或单圈位置翻转。保留同一个图元，只在绘制时按空点断开线段。
class LiveCurve : public QwtPlotCurve {
 public:
  using QwtPlotCurve::QwtPlotCurve;

  void setLiveSamples(const QVector<QPointF>& samples) {
    QPointF low(std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity());
    QPointF high(-low.x(), -low.y());
    for (const QPointF& point : samples) {
      if (!std::isfinite(point.y())) { continue; }
      low = {std::min(low.x(), point.x()), std::min(low.y(), point.y())};
      high = {std::max(high.x(), point.x()), std::max(high.y(), point.y())};
    }
    bounds_ = std::isfinite(low.y()) ? QRectF(low, high) : QRectF(1, 1, -2, -2);
    setSamples(samples);
  }

  QRectF boundingRect() const override { return bounds_; }

 protected:
  void drawCurve(QPainter* painter, int style, const QwtScaleMap& x, const QwtScaleMap& y,
                 const QRectF& canvas, int from, int to) const override {
    while (from <= to) {
      while (from <= to && !std::isfinite(sample(from).y())) { ++from; }
      int end = from;
      while (end <= to && std::isfinite(sample(end).y())) { ++end; }
      if (end > from) {
        QwtPlotCurve::drawCurve(painter, end - from == 1 ? Dots : style, x, y, canvas, from, end - 1);
      }
      from = end;
    }
  }

 private:
  QRectF bounds_;
};

void ConfigureCurve(QwtPlotCurve* curve, const QColor& color, Qt::PenStyle pen_style, bool discrete) {
  curve->setPen(color, 1.6, pen_style);
  curve->setLegendAttribute(QwtPlotCurve::LegendShowLine);
  curve->setLegendIconSize(QSize(19, 8));
  curve->setRenderHint(QwtPlotItem::RenderAntialiased);
  if (discrete) {
    // 离散量用阶梯线，避免状态码被连成斜线而看不出跳变时刻。
    curve->setStyle(QwtPlotCurve::Steps);
    curve->setCurveAttribute(QwtPlotCurve::Inverted);
  }
}

// 从按 x 升序排列的样点中查找离 time 最近的点。时间均为秒，返回值借用 samples 内的元素。
// within_range 为 true 时供游标读数使用，超出首末样点范围即返回 nullptr，缺测点交给读数逻辑处理。
// 为 false 时供游标吸附使用，跳过缺测点。没有符合条件的样点时返回 nullptr。
const QPointF* NearestSample(const QVector<QPointF>& samples, double time, bool within_range) {
  if (samples.empty() || (within_range && (time < samples.front().x() || time > samples.back().x()))) {
    return nullptr;
  }
  auto next = std::lower_bound(samples.cbegin(), samples.cend(), time,
                                     [](const QPointF& sample, double value) { return sample.x() < value; });
  // 加载器会在真实样点前插入同一时刻的断点，读数和吸附都优先用真实样点。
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

// 读数统一保留 8 位有效数字；带符号值（Δt、Δy）在正数前加 '+'，便于判断增减方向。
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

// 来源显示名，图例和读数表共用；图例中的拼接规则见 rebuild。
QString RunName(Run run) {
  return run == Baseline ? u"基线"_s : u"候选"_s;
}

const QVector<QPointF>& Samples(const WavePlotChannel& channel, Run run) {
  return run == Baseline ? channel.baseline : channel.candidate;
}

// 读数单元格的 tooltip 默认与文本相同；放置游标时补充真实样点时间，
// 因为吸附后的样点时间可能与点击位置不同。
void SetCell(QTableWidget* table, int row, int column, const QString& value,
             const QString& tooltip = {}) {
  auto* item = new QTableWidgetItem(value);
  item->setToolTip(tooltip.isEmpty() ? value : tooltip);
  table->setItem(row, column, item);
}
}  // namespace

// 面板状态。时间量均为秒：full_* 是数据的完整范围，有分图时在 rebuild 中按新数据重算；
// view_* 是当前可见范围，只由 setTimeRange 修改；cursor_time 为空表示对应游标尚未放置。
struct WavePlot::State {
  struct Curve {
    QwtPlotCurve* item;
    qsizetype color_index;
    qsizetype source_index = -1;
  };

  // 一张分图承载同单位、同离散性的全部通道，游标竖线随图创建。
  // 网格、游标、曲线都由所属的 QwtPlot 销毁。
  struct Plot {
    QString unit;
    bool discrete;
    QwtPlot* widget;
    QwtPlotGrid* grid;
    std::array<QwtPlotMarker*, 2> markers{};
    QVector<Curve> curves;
    std::optional<bool> milliseconds;
  };

  explicit State(WavePlot* owner);
  void rebuild(WavePlot* owner);
  void applyPlotAppearance(const Plot& plot) const;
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
  AppearanceTheme appearance;
  QVector<WavePlotChannel> channels;
  QVector<Plot> plots;
  std::array<std::optional<double>, 2> cursor_time{};
  double full_min = 0.0;
  double full_max = 1.0;
  double view_min = 0.0;
  double view_max = 1.0;
  bool showing_live = false;
  bool live_running = false;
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
  plot_host->setObjectName(u"wavePlotHost"_s);
  plot_host->setAttribute(Qt::WA_StyledBackground);
  plot_layout = new QVBoxLayout(plot_host);
  plot_layout->setContentsMargins(0, 0, 0, 0);
  plot_layout->setSizeConstraint(QLayout::SetMinimumSize);
  // 各分图有最小高度，容器随分图数量增高，竖向由滚动区域承担；
  // 横向滚动禁用，因为所有分图共享同一时间轴宽度。
  plot_scroll = new QScrollArea(owner);
  plot_scroll->setObjectName(u"wavePlotScroll"_s);
  plot_scroll->viewport()->setObjectName(u"wavePlotViewport"_s);
  plot_scroll->viewport()->setAttribute(Qt::WA_StyledBackground);
  plot_scroll->setFrameShape(QFrame::NoFrame);
  plot_scroll->setWidgetResizable(true);
  plot_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  plot_scroll->setWidget(plot_host);
  layout->addWidget(plot_scroll, 1);

  // 手势提示须与 eventFilter 中各事件分支保持一致。
  interaction = new QLabel(kPlotGestures, owner);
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
  state_->showing_live = false;
  state_->live_running = false;
  state_->interaction->setText(kPlotGestures);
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

void WavePlot::setLiveWindow(QVector<WavePlotChannel> channels, double start_s, double end_s, bool running) {
  auto& state = *state_;
  const bool same_layout = state.showing_live && std::equal(
      channels.cbegin(), channels.cend(), state.channels.cbegin(), state.channels.cend(),
      [](const WavePlotChannel& first, const WavePlotChannel& second) {
        return first.colorIndex == second.colorIndex && first.name == second.name &&
               first.unit == second.unit && first.discrete == second.discrete;
      });
  const bool follow = running || state.live_running || !state.showing_live;
  if (!state.showing_live || (running && !state.live_running)) {
    state.cursor_time = {};
    state.drag_button = Qt::NoButton;
  }
  state.showing_live = true;
  state.live_running = running;
  state.channels = std::move(channels);
  state.interaction->setText(running ? u"跟随最新样点 · 停止示波后可测量与缩放"_s : kPlotGestures);
  if (!same_layout) {
    state.rebuild(this);
  } else {
    for (const auto& plot : state.plots) {
      for (const auto& curve : plot.curves) {
        static_cast<LiveCurve*>(curve.item)->setLiveSamples(state.channels[curve.source_index].baseline);
      }
    }
    if (follow) { state.updateReadouts(); }
  }
  state.full_min = start_s;
  state.full_max = end_s;
  state.setTimeRange(follow ? start_s : state.view_min, follow ? end_s : state.view_max);
}

void WavePlot::resetView() {
  state_->setTimeRange(state_->full_min, state_->full_max);
}

void WavePlot::setAppearance(const AppearanceTheme& theme) {
  state_->appearance = theme;
  for (const State::Plot& plot : state_->plots) {
    state_->applyPlotAppearance(plot);
    plot.widget->replot();
  }
}

void WavePlot::State::applyPlotAppearance(const Plot& plot) const {
  auto* widget = plot.widget;
  auto palette = widget->palette();
  palette.setColor(QPalette::Window, appearance.surface());
  palette.setColor(QPalette::WindowText, appearance.panelText(QColor("#524537")));
  widget->setPalette(palette);

  const QColor canvas = appearance.plotCanvas();
  widget->setCanvasBackground(canvas);
  plot.grid->setMajorPen(appearance.plotGrid(), 0, Qt::SolidLine);
  const QColor tick_color = appearance.panelMuted(QColor("#716456"));
  const QColor annotation_color = appearance.panelMuted(kAnnotationColor);
  for (auto axis : {QwtPlot::yLeft, QwtPlot::xBottom}) {
    auto* axis_widget = widget->axisWidget(axis);
    auto axis_palette = axis_widget->palette();
    axis_palette.setColor(QPalette::WindowText, tick_color);
    axis_palette.setColor(QPalette::Text, tick_color);
    axis_widget->setPalette(axis_palette);
    QwtText title = axis_widget->title();
    title.setColor(annotation_color);
    axis_widget->setTitle(title);
  }
  for (Cursor cursor : {A, B}) {
    auto* marker = plot.markers[cursor];
    const QColor color = appearance.semanticInk(kCursorColors[cursor], canvas);
    marker->setLinePen(color, 1.2, Qt::DashLine);
    QwtText label = marker->label();
    label.setColor(color);
    marker->setLabel(label);
  }
  for (const Curve& curve : plot.curves) {
    auto pen = curve.item->pen();
    pen.setColor(appearance.semanticInk(kChannelColors[curve.color_index], canvas, 3.0));
    curve.item->setPen(pen);
    QwtText label = curve.item->title();
    label.setColor(annotation_color);
    curve.item->setTitle(label);
  }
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
  const QColor annotation_color = appearance.panelMuted(kAnnotationColor);
  const QColor canvas_color = appearance.plotCanvas();

  double minimum = std::numeric_limits<double>::infinity();
  double maximum = -minimum;
  for (qsizetype index = 0; index < channels.size(); ++index) {
    const WavePlotChannel& channel = channels[index];
    if (!showing_live && channel.baseline.empty() && channel.candidate.empty()) {
      continue;
    }
    auto group = std::find_if(plots.begin(), plots.end(), [&channel](const Plot& plot) {
      return plot.unit == channel.unit && plot.discrete == channel.discrete;
    });
    if (group == plots.end()) {
      auto* widget = new QwtPlot(owner);
      widget->setAutoFillBackground(true);
      auto* canvas = new QwtPlotCanvas(widget);
      canvas->setFrameStyle(QFrame::NoFrame);
      canvas->setMinimumHeight(170);
      widget->setCanvas(canvas);
      for (auto axis : {QwtPlot::yLeft, QwtPlot::xBottom}) {
        widget->setAxisFont(axis, annotationFont);
        widget->setAxisMaxMinor(axis, 0);
      }
      // 离散量没有物理单位，纵轴改称“离散状态”，否则单位为空时轴标题会留白。
      widget->setAxisTitle(QwtPlot::yLeft, PlotLabel(channel.discrete ? u"离散状态"_s : channel.unit,
                                                   annotationFont, annotation_color));
      widget->axisScaleDraw(QwtPlot::yLeft)->setMinimumExtent(46);
      // 右侧留出 30 px，避免最后一个时间刻度被画布边缘裁掉。
      widget->axisWidget(QwtPlot::xBottom)->setMinBorderDist(0, 30);
      widget->plotLayout()->setAlignCanvasToScales(true);
      widget->setMinimumHeight(260);
      canvas->installEventFilter(owner);
      widget->insertLegend(new QwtLegend, QwtPlot::TopLegend);
      auto* grid = new QwtPlotGrid;
      grid->attach(widget);

      Plot plot{channel.unit, channel.discrete, widget, grid};
      for (Cursor cursor : {A, B}) {
        auto* marker = new QwtPlotMarker;
        marker->setLineStyle(QwtPlotMarker::VLine);
        marker->setLabel(QwtText(cursor == A ? u"A"_s : u"B"_s));
        marker->setLabelAlignment(Qt::AlignTop | (cursor == A ? Qt::AlignLeft : Qt::AlignRight));
        marker->setZ(50.0);
        marker->setVisible(false);
        marker->attach(widget);
        plot.markers[cursor] = marker;
      }
      applyPlotAppearance(plot);
      plot_layout->addWidget(widget);
      plots.push_back(plot);
      group = plots.end() - 1;
    }

    const auto color_index = (channel.colorIndex >= 0 ? channel.colorIndex : index) %
                             static_cast<qsizetype>(kChannelColors.size());
    const QColor color = appearance.semanticInk(kChannelColors[color_index], canvas_color, 3.0);
    if (showing_live) {
      auto* curve = new LiveCurve(PlotLabel(channel.name, annotationFont, annotation_color));
      ConfigureCurve(curve, color, Qt::SolidLine, channel.discrete);
      curve->setLiveSamples(channel.baseline);
      curve->attach(group->widget);
      group->curves.push_back({curve, color_index, index});
      continue;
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
      // 以 NaN 为界把曲线切成连续段：缺测或单圈位置翻转处断开，不用直线跨越未知区间。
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
          // 每个通道的图例项只挂在第一条曲线上，避免缺测分段后重复：
          // 两轮都有有效样点时图例用纯通道名（第一条曲线即基线），只有一轮有样点时补“· 基线”或“· 候选”。
          const auto name = run == Baseline && hasCandidate ? channel.name
                                                            : channel.name + u" · "_s + RunName(run);
          auto* curve = new QwtPlotCurve(PlotLabel(name, annotationFont, annotation_color));
          curve->setItemAttribute(QwtPlotItem::Legend, needsLegendEntry);
          // 基线实线、候选虚线，与页面上来源标识的线型一致。
          ConfigureCurve(curve, color, run == Baseline ? Qt::SolidLine : Qt::DashLine, channel.discrete);
          if (end - begin == 1) {
            // 单点线段没有可视线长，改画成点才能看见孤立样点。
            curve->setStyle(QwtPlotCurve::Dots);
          }
          curve->setSamples(samples.mid(begin, end - begin));
          curve->attach(group->widget);
          group->curves.push_back({curve, color_index});
          needsLegendEntry = false;
        }
        begin = end;
      }
    }
  }

  if (!plots.empty() && !showing_live) {
    if (minimum == maximum) {
      // 全部样点同一时刻时给一个极小跨度，避免坐标轴零宽和随后的除零。
      minimum -= 0.0005;
      maximum += 0.0005;
    }
    full_min = minimum;
    full_max = maximum;
  }
  empty->setText(showing_live ? u"选择通道以显示实时波形。"_s : u"选择记录和通道以显示波形。"_s);
  empty->setVisible(plots.empty());
  plot_scroll->setVisible(!plots.empty());
  interaction->setVisible(!plots.empty());
  updateReadouts();
}

// 统一设置所有分图的时间范围，保持共享时间轴。
// 跨度夹在 [min(完整跨度, 1e-6 s), 完整跨度] 内，起点夹在完整范围内，
// 因此缩放到极限或平移到边缘时不会越过数据，也不会出现零宽或反转的坐标轴。
void WavePlot::State::setTimeRange(double minimum, double maximum) {
  const double full_span = full_max - full_min;
  const double min_span = std::min(full_span, 1e-6);
  const double span = std::clamp(maximum - minimum, min_span, full_span);
  view_min = std::clamp(minimum, full_min, std::max(full_min, full_max - span));
  view_max = view_min + span;
  const QColor annotation_color = appearance.panelMuted(kAnnotationColor);
  for (Plot& plot : plots) {
    // 跨度在 1 s 阈值两侧切换时，刻度单位随之在秒和毫秒之间切换；
    // 刻度绘制器重建后由 Qwt 接管所有权。
    const bool milliseconds = span < 1.0;
    if (plot.milliseconds != milliseconds) {
      plot.milliseconds = milliseconds;
      plot.widget->setAxisScaleDraw(QwtPlot::xBottom, new TimeScaleDraw(milliseconds));
      plot.widget->axisWidget(QwtPlot::xBottom)->setMinBorderDist(0, 30);
      plot.widget->setAxisTitle(QwtPlot::xBottom, PlotLabel(milliseconds ? u"时间 (ms)"_s : u"时间 (s)"_s,
                                                            plot.widget->axisFont(QwtPlot::xBottom), annotation_color));
    }
    plot.widget->setAxisScale(QwtPlot::xBottom, view_min, view_max);
    plot.widget->replot();
  }
}

// 把游标吸附到该分图（同单位、同离散性）所有通道、两轮录波中最近的有限样点。
// 只记录时间、不记录具体曲线：两轮采样网格可能不同，读数表各按自己的样点取最近值。
// 吸附时间未变化时不重绘，避免拖动经过同一段样点时反复整图渲染。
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

// 读数表按“通道 × 轮次”逐行排列。游标落在该轮记录时间范围外、或最近样点缺测时显示“—”，
// 不外推也不沿用相邻值；Δ 只在两个游标都有有效样点时计算。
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
      SetCell(readouts, row, 1, showing_live ? u"示波"_s : RunName(run));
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
  // 表格最多展开 4 行后改为内部滚动，避免通道多时挤占波形高度。
  const int shown_rows = std::clamp(readouts->rowCount(), 1, 4);
  readouts->setFixedHeight(readouts->horizontalHeader()->sizeHint().height() +
                           shown_rows * readouts->verticalHeader()->defaultSectionSize() + 4);
}

bool WavePlot::eventFilter(QObject* watched, QEvent* event) {
  auto& state = *state_;
  if (state.live_running) { return QWidget::eventFilter(watched, event); }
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
    // 以鼠标所在时间为锚点缩放；每格滚轮（120）改变 1.25 倍，水平滚动量不参与。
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
        // 按 Shift，或 A 已放置而 B 尚未放置时调整 B，否则调整 A。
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
        // 平移量按按下时的视图跨度换算：跨度/画布像素距离（pDist），
        // 使任意缩放级别下拖动的手感与视觉位移一致。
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
