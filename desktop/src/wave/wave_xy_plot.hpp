/** @file wave_xy_plot.hpp
 *  @brief 李萨如图的通道配对与绘图接口。
 */

#pragma once

#include "wave_range_editor.hpp"

#include <QVector>
#include <QWidget>
#include <memory>

class AppearanceTheme;
struct WavePlotChannel;

/** 按采样时刻配对 X、Y 通道的信号值，绘制轨迹。 */
class WaveXyPlot : public QWidget {
 public:
  explicit WaveXyPlot(QWidget* parent = nullptr);
  ~WaveXyPlot() override;

  /** 更新可见时间范围内单个 X 通道与各 Y 通道的轨迹。 */
  void setChannels(const WavePlotChannel& x_channel,
                   const QVector<WavePlotChannel>& y_channels, double min_s,
                   double max_s);
  /** 更新每个 X 通道与每个 Y 通道的轨迹，基线和候选各自配对。
   *  输入点须按秒数非递减排列，时间区间闭合。缺测或无法配对的点会断开曲线。
   *  同一份未改动样点和相同时间区间的重复更新复用配对结果。
   *  通道定义相同时保留手动量程及仍在源曲线上的测量点。
   *  切换 X 或 Y 通道时清除测量，恢复自动量程。
   */
  void setChannels(const QVector<WavePlotChannel>& x_channels,
                   const QVector<WavePlotChannel>& y_channels, double min_s,
                   double max_s);
  /** 与分析图同时显示时降低分图的最小高度。 */
  void setCompact(bool compact);
  /** 更新画布、坐标轴和曲线配色。 */
  void setAppearance(const AppearanceTheme& theme);
  /** 设置正数线宽（逻辑像素）和轴标签小数位。-1 使用自动格式，保留当前量程。 */
  void setPlotFormat(double line_width, int x_decimals, int y_decimals);
  /** 对每张分图的 X、Y 轴恢复自动量程。 */
  void resetView();
  /** 返回各有数据分图的横纵轴和当前量程，供量程编辑器使用。 */
  QVector<WaveRangeAxis> rangeAxes();

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  struct State;
  std::unique_ptr<State> state_;
};
