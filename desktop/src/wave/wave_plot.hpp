/** @file wave_plot.hpp
 *  @brief 波形通道与绘图控件接口。
 */

#pragma once

#include <QColor>
#include <QPointF>
#include <QString>
#include <QVector>
#include <QWidget>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include "wave_range_editor.hpp"

class AppearanceTheme;

/** 返回共享通道色板中的颜色。color_index 须为非负索引。 */
QColor wavePlotChannelColor(qsizetype color_index);

/** 实时通道的不可变样点视图。横坐标为有限、非递减的秒数，非有限纵坐标表示缺测。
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
  /** 若当前有效点与前一点断开则返回 true。index 须在 [0, size()) 内。 */
  virtual bool breakBefore(int index) const = 0;
  /** 查询闭区间 [first, last]。须为非空有效区间。无有限值时极值索引为 -1。
   * 区间内有缺测点或任何 breakBefore 标记时，hasGap 为 true。 */
  virtual Extrema extrema(int first, int last) const = 0;
};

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
  // 实时窗口优先采用此视图。游标仍按原始样点读取。
  std::shared_ptr<const WaveLiveSeries> liveSeries;
  // 可选分图分组键；为空时回退到
  // unit，设值后可用于分离同单位但量纲含义不同的轨（如误差轨）。
  QString trackGroup;
  // 可选完整历史纵轴范围（最小值, 最大值）。运行窗口只传入裁剪后的样点时，
  // 用它保持自动纵轴量程与完整回看一致；停机或离线绘制应留空。
  std::optional<std::pair<double, double>> liveBounds;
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
  /** 按分图顺序更新轨道标题与读数。随后刷新样点时可传 false，合并两次绘制。 */
  void setTrackOverlays(const QVector<WavePlotTrackOverlay>& overlays,
                        bool replot = true);
  /** 紧凑模式由父布局分配高度，避免 Qwt 的首选宽高比撑高整个页面。 */
  bool hasHeightForWidth() const override;
  /** 返回当前可见时间范围（秒）。 */
  std::pair<double, double> visibleTimeRange() const;
  /** 返回当前画布和线宽所需的运行窗口数据起点（秒）。
   * 起止时间须有限且递增；调用方仍须保留该起点前的邻点，并在布局或窗口变化后重新查询。
   */
  double liveDataStart(double start_s, double end_s) const;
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
