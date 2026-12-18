/** @file gpu_analysis_item.hpp
 *  @brief 基于 Qt Quick 场景图的最新值、直方图与频谱分析控制器及 GPU 绘制项。
 */

#pragma once

#include <QtQml/qqmlregistration.h>

#include <QColor>
#include <QPointF>
#include <QQuickItem>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVector>
#include <cstdint>
#include <optional>
#include <utility>

#include "appearance/appearance.hpp"
#include "wave/gpu_plot_utils.hpp"
#include "wave_math.hpp"
#include "wave_series.hpp"

class WaveAnalysisController;

/** @brief 渲染最新值/直方图/频谱 GPU 画布并处理缩放、平移、游标与边界线拖拽。
 */
class GpuAnalysisItem : public QQuickItem {
  Q_OBJECT
  QML_ELEMENT
  Q_PROPERTY(WaveAnalysisController* controller READ controller WRITE
                 setController NOTIFY controllerChanged)

 public:
  explicit GpuAnalysisItem(QQuickItem* parent = nullptr);

  WaveAnalysisController* controller() const { return controller_; }
  void setController(WaveAnalysisController* controller);

 signals:
  void controllerChanged();

 protected:
  QSGNode* updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*) override;
  void wheelEvent(QWheelEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void mouseDoubleClickEvent(QMouseEvent* event) override;

 private:
  WaveAnalysisController* controller_ = nullptr;
  int drag_cursor_ = -1;
  int drag_hist_bound_ = -1;  // 0=lower, 1=upper
  bool panning_ = false;
  QPointF pan_last_pos_;
};

/** @brief 管理条形图（Latest）、直方图与频谱分析的单位切换、参数及交互游标。 */
class WaveAnalysisController final : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Provided by app")
  Q_PROPERTY(int mode READ mode WRITE setModeInt NOTIFY stateChanged)
  Q_PROPERTY(QStringList units READ units NOTIFY unitsChanged)
  Q_PROPERTY(int selectedUnitIndex READ selectedUnitIndex WRITE
                 setSelectedUnitIndex NOTIFY stateChanged)
  Q_PROPERTY(double baselineValue READ baselineValue WRITE setBaselineValue
                 NOTIFY paramsChanged)
  Q_PROPERTY(int histogramBins READ histogramBins WRITE setHistogramBins NOTIFY
                 paramsChanged)
  Q_PROPERTY(bool histogramAutoRange READ histogramAutoRange WRITE
                 setHistogramAutoRange NOTIFY paramsChanged)
  Q_PROPERTY(double histogramLower READ histogramLower WRITE setHistogramLower
                 NOTIFY paramsChanged)
  Q_PROPERTY(double histogramUpper READ histogramUpper WRITE setHistogramUpper
                 NOTIFY paramsChanged)
  Q_PROPERTY(int fftCount READ fftCount WRITE setFftCount NOTIFY paramsChanged)
  Q_PROPERTY(bool hasPlot READ hasPlot NOTIFY stateChanged)
  Q_PROPERTY(QString xTitle READ xTitle NOTIFY viewChanged)
  Q_PROPERTY(QString yTitle READ yTitle NOTIFY viewChanged)
  Q_PROPERTY(QVariantList xTicks READ xTicks NOTIFY viewChanged)
  Q_PROPERTY(QVariantList yTicks READ yTicks NOTIFY viewChanged)
  Q_PROPERTY(QVariantList barLabels READ barLabels NOTIFY stateChanged)
  Q_PROPERTY(QVariantList legendItems READ legendItems NOTIFY stateChanged)
  Q_PROPERTY(QString readout READ readout NOTIFY readoutChanged)
  Q_PROPERTY(bool hasCursors READ hasCursors NOTIFY readoutChanged)

 public:
  enum class Mode { Latest = 0, Histogram = 1, Spectrum = 2 };
  Q_ENUM(Mode)

  explicit WaveAnalysisController(QObject* parent = nullptr);

  void setMode(Mode mode);
  void setModeInt(int mode);
  int mode() const { return static_cast<int>(mode_); }

  void setChannels(const QVector<WavePlotChannel>& channels, double min_s,
                   double max_s);
  Q_INVOKABLE void resetView();
  QVector<WaveRangeAxis> rangeAxes();
  void setPlotFormat(double line_width, int x_decimals, int y_decimals);
  void setAppearance(const AppearanceTheme& theme);

  QStringList units() const { return unit_keys_; }
  int selectedUnitIndex() const { return selected_unit_idx_; }
  void setSelectedUnitIndex(int index);

  double baselineValue() const { return baseline_value_; }
  void setBaselineValue(double v);

  int histogramBins() const { return hist_bins_; }
  void setHistogramBins(int bins);

  bool histogramAutoRange() const { return hist_auto_; }
  void setHistogramAutoRange(bool auto_range);

  double histogramLower() const { return hist_lower_; }
  void setHistogramLower(double v);

  double histogramUpper() const { return hist_upper_; }
  void setHistogramUpper(double v);

  int fftCount() const { return fft_count_; }
  void setFftCount(int count);

  bool hasPlot() const { return has_plot_; }
  QString xTitle() const;
  QString yTitle() const;
  QVariantList xTicks() const;
  QVariantList yTicks() const;
  QVariantList barLabels() const { return bar_labels_; }
  QVariantList legendItems() const;
  QString readout() const { return readout_; }
  bool hasCursors() const;

  Q_INVOKABLE void setCursorAt(int index, double pos);
  Q_INVOKABLE void addCursorAt(double pos);
  Q_INVOKABLE void removeCursor(int index);
  Q_INVOKABLE void clearCursors();
  Q_INVOKABLE double cursorPosAt(int index) const;

  int seriesCount() const { return static_cast<int>(computed_.size()); }
  QVector<QPointF> seriesPoints(int index) const;
  QString seriesName(int index) const;
  std::optional<double> seriesLatestValue(int index) const;
  bool seriesCandidate(int index) const;
  std::pair<double, double> xRange() const { return {x_min_, x_max_}; }
  std::pair<double, double> yRange() const { return {y_min_, y_max_}; }
  bool hasManualXRange() const { return manual_x_; }
  bool hasManualYRange() const { return manual_y_; }
  std::uint64_t computeRevision() const { return compute_revision_; }

  wave_gpu::PlotDrawList buildDrawList(const QSizeF& size) const;
  int hitTestCursor(double x_px, double width_px, double tol = 8.0) const;
  int hitTestHistBound(double x_px, double width_px, double tol = 8.0) const;
  void handlePress(double x_px, double width_px, bool shift, int& out_cursor,
                   int& out_hist_bound);
  void handleMoveCursor(int cursor_index, double x_px, double width_px);
  void handleMoveHistBound(int bound_index, double x_px, double width_px);
  Q_INVOKABLE void handleDoubleClickX(double x_px, double width_px, bool shift);
  Q_INVOKABLE void zoom(double xr, double yr, double factor, bool zx, bool zy);
  Q_INVOKABLE void pan(double dx_ratio, double dy_ratio);

 signals:
  void stateChanged();
  void unitsChanged();
  void paramsChanged();
  void viewChanged();
  void readoutChanged();
  void redrawNeeded();
  void cursorContextRequested(int cursor_index, double pos, double scene_x,
                              double scene_y);

 private:
  struct AnalysisSeries {
    QString name;
    QString unit;
    int colorIndex = 0;
    bool candidate = false;
    QVector<QPointF> points;
    std::optional<double> latestValue;
  };
  struct ComputedCurve {
    QString name;
    int colorIndex = 0;
    bool candidate = false;
    QVector<QPointF> points;
    double barValue = 0.0;
  };

  void recompute(bool reset_view);
  void updateReadout();
  double pixelToX(double x_px, double width_px) const;
  std::optional<double> evalCurveAt(const QVector<QPointF>& pts,
                                    double x) const;
  QColor curveColor(const ComputedCurve& c) const;
  QColor cursorColor(int idx) const;

  Mode mode_ = Mode::Latest;
  QVector<WavePlotChannel> raw_channels_;
  double min_s_ = 0.0;
  double max_s_ = 1.0;

  QStringList unit_keys_;
  int selected_unit_idx_ = 0;

  double baseline_value_ = 0.0;
  int hist_bins_ = 16;
  bool hist_auto_ = true;
  double hist_lower_ = -1.0;
  double hist_upper_ = 1.0;
  int fft_count_ = 32;

  wave_math::HistogramCache hist_cache_;
  QVector<AnalysisSeries> filtered_series_;
  QVector<ComputedCurve> computed_;
  QVariantList bar_labels_;
  bool has_plot_ = false;

  double auto_x_min_ = 0.0;
  double auto_x_max_ = 1.0;
  double auto_y_min_ = 0.0;
  double auto_y_max_ = 1.0;
  double x_min_ = 0.0;
  double x_max_ = 1.0;
  double y_min_ = 0.0;
  double y_max_ = 1.0;
  bool manual_x_ = false;
  bool manual_y_ = false;

  QVector<double> cursors_;  // [0]=A, [1]=B, [2+]=C..
  QString readout_;
  double line_width_ = 1.6;
  int x_decimals_ = -1;
  int y_decimals_ = -1;
  int state_token_ = 0;
  std::uint64_t compute_revision_ = 0;
  AppearanceTheme appearance_;
};
