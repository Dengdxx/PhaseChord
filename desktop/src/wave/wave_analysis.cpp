/** @file wave_analysis.cpp
 *  @brief 示波分析图的计算、量程和游标交互。
 */

#include "wave_analysis.hpp"

#include <qwt_legend.h>
#include <qwt_plot.h>
#include <qwt_plot_curve.h>
#include <qwt_plot_grid.h>
#include <qwt_plot_marker.h>
#include <qwt_scale_draw.h>
#include <qwt_scale_widget.h>

#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDoubleSpinBox>
#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPen>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStringList>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWidgetAction>
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <limits>
#include <optional>

#include "appearance/appearance.hpp"
#include "wave_plot.hpp"
#include "wave_render.hpp"

using namespace Qt::StringLiterals;

namespace {
using Mode = WaveAnalysis::Mode;
constexpr double kPi = 3.14159265358979323846;

class FixedScaleDraw : public QwtScaleDraw {
 public:
  explicit FixedScaleDraw(int decimals) : decimals_(decimals) {}

  QwtText label(double value) const override {
    return QwtText(QString::number(value, 'f', decimals_));
  }

 private:
  int decimals_;
};

struct VisibleSamples {
  QVector<QPointF>::const_iterator begin;
  QVector<QPointF>::const_iterator end;
};

struct AnalysisSeries {
  QString name;
  qsizetype color_index;
  bool candidate;
  QVector<QPointF> points;
};

VisibleSamples inTimeRange(const QVector<QPointF>& points, double min_s,
                           double max_s) {
  auto begin = std::lower_bound(
      points.cbegin(), points.cend(), min_s,
      [](const QPointF& p, double time) { return p.x() < time; });
  auto end = std::upper_bound(
      begin, points.cend(), max_s,
      [](double time, const QPointF& p) { return time < p.x(); });
  return {begin, end};
}

QVector<QPointF> histogram(VisibleSamples samples, double minimum,
                           double maximum, int bins) {
  if (!(minimum < maximum)) {
    return {};
  }
  QVector<int> counts(bins);
  const double step = (maximum - minimum) / bins;
  for (auto p = samples.begin; p != samples.end; ++p) {
    if (p->y() >= minimum && p->y() <= maximum) {
      const int index =
          std::min(bins - 1, static_cast<int>((p->y() - minimum) / step));
      ++counts[index];
    }
  }
  QVector<QPointF> result{{minimum, 0}};
  result.reserve(2 * bins + 2);
  for (int i = 0; i < bins; ++i) {
    result.append({minimum + i * step, counts[i] * 1.0});
    result.append({minimum + (i + 1) * step, counts[i] * 1.0});
  }
  result.append({maximum, 0});
  return result;
}

// 复用当前点数的 Hann 窗和各级旋转因子。FFT 本身仍按 O(N log N)
// 执行，这里只避免每次频谱分析重新求三角函数。
struct SpectrumTables {
  int count = 0;
  QVector<double> hann;
  QVector<std::complex<double>> twiddles;
};

const SpectrumTables& spectrumTables(int count) {
  thread_local SpectrumTables cached;
  if (cached.count == count) {
    return cached;
  }
  cached.count = count;
  cached.hann.resize(count);
  for (int i = 0; i < count; ++i) {
    cached.hann[i] = 0.5 - 0.5 * std::cos(2.0 * kPi * i / count);
  }
  cached.twiddles.clear();
  cached.twiddles.reserve(count - 1);
  // 各级因子按 width 递增连续存放，FFT 循环只需累加本级的 width/2。
  for (int width = 2; width <= count; width *= 2) {
    for (int i = 0; i < width / 2; ++i) {
      cached.twiddles.append(std::polar(1.0, -2.0 * kPi * i / width));
    }
  }
  return cached;
}

// 从可见窗尾部寻找最新一段连续且等间隔的样点。NaN
// 断点及缺包后的较长周期均截断这段数据。
QVector<QPointF> spectrum(VisibleSamples samples, int count) {
  auto first = samples.end;
  int length = 0;
  double step_s = 0.0;
  for (auto p = samples.end; p != samples.begin && length < count;) {
    --p;
    if (!std::isfinite(p->y())) {
      length = 0;
      continue;
    }
    if (length > 0) {
      const double delta_s = first->x() - p->x();
      if (delta_s <= 0.0) {
        length = 0;
      } else {
        if (length > 1 && std::abs(step_s - delta_s) > step_s * 0.001) {
          length = 1;
        }
        if (length == 1) {
          step_s = delta_s;
        }
      }
    }
    first = p;
    ++length;
  }
  if (length < count) {
    return {};
  }

  const auto& tables = spectrumTables(count);
  QVector<std::complex<double>> values(count);
  for (int i = 0, index = 0; i < count; ++i) {
    values[index] = first[i].y() * tables.hann[i];
    int bit = count / 2;
    while (bit && (index & bit)) {
      index ^= bit;
      bit /= 2;
    }
    index ^= bit;
  }
  int twiddle_offset = 0;
  for (int width = 2; width <= count; width *= 2) {
    for (int i = 0; i < width / 2; ++i) {
      const auto factor = tables.twiddles[twiddle_offset + i];
      for (int start = 0; start < count; start += width) {
        const int a = start + i;
        const int b = a + width / 2;
        const auto other = values[b] * factor;
        values[b] = values[a] - other;
        values[a] += other;
      }
    }
    twiddle_offset += width / 2;
  }

  const double span_s = first[count - 1].x() - first->x();
  QVector<QPointF> result;
  result.reserve(count / 2 + 1);
  for (int i = 0; i <= count / 2; ++i) {
    // Hann 窗的相干增益为 0.5。单边谱中 DC 和 Nyquist 频点只计一次。
    const double amplitude =
        std::abs(values[i]) * (i == 0 || i == count / 2 ? 2.0 : 4.0) / count;
    result.append({i * (count - 1.0) / (count * span_s), amplitude});
  }
  return result;
}

// 只记录影响曲线外观的元数据，避免为判断样式是否变化复制样点。
struct SeriesStyle {
  QString name;
  qsizetype color_index = 0;
  bool candidate = false;

  bool operator==(const SeriesStyle& other) const {
    return name == other.name && color_index == other.color_index &&
           candidate == other.candidate;
  }
};

QDoubleSpinBox* valueBox(QWidget* parent, const QString& name, double value) {
  auto* box = new QDoubleSpinBox(parent);
  box->setObjectName(name);
  box->setMinimumWidth(108);
  box->setMaximumWidth(138);
  box->setRange(-1e12, 1e12);
  box->setDecimals(6);
  box->setValue(value);
  box->setKeyboardTracking(false);
  return box;
}

QString number(double value) { return QString::number(value, 'g', 7); }

QString cursorName(qsizetype index) {
  return index < 26 ? QString(QChar(static_cast<char16_t>(u'A' + index)))
                    : QString::number(index + 1);
}

QString sourceName(const WavePlotChannel& channel, bool compare,
                   bool candidate) {
  if (!compare) {
    return channel.name;
  }
  return channel.name + (candidate ? u" · 候选"_s : u" · 基线"_s);
}

// 直方图缓存以不可变样点缓冲身份定位。调用方重新导入会换成新缓冲，
// 从而自然失效；窗口、分箱范围和分箱数计入同一键。
struct HistogramSource {
  const void* data = nullptr;
  qsizetype size = 0;

  bool operator==(const HistogramSource& other) const {
    return data == other.data && size == other.size;
  }
};

struct HistogramKey {
  HistogramSource source;
  double min_s = 0.0;
  double max_s = 0.0;
  double minimum = 0.0;
  double maximum = 0.0;
  int bins = 0;

  bool operator==(const HistogramKey& other) const {
    return source == other.source && min_s == other.min_s &&
           max_s == other.max_s && minimum == other.minimum &&
           maximum == other.maximum && bins == other.bins;
  }
};

struct HistogramCacheEntry {
  HistogramKey key;
  QVector<QPointF> points;
};

// 自动分箱范围由同单位全部通道共同决定，单次扫描后按这些源缓冲和窗口复用。
struct AutoBinsKey {
  QString unit;
  double min_s = 0.0;
  double max_s = 0.0;
  QVector<HistogramSource> sources;

  bool operator==(const AutoBinsKey& other) const {
    return unit == other.unit && min_s == other.min_s && max_s == other.max_s &&
           sources == other.sources;
  }
};

// 只有两轮样点缓冲仍是同一批数据时才允许命中旧缓存。来源更换后必须清空，
// 不能依赖可能被释放并复用的裸指针地址。
bool SameSources(const QVector<WavePlotChannel>& first,
                 const QVector<WavePlotChannel>& second) {
  if (first.size() != second.size()) {
    return false;
  }
  for (qsizetype i = 0; i < first.size(); ++i) {
    const auto& a = first[i];
    const auto& b = second[i];
    if (a.liveSeries.get() != b.liveSeries.get() ||
        a.baseline.constData() != b.baseline.constData() ||
        a.baseline.size() != b.baseline.size() ||
        a.candidate.constData() != b.candidate.constData() ||
        a.candidate.size() != b.candidate.size()) {
      return false;
    }
  }
  return true;
}

std::optional<double> LatestLiveValueInRange(const WaveLiveSeries& series,
                                             double min_s, double max_s) {
  const int n = series.size();
  if (n <= 0) return std::nullopt;
  int lo = 0;
  int hi = n;
  while (lo < hi) {
    const int mid = lo + (hi - lo) / 2;
    if (series.sample(mid).x() <= max_s) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  if (lo == 0) return std::nullopt;
  const QPointF pt = series.sample(lo - 1);
  if (pt.x() < min_s || !std::isfinite(pt.y())) return std::nullopt;
  return pt.y();
}
}  // namespace

struct WaveAnalysis::State {
  explicit State(WaveAnalysis* owner);

  void applyAppearance();
  void refresh();
  void rangeToData(const QVector<AnalysisSeries>& result, double latest_slots);
  void updateCursors();
  void clearCursors();
  void setCursor(qsizetype index, double position);
  qsizetype nextCursor() const;
  std::optional<qsizetype> cursorAt(double canvas_x) const;
  void showCursorMenu(WaveAnalysis* owner, const QPoint& global_position);

  struct Cursor {
    QwtPlotMarker* marker = nullptr;
    double x = 0.0;
  };

  Mode mode = Mode::Latest;
  AppearanceTheme appearance;
  QVector<WavePlotChannel> channels;
  double min_s = 0.0;
  double max_s = 0.0;
  double line_width = 1.6;
  int x_decimals = -1;
  int y_decimals = -1;
  // 主题、模式、单位和曲线定义共同决定外观；相同输入不重复计算颜色。
  bool appearance_dirty = true;
  Mode applied_mode = Mode::Latest;
  QString applied_unit;
  QVector<SeriesStyle> applied_series;
  QComboBox* unit;
  QWidget* baseline_controls;
  QWidget* histogram_controls;
  QWidget* range_controls;
  QWidget* fft_controls;
  QDoubleSpinBox* baseline;
  QCheckBox* automatic_bins;
  QSpinBox* bins;
  QDoubleSpinBox* lower;
  QDoubleSpinBox* upper;
  QComboBox* fft;
  QLabel* empty;
  QLabel* hint;
  QwtPlot* plot;
  QwtPlotGrid* grid;
  QwtPlotMarker* zero_marker;
  std::array<QwtPlotMarker*, 2> limits;
  QVector<Cursor> cursors;
  QVector<QwtPlotCurve*> curves;
  QVector<QwtPlotMarker*> latest_labels;
  QVector<qsizetype> colors;
  std::optional<AutoBinsKey> auto_bins_key;
  double auto_bins_minimum = 0.0;
  double auto_bins_maximum = 0.0;
  QVector<HistogramCacheEntry> histogram_cache;
  bool auto_x = true;
  bool auto_y = true;
  bool drag_middle = false;
  QPointF drag_start;
  QDoubleSpinBox* drag_limit = nullptr;
  bool resume_auto_x = false;
};

WaveAnalysis::State::State(WaveAnalysis* owner) {
  auto* layout = new QVBoxLayout(owner);
  layout->setContentsMargins(12, 8, 12, 8);
  layout->setSpacing(6);

  auto* toolbar = new QHBoxLayout;
  auto* unit_label = new QLabel(u"单位"_s, owner);
  unit = new QComboBox(owner);
  unit->setObjectName(u"waveAnalysisUnit"_s);
  unit_label->setBuddy(unit);
  toolbar->addWidget(unit_label);
  toolbar->addWidget(unit);
  auto* reset = new QPushButton(u"分析自动量程"_s, owner);
  layout->addLayout(toolbar);

  baseline_controls = new QWidget(owner);
  auto* baseline_row = new QHBoxLayout(baseline_controls);
  baseline_row->setContentsMargins(0, 0, 0, 0);
  baseline_row->setSpacing(6);
  baseline = valueBox(owner, u"waveAnalysisBaseline"_s, 0.0);
  baseline->setMaximumWidth(118);
  auto* baseline_label = new QLabel(u"条图基准"_s, owner);
  baseline_label->setBuddy(baseline);
  baseline_row->addWidget(baseline_label);
  baseline_row->addWidget(baseline);
  toolbar->addWidget(baseline_controls);

  histogram_controls = new QWidget(owner);
  auto* histogram_row = new QHBoxLayout(histogram_controls);
  histogram_row->setContentsMargins(0, 0, 0, 0);
  bins = new QSpinBox(owner);
  bins->setObjectName(u"waveHistogramBins"_s);
  bins->setRange(2, 512);
  bins->setValue(16);
  bins->setKeyboardTracking(false);
  auto* bins_label = new QLabel(u"分箱数"_s, owner);
  bins_label->setBuddy(bins);
  automatic_bins = new QCheckBox(u"按样点取范围"_s, owner);
  automatic_bins->setChecked(true);
  histogram_row->addWidget(bins_label);
  histogram_row->addWidget(bins);
  histogram_row->addWidget(automatic_bins);
  histogram_row->addStretch();
  layout->addWidget(histogram_controls);

  range_controls = new QWidget(owner);
  auto* range_row = new QHBoxLayout(range_controls);
  range_row->setContentsMargins(0, 0, 0, 0);
  lower = valueBox(owner, u"waveHistogramLower"_s, -1.0);
  upper = valueBox(owner, u"waveHistogramUpper"_s, 1.0);
  auto* lower_label = new QLabel(u"下限"_s, owner);
  auto* upper_label = new QLabel(u"上限"_s, owner);
  lower_label->setBuddy(lower);
  upper_label->setBuddy(upper);
  range_row->addWidget(lower_label);
  range_row->addWidget(lower);
  range_row->addWidget(upper_label);
  range_row->addWidget(upper);
  range_row->addStretch();
  layout->addWidget(range_controls);

  fft_controls = new QWidget(owner);
  auto* fft_row = new QHBoxLayout(fft_controls);
  fft_row->setContentsMargins(0, 0, 0, 0);
  fft_row->setSpacing(6);
  fft = new QComboBox(owner);
  fft->setObjectName(u"waveFftCount"_s);
  for (int n = 16; n <= 4096; n *= 2) {
    fft->addItem(QString::number(n), n);
  }
  fft->setCurrentIndex(1);
  auto* fft_label = new QLabel(u"FFT 点数"_s, owner);
  fft_label->setBuddy(fft);
  fft_row->addWidget(fft_label);
  fft_row->addWidget(fft);
  toolbar->addWidget(fft_controls);
  toolbar->addStretch();
  toolbar->addWidget(reset);

  empty = new QLabel(owner);
  empty->setAlignment(Qt::AlignCenter);
  empty->setWordWrap(true);
  layout->addWidget(empty, 1);
  plot = new QwtPlot(owner);
  plot->setObjectName(u"waveAnalysisPlot"_s);
  plot->setMinimumHeight(170);
  plot->setAxisMaxMajor(QwtPlot::yLeft, 5);
  plot->setAxisMaxMinor(QwtPlot::yLeft, 0);
  plot->setCanvas(makeWaveCanvas(plot));
  auto* legend = new QwtLegend(plot);
  legend->setMaxColumns(0);
  plot->insertLegend(legend, QwtPlot::BottomLegend);
  grid = new QwtPlotGrid;
  grid->enableX(true);
  grid->enableY(true);
  grid->attach(plot);
  zero_marker = new QwtPlotMarker;
  zero_marker->setLineStyle(QwtPlotMarker::HLine);
  zero_marker->attach(plot);
  for (qsizetype i = 0; i < 2; ++i) {
    auto* line = new QwtPlotMarker;
    line->setLineStyle(QwtPlotMarker::VLine);
    line->setLabel(QwtText(i == 0 ? u"下限"_s : u"上限"_s));
    line->setLabelAlignment(Qt::AlignBottom |
                            (i == 0 ? Qt::AlignRight : Qt::AlignLeft));
    line->attach(plot);
    limits[i] = line;
  }
  layout->addWidget(plot, 1);
  hint = new QLabel(owner);
  hint->setObjectName(u"waveAnalysisReadout"_s);
  hint->setWordWrap(true);
  layout->addWidget(hint);

  const auto reset_view = [this] {
    auto_x = auto_y = true;
    refresh();
  };
  QObject::connect(reset, &QPushButton::clicked, owner,
                   &WaveAnalysis::resetView);
  QObject::connect(unit, &QComboBox::currentIndexChanged, owner,
                   [this, reset_view] {
                     clearCursors();
                     reset_view();
                   });
  QObject::connect(automatic_bins, &QCheckBox::toggled, owner, reset_view);
  QObject::connect(bins, &QSpinBox::valueChanged, owner, reset_view);
  QObject::connect(fft, &QComboBox::currentIndexChanged, owner, reset_view);
  QObject::connect(baseline, &QDoubleSpinBox::valueChanged, owner,
                   [this] { refresh(); });
  const auto limits_changed = [this] {
    if (!drag_limit) {
      auto_x = true;
    }
    auto_y = true;
    refresh();
  };
  QObject::connect(lower, &QDoubleSpinBox::valueChanged, owner, limits_changed);
  QObject::connect(upper, &QDoubleSpinBox::valueChanged, owner, limits_changed);
  refresh();
}

void WaveAnalysis::State::applyAppearance() {
  const auto text_color = appearance.panelMuted(QColor("#65584a"));
  QFont annotation_font = plot->font();
  annotation_font.setPointSizeF(9);
  annotation_font.setBold(false);
  auto palette = plot->palette();
  palette.setColor(QPalette::Window, appearance.surface());
  palette.setColor(QPalette::WindowText, text_color);
  palette.setColor(QPalette::Text, text_color);
  plot->setPalette(palette);
  const QColor canvas = appearance.plotCanvas();
  plot->setCanvasBackground(canvas);
  grid->setMajorPen(appearance.plotGrid(), 0, Qt::SolidLine);
  const QColor marker_color =
      appearance.semanticInk(appearance.accent(), canvas);
  zero_marker->setLinePen(marker_color, 1, Qt::DotLine);
  for (auto* marker : limits) {
    marker->setLinePen(marker_color, 1.4, Qt::DotLine);
    QwtText label = marker->label();
    label.setColor(marker_color);
    label.setFont(annotation_font);
    marker->setLabel(label);
  }
  for (auto* marker : latest_labels) {
    QwtText label = marker->label();
    label.setColor(text_color);
    label.setFont(annotation_font);
    marker->setLabel(label);
  }
  for (auto axis : {QwtPlot::xBottom, QwtPlot::yLeft}) {
    plot->setAxisFont(axis, annotation_font);
    QwtText title = plot->axisTitle(axis);
    title.setColor(text_color);
    title.setFont(annotation_font);
    plot->setAxisTitle(axis, title);
  }
  for (qsizetype i = 0; i < curves.size(); ++i) {
    auto pen = curves[i]->pen();
    pen.setColor(
        appearance.semanticInk(wavePlotChannelColor(colors[i]), canvas, 3.0));
    curves[i]->setPen(pen);
  }
}

void WaveAnalysis::State::refresh() {
  baseline_controls->setVisible(mode == Mode::Latest);
  histogram_controls->setVisible(mode == Mode::Histogram);
  range_controls->setVisible(mode == Mode::Histogram &&
                             !automatic_bins->isChecked());
  fft_controls->setVisible(mode == Mode::Spectrum);
  const QString selected_unit = unit->currentData().toString();
  const int fft_count = fft->currentData().toInt();
  double minimum = lower->value();
  double maximum = upper->value();
  if (mode == Mode::Histogram && automatic_bins->isChecked()) {
    AutoBinsKey key;
    key.unit = selected_unit;
    key.min_s = min_s;
    key.max_s = max_s;
    for (const auto& channel : channels) {
      if (channel.unit != selected_unit) {
        continue;
      }
      for (const auto* points : {&channel.baseline, &channel.candidate}) {
        key.sources.append({points->constData(), points->size()});
      }
    }
    if (!auto_bins_key || !(*auto_bins_key == key)) {
      minimum = std::numeric_limits<double>::infinity();
      maximum = -minimum;
      for (const auto& channel : channels) {
        if (channel.unit != selected_unit) {
          continue;
        }
        for (const auto* points : {&channel.baseline, &channel.candidate}) {
          const auto samples = inTimeRange(*points, min_s, max_s);
          for (auto p = samples.begin; p != samples.end; ++p) {
            if (std::isfinite(p->y())) {
              minimum = std::min(minimum, p->y());
              maximum = std::max(maximum, p->y());
            }
          }
        }
      }
      if (minimum == maximum) {
        const double padding = std::max(0.000001, std::abs(minimum) * 0.05);
        minimum -= padding;
        maximum += padding;
      }
      auto_bins_key = std::move(key);
      auto_bins_minimum = minimum;
      auto_bins_maximum = maximum;
    }
    minimum = auto_bins_minimum;
    maximum = auto_bins_maximum;
  }

  QVector<AnalysisSeries> result;
  double latest_slots = 0.0;
  for (qsizetype i = 0; i < channels.size(); ++i) {
    const auto& channel = channels[i];
    if (channel.unit != selected_unit) {
      continue;
    }
    for (bool candidate : {false, true}) {
      if (!candidate && channel.liveSeries && mode == Mode::Latest) {
        if (channel.liveSeries->size() <= 0) {
          continue;
        }
        QVector<QPointF> data;
        if (const auto latest =
                LatestLiveValueInRange(*channel.liveSeries, min_s, max_s)) {
          data.append({latest_slots, *latest});
        }
        ++latest_slots;
        if (!data.empty()) {
          result.append({sourceName(channel, !channel.candidate.empty(), false),
                         channel.colorIndex >= 0 ? channel.colorIndex : i,
                         false, std::move(data)});
        }
        continue;
      }
      const auto& points = candidate ? channel.candidate : channel.baseline;
      if (points.empty()) {
        continue;
      }
      const auto samples = inTimeRange(points, min_s, max_s);
      QVector<QPointF> data;
      switch (mode) {
        case Mode::Latest:
          // 最右侧是缺测时保留空条，避免把前一个数值误认为当前值。
          if (samples.begin != samples.end &&
              std::isfinite((samples.end - 1)->y())) {
            data.append({latest_slots, (samples.end - 1)->y()});
          }
          ++latest_slots;
          break;
        case Mode::Histogram: {
          const HistogramKey key{{points.constData(), points.size()},
                                 min_s,
                                 max_s,
                                 minimum,
                                 maximum,
                                 bins->value()};
          const auto cached =
              std::find_if(histogram_cache.begin(), histogram_cache.end(),
                           [&key](const HistogramCacheEntry& entry) {
                             return entry.key == key;
                           });
          if (cached != histogram_cache.end()) {
            data = cached->points;
          } else {
            data = histogram(samples, minimum, maximum, bins->value());
            // 只保留最近若干组，避免换窗口或参数时逐组累积分箱结果。
            constexpr qsizetype kHistogramCacheLimit = 8;
            if (histogram_cache.size() >= kHistogramCacheLimit) {
              histogram_cache.removeFirst();
            }
            histogram_cache.append({key, data});
          }
          break;
        }
        case Mode::Spectrum:
          data = spectrum(samples, fft_count);
          break;
      }
      if (!data.empty()) {
        result.append(
            {sourceName(channel, !channel.candidate.empty(), candidate),
             channel.colorIndex >= 0 ? channel.colorIndex : i, candidate,
             std::move(data)});
      }
    }
  }

  empty->setVisible(result.empty());
  plot->setVisible(!result.empty());
  hint->setVisible(!result.empty());
  if (result.empty()) {
    if (channels.empty()) {
      empty->setText(u"选择通道后显示分析结果"_s);
    } else if (mode == Mode::Spectrum) {
      empty->setText(
          u"当前时间窗需要 %1 个连续等间隔样点。扩大时间窗或减少 FFT 点数。"_s
              .arg(fft_count));
    } else if (mode == Mode::Histogram && !automatic_bins->isChecked() &&
               minimum >= maximum) {
      empty->setText(u"直方图的上限须大于下限"_s);
    } else {
      empty->setText(u"当前范围内没有可分析的样点"_s);
    }
    return;
  }

  const bool style_changed =
      appearance_dirty || mode != applied_mode ||
      selected_unit != applied_unit || result.size() != applied_series.size() ||
      !std::equal(result.cbegin(), result.cend(), applied_series.cbegin(),
                  [](const AnalysisSeries& series, const SeriesStyle& style) {
                    return SeriesStyle{series.name, series.color_index,
                                       series.candidate} == style;
                  });
  if (style_changed) {
    applied_mode = mode;
    applied_unit = selected_unit;
    applied_series.clear();
    applied_series.reserve(result.size());
    for (const auto& series : result) {
      applied_series.append(
          {series.name, series.color_index, series.candidate});
    }
    appearance_dirty = false;
  }

  while (curves.size() > result.size()) {
    delete curves.takeLast();
  }
  while (curves.size() < result.size()) {
    auto* curve = new QwtPlotCurve;
    curve->setRenderHint(QwtPlotItem::RenderAntialiased);
    curve->setLegendAttribute(QwtPlotCurve::LegendShowLine);
    curve->setLegendIconSize({19, 8});
    curve->attach(plot);
    curves.append(curve);
  }
  const qsizetype label_count = mode == Mode::Latest ? result.size() : 0;
  while (latest_labels.size() > label_count) {
    delete latest_labels.takeLast();
  }
  while (latest_labels.size() < label_count) {
    auto* label = new QwtPlotMarker;
    label->setSpacing(4);
    label->attach(plot);
    latest_labels.append(label);
  }
  colors.resize(result.size());
  for (qsizetype i = 0; i < result.size(); ++i) {
    const auto& series = result[i];
    colors[i] = series.color_index;
    auto* curve = curves[i];
    if (curve->title().text() != series.name) {
      curve->setTitle(QwtText(series.name, QwtText::PlainText));
    }
    curve->setStyle(mode == Mode::Latest ? QwtPlotCurve::Sticks
                                         : QwtPlotCurve::Lines);
    if (style_changed) {
      QPen pen(Qt::black, mode == Mode::Latest ? 9 : line_width,
               series.candidate ? Qt::DashLine : Qt::SolidLine);
      if (mode == Mode::Latest) {
        pen.setCapStyle(Qt::FlatCap);
        if (series.candidate) {
          pen.setDashPattern({0.8, 0.55});
        }
      }
      curve->setPen(pen);
    }
    curve->setBaseline(baseline->value());
    curve->setSamples(series.points);
    if (mode == Mode::Latest) {
      const auto p = series.points.front();
      auto* label = latest_labels[i];
      label->setValue(p);
      QwtText text = label->label();
      text.setText(number(p.y()), QwtText::PlainText);
      label->setLabel(text);
      label->setLabelAlignment(p.y() >= baseline->value() ? Qt::AlignTop
                                                          : Qt::AlignBottom);
    }
  }
  const QString suffix =
      selected_unit.isEmpty() ? QString{} : u" (%1)"_s.arg(selected_unit);
  plot->setAxisVisible(QwtPlot::xBottom, mode != Mode::Latest);
  const auto setTitleIfChanged = [this](int axis, const QString& text) {
    // 文本未变时保留现有 QwtText 的字体和颜色，避免刷新重置外观。
    if (plot->axisTitle(axis).text() != text) {
      plot->setAxisTitle(axis, text);
    }
  };
  setTitleIfChanged(QwtPlot::xBottom, mode == Mode::Histogram
                                          ? u"数值"_s + suffix
                                          : u"频率 (Hz)"_s);
  setTitleIfChanged(QwtPlot::yLeft, mode == Mode::Histogram ? u"样点数"_s
                                    : mode == Mode::Spectrum
                                        ? u"幅值"_s + suffix
                                        : u"最新值"_s + suffix);
  grid->enableX(mode != Mode::Latest);
  zero_marker->setVisible(mode == Mode::Latest);
  zero_marker->setYValue(baseline->value());
  limits[0]->setXValue(minimum);
  limits[1]->setXValue(maximum);
  for (auto* limit : limits) {
    limit->setVisible(mode == Mode::Histogram && !automatic_bins->isChecked());
  }
  rangeToData(result, latest_slots);
  if (style_changed) {
    applyAppearance();
  }
  updateCursors();
  plot->replot();
}

void WaveAnalysis::State::rangeToData(const QVector<AnalysisSeries>& result,
                                      double latest_slots) {
  if (mode != Mode::Latest) {
    plot->setAxisAutoScale(QwtPlot::xBottom, auto_x);
    plot->setAxisAutoScale(QwtPlot::yLeft, auto_y);
    return;
  }
  plot->setAxisScale(QwtPlot::xBottom, -0.5, latest_slots - 0.5);
  if (auto_y) {
    double low = baseline->value();
    double high = low;
    for (const auto& series : result) {
      low = std::min(low, series.points.front().y());
      high = std::max(high, series.points.front().y());
    }
    const double margin = low == high ? std::max(0.01, std::abs(low) * 0.05)
                                      : (high - low) * 0.15;
    plot->setAxisScale(QwtPlot::yLeft, low - margin, high + margin);
  }
}

void WaveAnalysis::State::updateCursors() {
  QStringList readouts;
  const QString suffix = mode == Mode::Spectrum ? u" Hz"_s : QString{};
  const QColor color =
      appearance.semanticInk(appearance.accent(), appearance.plotCanvas());
  for (qsizetype i = 0; i < cursors.size(); ++i) {
    const auto& cursor = cursors[i];
    if (!cursor.marker) {
      continue;
    }
    QwtText label(u"%1  %2%3"_s.arg(cursorName(i), number(cursor.x), suffix),
                  QwtText::PlainText);
    label.setColor(color);
    cursor.marker->setLinePen(color, 1, Qt::DashLine);
    cursor.marker->setLabel(label);
    cursor.marker->setXValue(cursor.x);
    QStringList values;
    for (const auto* curve : curves) {
      const auto count = static_cast<int>(curve->dataSize());
      const auto start = curve->sample(0).x();
      const auto end = curve->sample(count - 1).x();
      if (cursor.x < start || cursor.x > end) {
        continue;
      }
      const double offset = (cursor.x - start) / (end - start);
      const int bins = (count - 2) / 2;
      const int index =
          mode == Mode::Spectrum
              ? std::clamp(qRound(offset * (count - 1)), 0, count - 1)
              : 1 + 2 * std::min(bins - 1, static_cast<int>(offset * bins));
      values.append(u"%1  %2"_s.arg(curve->title().text(),
                                    number(curve->sample(index).y())));
    }
    if (!values.empty()) {
      readouts.append(u"%1   %2"_s.arg(label.text(), values.join(u" · "_s)));
    }
  }
  if (mode == Mode::Latest) {
    hint->setText(u"中键拖动条图基准 · 滚轮缩放数值轴"_s);
  } else if (cursors.size() >= 2 && cursors[0].marker && cursors[1].marker) {
    hint->setText(u"Δx (B − A)  %1%2 · 右键管理游标"_s.arg(
        number(cursors[1].x - cursors[0].x), suffix));
  } else {
    hint->setText(mode == Mode::Histogram && !automatic_bins->isChecked()
                      ? u"双击横轴添加游标 · 右键编辑 · 拖动范围线"_s
                      : u"双击横轴添加游标 · 右键编辑 · 滚轮缩放"_s);
  }
  hint->setToolTip(readouts.join(u'\n'));
  if (!readouts.empty()) {
    hint->setText(hint->text() + u'\n' + readouts.first());
  }
}

void WaveAnalysis::State::clearCursors() {
  for (const auto& cursor : cursors) {
    delete cursor.marker;
  }
  cursors.clear();
}

void WaveAnalysis::State::setCursor(qsizetype index, double position) {
  if (index >= cursors.size()) {
    cursors.resize(index + 1);
  }
  auto& cursor = cursors[index];
  if (!cursor.marker) {
    cursor.marker = new QwtPlotMarker;
    cursor.marker->setLineStyle(QwtPlotMarker::VLine);
    cursor.marker->setLabelAlignment(Qt::AlignTop | Qt::AlignRight);
    cursor.marker->attach(plot);
  }
  cursor.x = position;
  updateCursors();
  plot->replot();
}

qsizetype WaveAnalysis::State::nextCursor() const {
  return std::find_if(cursors.cbegin(), cursors.cend(),
                      [](const Cursor& cursor) { return !cursor.marker; }) -
         cursors.cbegin();
}

std::optional<qsizetype> WaveAnalysis::State::cursorAt(double canvas_x) const {
  double closest = 8.0;
  std::optional<qsizetype> result;
  for (qsizetype i = 0; i < cursors.size(); ++i) {
    if (!cursors[i].marker) {
      continue;
    }
    const double distance =
        std::abs(plot->transform(QwtPlot::xBottom, cursors[i].x) - canvas_x);
    if (distance < closest) {
      result = i;
      closest = distance;
    }
  }
  return result;
}

void WaveAnalysis::State::showCursorMenu(WaveAnalysis* owner,
                                         const QPoint& global_position) {
  const QwtAxisId axis = QwtPlot::xBottom;
  const auto canvas_position = plot->canvas()->mapFromGlobal(global_position);
  const auto hit = cursorAt(canvas_position.x());
  const auto index = hit.value_or(nextCursor());
  const auto range = plot->axisScaleDiv(axis);
  auto* menu = new QMenu(owner);
  menu->setObjectName(u"waveAnalysisCursorMenu"_s);
  menu->setAttribute(Qt::WA_DeleteOnClose);
  menu->addSection(hit ? u"游标 %1"_s.arg(cursorName(index))
                       : u"添加游标 %1"_s.arg(cursorName(index)));
  auto* editor = new QWidget(menu);
  auto* layout = new QHBoxLayout(editor);
  layout->setContentsMargins(8, 4, 8, 4);
  auto* position = new QDoubleSpinBox(editor);
  position->setObjectName(u"waveAnalysisCursorPosition"_s);
  position->setAccessibleName(u"游标横轴位置"_s);
  position->setDecimals(9);
  position->setRange(range.lowerBound(), range.upperBound());
  position->setSingleStep(range.range() / 100.0);
  if (mode == Mode::Spectrum) {
    position->setSuffix(u" Hz"_s);
  }
  position->setValue(hit ? cursors[index].x
                         : plot->invTransform(axis, canvas_position.x()));
  layout->addWidget(position);
  auto* apply = new QPushButton(hit ? u"设置"_s : u"添加"_s, editor);
  layout->addWidget(apply);
  auto* action = new QWidgetAction(menu);
  action->setDefaultWidget(editor);
  menu->addAction(action);
  QObject::connect(apply, &QPushButton::clicked, menu,
                   [this, index, position, menu] {
                     position->interpretText();
                     setCursor(index, position->value());
                     menu->close();
                   });
  if (hit) {
    menu->addAction(u"移除游标"_s, owner, [this, index] {
      delete cursors[index].marker;
      cursors[index] = {};
      updateCursors();
      plot->replot();
    });
  } else if (std::any_of(cursors.cbegin(), cursors.cend(),
                         [](const Cursor& cursor) { return cursor.marker; })) {
    menu->addAction(u"清除全部游标"_s, owner, [this] {
      clearCursors();
      updateCursors();
      plot->replot();
    });
  }
  menu->popup(global_position);
}

WaveAnalysis::WaveAnalysis(QWidget* parent)
    : QWidget(parent), state_(std::make_unique<State>(this)) {
  setObjectName(u"waveAnalysisPanel"_s);
  setAttribute(Qt::WA_StyledBackground);
  state_->plot->canvas()->installEventFilter(this);
  state_->plot->axisWidget(QwtPlot::xBottom)->installEventFilter(this);
  state_->plot->axisWidget(QwtPlot::yLeft)->installEventFilter(this);
}
WaveAnalysis::~WaveAnalysis() = default;

void WaveAnalysis::setMode(Mode mode) {
  auto& s = *state_;
  if (mode != s.mode) {
    s.mode = mode;
    s.clearCursors();
    s.drag_limit = nullptr;
    resetView();
  }
}

void WaveAnalysis::setChannels(const QVector<WavePlotChannel>& channels,
                               double min_s, double max_s) {
  auto& s = *state_;
  if (!SameSources(s.channels, channels)) {
    s.histogram_cache.clear();
    s.auto_bins_key.reset();
  }
  s.channels = channels;
  s.min_s = min_s;
  s.max_s = max_s;
  QStringList units;
  for (const auto& channel : channels) {
    if (!units.contains(channel.unit)) {
      units.append(channel.unit);
    }
  }
  bool same_units = s.unit->count() == units.size();
  for (int i = 0; same_units && i < s.unit->count(); ++i) {
    same_units = s.unit->itemData(i).toString() == units[i];
  }
  if (!same_units) {
    const QString previous = s.unit->currentData().toString();
    const QSignalBlocker blocked(s.unit);
    s.unit->clear();
    for (const QString& unit : units) {
      s.unit->addItem(unit.isEmpty() ? u"无量纲"_s : unit, unit);
    }
    s.unit->setCurrentIndex(std::max(0, s.unit->findData(previous)));
    if (previous != s.unit->currentData().toString()) {
      s.clearCursors();
      s.auto_x = s.auto_y = true;
    }
  }
  s.refresh();
}

void WaveAnalysis::resetView() {
  state_->auto_x = state_->auto_y = true;
  state_->refresh();
}

QVector<WaveRangeAxis> WaveAnalysis::rangeAxes() {
  auto& s = *state_;
  if (s.plot->isHidden()) {
    return {};
  }
  const QPointer<WaveAnalysis> owner(this);
  const Mode mode = s.mode;
  const QString unit = s.unit->currentData().toString();
  const QString chart_name = mode == Mode::Latest ? u"条形图"_s
                             : mode == Mode::Histogram ? u"直方图"_s
                                                       : u"频谱"_s;
  QVector<WaveRangeAxis> axes;
  for (const auto axis : {QwtPlot::xBottom, QwtPlot::yLeft}) {
    const bool horizontal = axis == QwtPlot::xBottom;
    if (horizontal && mode == Mode::Latest) {
      continue;
    }
    const auto& bounds = s.plot->axisScaleDiv(axis);
    const QString label = u"%1 · %2（%3）"_s.arg(
        chart_name, horizontal ? u"横轴"_s : u"纵轴"_s,
        s.plot->axisTitle(axis).text());
    axes.append({label, bounds.lowerBound(), bounds.upperBound(),
                 [owner, mode, unit, axis, horizontal](double minimum,
                                                        double maximum) {
                   if (!owner || !(minimum < maximum) ||
                       !std::isfinite(maximum - minimum)) {
                     return false;
                   }
                   auto& current = *owner->state_;
                   if (current.plot->isHidden() || current.mode != mode ||
                       current.unit->currentData().toString() != unit) {
                     return false;
                   }
                   (horizontal ? current.auto_x : current.auto_y) = false;
                   current.plot->setAxisScale(axis, minimum, maximum);
                   current.plot->replot();
                   return true;
                 }});
  }
  return axes;
}

void WaveAnalysis::setPlotFormat(double line_width, int x_decimals,
                                 int y_decimals) {
  auto& s = *state_;
  if (line_width != s.line_width) {
    s.line_width = line_width;
    if (s.mode != Mode::Latest) {
      for (auto* curve : s.curves) {
        QPen pen = curve->pen();
        pen.setWidthF(line_width);
        curve->setPen(pen);
      }
    }
  }
  for (auto axis : {QwtPlot::xBottom, QwtPlot::yLeft}) {
    const bool horizontal = axis == QwtPlot::xBottom;
    int& previous = horizontal ? s.x_decimals : s.y_decimals;
    const int decimals = horizontal ? x_decimals : y_decimals;
    if (decimals != previous) {
      s.plot->setAxisScaleDraw(
          axis, decimals < 0 ? new QwtScaleDraw : new FixedScaleDraw(decimals));
      previous = decimals;
    }
  }
  s.plot->replot();
}

void WaveAnalysis::setAppearance(const AppearanceTheme& theme) {
  auto& s = *state_;
  // 同主题重复设置不触发抛光或重绘；颜色角色由 AppearanceTheme
  // 的覆盖项唯一决定。
  if (s.appearance.overrides() == theme.overrides()) {
    return;
  }
  s.appearance = theme;
  s.applyAppearance();
  s.updateCursors();
  s.plot->replot();
  // 当前曲线已经按新主题着色，后续同定义刷新无需再计算外观。
  s.appearance_dirty = false;
}

bool WaveAnalysis::eventFilter(QObject* watched, QEvent* event) {
  auto& s = *state_;
  const bool canvas = watched == s.plot->canvas();
  const bool x_axis = watched == s.plot->axisWidget(QwtPlot::xBottom);
  const bool latest = s.mode == Mode::Latest;
  if (!latest && (canvas || x_axis) && event->type() == QEvent::ContextMenu) {
    const auto* context = static_cast<QContextMenuEvent*>(event);
    s.showCursorMenu(this, context->globalPos());
    return true;
  }
  if (!latest && x_axis && event->type() == QEvent::MouseButtonDblClick) {
    const auto* mouse = static_cast<QMouseEvent*>(event);
    if (mouse->button() == Qt::LeftButton) {
      const int x = s.plot->canvas()
                        ->mapFromGlobal(mouse->globalPosition().toPoint())
                        .x();
      s.setCursor(s.nextCursor(), s.plot->invTransform(QwtPlot::xBottom, x));
      return true;
    }
  }
  if (event->type() == QEvent::Wheel) {
    const auto* wheel = static_cast<QWheelEvent*>(event);
    const double steps = wheel->angleDelta().y() / 120.0;
    if (steps == 0.0) {
      return false;
    }
    const double factor = std::pow(0.8, steps);
    for (auto axis : {QwtPlot::xBottom, QwtPlot::yLeft}) {
      const bool horizontal = axis == QwtPlot::xBottom;
      if ((horizontal && latest) ||
          (!canvas && watched != s.plot->axisWidget(axis))) {
        continue;
      }
      const bool x = horizontal;
      const QPoint global = wheel->globalPosition().toPoint();
      const QPoint local = s.plot->canvas()->mapFromGlobal(global);
      const double anchor =
          s.plot->invTransform(axis, x ? local.x() : local.y());
      const auto& range = s.plot->axisScaleDiv(axis);
      (x ? s.auto_x : s.auto_y) = false;
      s.plot->setAxisScale(axis,
                           anchor + (range.lowerBound() - anchor) * factor,
                           anchor + (range.upperBound() - anchor) * factor);
    }
    s.plot->replot();
    return true;
  }
  if (!canvas) {
    return QWidget::eventFilter(watched, event);
  }
  if (event->type() == QEvent::MouseButtonPress) {
    const auto* mouse = static_cast<QMouseEvent*>(event);
    if (mouse->button() == Qt::MiddleButton) {
      s.drag_middle = true;
      s.drag_start = mouse->position();
      if (latest) {
        s.auto_y = false;
      }
      return true;
    }
    if (!latest && mouse->button() == Qt::LeftButton) {
      if (s.mode == Mode::Histogram && !s.automatic_bins->isChecked() &&
          !s.cursorAt(mouse->position().x())) {
        for (auto* limit : {s.lower, s.upper}) {
          if (std::abs(s.plot->transform(QwtPlot::xBottom, limit->value()) -
                       mouse->position().x()) < 8.0) {
            s.drag_limit = limit;
            s.resume_auto_x = s.auto_x;
            s.auto_x = false;
            return true;
          }
        }
      }
      const bool use_b =
          mouse->modifiers().testFlag(Qt::ShiftModifier) || s.nextCursor() == 1;
      s.setCursor(use_b ? 1 : 0, s.plot->invTransform(QwtPlot::xBottom,
                                                      mouse->position().x()));
      return true;
    }
  }
  if (event->type() == QEvent::MouseMove && s.drag_limit) {
    const auto* mouse = static_cast<QMouseEvent*>(event);
    const double value =
        s.plot->invTransform(QwtPlot::xBottom, mouse->position().x());
    const double step = std::pow(10.0, -s.drag_limit->decimals());
    s.drag_limit->setValue(s.drag_limit == s.lower
                               ? std::min(value, s.upper->value() - step)
                               : std::max(value, s.lower->value() + step));
    return true;
  }
  if (event->type() == QEvent::MouseButtonRelease && s.drag_limit) {
    s.drag_limit = nullptr;
    s.auto_x = s.resume_auto_x;
    s.refresh();
    return true;
  }
  if (event->type() == QEvent::MouseMove && s.drag_middle) {
    const auto position = static_cast<QMouseEvent*>(event)->position();
    if (latest) {
      s.baseline->setValue(s.plot->invTransform(QwtPlot::yLeft, position.y()));
    } else {
      for (auto axis : {QwtPlot::xBottom, QwtPlot::yLeft}) {
        const bool x = axis == QwtPlot::xBottom;
        const double delta =
            s.plot->invTransform(axis,
                                 x ? s.drag_start.x() : s.drag_start.y()) -
            s.plot->invTransform(axis, x ? position.x() : position.y());
        const auto& range = s.plot->axisScaleDiv(axis);
        (x ? s.auto_x : s.auto_y) = false;
        s.plot->setAxisScale(axis, range.lowerBound() + delta,
                             range.upperBound() + delta);
      }
      s.plot->replot();
    }
    s.drag_start = position;
    return true;
  }
  if (event->type() == QEvent::MouseButtonRelease &&
      static_cast<QMouseEvent*>(event)->button() == Qt::MiddleButton) {
    s.drag_middle = false;
    return true;
  }
  return QWidget::eventFilter(watched, event);
}
