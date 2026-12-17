/** @file wave_page.cpp
 *  @brief 波形回放和实时示波页面。
 */

#include "wave_page.hpp"

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QKeySequence>
#include <QLabel>
#include <QListWidget>
#include <QMap>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSet>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <limits>
#include <optional>
#include <tuple>

#include "appearance/appearance.hpp"
#include "shell/elided_label.hpp"
#include "wave_analysis.hpp"
#include "wave_data.hpp"
#include "wave_plot.hpp"
#include "wave_range_editor.hpp"
#include "wave_xy_plot.hpp"

using namespace Qt::StringLiterals;

namespace {
const QColor kChannelUnitColor("#66645c");
constexpr double kLiveWindowSeconds = 5;
constexpr int kDefaultLiveSamples = 12001;
constexpr int kMaxLiveSamples = 1000000;
constexpr int kHistorySliderSteps = 10000;
constexpr int kLiveRepaintIntervalMs = 33;

// 让原生 item
// 样式绘制勾选框和焦点，并在通道名前渲染轨道同色圆点与勾选高亮底色。
// 单位放在右对齐列，不参与选中和命中测试；文字可用宽度需先扣除色点与单位宽度。
class ChannelDelegate : public QStyledItemDelegate {
 public:
  using QStyledItemDelegate::QStyledItemDelegate;

  void setAppearance(const AppearanceTheme& theme) {
    unit_color_ = theme.panelMuted(kChannelUnitColor);
    selected_unit_color_ = theme.selectionText(kChannelUnitColor);
    checked_tint_ = theme.subtleBackground();
  }

  void paint(QPainter* painter, const QStyleOptionViewItem& option,
             const QModelIndex& index) const override {
    QStyleOptionViewItem item(option);
    initStyleOption(&item, index);
    const bool checked = item.checkState == Qt::Checked;
    const bool enabled = item.state.testFlag(QStyle::State_Enabled);
    if (checked) {
      item.font.setWeight(QFont::DemiBold);
      item.fontMetrics = QFontMetrics(item.font);
    }
    if (checked && !item.state.testFlag(QStyle::State_Selected)) {
      painter->fillRect(item.rect, checked_tint_);
    }
    const auto unit = index.data(Qt::UserRole).toString();
    const int unitWidth = item.fontMetrics.horizontalAdvance(unit);
    const auto* style = item.widget->style();
    const QRect label =
        style->subElementRect(QStyle::SE_ItemViewItemText, &item, item.widget);
    constexpr int kDotSlot = 13;
    const QString displayText = item.fontMetrics.elidedText(
        item.text, Qt::ElideRight,
        std::max(0, label.width() - unitWidth - 12 - kDotSlot));
    item.text.clear();
    style->drawControl(QStyle::CE_ItemViewItem, &item, painter, item.widget);
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    QColor dotColor = wavePlotChannelColor(index.row());
    if (!enabled) {
      dotColor.setAlpha(95);
    } else if (!checked) {
      dotColor.setAlpha(155);
    }
    painter->setPen(Qt::NoPen);
    painter->setBrush(dotColor);
    painter->drawEllipse(QPointF(label.left() + 4.5, label.center().y() + 0.5),
                         3.5, 3.5);
    painter->setFont(item.font);
    const QColor textColor = item.palette.color(
        enabled ? QPalette::Normal : QPalette::Disabled,
        item.state.testFlag(QStyle::State_Selected) ? QPalette::HighlightedText
                                                    : QPalette::Text);
    painter->setPen(textColor);
    painter->drawText(label.adjusted(kDotSlot, 0, -(unitWidth + 8), 0),
                      Qt::AlignLeft | Qt::AlignVCenter, displayText);
    painter->setFont(option.font);
    painter->setPen(item.state.testFlag(QStyle::State_Selected) ? selected_unit_color_ : unit_color_);
    painter->drawText(item.rect.adjusted(0, 0, -6, 0), Qt::AlignRight | Qt::AlignVCenter, unit);
    painter->restore();
  }

 private:
  QColor unit_color_ = kChannelUnitColor;
  QColor selected_unit_color_ = kChannelUnitColor;
  QColor checked_tint_{"#f2f0e8"};
};

QLabel* Text(const QString& text, QWidget* parent = nullptr) {
  auto* label = new QLabel(text, parent);
  label->setTextFormat(Qt::PlainText);
  label->setWordWrap(true);
  return label;
}

// 内置模型数据只能靠资源路径识别；板上录波在触发源未知时使用固定标签。
QString RunTitle(const wave::Run& run) {
  if (run.csvPath == u":/wave-demo.csv"_s) { return u"电机模型演示 · 前馈关闭"_s; }
  if (run.csvPath == u":/wave-demo-candidate.csv"_s) { return u"同一电机模型 · 前馈开启"_s; }
  const bool board = !run.captures.isEmpty() && run.captures.first().label == u"board_trace_unknown"_s;
  return (board ? u"板上录波（触发源未知） · "_s : u"外部录波 · "_s) + run.csvPath;
}

// 动作标签转中文显示名；未知标签原样返回，使固件新增动作仍可辨认。
QString ActionName(const QString& label) {
  static const QMap<QString, QString> names{
      {u"iq_positive"_s, u"正向 Iq 阶跃"_s}, {u"iq_negative"_s, u"反向 Iq 阶跃"_s},
      {u"position_forward"_s, u"正向定位"_s}, {u"position_reverse"_s, u"反向定位"_s},
      {u"position_hold"_s, u"位置保持"_s}, {u"controlled_stop"_s, u"受控停止"_s},
      {u"saturation"_s, u"电压饱和"_s}, {u"board_trace_unknown"_s, u"板上录波（触发源未知）"_s}};
  return names.value(label, label);
}

// CSV 信号列名转中文显示名；未知列名原样返回。
QString SignalName(const QString& key) {
  static const QMap<QString, QString> names{
      {u"ia"_s, u"A 相电流"_s}, {u"ib"_s, u"B 相电流"_s},
      {u"id"_s, u"Id 电流"_s}, {u"iq"_s, u"Iq 电流"_s}, {u"iq_ref"_s, u"Iq 参考"_s},
      {u"da"_s, u"A 相占空比"_s}, {u"db"_s, u"B 相占空比"_s}, {u"dc"_s, u"C 相占空比"_s},
      {u"position"_s, u"位置"_s}, {u"velocity"_s, u"速度"_s},
      {u"velocity_ref"_s, u"参考速度"_s}, {u"acceleration_ref"_s, u"参考加速度"_s},
      {u"position_error"_s, u"跟随误差"_s}, {u"state"_s, u"轴状态"_s},
      {u"fault"_s, u"故障码"_s}, {u"voltage_limited"_s, u"电压限幅"_s},
      {u"current_limited"_s, u"电流限幅"_s},
      {u"adc_a"_s, u"A 相 ADC 原始码"_s}, {u"adc_b"_s, u"B 相 ADC 原始码"_s},
      {u"adc_c"_s, u"C 相 ADC 原始码"_s}};
  return names.value(key, key);
}

// 录波可用输入间隔重新标定时基；按相邻有效时刻差的中位数标定，保留缺测和时钟抖动。
struct CaptureClock {
  QVector<double> times;
  double median_s = 0;
};

double CaptureTimeScale(const wave::Capture* capture, double interval_ms,
                        CaptureClock& clock) {
  if (!capture || interval_ms == 0 || capture->times.size() < 2) { return 1; }
  const auto& times = capture->times;
  if (clock.times.constData() == times.constData() &&
      clock.times.size() == times.size()) {
    return clock.median_s > 0 ? (interval_ms / 1000.0) / clock.median_s : 1;
  }
  // 保留共享时基，源修改会触发 COW，避免缓存身份被新录波复用。
  clock.times = times;
  clock.median_s = 0;
  QVector<double> intervals;
  intervals.reserve(times.size() - 1);
  for (qsizetype i = 1; i < times.size(); ++i) {
    const double interval = times[i] - times[i - 1];
    if (interval > 0) { intervals.append(interval); }
  }
  if (intervals.isEmpty()) { return 1; }
  const auto middle = intervals.begin() + intervals.size() / 2;
  std::nth_element(intervals.begin(), middle, intervals.end());
  clock.median_s = *middle;
  return (interval_ms / 1000.0) / clock.median_s;
}

constexpr int kLiveBlockSize = 64;
constexpr std::size_t kLiveSignalCount =
    static_cast<std::size_t>(wave::Signal::Count);
constexpr auto kPositionSignal =
    static_cast<std::size_t>(wave::Signal::Position);

struct LiveSampleBlock {
  std::array<double, kLiveBlockSize> times;
  std::array<std::array<double, kLiveBlockSize>, kLiveSignalCount> values;
  std::array<bool, kLiveBlockSize> gaps;
  std::array<bool, kLiveBlockSize> position_wraps;
  std::array<WaveLiveSeries::Extrema, kLiveSignalCount> extrema;

  bool breakBefore(std::size_t signal, int index) const {
    return gaps[index] || (signal == kPositionSignal && position_wraps[index]);
  }
};

struct LiveSampleWindow {
  // 完整块发布后只读。尾块追加前先分离，图表仍能读取上一帧。
  QVector<std::shared_ptr<const LiveSampleBlock>> blocks;
  int offset;
  int count;
  double scale;
};

class LivePlotSeries final : public WaveLiveSeries {
 public:
  LivePlotSeries(std::shared_ptr<const LiveSampleWindow> window,
                 wave::Signal signal)
      : window_(std::move(window)), signal_(static_cast<std::size_t>(signal)) {}

  int size() const override { return window_->count; }

  QPointF sample(int index) const override {
    const int absolute = window_->offset + index;
    const auto& block = *window_->blocks[absolute / kLiveBlockSize];
    const int local = absolute % kLiveBlockSize;
    return {block.times[local] * window_->scale, block.values[signal_][local]};
  }

  bool breakBefore(int index) const override {
    const int absolute = window_->offset + index;
    return index > 0 && window_->blocks[absolute / kLiveBlockSize]->breakBefore(
                            signal_, absolute % kLiveBlockSize);
  }

  Extrema extrema(int first, int last) const override {
    Extrema result;
    double minimum = std::numeric_limits<double>::infinity();
    double maximum = -minimum;
    const int begin = window_->offset + first;
    const int end = window_->offset + last + 1;
    const auto include = [&](double value, int index) {
      if (value < minimum) {
        minimum = value;
        result.minimum = index;
      }
      if (value > maximum) {
        maximum = value;
        result.maximum = index;
      }
    };
    for (int at = begin; at < end;) {
      const int base = at - at % kLiveBlockSize;
      const int stop = std::min(base + kLiveBlockSize, end);
      const auto& block = *window_->blocks[base / kLiveBlockSize];
      const auto& values = block.values[signal_];
      if (at == base && stop - base == kLiveBlockSize) {
        const auto& bounds = block.extrema[signal_];
        result.hasGap |= bounds.hasGap;
        if (bounds.minimum >= 0) {
          include(values[bounds.minimum],
                  base + bounds.minimum - window_->offset);
          include(values[bounds.maximum],
                  base + bounds.maximum - window_->offset);
        }
      } else {
        for (int i = at - base; i < stop - base; ++i) {
          const double value = values[i];
          result.hasGap |=
              block.breakBefore(signal_, i) || !std::isfinite(value);
          if (std::isfinite(value)) {
            include(value, base + i - window_->offset);
          }
        }
      }
      at = stop;
    }
    return result;
  }

  QVector<QPointF> materialize() const {
    QVector<QPointF> points;
    points.reserve(size());
    const int begin = window_->offset;
    const int end = begin + size();
    for (int at = begin; at < end;) {
      const int base = at - at % kLiveBlockSize;
      const int stop = std::min(base + kLiveBlockSize, end);
      const auto& block = *window_->blocks[base / kLiveBlockSize];
      const auto& values = block.values[signal_];
      for (; at < stop; ++at) {
        const int i = at - base;
        const double time = block.times[i] * window_->scale;
        if (at > begin && block.breakBefore(signal_, i)) {
          points.append({time, std::numeric_limits<double>::quiet_NaN()});
        }
        points.append({time, values[i]});
      }
    }
    return points;
  }

 private:
  std::shared_ptr<const LiveSampleWindow> window_;
  std::size_t signal_;
};

class LiveHistory {
 public:
  bool empty() const { return count_ == 0; }
  int size() const { return count_; }

  double time(int index) const {
    const int absolute = offset_ + index;
    return blocks_[absolute / kLiveBlockSize]->times[absolute % kLiveBlockSize];
  }

  int bound(double time, bool upper, int first = 0) const {
    int last = count_;
    while (first < last) {
      const int middle = first + (last - first) / 2;
      const double value = this->time(middle);
      if (value < time || (upper && value == time)) {
        first = middle + 1;
      } else {
        last = middle;
      }
    }
    return first;
  }

  void append(double time, const std::array<double, kLiveSignalCount>& values,
              bool gap) {
    const int local = (offset_ + count_) % kLiveBlockSize;
    const double position = values[kPositionSignal];
    const bool wrapped = !empty() && std::abs(position - last_position_) > 0.5;
    last_position_ = position;
    if (local == 0) {
      blocks_.push_back(std::make_shared<LiveSampleBlock>());
    } else if (!blocks_.back().unique()) {
      blocks_.back() = std::make_shared<LiveSampleBlock>(*blocks_.back());
    }
    auto& block = *blocks_.back();
    block.times[local] = time;
    block.gaps[local] = gap;
    block.position_wraps[local] = wrapped;
    for (std::size_t signal = 0; signal < values.size(); ++signal) {
      const double value = values[signal];
      auto& samples = block.values[signal];
      samples[local] = value;
      auto& bounds = block.extrema[signal];
      const bool finite = std::isfinite(value);
      bounds.hasGap |= !finite || block.breakBefore(signal, local);
      if (!finite) {
        continue;
      }
      if (bounds.minimum < 0 || value < samples[bounds.minimum]) {
        bounds.minimum = local;
      }
      if (bounds.maximum < 0 || value > samples[bounds.maximum]) {
        bounds.maximum = local;
      }
    }
    ++count_;
  }

  void trim(int limit) {
    if (count_ <= limit) {
      return;
    }
    offset_ += count_ - limit;
    count_ = limit;
    while (offset_ >= kLiveBlockSize) {
      blocks_.pop_front();
      offset_ -= kLiveBlockSize;
    }
  }

  void clear() {
    blocks_.clear();
    offset_ = 0;
    count_ = 0;
  }

  std::shared_ptr<const LiveSampleWindow> window(int first, int last,
                                                 double scale) const {
    const int begin = offset_ + first;
    const int end = offset_ + last;
    auto window = std::make_shared<LiveSampleWindow>();
    window->offset = begin % kLiveBlockSize;
    window->count = last - first;
    window->scale = scale;
    if (first != last) {
      const int first_block = begin / kLiveBlockSize;
      const int last_block = (end - 1) / kLiveBlockSize;
      window->blocks.reserve(last_block - first_block + 1);
      for (int block = first_block; block <= last_block; ++block) {
        window->blocks.append(blocks_[block]);
      }
    }
    return window;
  }

 private:
  std::deque<std::shared_ptr<LiveSampleBlock>> blocks_;
  int offset_ = 0;
  int count_ = 0;
  double last_position_ = 0;
};

// X–Y
// 和分析继续使用窗内所有原始点。时域图已持有样点视图，分析缓存只保留展开后的点。
void MaterializeLiveChannels(QVector<WavePlotChannel>& channels) {
  for (auto& channel : channels) {
    if (!channel.liveSeries) {
      continue;
    }
    // 页面创建的实时视图统一使用 LivePlotSeries，可按块展开各通道。
    const auto& series =
        static_cast<const LivePlotSeries&>(*channel.liveSeries);
    channel.baseline = series.materialize();
    channel.liveSeries.reset();
  }
}
}

// 页面状态：两轮录波、动作与通道控件，以及由勾选状态刷新波形图的逻辑。
struct WavePage::State {
  enum class View { Playback, Live, Stopped };
  enum class LiveRefresh { Controls, Samples, ResetWindow };

  std::optional<wave::Run> baseline;
  std::optional<wave::Run> candidate;
  std::array<CaptureClock, 2> capture_clocks;
  QComboBox* actions;
  QListWidget* channels;
  QLabel* channels_count;
  std::array<QPushButton*, 3> channel_presets{};
  ChannelDelegate* channel_delegate;
  WavePlot* plot;
  WaveXyPlot* xy_plot;
  WaveAnalysis* analysis;
  QComboBox* x_channel;
  QToolButton* extra_x_button;
  QMenu* extra_x_menu;
  QComboBox* analysis_mode;
  QCheckBox* show_primary;
  QWidget* interval_controls;
  QWidget* title_controls;
  QWidget* action_controls;
  QWidget* sidebar;
  QPushButton* focus;
  Qt::WindowStates window_state;
  QDoubleSpinBox* sample_interval;
  QSpinBox* history_limit;
  QWidget* history_controls;
  QSlider* history;
  QDoubleSpinBox* history_span;
  QPushButton* follow_button;
  QLabel* history_range;
  double live_interval_s = 0;
  ElidedLabel* baseline_text;
  ElidedLabel* candidate_text;
  ElidedLabel* status;
  QString normal_status;
  bool status_error = false;
  QLabel* action_label;
  QFrame* sources;
  QAction* clear;
  QToolButton* baseline_button;
  QToolButton* candidate_button;
  QPushButton* demo_button;
  QPushButton* live_button;
  QPushButton* replay_button;
  QPushButton* reset_button;
  QPushButton* range_button;
  QTimer* live_timer;
  std::function<void()> start_live;
  std::function<void()> stop_live;
  View view = View::Playback;
  bool live_available = false;
  bool live_dirty = false;
  bool follow_live = true;
  double review_end = kLiveWindowSeconds;
  double live_tick_hz = 0;
  unsigned live_decimation = 0;
  bool live_include_adc = false;
  std::optional<quint32> last_live_tick;
  quint32 last_live_cycle = 0;
  quint64 elapsed_live_ticks = 0;
  quint64 missing_live_samples = 0;
  quint64 received_live_samples = 0;
  LiveHistory live_samples;
  // 时窗起止（秒）、时基缩放、尾后样点序号和窗内样点数。序号可区分相同 tick 的样点。
  std::optional<std::tuple<double, double, double, quint64, int>>
      painted_live_window;
  QSet<int> playback_checks;
  QVector<WavePlotChannel> plot_channels;
  QVector<WavePlotChannel> x_series;
  QSet<int> extra_x;
  double baseline_scale = 1;
  double candidate_scale = 1;
  QSettings* settings = nullptr;
  QString cursor_key;
  QVector<double> saved_cursors;
  bool has_saved_cursors = false;

  static bool SameCursorPositions(const QVector<double>& first,
                                  const QVector<double>& second) {
    if (first.size() != second.size()) return false;
    for (qsizetype i = 0; i < first.size(); ++i) {
      const double a = first[i];
      const double b = second[i];
      if (a != b && !(std::isnan(a) && std::isnan(b))) return false;
    }
    return true;
  }

  void saveCursors() {
    if (!settings || cursor_key.isEmpty()) { return; }
    const QVector<double> current = plot->cursorPositions();
    if (has_saved_cursors && SameCursorPositions(saved_cursors, current)) {
      return;
    }
    QVariantList positions;
    bool has_cursor = false;
    for (double position : current) {
      const bool valid = std::isfinite(position);
      has_cursor |= valid;
      positions.append(valid ? QVariant(position) : QVariant(QString{}));
    }
    if (has_cursor) { settings->setValue(cursor_key, positions); }
    else { settings->remove(cursor_key); }
    saved_cursors = current;
    has_saved_cursors = true;
  }

  void restoreCursors(const wave::Capture* capture) {
    if (!settings || !capture) {
      cursor_key.clear();
      saved_cursors.clear();
      has_saved_cursors = false;
      return;
    }
    const auto key = u"%1\n%2\n%3\n%4"_s.arg(baseline->csvPath, capture->label)
        .arg(capture->occurrence).arg(sample_interval->value());
    cursor_key = u"wave/cursors/"_s + QString::fromLatin1(
        QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256).toHex());
    QVector<double> positions;
    for (const auto& value : settings->value(cursor_key).toList()) {
      bool valid = false;
      const auto position = value.toDouble(&valid);
      positions.append(valid ? position : std::numeric_limits<double>::quiet_NaN());
    }
    plot->restoreCursors(positions);
    saved_cursors = plot->cursorPositions();
    has_saved_cursors = true;
  }

  void trimLiveCache() { live_samples.trim(history_limit->value()); }

  WavePlotChannel playbackChannel(int index, const wave::Capture* capture, const wave::Capture* other) const {
    const auto& signal = wave::signalsInfo()[index];
    WavePlotChannel channel{SignalName(signal.name), signal.unit, capture->series(signal.signal),
                            other ? other->series(signal.signal) : QVector<QPointF>{}, signal.discrete, index};
    if (baseline_scale != 1) {
      for (auto& point : channel.baseline) { point.rx() *= baseline_scale; }
    }
    if (candidate_scale != 1) {
      for (auto& point : channel.candidate) { point.rx() *= candidate_scale; }
    }
    return channel;
  }

  void rebuildXChoices() const {
    const QSignalBlocker block(x_channel);
    const int prior = x_channel->currentData().toInt();
    x_channel->clear();
    x_channel->addItem(u"时间轴"_s, -1);
    for (int i = 0; i < channels->count(); ++i) {
      const auto* item = channels->item(i);
      if (item->flags().testFlag(Qt::ItemIsEnabled)) { x_channel->addItem(item->text(), i); }
    }
    x_channel->setCurrentIndex(std::max(0, x_channel->findData(prior)));
  }

  void rebuildExtraXMenu() {
    const int primary_x = x_channel->currentData().toInt();
    extra_x_button->setVisible(primary_x >= 0);
    extra_x_menu->clear();
    for (int i = 1; i < x_channel->count(); ++i) {
      const int index = x_channel->itemData(i).toInt();
      auto* action = extra_x_menu->addAction(x_channel->itemText(i));
      action->setCheckable(true);
      action->setChecked(index == primary_x || extra_x.contains(index));
      action->setEnabled(index != primary_x);
      QObject::connect(action, &QAction::toggled, extra_x_menu, [this, index](bool checked) {
        if (checked) { extra_x.insert(index); } else { extra_x.remove(index); }
        refreshPlot(false);
      });
    }
  }

  bool isXChannel(int index) const {
    const int primary_x = x_channel->currentData().toInt();
    return primary_x >= 0 && (index == primary_x ||
           (extra_x.contains(index) && channels->item(index)->flags().testFlag(Qt::ItemIsEnabled)));
  }

  void refreshViews() {
    const auto [minimum, maximum] = plot->visibleTimeRange();
    const bool analyze = analysis_mode->currentIndex() > 0;
    const bool primary = !analyze || show_primary->isChecked();
    const bool xy = x_channel->currentData().toInt() >= 0;
    plot->setCompact(analyze && primary);
    xy_plot->setCompact(analyze && primary);
    plot->setVisible(primary && !xy);
    xy_plot->setVisible(primary && xy);
    show_primary->setVisible(analyze);
    analysis->setVisible(analyze);
    if (primary && xy) {
      MaterializeLiveChannels(plot_channels);
      MaterializeLiveChannels(x_series);
      xy_plot->setChannels(x_series, plot_channels, minimum, maximum);
    } else if (analyze && static_cast<WaveAnalysis::Mode>(
                              analysis_mode->currentData().toInt()) !=
                              WaveAnalysis::Mode::Latest) {
      MaterializeLiveChannels(plot_channels);
    }
    if (analyze) { analysis->setChannels(plot_channels, minimum, maximum); }
    range_button->setEnabled(!plot_channels.isEmpty());
  }

  double liveTimeScale() const {
    return live_interval_s > 0 && sample_interval->value() > 0
        ? sample_interval->value() / (1000 * live_interval_s) : 1.0;
  }

  double rawWindowSpan() const { return history_span->value() / liveTimeScale(); }

  double latestEnd() const {
    const double span = rawWindowSpan();
    return live_samples.empty()
               ? span
               : std::max(span, live_samples.time(live_samples.size() - 1));
  }

  double earliestEnd() const {
    return rawWindowSpan() + (live_samples.empty() ? 0 : live_samples.time(0));
  }

  QSet<int> checkedChannels() const {
    QSet<int> checked;
    for (int i = 0; i < channels->count(); ++i) {
      if (channels->item(i)->checkState() == Qt::Checked) { checked.insert(i); }
    }
    return checked;
  }

  void updateChannelCount() const {
    if (!channels || !channels_count) {
      return;
    }
    int enabled = 0;
    int checked = 0;
    for (int i = 0; i < channels->count(); ++i) {
      const auto* item = channels->item(i);
      if (!item->flags().testFlag(Qt::ItemIsEnabled)) {
        continue;
      }
      ++enabled;
      if (item->checkState() == Qt::Checked) {
        ++checked;
      }
    }
    channels_count->setText(u"%1 / %2"_s.arg(checked).arg(enabled));
    for (auto* btn : channel_presets) {
      if (btn) {
        btn->setEnabled(enabled > 0);
      }
    }
  }

  void applyChannelPreset(int preset) {
    if (!channels) {
      return;
    }
    const auto& infos = wave::signalsInfo();
    auto matches = [&](int i) {
      if (i < 0 || i >= infos.size()) {
        return false;
      }
      const auto sig = infos[i].signal;
      if (preset == 0) {
        return sig == wave::Signal::Iq || sig == wave::Signal::IqRef ||
               sig == wave::Signal::Id;
      }
      if (preset == 1) {
        return sig == wave::Signal::Position || sig == wave::Signal::Velocity ||
               sig == wave::Signal::VelocityRef ||
               sig == wave::Signal::PositionError;
      }
      return true;
    };
    int matchedEnabled = 0;
    for (int i = 0; i < channels->count(); ++i) {
      if (channels->item(i)->flags().testFlag(Qt::ItemIsEnabled) &&
          matches(i)) {
        ++matchedEnabled;
      }
    }
    if (matchedEnabled == 0) {
      return;
    }
    {
      const QSignalBlocker block(channels);
      for (int i = 0; i < channels->count(); ++i) {
        auto* item = channels->item(i);
        if (!item->flags().testFlag(Qt::ItemIsEnabled)) {
          continue;
        }
        item->setCheckState(matches(i) ? Qt::Checked : Qt::Unchecked);
      }
    }
    refreshPlot(false);
  }

  void updateControls() const {
    const bool playback = view == View::Playback;
    const std::array<QWidget*, 5> playback_widgets{baseline_button, candidate_button, demo_button,
                                                   action_label, actions};
    for (auto* widget : playback_widgets) { widget->setVisible(playback); }
    sources->setVisible(playback && !focus->isChecked());
    replay_button->setVisible(!playback);
    replay_button->setEnabled(view != View::Live || live_available);
    history_controls->setVisible(!playback);
    follow_button->setVisible(view == View::Live);
    follow_button->setText(follow_live ? u"暂停跟随"_s : u"跟随最新"_s);
    live_button->setText(view == View::Live ? u"停止示波"_s : u"实时示波"_s);
    live_button->setEnabled(live_available);
    live_button->setToolTip(live_available ? QString{} : u"连接板卡并等待当前查询结束后使用示波"_s);
  }

  void setStatus(const QString& text) {
    normal_status = text;
    if (!status_error) {
      status->setFullText(text);
    }
  }

  void setError(const QString& error) {
    const bool show_error = !error.isEmpty();
    if (status_error != show_error) {
      status_error = show_error;
      status->setProperty("statusError", status_error);
      status->style()->unpolish(status);
      status->style()->polish(status);
    }
    status->setFullText(show_error ? error : normal_status);
  }

  // 采样只追加到上位机缓冲。按显示节奏取最近窗口，当中缺测或位置翻转时断线。
  void refreshLivePlot(LiveRefresh reason = LiveRefresh::Controls) {
    const double latest = latestEnd();
    const double earliest = std::min(earliestEnd(), latest);
    if (follow_live) { review_end = latest; }
    review_end = std::clamp(review_end, earliest, latest);
    const double start = review_end - rawWindowSpan();
    const double scale = liveTimeScale();
    const int first = live_samples.bound(start, false);
    const int last = live_samples.bound(review_end, true, first);
    const QSignalBlocker block(history);
    const bool can_scrub = latest > earliest;
    history->setRange(0, can_scrub ? kHistorySliderSteps : 0);
    if (can_scrub) {
      history->setValue(qRound((review_end - earliest) / (latest - earliest) * kHistorySliderSteps));
    }
    history_range->setText(u"%1–%2 s"_s.arg(start * scale, 0, 'f', 2).arg(review_end * scale, 0, 'f', 2));

    const QString state = view == View::Live ? u"正在示波"_s : u"示波已停止"_s;
    if (live_samples.empty()) {
      setStatus(view == View::Live ? u"等待首个样点"_s : u"未收到样点"_s);
    } else {
      setStatus(u"%1 · 缓存 %2 点 · 缺失 %3"_s.arg(state)
                    .arg(live_samples.size())
                    .arg(missing_live_samples));
    }
    live_dirty = false;
    const auto window =
        std::make_tuple(start, review_end, scale,
                        received_live_samples -
                            static_cast<quint64>(live_samples.size() - last),
                        last - first);
    // 回看时，新样点可能全在窗外。此时只更新缓存信息，保留曲线、分析结果和测量读数。
    if (reason == LiveRefresh::Samples && painted_live_window == window) { return; }
    painted_live_window = window;

    const auto snapshot = live_samples.window(first, last, scale);
    QVector<WavePlotChannel> visible;
    x_series.clear();
    const auto& info = wave::signalsInfo();
    for (int i = 0; i < channels->count(); ++i) {
      const bool checked = channels->item(i)->checkState() == Qt::Checked;
      const bool x = isXChannel(i);
      if (!checked && !x) { continue; }
      const auto& signal = info[i];
      WavePlotChannel channel{SignalName(signal.name), signal.unit, {}, {}, signal.discrete,
                              static_cast<int>(signal.signal)};
      channel.liveSeries =
          std::make_shared<LivePlotSeries>(snapshot, signal.signal);
      if (x) {
        x_series.push_back(channel);
      }
      if (checked) {
        visible.push_back(std::move(channel));
      }
    }
    plot_channels = std::move(visible);
    plot->setLiveWindow(plot_channels, start * scale, review_end * scale,
                        view == View::Live && follow_live);
    updateChannelCount();
    if (reason == LiveRefresh::ResetWindow) {
      plot->resetTimeRange();
    } else {
      refreshViews();
    }
  }

  void returnToPlayback() {
    if (view == View::Playback) { return; }
    const bool running = view == View::Live;
    live_timer->stop();
    live_samples.clear();
    view = View::Playback;
    if (running && stop_live) { stop_live(); }
    setError({});
    updateControls();
    rebuildChannels(false, &playback_checks);
  }

  // 当前动作下拉框的索引对应基线 captures 的下标；候选不参与动作选择。
  const wave::Capture* selected() const {
    const int index = actions->currentIndex();
    return baseline && index >= 0 && index < baseline->captures.size()
        ? &baseline->captures[index] : nullptr;
  }

  // 候选按动作标签和同标签内的采集序号匹配；板上录波的触发源未知，
  // 无法确认与基线是同一动作，因此不参与叠加。
  const wave::Capture* matched() const {
    const auto* capture = selected();
    if (capture && candidate && capture->label != u"board_trace_unknown"_s) {
      for (const auto& other : candidate->captures) {
        if (other.label == capture->label && other.occurrence == capture->occurrence) {
          return &other;
        }
      }
    }
    return nullptr;
  }

  // 按勾选状态更新分图。colorIndex 取信号枚举值，保持通道显隐前后的颜色一致。
  void refreshPlot(bool reset_view) {
    if (view != View::Playback) { refreshLivePlot(); return; }
    if (reset_view) { saveCursors(); }
    plot_channels.clear();
    x_series.clear();
    const auto* capture = selected();
    const auto* other = matched();
    if (capture) {
      baseline_scale = CaptureTimeScale(capture, sample_interval->value(),
                                        capture_clocks[0]);
      candidate_scale =
          CaptureTimeScale(other, sample_interval->value(), capture_clocks[1]);
      for (int i = 0; i < channels->count(); ++i) {
        const bool checked = channels->item(i)->checkState() == Qt::Checked;
        const bool x = isXChannel(i);
        if (!checked && !x) { continue; }
        auto channel = playbackChannel(i, capture, other);
        if (x) { x_series.push_back(channel); }
        if (checked) { plot_channels.push_back(std::move(channel)); }
      }
      actions->setToolTip(u"%1 · 第 %2 次采集"_s.arg(capture->label).arg(capture->occurrence));
      QString detail = u"首个样点为 0 s"_s;
      if (!capture->command.isEmpty()) { detail += u" · 基线命令 %1"_s.arg(capture->command); }
      if (candidate) {
        if (other) {
          detail += u" · 同动作、同次采集"_s;
          if (!other->command.isEmpty()) { detail += u" · 候选命令 %1"_s.arg(other->command); }
        } else {
          const bool unknown = capture->label == u"board_trace_unknown"_s
              || (!candidate->captures.isEmpty() && candidate->captures.first().label == u"board_trace_unknown"_s);
          detail += unknown ? u" · 触发源未知，候选未叠加"_s : u" · 候选缺少匹配动作"_s;
        }
      }
      if (baseline->csvPath.startsWith(u":/"_s)) { detail += u" · 模型时基 170 MHz"_s; }
      // result.json 缺少 info.tick_hz 时按 G431 的 170 MHz 解释，需在界面上说明这一缺省。
      if (baseline->defaultTickHz && !baseline->csvPath.startsWith(u":/"_s)) {
        detail += u" · 基线时钟缺省 %1 MHz"_s.arg(baseline->tickHz / 1e6);
      }
      if (other && candidate->defaultTickHz && !candidate->csvPath.startsWith(u":/"_s)) {
        detail += u" · 候选时钟缺省 %1 MHz"_s.arg(candidate->tickHz / 1e6);
      }
      if (sample_interval->value() > 0) { detail += u" · 手动 Δt %1 ms"_s.arg(sample_interval->value()); }
      setStatus(detail);
    } else {
      setStatus(u"打开 CLI 试验目录或 trace CSV，或加载电机模型演示。"_s);
    }
    plot->setChannels(plot_channels, reset_view);
    updateChannelCount();
    if (reset_view) {
      restoreCursors(capture);
    }
    refreshViews();
    if (reset_view) { xy_plot->resetView(); }
  }

  // 依据基线数据重建通道清单。清单始终按 signalsInfo() 顺序生成，旧索引可直接沿用。
  // preserve 为 true 时保留用户已勾选的通道，用于替换或清除候选；
  // false 时按动作类型选择默认通道（定位类看位置/速度及其参考、误差，其余看 Iq/Id），
  // 无可用默认项时勾选首个可用通道。
  // 仅候选有样点的通道也可勾选，因为叠加后仍会显示。
  void rebuildChannels(bool preserve = false, const QSet<int>* restore = nullptr) {
    QSignalBlocker block(channels);
    const auto checked = restore ? *restore : preserve ? checkedChannels() : QSet<int>{};
    channels->clear();
    QListWidgetItem* first_available = nullptr;
    bool has_visible = false;
    const auto* capture = selected();
    const auto* other = matched();
    const bool live = view != View::Playback;
    const bool position = !live && capture && capture->label.contains(u"position"_s);
    for (const auto& signal : wave::signalsInfo()) {
      auto* item = new QListWidgetItem(SignalName(signal.name), channels);
      item->setData(Qt::UserRole, signal.unit);
      item->setData(Qt::AccessibleTextRole, (item->text() + u' ' + signal.unit).trimmed());
      item->setToolTip(signal.name);
      const bool available = live ? (live_include_adc || signal.signal < wave::Signal::AdcA)
                                  : (capture && (!capture->series(signal.signal).isEmpty() ||
                                                 (other && !other->series(signal.signal).isEmpty())));
      item->setFlags(available ? Qt::ItemIsEnabled | Qt::ItemIsUserCheckable : Qt::NoItemFlags);
      const bool preferred = position
          ? signal.signal == wave::Signal::Position || signal.signal == wave::Signal::Velocity
              || signal.signal == wave::Signal::VelocityRef || signal.signal == wave::Signal::PositionError
          : signal.signal == wave::Signal::Iq || signal.signal == wave::Signal::IqRef
              || signal.signal == wave::Signal::Id;
      const bool visible = preserve || restore ? checked.contains(channels->count() - 1) : preferred;
      item->setCheckState(available && visible ? Qt::Checked : Qt::Unchecked);
      if (available && !first_available) first_available = item;
      has_visible |= available && visible;
    }
    if (!preserve && !restore && !has_visible && first_available) first_available->setCheckState(Qt::Checked);
    rebuildXChoices();
    rebuildExtraXMenu();
    refreshPlot(!preserve);
  }

  // 候选必须建立在基线之上；加载失败时保留已加载的录波。
  bool open(const QString& path, bool as_candidate) {
    if (as_candidate && !baseline) {
      setError(u"请先打开基线，再叠加候选录波。"_s);
      return false;
    }
    QString problem;
    auto run = wave::load(path, problem);
    if (!run) {
      setError(u"打开失败 · %1"_s.arg(problem));
      return false;
    }
    applyRun(std::move(*run), as_candidate);
    return true;
  }

  void applyRun(wave::Run run, bool as_candidate) {
    capture_clocks = {};
    returnToPlayback();
    setError({});
    if (as_candidate) {
      candidate = std::move(run);
      candidate_text->setFullText(RunTitle(*candidate));
      clear->setEnabled(true);
      // 替换对照录波时，保留用户当前的可见通道。
      rebuildChannels(true);
    } else {
      // 外部基线替换内置模型基线时丢弃模型候选，避免两轮数据来源混杂。
      if (!run.csvPath.startsWith(u":/"_s) && candidate && candidate->csvPath.startsWith(u":/"_s)) {
        candidate.reset();
        candidate_text->setFullText(u"尚未叠加"_s);
        clear->setEnabled(false);
      }
      baseline = std::move(run);
      baseline_text->setFullText(RunTitle(*baseline));
      candidate_button->setEnabled(true);
      QSignalBlocker block(actions);
      // 按动作标签和采集序号恢复选择。首次打开优先选正向 Iq 阶跃，找不到时选首项。
      const QString old_label = actions->currentData().toString();
      actions->clear();
      int preferred = 0;
      for (const auto& capture : baseline->captures) {
        const QString key = u"%1/%2"_s.arg(capture.label).arg(capture.occurrence);
        actions->addItem(u"%1 · 第 %2 次"_s.arg(ActionName(capture.label)).arg(capture.occurrence), key);
        actions->setItemData(actions->count() - 1, capture.label, Qt::ToolTipRole);
        if (key == old_label || (old_label.isEmpty() && key == u"iq_positive/1"_s)) {
          preferred = actions->count() - 1;
        }
      }
      actions->setCurrentIndex(preferred);
      actions->setEnabled(true);
      rebuildChannels();
    }
  }
};

WavePage::WavePage(QWidget* parent, QSettings* settings) : QWidget(parent), state_(std::make_unique<State>()) {
  auto& s = *state_;
  s.settings = settings;
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(20, 10, 20, 10);
  layout->setSpacing(8);
  s.title_controls = new QWidget;
  auto* toolbar = new QHBoxLayout(s.title_controls);
  toolbar->setContentsMargins(0, 0, 0, 0);
  auto* title = Text(u"波形分析"_s);
  title->setObjectName(u"title"_s);
  toolbar->addWidget(title);
  toolbar->addStretch();
  s.live_button = new QPushButton(u"实时示波"_s);
  s.live_button->setObjectName(u"waveLive"_s);
  toolbar->addWidget(s.live_button);
  s.replay_button = new QPushButton(u"录波回放"_s);
  s.replay_button->setObjectName(u"waveReplay"_s);
  toolbar->addWidget(s.replay_button);
  // 基线与候选按钮共用创建流程；候选菜单多一项清除动作，且在基线就绪前保持禁用。
  auto addOpen = [this, toolbar](const QString& label, bool candidate) {
    auto* button = new QToolButton;
    button->setText(label);
    button->setObjectName(candidate ? u"waveOpenCandidate"_s : u"waveOpenBaseline"_s);
    button->setPopupMode(QToolButton::MenuButtonPopup);
    button->setMinimumWidth(button->fontMetrics().horizontalAdvance(label) + 54);
    auto* menu = new QMenu(button);
    auto* file = menu->addAction(u"打开 CSV…"_s);
    auto* directory = menu->addAction(u"打开 CLI 试验目录…"_s);
    button->setMenu(menu);
    toolbar->addWidget(button);
    auto open_file = [this, candidate] {
      const auto path = QFileDialog::getOpenFileName(this, u"打开波形 CSV"_s, {}, u"波形 CSV (*.csv);;所有文件 (*)"_s);
      if (!path.isEmpty()) { state_->open(path, candidate); }
    };
    connect(button, &QToolButton::clicked, this, open_file);
    connect(file, &QAction::triggered, this, open_file);
    connect(directory, &QAction::triggered, this, [this, candidate] {
      const auto path = QFileDialog::getExistingDirectory(this, u"打开 CLI 试验目录"_s);
      if (!path.isEmpty()) { state_->open(path, candidate); }
    });
    if (candidate) {
      menu->addSeparator();
      state_->clear = menu->addAction(u"清除候选"_s);
      state_->clear->setObjectName(u"waveClearCandidate"_s);
      state_->clear->setEnabled(false);
      state_->candidate_button = button;
      button->setEnabled(false);
    } else {
      state_->baseline_button = button;
    }
  };
  addOpen(u"打开基线"_s, false);
  addOpen(u"叠加候选"_s, true);
  s.demo_button = new QPushButton(u"模型演示"_s);
  toolbar->addWidget(s.demo_button);
  layout->addWidget(s.title_controls);
  s.baseline_text = new ElidedLabel(Qt::ElideMiddle);
  s.baseline_text->setObjectName(u"waveBaselineSource"_s);
  s.baseline_text->setFullText(u"尚未加载"_s);
  s.candidate_text = new ElidedLabel(Qt::ElideMiddle);
  s.candidate_text->setObjectName(u"waveCandidateSource"_s);
  s.candidate_text->setFullText(u"尚未叠加"_s);
  auto* files = new QFrame;
  s.sources = files;
  files->setObjectName(u"waveTools"_s);
  auto* sources = new QHBoxLayout(files);
  sources->setContentsMargins(14, 7, 14, 7);
  sources->setSpacing(8);
  for (auto* source : {s.baseline_text, s.candidate_text}) {
    const bool baseline = source == s.baseline_text;
    auto* sample = new QFrame;
    sample->setFixedSize(24, 2);
    sample->setObjectName(baseline ? u"baselineStroke"_s : u"candidateStroke"_s);
    sources->addWidget(sample);
    auto* role = new QLabel(baseline ? u"基线"_s : u"候选"_s);
    role->setObjectName(u"waveRunRole"_s);
    sources->addWidget(role);
    source->setAccessibleName(role->text());
    sources->addWidget(source, 1);
  }
  layout->addWidget(files);
  s.status = new ElidedLabel(Qt::ElideRight);
  s.status->setObjectName(u"waveAlignment"_s);
  layout->addWidget(s.status);
  s.action_controls = new QWidget;
  auto* controls = new QHBoxLayout(s.action_controls);
  controls->setContentsMargins(0, 0, 0, 0);
  s.action_label = Text(u"动作"_s);
  controls->addWidget(s.action_label);
  s.actions = new QComboBox;
  s.actions->setObjectName(u"waveAction"_s);
  s.actions->setMinimumWidth(160);
  s.actions->setSizeAdjustPolicy(QComboBox::AdjustToContents);
  s.actions->setMaximumWidth(300);
  s.actions->setEnabled(false);
  controls->addWidget(s.actions);
  controls->addStretch();
  s.interval_controls = new QWidget;
  auto* interval = new QHBoxLayout(s.interval_controls);
  interval->setContentsMargins(0, 0, 0, 0);
  auto* interval_label = new QLabel(u"采样间隔"_s);
  s.sample_interval = new QDoubleSpinBox;
  s.sample_interval->setObjectName(u"waveSampleInterval"_s);
  s.sample_interval->setAccessibleName(interval_label->text());
  s.sample_interval->setRange(0, 10000);
  s.sample_interval->setDecimals(6);
  s.sample_interval->setSingleStep(0.1);
  s.sample_interval->setMaximumWidth(156);
  s.sample_interval->setSuffix(u" ms"_s);
  s.sample_interval->setSpecialValueText(u"自动"_s);
  s.sample_interval->setKeyboardTracking(false);
  s.sample_interval->setToolTip(u"自动使用录波时钟。手动输入相邻样点的标称间隔可重新标定时轴。"_s);
  interval_label->setBuddy(s.sample_interval);
  interval->addWidget(interval_label);
  interval->addWidget(s.sample_interval);
  controls->addWidget(s.interval_controls);
  auto* formats = new QToolButton;
  formats->setText(u"绘图设置"_s);
  formats->setPopupMode(QToolButton::InstantPopup);
  auto* format_menu = new QMenu(formats);
  auto* format_action = new QWidgetAction(format_menu);
  auto* format_panel = new QWidget;
  auto* format_rows = new QFormLayout(format_panel);
  auto* width = new QDoubleSpinBox;
  width->setRange(0.5, 6);
  width->setDecimals(1);
  width->setSingleStep(0.1);
  width->setSuffix(u" px"_s);
  width->setKeyboardTracking(false);
  width->setValue(settings ? settings->value(u"wave/lineWidth"_s, 1.6).toDouble() : 1.6);
  format_rows->addRow(u"曲线线宽"_s, width);
  auto decimals = [&](const QString& label, const QString& key) {
    auto* box = new QSpinBox;
    box->setRange(-1, 9);
    box->setSpecialValueText(u"自动"_s);
    box->setValue(settings ? settings->value(key, -1).toInt() : -1);
    format_rows->addRow(label, box);
    return box;
  };
  auto* x_decimals = decimals(u"横轴小数位"_s, u"wave/xDecimals"_s);
  auto* y_decimals = decimals(u"纵轴小数位"_s, u"wave/yDecimals"_s);
  s.history_limit = new QSpinBox;
  s.history_limit->setObjectName(u"waveHistoryLimit"_s);
  s.history_limit->setRange(100, kMaxLiveSamples);
  s.history_limit->setSingleStep(1000);
  s.history_limit->setKeyboardTracking(false);
  s.history_limit->setValue(settings ? settings->value(u"wave/historyLimit"_s, kDefaultLiveSamples).toInt()
                                    : kDefaultLiveSamples);
  format_rows->addRow(u"缓存容量（点）"_s, s.history_limit);
  format_action->setDefaultWidget(format_panel);
  format_menu->addAction(format_action);
  formats->setMenu(format_menu);
  controls->addWidget(formats);
  layout->addWidget(s.action_controls);

  auto* view_tools = new QHBoxLayout;
  auto* x_label = new QLabel(u"横轴"_s);
  view_tools->addWidget(x_label);
  s.x_channel = new QComboBox;
  s.x_channel->setObjectName(u"waveXAxis"_s);
  s.x_channel->setAccessibleName(x_label->text());
  s.x_channel->setMinimumContentsLength(6);
  s.x_channel->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  s.x_channel->setToolTip(u"选择信号作为横轴以绘制 X–Y 图。"_s);
  x_label->setBuddy(s.x_channel);
  view_tools->addWidget(s.x_channel);
  s.extra_x_button = new QToolButton;
  s.extra_x_button->setObjectName(u"waveExtraX"_s);
  s.extra_x_button->setText(u"多横轴"_s);
  s.extra_x_button->setPopupMode(QToolButton::InstantPopup);
  s.extra_x_menu = new QMenu(s.extra_x_button);
  s.extra_x_button->setMenu(s.extra_x_menu);
  view_tools->addWidget(s.extra_x_button);
  view_tools->addSpacing(8);
  auto* analysis_label = new QLabel(u"分析"_s);
  view_tools->addWidget(analysis_label);
  s.analysis_mode = new QComboBox;
  s.analysis_mode->setObjectName(u"waveAnalysisMode"_s);
  s.analysis_mode->setAccessibleName(analysis_label->text());
  s.analysis_mode->addItem(u"关闭"_s);
  s.analysis_mode->addItem(u"条形图"_s, static_cast<int>(WaveAnalysis::Mode::Latest));
  s.analysis_mode->addItem(u"直方图"_s, static_cast<int>(WaveAnalysis::Mode::Histogram));
  s.analysis_mode->addItem(u"频谱"_s, static_cast<int>(WaveAnalysis::Mode::Spectrum));
  analysis_label->setBuddy(s.analysis_mode);
  view_tools->addWidget(s.analysis_mode);
  s.show_primary = new QCheckBox(u"同时显示主图"_s);
  s.show_primary->setObjectName(u"waveShowPrimary"_s);
  s.show_primary->setChecked(true);
  view_tools->addWidget(s.show_primary);
  view_tools->addStretch();
  s.range_button = new QPushButton(u"手动量程…"_s);
  s.range_button->setObjectName(u"waveManualRange"_s);
  s.range_button->setToolTip(u"选择坐标轴并输入上下限。实时跟随时可调整纵轴或设置时窗。"_s);
  view_tools->addWidget(s.range_button);
  s.reset_button = new QPushButton(u"自动量程"_s);
  s.reset_button->setObjectName(u"waveAutoRange"_s);
  view_tools->addWidget(s.reset_button);
  auto* focus = new QPushButton(u"全屏图表"_s);
  s.focus = focus;
  focus->setObjectName(u"waveFocus"_s);
  focus->setCheckable(true);
  view_tools->addWidget(focus);
  layout->addLayout(view_tools);

  s.history_controls = new QWidget;
  auto* history = new QHBoxLayout(s.history_controls);
  history->setContentsMargins(0, 0, 0, 0);
  auto* history_label = new QLabel(u"采样缓存"_s);
  s.history = new QSlider(Qt::Horizontal);
  s.history->setObjectName(u"waveHistory"_s);
  s.history->setAccessibleName(history_label->text());
  s.history->setRange(0, kHistorySliderSteps);
  s.history->setSingleStep(10);
  s.history->setPageStep(500);
  s.history->setToolTip(u"拖动回看上位机缓存，右端为最新波形。"_s);
  history_label->setBuddy(s.history);
  auto* span_label = new QLabel(u"时窗"_s);
  s.history_span = new QDoubleSpinBox;
  s.history_span->setObjectName(u"waveHistorySpan"_s);
  s.history_span->setDecimals(2);
  s.history_span->setRange(0.05, 100000);
  s.history_span->setSingleStep(1);
  s.history_span->setValue(kLiveWindowSeconds);
  s.history_span->setSuffix(u" s"_s);
  s.history_span->setKeyboardTracking(false);
  s.history_span->setAccessibleName(span_label->text());
  span_label->setBuddy(s.history_span);
  s.history_range = new QLabel;
  s.history_range->setObjectName(u"waveHistoryRange"_s);
  s.follow_button = new QPushButton;
  s.follow_button->setObjectName(u"waveFollowLive"_s);
  history->addWidget(history_label);
  history->addWidget(s.history, 1);
  history->addWidget(s.history_range);
  history->addWidget(span_label);
  history->addWidget(s.history_span);
  history->addWidget(s.follow_button);
  layout->addWidget(s.history_controls);
  auto* splitter = new QSplitter;
  auto* sidebar = new QWidget;
  s.sidebar = sidebar;
  auto* side_layout = new QVBoxLayout(sidebar);
  sidebar->setObjectName(u"channelPanel"_s);
  sidebar->setAttribute(Qt::WA_StyledBackground);
  side_layout->setContentsMargins(12, 10, 10, 10);
  side_layout->setSpacing(6);
  auto* ch_head = new QHBoxLayout;
  ch_head->setContentsMargins(0, 0, 0, 0);
  ch_head->setSpacing(4);
  auto* heading = Text(u"可见通道"_s);
  heading->setObjectName(u"waveChannelsHeading"_s);
  s.channels_count = Text(u"0 / 0"_s);
  s.channels_count->setObjectName(u"waveChannelsCount"_s);
  ch_head->addWidget(heading);
  ch_head->addStretch();
  ch_head->addWidget(s.channels_count);
  side_layout->addLayout(ch_head);
  auto* preset_row = new QHBoxLayout;
  preset_row->setContentsMargins(0, 0, 0, 0);
  preset_row->setSpacing(4);
  const std::array<std::pair<const char*, const char16_t*>, 3> presetDefs{{
      {"wavePresetCurrent", u"电流环"},
      {"wavePresetMotion", u"运动"},
      {"wavePresetAll", u"全选"},
  }};
  for (int i = 0; i < 3; ++i) {
    auto* btn = new QPushButton(QString::fromUtf16(presetDefs[i].second));
    btn->setObjectName(QString::fromLatin1(presetDefs[i].first));
    btn->setProperty("spinMiniSeg", true);
    btn->setProperty("wavePreset", true);
    s.channel_presets[i] = btn;
    preset_row->addWidget(btn);
    connect(btn, &QPushButton::clicked, this,
            [this, i] { state_->applyChannelPreset(i); });
  }
  preset_row->addStretch();
  side_layout->addLayout(preset_row);
  s.channels = new QListWidget;
  s.channels->setObjectName(u"waveChannels"_s);
  s.channel_delegate = new ChannelDelegate(s.channels);
  s.channels->setItemDelegate(s.channel_delegate);
  s.channels->setMinimumWidth(145);
  side_layout->addWidget(s.channels);
  splitter->addWidget(sidebar);
  s.plot = new WavePlot;
  s.xy_plot = new WaveXyPlot;
  s.analysis = new WaveAnalysis;
  const auto apply_format = [this, width, x_decimals, y_decimals] {
    auto& state = *state_;
    const double line = width->value();
    const int x = x_decimals->value();
    const int y = y_decimals->value();
    state.plot->setPlotFormat(line, x, y);
    state.xy_plot->setPlotFormat(line, x, y);
    state.analysis->setPlotFormat(line, x, y);
  };
  const auto update_format = [this, apply_format, width, x_decimals, y_decimals] {
    apply_format();
    if (auto* settings = state_->settings) {
      settings->setValue(u"wave/lineWidth"_s, width->value());
      settings->setValue(u"wave/xDecimals"_s, x_decimals->value());
      settings->setValue(u"wave/yDecimals"_s, y_decimals->value());
    }
  };
  apply_format();
  connect(width, &QDoubleSpinBox::valueChanged, this, update_format);
  connect(x_decimals, &QSpinBox::valueChanged, this, update_format);
  connect(y_decimals, &QSpinBox::valueChanged, this, update_format);
  connect(s.history_limit, &QSpinBox::valueChanged, this, [this](int limit) {
    if (state_->settings) { state_->settings->setValue(u"wave/historyLimit"_s, limit); }
    state_->trimLiveCache();
    if (state_->view != State::View::Playback) { state_->refreshLivePlot(State::LiveRefresh::ResetWindow); }
  });
  for (auto* panel : std::array<QWidget*, 3>{s.plot, s.xy_plot, s.analysis}) {
    panel->installEventFilter(this);
  }
  auto* views = new QSplitter(Qt::Vertical);
  views->setChildrenCollapsible(false);
  views->addWidget(s.plot);
  views->addWidget(s.xy_plot);
  views->addWidget(s.analysis);
  views->setStretchFactor(0, 72);
  views->setStretchFactor(1, 72);
  views->setStretchFactor(2, 28);
  splitter->addWidget(views);
  splitter->setStretchFactor(0, 18);
  splitter->setStretchFactor(1, 82);
  splitter->setHandleWidth(10);
  splitter->setSizes({216, 984});
  layout->addWidget(splitter, 1);
  // 勾选变化只增删通道，保留当前缩放窗口和游标；切换动作才会复位视图。
  connect(s.channels, &QListWidget::itemChanged, this, [this] { state_->refreshPlot(false); });
  connect(s.actions, &QComboBox::currentIndexChanged, this, [this] { state_->rebuildChannels(); });
  s.plot->setTimeRangeChanged([this] { state_->refreshViews(); });
  connect(s.range_button, &QPushButton::clicked, this, [this] {
    const auto& state = *state_;
    QVector<WaveRangeAxis> axes;
    if (state.plot->isVisible()) { axes.append(state.plot->rangeAxes()); }
    if (state.xy_plot->isVisible()) { axes.append(state.xy_plot->rangeAxes()); }
    if (state.analysis->isVisible()) { axes.append(state.analysis->rangeAxes()); }
    if (!axes.isEmpty()) { openWaveRangeEditor(this, axes); }
  });
  connect(s.reset_button, &QPushButton::clicked, this, [this] {
    state_->plot->resetView();
    state_->xy_plot->resetView();
    state_->analysis->resetView();
  });
  connect(focus, &QPushButton::toggled, this, [this, focus](bool checked) {
    setChartFullScreen(checked);
    focus->setText(checked ? u"退出全屏"_s : u"全屏图表"_s);
  });
  auto* full_screen = new QShortcut(QKeySequence(Qt::Key_F11), this);
  full_screen->setContext(Qt::WidgetWithChildrenShortcut);
  connect(full_screen, &QShortcut::activated, focus, &QPushButton::click);
  auto* exit_full_screen = new QShortcut(QKeySequence(Qt::Key_Escape), this);
  exit_full_screen->setContext(Qt::WidgetWithChildrenShortcut);
  connect(exit_full_screen, &QShortcut::activated, this, [focus] {
    if (focus->isChecked()) { focus->setChecked(false); }
  });
  connect(s.x_channel, &QComboBox::currentIndexChanged, this, [this] {
    state_->rebuildExtraXMenu();
    state_->refreshPlot(false);
  });
  connect(s.analysis_mode, &QComboBox::currentIndexChanged, this, [this] {
    auto& state = *state_;
    if (state.analysis_mode->currentIndex() > 0) {
      state.analysis->setMode(static_cast<WaveAnalysis::Mode>(state.analysis_mode->currentData().toInt()));
    }
    state.refreshViews();
  });
  connect(s.show_primary, &QCheckBox::toggled, this, [this] { state_->refreshViews(); });
  connect(s.sample_interval, &QDoubleSpinBox::valueChanged, this, [this] {
    if (state_->view == State::View::Playback) { state_->refreshPlot(true); }
    else { state_->refreshLivePlot(State::LiveRefresh::ResetWindow); }
  });
  connect(s.history_span, &QDoubleSpinBox::valueChanged, this, [this] {
    state_->refreshLivePlot(State::LiveRefresh::ResetWindow);
  });
  s.history->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(s.history, &QWidget::customContextMenuRequested, this, [this](const QPoint& position) {
    auto& state = *state_;
    QMenu menu(this);
    auto* clear = menu.addAction(u"清除采样缓存"_s);
    clear->setEnabled(!state.live_samples.empty());
    if (menu.exec(state.history->mapToGlobal(position)) == clear) {
      state.live_samples.clear();
      state.last_live_tick.reset();
      state.elapsed_live_ticks = 0;
      state.missing_live_samples = 0;
      state.received_live_samples = 0;
      state.live_interval_s = 0;
      state.follow_live = true;
      state.updateControls();
      state.refreshLivePlot(State::LiveRefresh::ResetWindow);
    }
  });
  connect(s.follow_button, &QPushButton::clicked, this, [this] {
    state_->follow_live = !state_->follow_live;
    state_->updateControls();
    state_->refreshLivePlot(State::LiveRefresh::ResetWindow);
  });
  connect(s.history, &QSlider::valueChanged, this, [this](int value) {
    auto& state = *state_;
    const double latest = state.latestEnd();
    const double earliest = std::min(state.earliestEnd(), latest);
    state.follow_live = value == kHistorySliderSteps && state.view == State::View::Live;
    state.review_end = earliest + (latest - earliest) * value / kHistorySliderSteps;
    state.updateControls();
    state.refreshLivePlot(State::LiveRefresh::ResetWindow);
  });
  connect(s.demo_button, &QPushButton::clicked, this, [this] { openDemo(); });
  connect(s.live_button, &QPushButton::clicked, this, [this] {
    const auto& control = state_->view == State::View::Live ? state_->stop_live : state_->start_live;
    if (control) { control(); }
  });
  connect(s.replay_button, &QPushButton::clicked, this, [this] { state_->returnToPlayback(); });
  s.live_timer = new QTimer(this);
  s.live_timer->setInterval(kLiveRepaintIntervalMs);
  connect(s.live_timer, &QTimer::timeout, this, [this] {
    if (state_->live_dirty && isVisible()) { state_->refreshLivePlot(State::LiveRefresh::Samples); }
  });
  // 清除候选时保留基线仍有样点的已勾选通道。
  connect(s.clear, &QAction::triggered, this, [this] {
    state_->candidate.reset();
    state_->capture_clocks = {};
    state_->candidate_text->setFullText(u"尚未叠加"_s);
    state_->clear->setEnabled(false);
    state_->rebuildChannels(true);
  });
  s.updateControls();
  s.rebuildChannels();
  setAppearance(AppearanceTheme{});
}

WavePage::~WavePage() { state_->saveCursors(); }

void WavePage::setChartFullScreen(bool enabled) {
  auto& s = *state_;
  s.title_controls->setVisible(!enabled);
  s.action_controls->setVisible(!enabled);
  s.sidebar->setVisible(!enabled);
  s.updateControls();
  if (enabled) {
    s.window_state = window()->windowState();
    window()->setWindowState(s.window_state | Qt::WindowFullScreen);
  } else {
    window()->setWindowState(s.window_state);
  }
}

bool WavePage::eventFilter(QObject* watched, QEvent* event) {
  if (event->type() == QEvent::MouseButtonDblClick &&
      (watched == state_->plot || watched == state_->xy_plot || watched == state_->analysis)) {
    auto* panel = static_cast<QWidget*>(watched);
    const auto* mouse = static_cast<QMouseEvent*>(event);
    const auto inside = panel->rect().adjusted(10, 10, -10, -10);
    if (mouse->button() == Qt::LeftButton && !inside.contains(mouse->position().toPoint())) {
      state_->focus->click();
      return true;
    }
  }
  return QWidget::eventFilter(watched, event);
}

void WavePage::hideEvent(QHideEvent* event) {
  QWidget::hideEvent(event);
  if (state_->focus->isChecked()) { state_->focus->setChecked(false); }
}

void WavePage::setAppearance(const AppearanceTheme& theme) {
  auto& s = *state_;
  const QColor ink =
      theme.semanticInk(theme.statusDangerInk(), theme.background());
  const QString sheet =
      u"QLabel[statusError=\"true\"] { color: %1; }"_s.arg(ink.name());
  if (s.status->styleSheet() != sheet) {
    s.status->setStyleSheet(sheet);
  }
  s.channel_delegate->setAppearance(theme);
  s.channels->viewport()->update();
  s.plot->setAppearance(theme);
  s.xy_plot->setAppearance(theme);
  s.analysis->setAppearance(theme);
}

void WavePage::setLiveControls(std::function<void()> start, std::function<void()> stop) {
  state_->start_live = std::move(start);
  state_->stop_live = std::move(stop);
}

void WavePage::setLiveAvailable(bool available) {
  state_->live_available = available;
  state_->updateControls();
}

void WavePage::beginLive(double tick_hz, unsigned decimation, bool include_adc) {
  auto& s = *state_;
  const bool from_playback = s.view == State::View::Playback;
  if (from_playback) {
    s.playback_checks = s.checkedChannels();
    s.saveCursors();
    s.cursor_key.clear();
  }
  s.view = State::View::Live;
  s.follow_live = true;
  s.live_tick_hz = tick_hz;
  s.live_decimation = decimation;
  s.live_include_adc = include_adc;
  s.last_live_tick.reset();
  s.elapsed_live_ticks = 0;
  s.live_interval_s = 0;
  s.missing_live_samples = 0;
  s.received_live_samples = 0;
  s.live_samples.clear();
  s.setError({});
  s.updateControls();
  s.rebuildChannels(!from_playback);
  s.live_timer->start();
}

void WavePage::appendLiveSample(const QJsonObject& row) {
  auto& s = *state_;
  if (s.view != State::View::Live) { return; }
  const auto tick = static_cast<quint32>(row.value(u"tick").toDouble());
  const auto cycle = static_cast<quint32>(row.value(u"cycle").toDouble());
  bool gap = false;
  if (s.last_live_tick) {
    // 用无符号差值展开板上 32 位计数器的回绕，不用串口到达时刻推测时间轴。
    const quint32 ticks = tick - *s.last_live_tick;
    s.elapsed_live_ticks += ticks;
    const quint32 cycles = cycle - s.last_live_cycle;
    gap = cycles != s.live_decimation;
    if (!gap && s.live_interval_s == 0 && ticks > 0) { s.live_interval_s = ticks / s.live_tick_hz; }
    if (cycles > s.live_decimation) { s.missing_live_samples += (cycles - 1) / s.live_decimation; }
  }
  s.last_live_tick = tick;
  s.last_live_cycle = cycle;
  std::array<double, kLiveSignalCount> samples;
  for (const auto& signal : wave::signalsInfo()) {
    const auto value = row.value(signal.name);
    samples[static_cast<std::size_t>(signal.signal)] =
        value.isBool()
            ? (value.toBool() ? 1.0 : 0.0)
            : value.toDouble(std::numeric_limits<double>::quiet_NaN());
  }
  s.live_samples.append(
      static_cast<double>(s.elapsed_live_ticks) / s.live_tick_hz, samples, gap);
  ++s.received_live_samples;
  s.trimLiveCache();
  s.live_dirty = true;
}

void WavePage::endLive(const QString& reason) {
  auto& s = *state_;
  if (s.view == State::View::Live) {
    s.view = State::View::Stopped;
    s.live_timer->stop();
    s.updateControls();
    s.refreshLivePlot();
  }
  if (!reason.isEmpty()) {
    s.setError(reason);
  }
}

bool WavePage::openBaseline(const QString& path) { return state_->open(path, false); }
bool WavePage::openCandidate(const QString& path) { return state_->open(path, true); }

bool WavePage::openDemo() {
  QString problem;
  // 两份资源必须同时可读，任一失败都不进入演示状态，避免留下半套对照。
  auto baseline = wave::load(u":/wave-demo.csv"_s, problem);
  auto candidate = baseline ? wave::load(u":/wave-demo-candidate.csv"_s, problem) : std::nullopt;
  if (!baseline || !candidate) {
    state_->setError(u"演示加载失败 · %1"_s.arg(problem));
    return false;
  }
  state_->returnToPlayback();
  {
    const QSignalBlocker block(state_->actions);
    state_->actions->clear();
  }
  state_->candidate = std::move(*candidate);
  state_->candidate_text->setFullText(RunTitle(*state_->candidate));
  state_->clear->setEnabled(true);
  state_->applyRun(std::move(*baseline), false);
  const int index = state_->actions->findData(u"iq_positive/1"_s);
  if (index >= 0 && state_->actions->currentIndex() != index) {
    state_->actions->setCurrentIndex(index);
  }
  return true;
}
