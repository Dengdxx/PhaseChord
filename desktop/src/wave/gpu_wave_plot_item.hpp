/** @file gpu_wave_plot_item.hpp
 *  @brief 基于 Qt Quick 场景图的多轨时域示波器控制器与单轨 GPU 渲染项。
 */

#pragma once

#include <QtQml/qqmlregistration.h>

#include <QColor>
#include <QMap>
#include <QPointF>
#include <QQuickItem>
#include <QString>
#include <QVariantList>
#include <QVector>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>

#include "appearance/appearance.hpp"
#include "wave/gpu_plot_utils.hpp"
#include "wave_math.hpp"
#include "wave_series.hpp"

class WavePlotController;

/** @brief 渲染单个时域分轨画布并响应缩放、平移、游标与双击样点测量。 */
class GpuWaveTrackItem : public QQuickItem {
  Q_OBJECT
  QML_ELEMENT
  Q_PROPERTY(WavePlotController* controller READ controller WRITE setController
                 NOTIFY controllerChanged)
  Q_PROPERTY(int trackIndex READ trackIndex WRITE setTrackIndex NOTIFY
                 trackIndexChanged)

 public:
  explicit GpuWaveTrackItem(QQuickItem* parent = nullptr);

  WavePlotController* controller() const { return controller_; }
  void setController(WavePlotController* controller);

  int trackIndex() const { return track_index_; }
  void setTrackIndex(int index);

 signals:
  void controllerChanged();
  void trackIndexChanged();

 protected:
  QSGNode* updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*) override;
  void geometryChange(const QRectF& newGeometry,
                      const QRectF& oldGeometry) override;
  void wheelEvent(QWheelEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void mouseDoubleClickEvent(QMouseEvent* event) override;

 private:
  WavePlotController* controller_ = nullptr;
  int track_index_ = -1;
  bool panning_ = false;
  int dragging_cursor_ = -1;
  QPointF pan_last_pos_;
  QVector<double> pre_press_cursors_;
  bool had_pre_press_cursors_ = false;
};

/** @brief 管理多轨分图分组、同步时间轴、双/多游标、测量点与图例/读数表模型。 */
class WavePlotController final : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Provided by app")
  Q_PROPERTY(int trackCount READ trackCount NOTIFY layoutChanged)
  Q_PROPERTY(bool compact READ compact WRITE setCompact NOTIFY layoutChanged)
  Q_PROPERTY(
      bool showLegend READ showLegend WRITE setShowLegend NOTIFY layoutChanged)
  Q_PROPERTY(bool liveRunning READ liveRunning NOTIFY stateChanged)
  Q_PROPERTY(bool hasCursors READ hasCursors NOTIFY cursorsChanged)
  Q_PROPERTY(QString cursorSummary READ cursorSummary NOTIFY cursorsChanged)
  Q_PROPERTY(
      QString measurementSummary READ measurementSummary NOTIFY cursorsChanged)
  Q_PROPERTY(QString xUnitTitle READ xUnitTitle NOTIFY viewChanged)
  Q_PROPERTY(QVariantList xTicks READ xTicks NOTIFY viewChanged)
  Q_PROPERTY(QVariantList cursorMarks READ cursorMarks NOTIFY cursorsChanged)
  Q_PROPERTY(
      int nextCursor READ nextCursor WRITE setNextCursor NOTIFY cursorsChanged)
  Q_PROPERTY(QVariantList readouts READ readouts NOTIFY cursorsChanged)
  Q_PROPERTY(bool useMilliseconds READ useMilliseconds NOTIFY viewChanged)
  Q_PROPERTY(double timeMin READ timeMin NOTIFY viewChanged)
  Q_PROPERTY(double timeMax READ timeMax NOTIFY viewChanged)
  Q_PROPERTY(int viewRevision READ viewRevision NOTIFY viewChanged)
  Q_PROPERTY(int layoutRevision READ layoutRevision NOTIFY layoutChanged)
  Q_PROPERTY(int overlayRevision READ overlayRevision NOTIFY overlayChanged)
  Q_PROPERTY(bool hasManualView READ hasManualView NOTIFY viewChanged)

 public:
  explicit WavePlotController(QObject* parent = nullptr);

  void setChannels(QVector<WavePlotChannel> channels, bool reset_view = true);
  void setLiveWindow(QVector<WavePlotChannel> channels, double start_s,
                     double end_s, bool running);
  Q_INVOKABLE void resetView();
  void resetTimeRange();
  QVector<WaveRangeAxis> rangeAxes();

  void setCompact(bool compact);
  bool compact() const { return compact_; }

  void setShowLegend(bool show);
  bool showLegend() const { return show_legend_; }

  void setTrackOverlays(const QVector<WavePlotTrackOverlay>& overlays,
                        bool replot = true);
  std::pair<double, double> visibleTimeRange() const {
    return {time_min_, time_max_};
  }
  double liveDataStart(double start_s, double end_s) const;
  void setTimeRangeChanged(std::function<void()> on_change);
  void setAppearance(const AppearanceTheme& theme);
  void setPlotFormat(double line_width, int x_decimals, int y_decimals);

  QVector<double> cursorPositions() const { return cursors_; }
  void restoreCursors(const QVector<double>& positions);
  Q_INVOKABLE void clearCursors();
  Q_INVOKABLE void clearMeasurements();
  Q_INVOKABLE void setCursorAt(int index, double time_sec);
  Q_INVOKABLE void addCursorAt(double time_sec);
  Q_INVOKABLE void removeCursor(int index);

  int trackCount() const { return static_cast<int>(tracks_.size()); }
  bool liveRunning() const { return live_running_; }
  bool hasCursors() const;
  QString cursorSummary() const;
  QString measurementSummary() const { return measurement_summary_; }
  bool useMilliseconds() const;
  QString xUnitTitle() const;
  QVariantList xTicks() const;
  /** 每个游标的名称、颜色、时刻（秒，未放置为 NaN）。 */
  QVariantList cursorMarks() const;
  /** 下次单击画布时放置的游标：0 为 A，1 为 B；放下后自动轮到另一个。 */
  int nextCursor() const { return next_cursor_; }
  void setNextCursor(int index);
  QVariantList readouts() const { return readout_rows_; }
  double timeMin() const { return time_min_; }
  double timeMax() const { return time_max_; }
  int viewRevision() const { return view_revision_; }
  int layoutRevision() const { return layout_revision_; }
  int overlayRevision() const { return overlay_revision_; }
  bool hasManualView() const {
    return manual_time_range_ || !manual_y_ranges_.isEmpty();
  }

  /** 分轨标题，写物理量和单位，如“电流 / A”。 */
  Q_INVOKABLE QString trackHeading(int track_index) const;
  Q_INVOKABLE QVariantList trackLegend(int track_index) const;
  Q_INVOKABLE QString trackUnit(int track_index) const;
  Q_INVOKABLE bool trackDiscrete(int track_index) const;
  Q_INVOKABLE QVariantList trackYTicks(int track_index) const;
  Q_INVOKABLE QString trackOverlayTitle(int track_index) const;
  Q_INVOKABLE QString trackOverlayReadout(int track_index) const;
  Q_INVOKABLE QColor trackOverlayColor(int track_index) const;
  Q_INVOKABLE int cursorCount() const {
    return static_cast<int>(cursors_.size());
  }
  Q_INVOKABLE double cursorTimeAt(int index) const;
  Q_INVOKABLE QString cursorNameAt(int index) const;

  const QVector<WavePlotChannel>& channels() const { return channels_; }
  std::pair<double, double> trackYRange(int track_index) const;
  bool trackHasManualYRange(int track_index) const;
  std::uint64_t dataRevision() const { return data_revision_; }

  // 供 GpuWaveTrackItem 与外部交互调用的坐标与事件钩子
  wave_gpu::PlotDrawList buildTrackDrawList(int track_index,
                                            const QSizeF& size) const;
  void setCanvasWidthHint(double width_px);
  int hitTestCursor(double x_px, double width_px,
                    double tolerance_px = 8.0) const;
  double pixelToTime(double x_px, double width_px) const;
  void handleTrackPress(int track_index, double x_px, double width_px,
                        bool shift, int& out_dragging_cursor);
  void handleTrackMoveCursor(int track_index, int cursor_index, double x_px,
                             double width_px);
  void handleTrackDoubleClick(int track_index, double x_px, double y_px,
                              double width_px, double height_px,
                              const QVector<double>& pre_press_cursors,
                              bool restore_pre_press);
  Q_INVOKABLE void handleXAxisDoubleClick(double x_px, double width_px,
                                          bool shift);
  Q_INVOKABLE void zoomTrack(int track_index, double x_ratio, double y_ratio,
                             double factor, bool zoom_x, bool zoom_y);
  Q_INVOKABLE void panTime(double dx_ratio);

 signals:
  void stateChanged();
  void layoutChanged();
  void viewChanged();
  void overlayChanged();
  void cursorsChanged();
  void redrawNeeded();
  void cursorContextRequested(int cursor_index, double time_sec,
                              double screen_x, double screen_y);

 private:
  struct Track {
    QString groupKey;
    QString unit;
    bool discrete = false;
    QVector<int> channelIndices;
    double autoYMin = -1.0;
    double autoYMax = 1.0;
    double yMin = -1.0;
    double yMax = 1.0;
  };
  struct MeasurementPoint {
    int cursorIndex = -1;  // >= 0 表示随对应游标实时同步时刻与数值
    int trackIndex = 0;
    double x = 0.0;
    double y = 0.0;
    bool valid = false;
  };

  void rebuildTracks(bool reset_view);
  void computeTrackAutoBounds(Track& track) const;
  void applyTrackYRange(Track& track);
  void updateMeasurementSummary();
  void refreshReadouts();
  int yTickTarget() const;
  double snapToTrackTime(int track_index, double target_x) const;
  std::optional<QPointF> snapToTrackPoint(int track_index,
                                          double target_x) const;
  QColor channelColorFor(int channel_idx) const;
  QColor cursorColorFor(int cursor_idx) const;
  void notifyTimeRangeChanged();
  void emitViewChanged();
  void emitLayoutChanged();
  void emitOverlayChanged();

  QVector<WavePlotChannel> channels_;
  QVector<Track> tracks_;
  QVector<WavePlotTrackOverlay> overlays_;
  QMap<QPair<QString, bool>, std::pair<double, double>> manual_y_ranges_;
  QVector<double> cursors_;  // [0]=A, [1]=B, [2+]=C1..
  int next_cursor_ = 0;
  int next_before_press_ = 0;  // 双击会先触发一次单击，撤销时恢复到这里
  QVector<MeasurementPoint> measurements_;
  QVariantList readout_rows_;
  QString measurement_summary_;

  double data_x_min_ = 0.0;
  double data_x_max_ = 1.0;
  double time_min_ = 0.0;
  double time_max_ = 1.0;
  bool manual_time_range_ = false;
  bool showing_live_ = false;
  bool live_running_ = false;
  bool compact_ = false;
  bool show_legend_ = true;
  double canvas_width_px_ = 640.0;
  int rebuild_token_ = 0;
  int view_revision_ = 0;
  int layout_revision_ = 0;
  int overlay_revision_ = 0;
  std::uint64_t data_revision_ = 0;

  double line_width_ = 1.6;
  int x_decimals_ = -1;
  int y_decimals_ = -1;
  AppearanceTheme appearance_;
  std::function<void()> time_range_changed_;
};
