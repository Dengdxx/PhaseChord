/** @file wave_plot.hpp
 *  @brief 波形通道与绘图控件接口。
 */

#pragma once

#include "wave_range_editor.hpp"

#include <QColor>
#include <QPointF>
#include <QString>
#include <QVector>
#include <QWidget>

#include <functional>
#include <memory>
#include <utility>

class AppearanceTheme;

/** 返回共享通道色板中的颜色。color_index 须为非负索引。 */
QColor wavePlotChannelColor(qsizetype color_index);

// 一条待绘制的信号：同一通道的两轮录波共用名称、单位和颜色。
struct WavePlotChannel {
  QString name;
  QString unit;
  // x 为有限的秒数，按时间非递减排列。非有限的 y 表示缺测，绘制时在此断开曲线。
  QVector<QPointF> baseline;
  QVector<QPointF> candidate;
  // 轴状态、故障、限幅等离散量：用阶梯线绘制，并与连续量分图显示。
  bool discrete = false;
  // 指定固定的配色索引以跨列表更新保持颜色，负值则按当前列表顺序配色。
  int colorIndex = -1;
  // 实时示波的参考通道使用虚线；离线录波仍按基线与候选区分线型。
  bool reference = false;
};

/** 紧凑分图画布左上与右上角的标题和实时读数覆盖信息。 */
struct WavePlotTrackOverlay {
  QString title;
  QString readout;
  int colorIndex = -1;
};

// Qwt 波形面板：按单位与离散性分图，各图共享一条时间轴，支持双游标测量及缩放平移。
class WavePlot : public QWidget {
 public:
  explicit WavePlot(QWidget* parent = nullptr);
  ~WavePlot() override;

  // 替换要显示的通道并重建各分图。
  // reset_view 为 true 时清除游标并显示完整时间范围；为 false 时保留游标和当前缩放窗口，
  // 供仅切换可见通道时使用。手动设置的时间范围保留原端点，其他窗口按完整数据范围夹取。
  void setChannels(QVector<WavePlotChannel> channels, bool reset_view = true);
  // 显示滚动窗口。通道结构相同时只更新样点，保留分图和滚动位置。
  // 起止时间为有限的秒数且 end_s 大于 start_s。仅使用通道的 baseline 样点。
  // running 为 true 时跟随窗口并暂停游标与平移，停止后可测量保留的数据。
  void setLiveWindow(QVector<WavePlotChannel> channels, double start_s, double end_s, bool running);
  /** 恢复完整时间范围与纵轴自动量程，游标保持不动。 */
  void resetView();
  /** 恢复完整时间范围，保留纵轴量程与游标。 */
  void resetTimeRange();
  /** 返回当前可编辑的量程。跟随实时数据期间只提供纵轴，时间轴使用秒。 */
  QVector<WaveRangeAxis> rangeAxes();
  /** 缩小分图最小高度，多轨时仅在最后一轨显示共享时间轴。 */
  void setCompact(bool compact);
  /** 控制是否在每个分图上方插入独立 Qwt
   * 图例。关闭时由外部合并图例与轨内标签替代。 */
  void setShowLegend(bool show);
  /** 更新分图画布内的轨道标题与读数，按分图显示顺序对应，不重建分图结构。 */
  void setTrackOverlays(const QVector<WavePlotTrackOverlay>& overlays);
  /** 按设计比例更新内部布局和绘图度量，保留通道、量程与游标。
   *  仅允许宿主在 GUI
   * 线程传入有限正数；重复传入同一比例会重新应用当前子图度量。
   */
  void setUiScale(qreal scale);
  /** 紧凑模式由父布局分配高度，避免 Qwt 的首选宽高比撑高整个页面。 */
  bool hasHeightForWidth() const override;
  /** 返回当前可见时间范围（秒）。 */
  std::pair<double, double> visibleTimeRange() const;
  /** 注册手动量程、滚轮或平移改变时间视窗后的通知。传入空函数可取消。 */
  void setTimeRangeChanged(std::function<void()> on_change);
  // 更新现有分图及后续绘图的颜色，保留录波、视图范围和游标。
  void setAppearance(const AppearanceTheme& theme);
  // 设置曲线宽度（逻辑像素，须大于 0）与两轴的小数位数。-1 沿用自动格式。
  // 时轴小数位应用于当前显示的秒或毫秒刻度。保留缩放和游标读数。
  void setPlotFormat(double line_width, int x_decimals, int y_decimals);
  // 按置放顺序读取或恢复游标时间（秒）。首两项固定为 A/B，NaN 表示未放置。
  // 恢复时丢弃未设置的附加游标及旧测量选择，保留当前视图范围。
  QVector<double> cursorPositions() const;
  void restoreCursors(const QVector<double>& positions);

 protected:
  // 只安装在每个分图的 QwtPlotCanvas 上，处理滚轮缩放、中键平移和左键放置游标。
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  struct State;
  std::unique_ptr<State> state_;
};
