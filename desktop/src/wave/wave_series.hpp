/** @file wave_series.hpp
 *  @brief 跨模块共享的纯波形通道、实时分块视图与量程编辑数据结构（无 Widgets
 * 依赖）。
 */

#pragma once

#include <QColor>
#include <QPointF>
#include <QString>
#include <QVector>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include "appearance/appearance.hpp"

/** 返回共享通道色板中的颜色，color_index 为非负索引。 */
inline QColor wavePlotChannelColor(qsizetype color_index) {
  return AppearanceTheme::plotChannelColor(static_cast<int>(color_index));
}

/** @brief 实时通道的不可变样点视图。
 *  @note 横坐标须为有限且非递减的秒数，非有限纵坐标表示缺测断点。
 */
class WaveLiveSeries {
 public:
  struct Extrema {
    int minimum = -1;
    int maximum = -1;
    bool hasGap = false;
  };

  virtual ~WaveLiveSeries() = default;
  virtual int size() const = 0;
  /** index 须在 [0, size()) 内。 */
  virtual QPointF sample(int index) const = 0;
  /** 若当前有效点与前一点存在丢包或回绕断点则返回 true，index 须在 [0, size())
   * 内。 */
  virtual bool breakBefore(int index) const = 0;
  /** 查询闭区间 [first, last] 极值与断点标记，区间须非空有效；无有限值时索引为
   * -1。 */
  virtual Extrema extrema(int first, int last) const = 0;
};

/** @brief 一条待绘制的信号：同一通道可同时承载基线、候选或实时分块视图。 */
struct WavePlotChannel {
  QString name;
  QString unit;
  QVector<QPointF> baseline;
  QVector<QPointF> candidate;
  bool discrete = false;
  int colorIndex = -1;
  bool reference = false;
  std::shared_ptr<const WaveLiveSeries> liveSeries;
  QString trackGroup;
  std::optional<std::pair<double, double>> liveBounds;
};

/** @brief 紧凑分图画布左上与右上的标题与实时数值覆盖标签。 */
struct WavePlotTrackOverlay {
  QString title;
  QString readout;
  int colorIndex = -1;
};

/** @brief 供手动量程弹窗编辑的一条数值轴描述与回调。 */
struct WaveRangeAxis {
  QString id;
  QString label;
  double minimum = 0.0;
  double maximum = 0.0;
  std::function<bool(double, double)> apply;
};
