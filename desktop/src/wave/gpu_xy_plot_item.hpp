/** @file gpu_xy_plot_item.hpp
 *  @brief 基于 Qt Quick 场景图的李萨如 X-Y 轨迹控制器与 GPU 绘制项。
 */

#pragma once

#include <QtQml/qqmlregistration.h>

#include <QColor>
#include <QPointF>
#include <QQuickItem>
#include <QRectF>
#include <QString>
#include <QVariantList>
#include <QVector>
#include <cstdint>
#include <utility>

#include "appearance/appearance.hpp"
#include "wave/gpu_plot_utils.hpp"
#include "wave_math.hpp"
#include "wave_series.hpp"

class WaveXyController;

/** @brief 渲染单个 X-Y 李萨如分图并处理双轴缩放、平移及两点双击测量。 */
class GpuXySubplotItem : public QQuickItem {
  Q_OBJECT
  QML_ELEMENT
  Q_PROPERTY(WaveXyController* controller READ controller WRITE setController
                 NOTIFY controllerChanged)
  Q_PROPERTY(int subplotIndex READ subplotIndex WRITE setSubplotIndex NOTIFY
                 subplotIndexChanged)

 public:
  explicit GpuXySubplotItem(QQuickItem* parent = nullptr);

  WaveXyController* controller() const { return controller_; }
  void setController(WaveXyController* controller);

  int subplotIndex() const { return subplot_index_; }
  void setSubplotIndex(int index);

 signals:
  void controllerChanged();
  void subplotIndexChanged();

 protected:
  QSGNode* updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*) override;
  void wheelEvent(QWheelEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void mouseDoubleClickEvent(QMouseEvent* event) override;

 private:
  WaveXyController* controller_ = nullptr;
  int subplot_index_ = -1;
  bool panning_ = false;
  QPointF pan_last_pos_;
};

/** @brief 管理按 (xUnit, xDiscrete, yUnit, yDiscrete) 分组的李萨如分图状态。 */
class WaveXyController final : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Provided by app")
  Q_PROPERTY(int subplotCount READ subplotCount NOTIFY layoutChanged)
  Q_PROPERTY(bool compact READ compact WRITE setCompact NOTIFY layoutChanged)
  Q_PROPERTY(QString measurementSummary READ measurementSummary NOTIFY
                 measurementChanged)
  Q_PROPERTY(QString measurementTooltip READ measurementTooltip NOTIFY
                 measurementChanged)
  Q_PROPERTY(int viewRevision READ viewRevision NOTIFY viewChanged)
  Q_PROPERTY(int layoutRevision READ layoutRevision NOTIFY layoutChanged)

 public:
  explicit WaveXyController(QObject* parent = nullptr);

  void setChannels(const WavePlotChannel& x_channel,
                   const QVector<WavePlotChannel>& y_channels, double min_s,
                   double max_s);
  void setChannels(const QVector<WavePlotChannel>& x_channels,
                   const QVector<WavePlotChannel>& y_channels, double min_s,
                   double max_s);

  void setCompact(bool compact);
  bool compact() const { return compact_; }
  void setAppearance(const AppearanceTheme& theme);
  void setPlotFormat(double line_width, int x_decimals, int y_decimals);
  Q_INVOKABLE void resetView();
  QVector<WaveRangeAxis> rangeAxes();

  int subplotCount() const { return static_cast<int>(subplots_.size()); }
  QString measurementSummary() const { return measurement_summary_; }
  QString measurementTooltip() const { return measurement_tooltip_; }
  int viewRevision() const { return view_revision_; }
  int layoutRevision() const { return layout_revision_; }

  Q_INVOKABLE QString subplotXTitle(int index) const;
  Q_INVOKABLE QString subplotYTitle(int index) const;
  Q_INVOKABLE QVariantList subplotXTicks(int index) const;
  Q_INVOKABLE QVariantList subplotYTicks(int index) const;
  Q_INVOKABLE QVariantList subplotLegend(int index) const;

  int subplotCurveCount(int subplot_index) const;
  wave_math::PairedXySamples subplotCurveSamples(int subplot_index,
                                                 int curve_index) const;
  QString subplotCurveLegend(int subplot_index, int curve_index) const;
  bool subplotCurveCandidate(int subplot_index, int curve_index) const;
  std::pair<double, double> subplotXRange(int subplot_index) const;
  std::pair<double, double> subplotYRange(int subplot_index) const;
  bool subplotHasManualRange(int subplot_index) const;
  int measurementPickCount() const { return static_cast<int>(picks_.size()); }
  std::uint64_t pairRevision() const { return pair_revision_; }

  wave_gpu::PlotDrawList buildSubplotDrawList(int subplot_index,
                                              const QSizeF& size) const;
  Q_INVOKABLE void zoomSubplot(int subplot_index, double xr, double yr,
                               double factor, bool zoom_x, bool zoom_y);
  Q_INVOKABLE void panSubplot(int subplot_index, double dx_ratio,
                              double dy_ratio);
  void handleSubplotDoubleClick(int subplot_index, double x_px, double y_px,
                                double width_px, double height_px);

 signals:
  void layoutChanged();
  void viewChanged();
  void measurementChanged();
  void redrawNeeded();

 private:
  struct SourceKey {
    const void* xPtr = nullptr;
    qsizetype xSize = 0;
    const void* yPtr = nullptr;
    qsizetype ySize = 0;
    double minS = 0.0;
    double maxS = 0.0;
    bool operator==(const SourceKey& o) const {
      return xPtr == o.xPtr && xSize == o.xSize && yPtr == o.yPtr &&
             ySize == o.ySize && minS == o.minS && maxS == o.maxS;
    }
  };
  struct CurvePair {
    QString legend;
    int colorIndex = 0;
    bool candidate = false;
    SourceKey cacheKey;
    // 保留浅拷贝引用计数，确保外部原地修改源序列时触发 Qt COW
    // detach，使缓存失效。
    QVector<QPointF> xSource;
    QVector<QPointF> ySource;
    wave_math::PairedXySamples paired;
  };
  struct ScaleKey {
    QString xUnit;
    bool xDiscrete = false;
    QString yUnit;
    bool yDiscrete = false;
    bool operator==(const ScaleKey& o) const {
      return xUnit == o.xUnit && xDiscrete == o.xDiscrete && yUnit == o.yUnit &&
             yDiscrete == o.yDiscrete;
    }
  };
  struct Subplot {
    ScaleKey key;
    QString xLabel;
    QString yLabel;
    QVector<CurvePair> curves;
    double autoXMin = -1.0;
    double autoXMax = 1.0;
    double autoYMin = -1.0;
    double autoYMax = 1.0;
    double xMin = -1.0;
    double xMax = 1.0;
    double yMin = -1.0;
    double yMax = 1.0;
    bool manualRange = false;
  };
  struct MeasurementPick {
    int curveIndex = -1;
    QString sourceName;
    QPointF pt;
  };

  void pruneExpiredMeasurements();
  void updateMeasurementSummary();
  void emitViewChanged();
  void emitLayoutChanged();

  QVector<Subplot> subplots_;
  QVector<ScaleKey> prev_layout_;
  QString measurement_summary_;
  QString measurement_tooltip_;
  int measured_subplot_ = -1;
  QVector<MeasurementPick> picks_;
  bool compact_ = false;
  double line_width_ = 1.6;
  int x_decimals_ = -1;
  int y_decimals_ = -1;
  int rebuild_token_ = 0;
  int view_revision_ = 0;
  int layout_revision_ = 0;
  std::uint64_t pair_revision_ = 0;
  AppearanceTheme appearance_;
};
