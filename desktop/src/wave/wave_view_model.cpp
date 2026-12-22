/** @file wave_view_model.cpp
 *  @brief 实现波形回放、实时分块示波缓存及多视图协调控制逻辑。
 */

#include "wave/wave_view_model.hpp"

#include <QCryptographicHash>
#include <QMap>
#include <QVariantMap>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

using namespace Qt::StringLiterals;

namespace {

constexpr double kLiveWindowSeconds = 5.0;
constexpr int kDefaultLiveSamples = 12001;
constexpr int kMinLiveSamples = 100;
constexpr int kMaxLiveSamples = 1000000;
constexpr int kHistorySliderSteps = 10000;
constexpr int kLiveRepaintIntervalMs = 33;

constexpr int kLiveBlockSize = 64;
constexpr std::size_t kLiveSignalCount =
    static_cast<std::size_t>(wave::Signal::Count);
constexpr auto kPositionSignal =
    static_cast<std::size_t>(wave::Signal::Position);

QString LocalPathFromUrl(const QUrl& url) {
  return url.isLocalFile() ? url.toLocalFile() : url.toString();
}

QString RunTitle(const wave::Run& run) {
  if (run.csvPath == u":/wave-demo.csv"_s) {
    return u"电机模型演示 · 前馈关闭"_s;
  }
  if (run.csvPath == u":/wave-demo-candidate.csv"_s) {
    return u"同一电机模型 · 前馈开启"_s;
  }
  const bool board = !run.captures.isEmpty() &&
                     run.captures.first().label == u"board_trace_unknown"_s;
  return (board ? u"板上录波（触发源未知） · "_s : u"外部录波 · "_s) +
         run.csvPath;
}

QString ActionName(const QString& label) {
  static const QMap<QString, QString> names{
      {u"iq_positive"_s, u"正向 Iq 阶跃"_s},
      {u"iq_negative"_s, u"反向 Iq 阶跃"_s},
      {u"position_forward"_s, u"正向定位"_s},
      {u"position_reverse"_s, u"反向定位"_s},
      {u"position_hold"_s, u"位置保持"_s},
      {u"controlled_stop"_s, u"受控停止"_s},
      {u"saturation"_s, u"电压饱和"_s},
      {u"board_trace_unknown"_s, u"板上录波（触发源未知）"_s},
  };
  return names.value(label, label);
}

QString SignalName(const QString& key) {
  static const QMap<QString, QString> names{
      {u"ia"_s, u"A 相电流"_s},
      {u"ib"_s, u"B 相电流"_s},
      {u"id"_s, u"Id 电流"_s},
      {u"iq"_s, u"Iq 电流"_s},
      {u"iq_ref"_s, u"Iq 参考"_s},
      {u"da"_s, u"A 相占空比"_s},
      {u"db"_s, u"B 相占空比"_s},
      {u"dc"_s, u"C 相占空比"_s},
      {u"position"_s, u"位置"_s},
      {u"velocity"_s, u"速度"_s},
      {u"velocity_ref"_s, u"参考速度"_s},
      {u"acceleration_ref"_s, u"参考加速度"_s},
      {u"position_error"_s, u"跟随误差"_s},
      {u"state"_s, u"轴状态"_s},
      {u"fault"_s, u"故障码"_s},
      {u"voltage_limited"_s, u"电压限幅"_s},
      {u"current_limited"_s, u"电流限幅"_s},
      {u"adc_a"_s, u"A 相 ADC 原始码"_s},
      {u"adc_b"_s, u"B 相 ADC 原始码"_s},
      {u"adc_c"_s, u"C 相 ADC 原始码"_s},
  };
  return names.value(key, key);
}

struct LiveSampleBlock {
  std::array<double, kLiveBlockSize> times{};
  std::array<std::array<double, kLiveBlockSize>, kLiveSignalCount> values{};
  std::array<bool, kLiveBlockSize> gaps{};
  std::array<bool, kLiveBlockSize> position_wraps{};
  std::array<WaveLiveSeries::Extrema, kLiveSignalCount> extrema{};

  bool breakBefore(std::size_t signal, int index) const {
    return gaps[index] || (signal == kPositionSignal && position_wraps[index]);
  }
};

struct LiveSampleWindow {
  // 完整块发布后只读；尾块追加前先写时复制分离，保证渲染帧看到一致快照。
  QVector<std::shared_ptr<const LiveSampleBlock>> blocks;
  int offset = 0;
  int count = 0;
  double scale = 1.0;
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

void MaterializeLiveChannels(QVector<WavePlotChannel>& channels) {
  for (auto& channel : channels) {
    if (!channel.liveSeries) {
      continue;
    }
    const auto& series =
        static_cast<const LivePlotSeries&>(*channel.liveSeries);
    channel.baseline = series.materialize();
    channel.liveSeries.reset();
  }
}

bool SameCursorPositions(const QVector<double>& first,
                         const QVector<double>& second) {
  if (first.size() != second.size()) {
    return false;
  }
  for (qsizetype i = 0; i < first.size(); ++i) {
    const double a = first[i];
    const double b = second[i];
    if (a != b && !(std::isnan(a) && std::isnan(b))) {
      return false;
    }
  }
  return true;
}

}  // namespace

struct WaveViewModel::LiveHistoryData {
  bool empty() const { return count == 0; }
  int size() const { return count; }

  double time(int index) const {
    const int absolute = offset + index;
    return blocks[absolute / kLiveBlockSize]->times[absolute % kLiveBlockSize];
  }

  int bound(double target, bool upper, int first = 0) const {
    int last = count;
    while (first < last) {
      const int middle = first + (last - first) / 2;
      const double value = time(middle);
      if (value < target || (upper && value == target)) {
        first = middle + 1;
      } else {
        last = middle;
      }
    }
    return first;
  }

  void append(double time_s, const std::array<double, kLiveSignalCount>& values,
              bool gap) {
    const int local = (offset + count) % kLiveBlockSize;
    const double position = values[kPositionSignal];
    const bool wrapped = !empty() && std::abs(position - last_position) > 0.5;
    last_position = position;
    if (local == 0) {
      blocks.push_back(std::make_shared<LiveSampleBlock>());
    } else if (blocks.back().use_count() > 1) {
      blocks.back() = std::make_shared<LiveSampleBlock>(*blocks.back());
    }
    auto& block = *blocks.back();
    block.times[local] = time_s;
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
    ++count;
  }

  void trim(int limit) {
    if (count <= limit) {
      return;
    }
    offset += count - limit;
    count = limit;
    while (offset >= kLiveBlockSize) {
      blocks.pop_front();
      offset -= kLiveBlockSize;
    }
  }

  void clear() {
    blocks.clear();
    offset = 0;
    count = 0;
  }

  std::shared_ptr<const LiveSampleWindow> window(int first, int last,
                                                 double scale) const {
    const int begin = offset + first;
    const int end = offset + last;
    auto win = std::make_shared<LiveSampleWindow>();
    win->offset = begin % kLiveBlockSize;
    win->count = last - first;
    win->scale = scale;
    if (first != last) {
      const int first_block = begin / kLiveBlockSize;
      const int last_block = (end - 1) / kLiveBlockSize;
      win->blocks.reserve(last_block - first_block + 1);
      for (int block = first_block; block <= last_block; ++block) {
        win->blocks.append(blocks[block]);
      }
    }
    return win;
  }

  std::deque<std::shared_ptr<LiveSampleBlock>> blocks;
  int offset = 0;
  int count = 0;
  double last_position = 0.0;
};

WaveViewModel::WaveViewModel(QSettings* settings, QObject* parent)
    : QObject(parent),
      settings_(settings),
      live_samples_(std::make_unique<LiveHistoryData>()),
      live_timer_(this) {
  if (settings_) {
    line_width_ = std::clamp(
        settings_->value(u"wave/lineWidth"_s, 1.6).toDouble(), 0.5, 6.0);
    x_decimals_ =
        std::clamp(settings_->value(u"wave/xDecimals"_s, -1).toInt(), -1, 9);
    y_decimals_ =
        std::clamp(settings_->value(u"wave/yDecimals"_s, -1).toInt(), -1, 9);
    history_limit_ = std::clamp(
        settings_->value(u"wave/historyLimit"_s, kDefaultLiveSamples).toInt(),
        kMinLiveSamples, kMaxLiveSamples);
  }
  applyPlotFormat(false);

  time_plot_.setTimeRangeChanged([this] { refreshViews(); });

  live_timer_.setInterval(kLiveRepaintIntervalMs);
  connect(&live_timer_, &QTimer::timeout, this, [this] {
    if (live_dirty_ && active_) {
      refreshLivePlot(LiveRefresh::Samples);
    }
  });

  rebuildChannels(false);
  setAppearance(AppearanceTheme{});
}

WaveViewModel::~WaveViewModel() { saveCursors(); }

void WaveViewModel::setActive(bool active) {
  if (active_ == active) {
    return;
  }
  active_ = active;
  if (!active_) {
    if (chart_full_screen_) {
      setChartFullScreen(false);
    }
  } else if (live_dirty_) {
    refreshLivePlot(LiveRefresh::Samples);
  }
}

bool WaveViewModel::hasLiveSamples() const { return !live_samples_->empty(); }

QStringList WaveViewModel::analysisModeOptions() const {
  return {u"关闭"_s, u"条形图"_s, u"直方图"_s, u"频谱"_s};
}

bool WaveViewModel::showTimePlot() const {
  const bool analyze = analysis_mode_index_ > 0;
  const bool primary = !analyze || show_primary_;
  const bool xy = primaryXSignalIndex() >= 0;
  return primary && !xy;
}

bool WaveViewModel::showXyPlot() const {
  const bool analyze = analysis_mode_index_ > 0;
  const bool primary = !analyze || show_primary_;
  const bool xy = primaryXSignalIndex() >= 0;
  return primary && xy;
}

QString WaveViewModel::actionKeyAt(int index) const {
  return (index >= 0 && index < action_keys_.size()) ? action_keys_[index]
                                                     : QString{};
}

int WaveViewModel::findActionIndexByKey(const QString& key) const {
  return static_cast<int>(action_keys_.indexOf(key));
}

int WaveViewModel::findXAxisIndexBySignal(int signal_index) const {
  return static_cast<int>(x_axis_signal_ids_.indexOf(signal_index));
}

void WaveViewModel::setStatus(const QString& text) {
  normal_status_ = text;
  if (!status_error_) {
    emit statusChanged();
  }
}

void WaveViewModel::setError(const QString& error) {
  const bool show_error = !error.isEmpty();
  if (status_error_ == show_error &&
      (show_error ? error_status_ == error : true)) {
    return;
  }
  status_error_ = show_error;
  error_status_ = error;
  emit statusChanged();
}

void WaveViewModel::applyPlotFormat(bool save_to_settings) {
  time_plot_.setPlotFormat(line_width_, x_decimals_, y_decimals_);
  xy_plot_.setPlotFormat(line_width_, x_decimals_, y_decimals_);
  analysis_plot_.setPlotFormat(line_width_, x_decimals_, y_decimals_);
  if (save_to_settings && settings_) {
    settings_->setValue(u"wave/lineWidth"_s, line_width_);
    settings_->setValue(u"wave/xDecimals"_s, x_decimals_);
    settings_->setValue(u"wave/yDecimals"_s, y_decimals_);
  }
}

void WaveViewModel::setSampleIntervalMs(double ms) {
  const double clamped = std::clamp(ms, 0.0, 10000.0);
  if (sample_interval_ms_ == clamped) {
    return;
  }
  sample_interval_ms_ = clamped;
  emit stateChanged();
  if (view_ == View::Playback) {
    refreshPlot(true);
  } else {
    refreshLivePlot(LiveRefresh::ResetWindow);
  }
}

void WaveViewModel::setLineWidth(double width) {
  const double clamped = std::clamp(width, 0.5, 6.0);
  if (line_width_ == clamped) {
    return;
  }
  line_width_ = clamped;
  applyPlotFormat(true);
  emit stateChanged();
}

void WaveViewModel::setXDecimals(int decimals) {
  const int clamped = std::clamp(decimals, -1, 9);
  if (x_decimals_ == clamped) {
    return;
  }
  x_decimals_ = clamped;
  applyPlotFormat(true);
  emit stateChanged();
}

void WaveViewModel::setYDecimals(int decimals) {
  const int clamped = std::clamp(decimals, -1, 9);
  if (y_decimals_ == clamped) {
    return;
  }
  y_decimals_ = clamped;
  applyPlotFormat(true);
  emit stateChanged();
}

void WaveViewModel::setHistoryLimit(int limit) {
  const int clamped = std::clamp(limit, kMinLiveSamples, kMaxLiveSamples);
  if (history_limit_ == clamped) {
    return;
  }
  history_limit_ = clamped;
  if (settings_) {
    settings_->setValue(u"wave/historyLimit"_s, history_limit_);
  }
  trimLiveCache();
  emit stateChanged();
  if (view_ != View::Playback) {
    refreshLivePlot(LiveRefresh::ResetWindow);
  }
}

void WaveViewModel::setActionIndex(int index) {
  if (index < 0 || index >= action_options_.size() || action_index_ == index) {
    return;
  }
  action_index_ = index;
  action_tooltip_ = action_labels_[index];
  emit stateChanged();
  rebuildChannels(false);
}

void WaveViewModel::setXAxisIndex(int index) {
  const int clamped =
      x_axis_signal_ids_.isEmpty()
          ? 0
          : std::clamp(index, 0,
                       static_cast<int>(x_axis_signal_ids_.size()) - 1);
  if (x_axis_index_ == clamped) {
    return;
  }
  x_axis_index_ = clamped;
  rebuildExtraXOptions();
  emit stateChanged();
  refreshPlot(false);
}

void WaveViewModel::setAnalysisModeIndex(int index) {
  const int clamped = std::clamp(index, 0, 3);
  if (analysis_mode_index_ == clamped) {
    return;
  }
  analysis_mode_index_ = clamped;
  if (analysis_mode_index_ > 0) {
    analysis_plot_.setModeInt(analysis_mode_index_ - 1);
  }
  emit stateChanged();
  refreshViews();
}

void WaveViewModel::setShowPrimary(bool show) {
  if (show_primary_ == show) {
    return;
  }
  show_primary_ = show;
  emit stateChanged();
  refreshViews();
}

void WaveViewModel::setChartFullScreen(bool enabled) {
  if (chart_full_screen_ == enabled) {
    return;
  }
  chart_full_screen_ = enabled;
  emit stateChanged();
  emit fullScreenChanged(enabled);
}

void WaveViewModel::setHistorySpanS(double seconds) {
  const double clamped = std::clamp(seconds, 0.05, 100000.0);
  if (history_span_s_ == clamped) {
    return;
  }
  history_span_s_ = clamped;
  refreshLivePlot(LiveRefresh::ResetWindow);
}

void WaveViewModel::saveCursors() {
  if (!settings_ || cursor_key_.isEmpty()) {
    return;
  }
  const QVector<double> current = time_plot_.cursorPositions();
  if (has_saved_cursors_ && SameCursorPositions(saved_cursors_, current)) {
    return;
  }
  QVariantList positions;
  bool has_cursor = false;
  for (double position : current) {
    const bool valid = std::isfinite(position);
    has_cursor |= valid;
    positions.append(valid ? QVariant(position) : QVariant(QString{}));
  }
  if (has_cursor) {
    settings_->setValue(cursor_key_, positions);
  } else {
    settings_->remove(cursor_key_);
  }
  saved_cursors_ = current;
  has_saved_cursors_ = true;
}

void WaveViewModel::restoreCursors(const wave::Capture* capture) {
  if (!settings_ || !capture || !baseline_) {
    cursor_key_.clear();
    saved_cursors_.clear();
    has_saved_cursors_ = false;
    return;
  }
  const QString key =
      u"%1\n%2\n%3\n%4"_s.arg(baseline_->csvPath, capture->label)
          .arg(capture->occurrence)
          .arg(sample_interval_ms_);
  cursor_key_ =
      u"wave/cursors/"_s +
      QString::fromLatin1(
          QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256)
              .toHex());
  QVector<double> positions;
  for (const auto& value : settings_->value(cursor_key_).toList()) {
    bool valid = false;
    const double pos = value.toDouble(&valid);
    positions.append(valid ? pos : std::numeric_limits<double>::quiet_NaN());
  }
  time_plot_.restoreCursors(positions);
  saved_cursors_ = time_plot_.cursorPositions();
  has_saved_cursors_ = true;
}

void WaveViewModel::trimLiveCache() { live_samples_->trim(history_limit_); }

namespace {

double CaptureTimeScale(const wave::Capture* capture, double interval_ms,
                        double& median_cache_s, QVector<double>& times_cache) {
  if (!capture || interval_ms == 0.0 || capture->times.size() < 2) {
    return 1.0;
  }
  const auto& times = capture->times;
  if (times_cache.constData() == times.constData() &&
      times_cache.size() == times.size()) {
    return median_cache_s > 0.0 ? (interval_ms / 1000.0) / median_cache_s : 1.0;
  }
  times_cache = times;
  median_cache_s = 0.0;
  QVector<double> intervals;
  intervals.reserve(times.size() - 1);
  for (qsizetype i = 1; i < times.size(); ++i) {
    const double interval = times[i] - times[i - 1];
    if (interval > 0.0) {
      intervals.append(interval);
    }
  }
  if (intervals.isEmpty()) {
    return 1.0;
  }
  const auto middle = intervals.begin() + intervals.size() / 2;
  std::nth_element(intervals.begin(), middle, intervals.end());
  median_cache_s = *middle;
  return (interval_ms / 1000.0) / median_cache_s;
}

}  // namespace

const wave::Capture* WaveViewModel::selectedCapture() const {
  return baseline_ && action_index_ >= 0 &&
                 action_index_ < baseline_->captures.size()
             ? &baseline_->captures[action_index_]
             : nullptr;
}

const wave::Capture* WaveViewModel::matchedCapture() const {
  const auto* capture = selectedCapture();
  if (capture && candidate_ && capture->label != u"board_trace_unknown"_s) {
    for (const auto& other : candidate_->captures) {
      if (other.label == capture->label &&
          other.occurrence == capture->occurrence) {
        return &other;
      }
    }
  }
  return nullptr;
}

WavePlotChannel WaveViewModel::playbackChannel(
    int index, const wave::Capture* capture, const wave::Capture* other) const {
  const auto& signal = wave::signalsInfo()[index];
  WavePlotChannel channel{
      SignalName(signal.name),
      signal.unit,
      capture->series(signal.signal),
      other ? other->series(signal.signal) : QVector<QPointF>{},
      signal.discrete,
      index};
  if (baseline_scale_ != 1.0) {
    for (auto& point : channel.baseline) {
      point.rx() *= baseline_scale_;
    }
  }
  if (candidate_scale_ != 1.0) {
    for (auto& point : channel.candidate) {
      point.rx() *= candidate_scale_;
    }
  }
  return channel;
}

int WaveViewModel::primaryXSignalIndex() const {
  if (x_axis_index_ >= 0 && x_axis_index_ < x_axis_signal_ids_.size()) {
    return x_axis_signal_ids_[x_axis_index_];
  }
  return -1;
}

bool WaveViewModel::isXChannel(int index) const {
  const int primary_x = primaryXSignalIndex();
  return primary_x >= 0 &&
         (index == primary_x ||
          (extra_x_.contains(index) && index >= 0 &&
           index < channel_entries_.size() && channel_entries_[index].enabled));
}

void WaveViewModel::rebuildXChoices() {
  const int prior = primaryXSignalIndex();
  x_axis_options_.clear();
  x_axis_signal_ids_.clear();
  x_axis_options_.append(u"时间轴"_s);
  x_axis_signal_ids_.append(-1);
  for (int i = 0; i < channel_entries_.size(); ++i) {
    if (channel_entries_[i].enabled) {
      x_axis_options_.append(channel_entries_[i].name);
      x_axis_signal_ids_.append(i);
    }
  }
  const int found = static_cast<int>(x_axis_signal_ids_.indexOf(prior));
  x_axis_index_ = found >= 0 ? found : 0;
  rebuildExtraXOptions();
  emit stateChanged();
}

void WaveViewModel::rebuildExtraXOptions() {
  const int primary_x = primaryXSignalIndex();
  QVariantList opts;
  for (int i = 1; i < x_axis_signal_ids_.size(); ++i) {
    const int idx = x_axis_signal_ids_[i];
    opts.append(QVariantMap{
        {u"index"_s, idx},
        {u"name"_s, x_axis_options_[i]},
        {u"checked"_s, idx == primary_x || extra_x_.contains(idx)},
        {u"enabled"_s, idx != primary_x},
    });
  }
  extra_x_options_ = std::move(opts);
}

void WaveViewModel::toggleExtraX(int signal_index) {
  if (signal_index == primaryXSignalIndex()) {
    return;
  }
  if (extra_x_.contains(signal_index)) {
    extra_x_.remove(signal_index);
  } else {
    extra_x_.insert(signal_index);
  }
  rebuildExtraXOptions();
  emit stateChanged();
  refreshPlot(false);
}

void WaveViewModel::rebuildChannelItemsModel() {
  QVariantList items;
  items.reserve(channel_entries_.size());
  int enabled = 0;
  int checked = 0;
  for (const auto& entry : channel_entries_) {
    if (entry.enabled) {
      ++enabled;
      if (entry.checked) {
        ++checked;
      }
    }
    items.append(QVariantMap{
        {u"index"_s, entry.index},
        {u"name"_s, entry.name},
        {u"rawName"_s, entry.rawName},
        {u"unit"_s, entry.unit},
        {u"color"_s, entry.color},
        {u"enabled"_s, entry.enabled},
        {u"checked"_s, entry.checked},
    });
  }
  channel_items_ = std::move(items);
  channels_count_text_ = u"%1 / %2"_s.arg(checked).arg(enabled);
  presets_enabled_ = enabled > 0;
  emit channelsChanged();
}

void WaveViewModel::toggleChannel(int signal_index) {
  if (signal_index < 0 || signal_index >= channel_entries_.size()) {
    return;
  }
  if (!channel_entries_[signal_index].enabled) {
    return;
  }
  channel_entries_[signal_index].checked =
      !channel_entries_[signal_index].checked;
  rebuildChannelItemsModel();
  refreshPlot(false);
}

void WaveViewModel::applyChannelPreset(int preset) {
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
  int matched_enabled = 0;
  for (int i = 0; i < channel_entries_.size(); ++i) {
    if (channel_entries_[i].enabled && matches(i)) {
      ++matched_enabled;
    }
  }
  if (matched_enabled == 0) {
    return;
  }
  for (int i = 0; i < channel_entries_.size(); ++i) {
    if (channel_entries_[i].enabled) {
      channel_entries_[i].checked = matches(i);
    }
  }
  rebuildChannelItemsModel();
  refreshPlot(false);
}

void WaveViewModel::refreshViews() {
  const auto [minimum, maximum] = time_plot_.visibleTimeRange();
  const bool analyze = analysis_mode_index_ > 0;
  const bool primary = !analyze || show_primary_;
  const bool xy = primaryXSignalIndex() >= 0;
  time_plot_.setCompact(analyze && primary);
  xy_plot_.setCompact(analyze && primary);
  if (primary && xy) {
    MaterializeLiveChannels(plot_channels_);
    MaterializeLiveChannels(x_series_);
    xy_plot_.setChannels(x_series_, plot_channels_, minimum, maximum);
  } else if (analyze && static_cast<WaveAnalysisController::Mode>(
                            analysis_mode_index_ - 1) !=
                            WaveAnalysisController::Mode::Latest) {
    MaterializeLiveChannels(plot_channels_);
  }
  if (analyze) {
    analysis_plot_.setChannels(plot_channels_, minimum, maximum);
  }
  emit stateChanged();
}

double WaveViewModel::liveTimeScale() const {
  return live_interval_s_ > 0.0 && sample_interval_ms_ > 0.0
             ? sample_interval_ms_ / (1000.0 * live_interval_s_)
             : 1.0;
}

double WaveViewModel::rawWindowSpan() const {
  return history_span_s_ / liveTimeScale();
}

double WaveViewModel::latestEnd() const {
  const double span = rawWindowSpan();
  return live_samples_->empty()
             ? span
             : std::max(span, live_samples_->time(live_samples_->size() - 1));
}

double WaveViewModel::earliestEnd() const {
  return rawWindowSpan() +
         (live_samples_->empty() ? 0.0 : live_samples_->time(0));
}

void WaveViewModel::refreshLivePlot(LiveRefresh reason) {
  const double latest = latestEnd();
  const double earliest = std::min(earliestEnd(), latest);
  if (follow_live_) {
    review_end_ = latest;
  }
  review_end_ = std::clamp(review_end_, earliest, latest);
  const double start = review_end_ - rawWindowSpan();
  const double scale = liveTimeScale();
  const int first = live_samples_->bound(start, false);
  const int last = live_samples_->bound(review_end_, true, first);

  const bool can_scrub = latest > earliest;
  history_max_ = can_scrub ? kHistorySliderSteps : 0;
  if (can_scrub) {
    history_value_ = qRound((review_end_ - earliest) / (latest - earliest) *
                            kHistorySliderSteps);
  } else {
    history_value_ = 0;
  }
  history_range_text_ = u"%1–%2 s"_s.arg(start * scale, 0, 'f', 2)
                            .arg(review_end_ * scale, 0, 'f', 2);
  emit liveHistoryChanged();

  const QString state = view_ == View::Live ? u"正在示波"_s : u"示波已停止"_s;
  if (live_samples_->empty()) {
    setStatus(view_ == View::Live ? u"等待首个样点"_s : u"未收到样点"_s);
  } else {
    setStatus(u"%1 · 缓存 %2 点 · 缺失 %3"_s.arg(state)
                  .arg(live_samples_->size())
                  .arg(missing_live_samples_));
  }

  live_dirty_ = false;
  const auto window =
      std::make_tuple(start, review_end_, scale,
                      received_live_samples_ -
                          static_cast<quint64>(live_samples_->size() - last),
                      last - first);
  if (reason == LiveRefresh::Samples && painted_live_window_ == window) {
    return;
  }
  painted_live_window_ = window;

  const auto snapshot = live_samples_->window(first, last, scale);
  QVector<WavePlotChannel> visible;
  x_series_.clear();
  const auto& info = wave::signalsInfo();
  for (int i = 0; i < channel_entries_.size(); ++i) {
    const bool checked = channel_entries_[i].checked;
    const bool x = isXChannel(i);
    if (!checked && !x) {
      continue;
    }
    const auto& signal = info[i];
    WavePlotChannel channel{
        SignalName(signal.name),        signal.unit, {}, {}, signal.discrete,
        static_cast<int>(signal.signal)};
    channel.liveSeries =
        std::make_shared<LivePlotSeries>(snapshot, signal.signal);
    if (x) {
      x_series_.push_back(channel);
    }
    if (checked) {
      visible.push_back(std::move(channel));
    }
  }
  plot_channels_ = std::move(visible);
  time_plot_.setLiveWindow(plot_channels_, start * scale, review_end_ * scale,
                           view_ == View::Live && follow_live_);
  if (reason == LiveRefresh::ResetWindow) {
    time_plot_.resetTimeRange();
  } else {
    refreshViews();
  }
}

void WaveViewModel::refreshPlot(bool reset_view) {
  if (view_ != View::Playback) {
    refreshLivePlot();
    return;
  }
  if (reset_view) {
    saveCursors();
  }
  plot_channels_.clear();
  x_series_.clear();
  const auto* capture = selectedCapture();
  const auto* other = matchedCapture();
  if (capture) {
    baseline_scale_ =
        CaptureTimeScale(capture, sample_interval_ms_,
                         capture_clocks_[0].median_s, capture_clocks_[0].times);
    candidate_scale_ =
        CaptureTimeScale(other, sample_interval_ms_,
                         capture_clocks_[1].median_s, capture_clocks_[1].times);
    for (int i = 0; i < channel_entries_.size(); ++i) {
      const bool checked = channel_entries_[i].checked;
      const bool x = isXChannel(i);
      if (!checked && !x) {
        continue;
      }
      auto channel = playbackChannel(i, capture, other);
      if (x) {
        x_series_.push_back(channel);
      }
      if (checked) {
        plot_channels_.push_back(std::move(channel));
      }
    }
    action_tooltip_ =
        u"%1 · 第 %2 次采集"_s.arg(capture->label).arg(capture->occurrence);
    QString detail = u"首个样点为 0 s"_s;
    if (!capture->command.isEmpty()) {
      detail += u" · 基线命令 %1"_s.arg(capture->command);
    }
    if (candidate_) {
      if (other) {
        detail += u" · 同动作、同次采集"_s;
        if (!other->command.isEmpty()) {
          detail += u" · 候选命令 %1"_s.arg(other->command);
        }
      } else {
        const bool unknown =
            capture->label == u"board_trace_unknown"_s ||
            (!candidate_->captures.isEmpty() &&
             candidate_->captures.first().label == u"board_trace_unknown"_s);
        detail +=
            unknown ? u" · 触发源未知，候选未叠加"_s : u" · 候选缺少匹配动作"_s;
      }
    }
    if (baseline_->csvPath.startsWith(u":/"_s)) {
      detail += u" · 模型时基 170 MHz"_s;
    }
    if (baseline_->defaultTickHz && !baseline_->csvPath.startsWith(u":/"_s)) {
      detail += u" · 基线时钟缺省 %1 MHz"_s.arg(baseline_->tickHz / 1e6);
    }
    if (other && candidate_->defaultTickHz &&
        !candidate_->csvPath.startsWith(u":/"_s)) {
      detail += u" · 候选时钟缺省 %1 MHz"_s.arg(candidate_->tickHz / 1e6);
    }
    if (sample_interval_ms_ > 0.0) {
      detail += u" · 手动 Δt %1 ms"_s.arg(sample_interval_ms_);
    }
    setStatus(detail);
  } else {
    setStatus(u"打开 CLI 试验目录或 trace CSV，或加载电机模型演示。"_s);
  }
  time_plot_.setChannels(plot_channels_, reset_view);
  if (reset_view) {
    restoreCursors(capture);
  }
  refreshViews();
  if (reset_view) {
    xy_plot_.resetView();
  }
}

void WaveViewModel::rebuildChannels(bool preserve, const QSet<int>* restore) {
  QSet<int> prev_checked;
  if (restore) {
    prev_checked = *restore;
  } else if (preserve) {
    for (const auto& entry : channel_entries_) {
      if (entry.checked) {
        prev_checked.insert(entry.index);
      }
    }
  }

  channel_entries_.clear();
  int first_available = -1;
  bool has_visible = false;
  const auto* capture = selectedCapture();
  const auto* other = matchedCapture();
  const bool live = view_ != View::Playback;
  const bool position =
      !live && capture && capture->label.contains(u"position"_s);
  const auto& infos = wave::signalsInfo();
  for (int i = 0; i < infos.size(); ++i) {
    const auto& signal = infos[i];
    const bool available =
        live
            ? (live_include_adc_ || signal.signal < wave::Signal::AdcA)
            : (capture && (!capture->series(signal.signal).isEmpty() ||
                           (other && !other->series(signal.signal).isEmpty())));
    const bool preferred = position
                               ? (signal.signal == wave::Signal::Position ||
                                  signal.signal == wave::Signal::Velocity ||
                                  signal.signal == wave::Signal::VelocityRef ||
                                  signal.signal == wave::Signal::PositionError)
                               : (signal.signal == wave::Signal::Iq ||
                                  signal.signal == wave::Signal::IqRef ||
                                  signal.signal == wave::Signal::Id);
    const bool visible =
        (preserve || restore) ? prev_checked.contains(i) : preferred;
    ChannelEntry entry;
    entry.index = i;
    entry.rawName = signal.name;
    entry.name = SignalName(signal.name);
    entry.unit = signal.unit;
    entry.color = wavePlotChannelColor(i);
    entry.enabled = available;
    entry.checked = available && visible;
    if (available && first_available < 0) {
      first_available = i;
    }
    has_visible |= entry.checked;
    channel_entries_.append(std::move(entry));
  }
  if (!preserve && !restore && !has_visible && first_available >= 0) {
    channel_entries_[first_available].checked = true;
  }
  rebuildChannelItemsModel();
  rebuildXChoices();
  refreshPlot(!preserve);
}

void WaveViewModel::returnToPlayback() {
  if (view_ == View::Playback) {
    return;
  }
  const bool running = view_ == View::Live;
  live_timer_.stop();
  live_samples_->clear();
  view_ = View::Playback;
  if (running && stop_live_) {
    stop_live_();
  }
  setError({});
  emit stateChanged();
  emit liveHistoryChanged();
  rebuildChannels(false, &playback_checks_);
}

bool WaveViewModel::open(const QString& path, bool as_candidate) {
  if (as_candidate && !baseline_) {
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

void WaveViewModel::applyRun(wave::Run run, bool as_candidate) {
  capture_clocks_ = {};
  returnToPlayback();
  setError({});
  if (as_candidate) {
    candidate_ = std::move(run);
    candidate_source_ = RunTitle(*candidate_);
    emit stateChanged();
    rebuildChannels(true);
    return;
  }
  if (!run.csvPath.startsWith(u":/"_s) && candidate_ &&
      candidate_->csvPath.startsWith(u":/"_s)) {
    candidate_.reset();
    candidate_source_ = u"尚未叠加"_s;
  }
  baseline_ = std::move(run);
  baseline_source_ = RunTitle(*baseline_);

  const QString old_key = actionKeyAt(action_index_);
  action_options_.clear();
  action_keys_.clear();
  action_labels_.clear();
  int preferred = 0;
  for (int i = 0; i < baseline_->captures.size(); ++i) {
    const auto& capture = baseline_->captures[i];
    const QString key = u"%1/%2"_s.arg(capture.label).arg(capture.occurrence);
    action_options_.append(u"%1 · 第 %2 次"_s.arg(ActionName(capture.label))
                               .arg(capture.occurrence));
    action_keys_.append(key);
    action_labels_.append(capture.label);
    if (key == old_key || (old_key.isEmpty() && key == u"iq_positive/1"_s)) {
      preferred = i;
    }
  }
  action_index_ = action_options_.isEmpty() ? -1 : preferred;
  action_tooltip_ =
      action_index_ >= 0 ? action_labels_[action_index_] : QString{};
  emit stateChanged();
  rebuildChannels(false);
}

bool WaveViewModel::openBaseline(const QString& path) {
  return open(path, false);
}

bool WaveViewModel::openCandidate(const QString& path) {
  return open(path, true);
}

bool WaveViewModel::openBaselineUrl(const QUrl& url) {
  const QString path = LocalPathFromUrl(url);
  return !path.isEmpty() && openBaseline(path);
}

bool WaveViewModel::openCandidateUrl(const QUrl& url) {
  const QString path = LocalPathFromUrl(url);
  return !path.isEmpty() && openCandidate(path);
}

void WaveViewModel::clearCandidate() {
  if (!candidate_) {
    return;
  }
  candidate_.reset();
  capture_clocks_ = {};
  candidate_source_ = u"尚未叠加"_s;
  emit stateChanged();
  rebuildChannels(true);
}

bool WaveViewModel::openDemo() {
  QString problem;
  auto base = wave::load(u":/wave-demo.csv"_s, problem);
  auto cand =
      base ? wave::load(u":/wave-demo-candidate.csv"_s, problem) : std::nullopt;
  if (!base || !cand) {
    setError(u"演示加载失败 · %1"_s.arg(problem));
    return false;
  }
  returnToPlayback();
  action_options_.clear();
  action_keys_.clear();
  action_labels_.clear();
  action_index_ = -1;
  candidate_ = std::move(*cand);
  candidate_source_ = RunTitle(*candidate_);
  applyRun(std::move(*base), false);
  const int index = findActionIndexByKey(u"iq_positive/1"_s);
  if (index >= 0 && action_index_ != index) {
    setActionIndex(index);
  }
  return true;
}

void WaveViewModel::setAppearance(const AppearanceTheme& theme) {
  time_plot_.setAppearance(theme);
  xy_plot_.setAppearance(theme);
  analysis_plot_.setAppearance(theme);
}

void WaveViewModel::setLiveControls(std::function<void()> start,
                                    std::function<void()> stop) {
  start_live_ = std::move(start);
  stop_live_ = std::move(stop);
}

void WaveViewModel::setLiveAvailable(bool available) {
  if (live_available_ == available) {
    return;
  }
  live_available_ = available;
  emit stateChanged();
}

void WaveViewModel::toggleLive() {
  const auto& control = view_ == View::Live ? stop_live_ : start_live_;
  if (control) {
    control();
  }
}

void WaveViewModel::beginLive(double tick_hz, unsigned decimation,
                              bool include_adc) {
  const bool from_playback = view_ == View::Playback;
  if (from_playback) {
    playback_checks_.clear();
    for (const auto& entry : channel_entries_) {
      if (entry.checked) {
        playback_checks_.insert(entry.index);
      }
    }
    saveCursors();
    cursor_key_.clear();
  }
  view_ = View::Live;
  follow_live_ = true;
  live_tick_hz_ = tick_hz;
  live_decimation_ = decimation;
  live_include_adc_ = include_adc;
  last_live_tick_.reset();
  last_live_cycle_ = 0;
  elapsed_live_ticks_ = 0;
  live_interval_s_ = 0.0;
  missing_live_samples_ = 0;
  received_live_samples_ = 0;
  live_samples_->clear();
  painted_live_window_.reset();
  setError({});
  emit stateChanged();
  rebuildChannels(!from_playback);
  live_timer_.start();
}

void WaveViewModel::appendLiveSample(const QJsonObject& row) {
  if (view_ != View::Live) {
    return;
  }
  const auto tick = static_cast<quint32>(row.value(u"tick"_s).toDouble());
  const auto cycle = static_cast<quint32>(row.value(u"cycle"_s).toDouble());
  bool gap = false;
  if (last_live_tick_) {
    const quint32 ticks = tick - *last_live_tick_;
    elapsed_live_ticks_ += ticks;
    const quint32 cycles = cycle - last_live_cycle_;
    gap = cycles != live_decimation_;
    if (!gap && live_interval_s_ == 0.0 && ticks > 0) {
      live_interval_s_ = ticks / live_tick_hz_;
    }
    if (cycles > live_decimation_) {
      missing_live_samples_ += (cycles - 1) / live_decimation_;
    }
  }
  last_live_tick_ = tick;
  last_live_cycle_ = cycle;
  std::array<double, kLiveSignalCount> samples{};
  for (const auto& signal : wave::signalsInfo()) {
    const auto value = row.value(signal.name);
    samples[static_cast<std::size_t>(signal.signal)] =
        value.isBool()
            ? (value.toBool() ? 1.0 : 0.0)
            : value.toDouble(std::numeric_limits<double>::quiet_NaN());
  }
  live_samples_->append(
      static_cast<double>(elapsed_live_ticks_) / live_tick_hz_, samples, gap);
  ++received_live_samples_;
  trimLiveCache();
  live_dirty_ = true;
}

void WaveViewModel::endLive(const QString& reason) {
  if (view_ == View::Live) {
    view_ = View::Stopped;
    live_timer_.stop();
    emit stateChanged();
    refreshLivePlot();
  }
  if (!reason.isEmpty()) {
    setError(reason);
  }
}

void WaveViewModel::resetAllViews() {
  time_plot_.resetView();
  xy_plot_.resetView();
  analysis_plot_.resetView();
}

QVariantList WaveViewModel::collectRangeAxes() {
  cached_range_axes_.clear();
  if (showTimePlot()) {
    cached_range_axes_.append(time_plot_.rangeAxes());
  }
  if (showXyPlot()) {
    cached_range_axes_.append(xy_plot_.rangeAxes());
  }
  if (showAnalysisPlot()) {
    cached_range_axes_.append(analysis_plot_.rangeAxes());
  }
  QVariantList list;
  for (const auto& axis : cached_range_axes_) {
    list.append(QVariantMap{
        {u"id"_s, axis.id},
        {u"label"_s, axis.label},
        {u"minimum"_s, axis.minimum},
        {u"maximum"_s, axis.maximum},
    });
  }
  return list;
}

void WaveViewModel::applyManualRanges(const QVariantList& pairs) {
  const int n = std::min<int>(static_cast<int>(pairs.size()),
                              static_cast<int>(cached_range_axes_.size()));
  for (int i = 0; i < n; ++i) {
    const auto map = pairs[i].toMap();
    const double lo = map.value(u"minimum"_s).toDouble();
    const double hi = map.value(u"maximum"_s).toDouble();
    const auto& ax = cached_range_axes_[i];
    const double lo_tol = 1e-6 * std::max(1.0, std::abs(ax.minimum));
    const double hi_tol = 1e-6 * std::max(1.0, std::abs(ax.maximum));
    if (std::abs(lo - ax.minimum) <= lo_tol &&
        std::abs(hi - ax.maximum) <= hi_tol) {
      continue;
    }
    if (ax.apply) {
      ax.apply(lo, hi);
    }
  }
}

void WaveViewModel::scrubHistory(int slider_value) {
  const int val = std::clamp(slider_value, 0, kHistorySliderSteps);
  const double latest = latestEnd();
  const double earliest = std::min(earliestEnd(), latest);
  follow_live_ = (val == kHistorySliderSteps) && (view_ == View::Live);
  review_end_ = earliest + (latest - earliest) * val / kHistorySliderSteps;
  refreshLivePlot(LiveRefresh::ResetWindow);
}

void WaveViewModel::toggleFollowLive() {
  follow_live_ = !follow_live_;
  refreshLivePlot(LiveRefresh::ResetWindow);
}

void WaveViewModel::flushLiveRefresh() {
  if (view_ == View::Playback) {
    return;
  }
  refreshLivePlot(LiveRefresh::Samples);
}

void WaveViewModel::clearLiveHistory() {
  live_samples_->clear();
  last_live_tick_.reset();
  last_live_cycle_ = 0;
  elapsed_live_ticks_ = 0;
  missing_live_samples_ = 0;
  received_live_samples_ = 0;
  live_interval_s_ = 0.0;
  follow_live_ = true;
  refreshLivePlot(LiveRefresh::ResetWindow);
}
// CI 缓存的临时测试
