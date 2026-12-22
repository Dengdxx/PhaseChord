/** @file wave_view_model.hpp
 *  @brief 波形分析页面的 QML 视图模型与实时 64 点分块写时复制环形缓存。
 */

#pragma once

#include <QtQml/qqmlregistration.h>

#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QSettings>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QVector>
#include <array>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <tuple>

#include "appearance/appearance.hpp"
#include "wave/gpu_analysis_item.hpp"
#include "wave/gpu_wave_plot_item.hpp"
#include "wave/gpu_xy_plot_item.hpp"
#include "wave/wave_data.hpp"

/** @brief 管理录波回放、实时示波缓存、通道选择、X-Y 轨迹与统计分析的视图状态。
 */
class WaveViewModel final : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Provided by app")

  // 三个独立绘图子控制器
  Q_PROPERTY(WavePlotController* timePlot READ timePlot CONSTANT)
  Q_PROPERTY(WaveXyController* xyPlot READ xyPlot CONSTANT)
  Q_PROPERTY(WaveAnalysisController* analysisPlot READ analysisPlot CONSTANT)

  // 运行模式与文件来源
  Q_PROPERTY(bool isPlayback READ isPlayback NOTIFY stateChanged)
  Q_PROPERTY(bool isLive READ isLive NOTIFY stateChanged)
  Q_PROPERTY(bool liveAvailable READ liveAvailable NOTIFY stateChanged)
  Q_PROPERTY(bool hasBaseline READ hasBaseline NOTIFY stateChanged)
  Q_PROPERTY(bool hasCandidate READ hasCandidate NOTIFY stateChanged)
  Q_PROPERTY(QString baselineSource READ baselineSource NOTIFY stateChanged)
  Q_PROPERTY(QString candidateSource READ candidateSource NOTIFY stateChanged)

  // 状态提示条（可随实时刷新高频更新）
  Q_PROPERTY(QString statusText READ statusText NOTIFY statusChanged)
  Q_PROPERTY(bool statusError READ statusError NOTIFY statusChanged)

  // 动作、采样间隔与绘图设置
  Q_PROPERTY(QStringList actionOptions READ actionOptions NOTIFY stateChanged)
  Q_PROPERTY(
      int actionIndex READ actionIndex WRITE setActionIndex NOTIFY stateChanged)
  Q_PROPERTY(QString actionTooltip READ actionTooltip NOTIFY stateChanged)
  Q_PROPERTY(double sampleIntervalMs READ sampleIntervalMs WRITE
                 setSampleIntervalMs NOTIFY stateChanged)
  Q_PROPERTY(
      double lineWidth READ lineWidth WRITE setLineWidth NOTIFY stateChanged)
  Q_PROPERTY(
      int xDecimals READ xDecimals WRITE setXDecimals NOTIFY stateChanged)
  Q_PROPERTY(
      int yDecimals READ yDecimals WRITE setYDecimals NOTIFY stateChanged)
  Q_PROPERTY(int historyLimit READ historyLimit WRITE setHistoryLimit NOTIFY
                 stateChanged)

  // 横轴、分析模式与视区显隐
  Q_PROPERTY(QStringList xAxisOptions READ xAxisOptions NOTIFY stateChanged)
  Q_PROPERTY(
      int xAxisIndex READ xAxisIndex WRITE setXAxisIndex NOTIFY stateChanged)
  Q_PROPERTY(QVariantList extraXOptions READ extraXOptions NOTIFY stateChanged)
  Q_PROPERTY(bool extraXVisible READ extraXVisible NOTIFY stateChanged)
  Q_PROPERTY(QStringList analysisModeOptions READ analysisModeOptions CONSTANT)
  Q_PROPERTY(int analysisModeIndex READ analysisModeIndex WRITE
                 setAnalysisModeIndex NOTIFY stateChanged)
  Q_PROPERTY(bool showPrimary READ showPrimary WRITE setShowPrimary NOTIFY
                 stateChanged)
  Q_PROPERTY(bool showTimePlot READ showTimePlot NOTIFY stateChanged)
  Q_PROPERTY(bool showXyPlot READ showXyPlot NOTIFY stateChanged)
  Q_PROPERTY(bool showAnalysisPlot READ showAnalysisPlot NOTIFY stateChanged)
  Q_PROPERTY(bool rangeAvailable READ rangeAvailable NOTIFY stateChanged)
  Q_PROPERTY(bool chartFullScreen READ chartFullScreen WRITE setChartFullScreen
                 NOTIFY stateChanged)

  // 通道侧栏（勾选状态与预设）
  Q_PROPERTY(QVariantList channelItems READ channelItems NOTIFY channelsChanged)
  Q_PROPERTY(
      QString channelsCountText READ channelsCountText NOTIFY channelsChanged)
  Q_PROPERTY(bool presetsEnabled READ presetsEnabled NOTIFY channelsChanged)

  // 实时采样缓存回看条
  Q_PROPERTY(bool historyVisible READ historyVisible NOTIFY stateChanged)
  Q_PROPERTY(int historyValue READ historyValue NOTIFY liveHistoryChanged)
  Q_PROPERTY(int historyMax READ historyMax NOTIFY liveHistoryChanged)
  Q_PROPERTY(
      QString historyRangeText READ historyRangeText NOTIFY liveHistoryChanged)
  Q_PROPERTY(double historySpanS READ historySpanS WRITE setHistorySpanS NOTIFY
                 liveHistoryChanged)
  Q_PROPERTY(bool followLive READ followLive NOTIFY liveHistoryChanged)
  Q_PROPERTY(bool hasLiveSamples READ hasLiveSamples NOTIFY liveHistoryChanged)

 public:
  /** settings 可为空；传入时须在视图模型销毁前保持有效。 */
  explicit WaveViewModel(QSettings* settings = nullptr,
                         QObject* parent = nullptr);
  ~WaveViewModel() override;

  WavePlotController* timePlot() { return &time_plot_; }
  WaveXyController* xyPlot() { return &xy_plot_; }
  WaveAnalysisController* analysisPlot() { return &analysis_plot_; }

  /** 设置页面活跃状态；切离页面时自动退出图表全屏，恢复活跃时补刷积压采样。 */
  Q_INVOKABLE void setActive(bool active);

  // 核心数据与硬件会话接口（与工作台、CLI 及回归测试对接）
  bool openBaseline(const QString& path);
  bool openCandidate(const QString& path);
  Q_INVOKABLE bool openDemo();
  void setAppearance(const AppearanceTheme& theme);
  void setLiveControls(std::function<void()> start, std::function<void()> stop);
  void setLiveAvailable(bool available);
  void beginLive(double tick_hz, unsigned decimation, bool include_adc = false);
  void appendLiveSample(const QJsonObject& row);
  void endLive(const QString& reason);

  Q_INVOKABLE bool openBaselineUrl(const QUrl& url);
  Q_INVOKABLE bool openCandidateUrl(const QUrl& url);
  Q_INVOKABLE void clearCandidate();
  Q_INVOKABLE void toggleLive();
  Q_INVOKABLE void returnToPlayback();

  Q_INVOKABLE void setActionIndex(int index);
  Q_INVOKABLE void toggleChannel(int signal_index);
  Q_INVOKABLE void applyChannelPreset(int preset);
  Q_INVOKABLE void toggleExtraX(int signal_index);
  Q_INVOKABLE void resetAllViews();
  Q_INVOKABLE QVariantList collectRangeAxes();
  Q_INVOKABLE void applyManualRanges(const QVariantList& pairs);
  Q_INVOKABLE void scrubHistory(int slider_value);
  Q_INVOKABLE void toggleFollowLive();
  Q_INVOKABLE void clearLiveHistory();

  bool isPlayback() const { return view_ == View::Playback; }
  bool isLive() const { return view_ == View::Live; }
  bool liveAvailable() const { return live_available_; }
  bool hasBaseline() const { return baseline_.has_value(); }
  bool hasCandidate() const { return candidate_.has_value(); }
  QString baselineSource() const { return baseline_source_; }
  QString candidateSource() const { return candidate_source_; }

  QString statusText() const {
    return status_error_ ? error_status_ : normal_status_;
  }
  bool statusError() const { return status_error_; }

  QStringList actionOptions() const { return action_options_; }
  int actionIndex() const { return action_index_; }
  QString actionTooltip() const { return action_tooltip_; }
  double sampleIntervalMs() const { return sample_interval_ms_; }
  void setSampleIntervalMs(double ms);
  double lineWidth() const { return line_width_; }
  void setLineWidth(double width);
  int xDecimals() const { return x_decimals_; }
  void setXDecimals(int decimals);
  int yDecimals() const { return y_decimals_; }
  void setYDecimals(int decimals);
  int historyLimit() const { return history_limit_; }
  void setHistoryLimit(int limit);

  QStringList xAxisOptions() const { return x_axis_options_; }
  int xAxisIndex() const { return x_axis_index_; }
  void setXAxisIndex(int index);
  QVariantList extraXOptions() const { return extra_x_options_; }
  bool extraXVisible() const { return primaryXSignalIndex() >= 0; }
  QStringList analysisModeOptions() const;
  int analysisModeIndex() const { return analysis_mode_index_; }
  void setAnalysisModeIndex(int index);
  bool showPrimary() const { return show_primary_; }
  void setShowPrimary(bool show);
  bool showTimePlot() const;
  bool showXyPlot() const;
  bool showAnalysisPlot() const { return analysis_mode_index_ > 0; }
  bool rangeAvailable() const { return !plot_channels_.isEmpty(); }
  bool chartFullScreen() const { return chart_full_screen_; }
  void setChartFullScreen(bool enabled);

  QVariantList channelItems() const { return channel_items_; }
  QString channelsCountText() const { return channels_count_text_; }
  bool presetsEnabled() const { return presets_enabled_; }

  bool historyVisible() const { return view_ != View::Playback; }
  int historyValue() const { return history_value_; }
  int historyMax() const { return history_max_; }
  QString historyRangeText() const { return history_range_text_; }
  double historySpanS() const { return history_span_s_; }
  void setHistorySpanS(double seconds);
  bool followLive() const { return follow_live_; }
  bool hasLiveSamples() const;

  QString actionKeyAt(int index) const;
  int findActionIndexByKey(const QString& key) const;
  Q_INVOKABLE int findXAxisIndexBySignal(int signal_index) const;
  const QVector<WavePlotChannel>& plotChannels() const {
    return plot_channels_;
  }
  void flushLiveRefresh();

 signals:
  void stateChanged();
  void statusChanged();
  void channelsChanged();
  void liveHistoryChanged();
  void fullScreenChanged(bool enabled);

 private:
  enum class View { Playback, Live, Stopped };
  enum class LiveRefresh { Controls, Samples, ResetWindow };

  struct CaptureClock {
    QVector<double> times;
    double median_s = 0.0;
  };

  struct LiveHistoryData;

  bool open(const QString& path, bool as_candidate);
  void applyRun(wave::Run run, bool as_candidate);
  void setStatus(const QString& text);
  void setError(const QString& error);

  const wave::Capture* selectedCapture() const;
  const wave::Capture* matchedCapture() const;
  WavePlotChannel playbackChannel(int index, const wave::Capture* capture,
                                  const wave::Capture* other) const;

  void rebuildChannels(bool preserve = false,
                       const QSet<int>* restore = nullptr);
  void rebuildChannelItemsModel();
  void rebuildXChoices();
  void rebuildExtraXOptions();
  int primaryXSignalIndex() const;
  bool isXChannel(int index) const;

  void refreshPlot(bool reset_view);
  void refreshViews();
  void refreshLivePlot(LiveRefresh reason = LiveRefresh::Controls);
  void trimLiveCache();
  void saveCursors();
  void restoreCursors(const wave::Capture* capture);
  void applyPlotFormat(bool save_to_settings);

  double liveTimeScale() const;
  double rawWindowSpan() const;
  double latestEnd() const;
  double earliestEnd() const;

  WavePlotController time_plot_;
  WaveXyController xy_plot_;
  WaveAnalysisController analysis_plot_;
  QSettings* settings_ = nullptr;

  std::optional<wave::Run> baseline_;
  std::optional<wave::Run> candidate_;
  std::array<CaptureClock, 2> capture_clocks_{};

  QString baseline_source_{QStringLiteral("尚未加载")};
  QString candidate_source_{QStringLiteral("尚未叠加")};
  QString normal_status_;
  QString error_status_;
  bool status_error_ = false;

  QStringList action_options_;
  QStringList action_keys_;
  QStringList action_labels_;
  int action_index_ = -1;
  QString action_tooltip_;

  double sample_interval_ms_ = 0.0;
  double line_width_ = 1.6;
  int x_decimals_ = -1;
  int y_decimals_ = -1;
  int history_limit_ = 12001;

  struct ChannelEntry {
    int index = 0;
    QString rawName;
    QString name;
    QString unit;
    QColor color;
    bool enabled = false;
    bool checked = false;
  };
  QVector<ChannelEntry> channel_entries_;
  QVariantList channel_items_;
  QString channels_count_text_{QStringLiteral("0 / 0")};
  bool presets_enabled_ = false;

  QStringList x_axis_options_;
  QVector<int> x_axis_signal_ids_;  // -1=时间轴，其余为 signal 下标
  int x_axis_index_ = 0;
  QSet<int> extra_x_;
  QVariantList extra_x_options_;

  int analysis_mode_index_ = 0;
  bool show_primary_ = true;
  bool chart_full_screen_ = false;
  bool active_ = true;

  View view_ = View::Playback;
  bool live_available_ = false;
  bool live_dirty_ = false;
  bool follow_live_ = true;
  double history_span_s_ = 5.0;
  double review_end_ = 5.0;
  int history_value_ = 0;
  int history_max_ = 0;
  QString history_range_text_;

  double live_interval_s_ = 0.0;
  double live_tick_hz_ = 0.0;
  unsigned live_decimation_ = 0;
  bool live_include_adc_ = false;
  std::optional<quint32> last_live_tick_;
  quint32 last_live_cycle_ = 0;
  quint64 elapsed_live_ticks_ = 0;
  quint64 missing_live_samples_ = 0;
  quint64 received_live_samples_ = 0;
  std::unique_ptr<LiveHistoryData> live_samples_;
  std::optional<std::tuple<double, double, double, quint64, int>>
      painted_live_window_;

  QSet<int> playback_checks_;
  QVector<WavePlotChannel> plot_channels_;
  QVector<WavePlotChannel> x_series_;
  double baseline_scale_ = 1.0;
  double candidate_scale_ = 1.0;

  QString cursor_key_;
  QVector<double> saved_cursors_;
  bool has_saved_cursors_ = false;

  QVector<WaveRangeAxis> cached_range_axes_;
  QTimer live_timer_;
  std::function<void()> start_live_;
  std::function<void()> stop_live_;
};
// CI 缓存的临时测试
