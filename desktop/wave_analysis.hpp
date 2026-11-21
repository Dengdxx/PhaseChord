/** @file wave_analysis.hpp
 *  @brief 可见时间窗的最新值、直方图和频谱控件。
 */

#pragma once

#include "wave_range_editor.hpp"

#include <QVector>
#include <QWidget>
#include <memory>

class AppearanceTheme;
struct WavePlotChannel;

class WaveAnalysis : public QWidget {
 public:
  enum class Mode { Latest, Histogram, Spectrum };

  explicit WaveAnalysis(QWidget* parent = nullptr);
  ~WaveAnalysis() override;

  /** 切换分析类型，保留各类型的参数并恢复自动量程。 */
  void setMode(Mode mode);
  /** 分析当前可见时间窗中的样点。起止时间为秒且包含两端，通道样点按时间排序。
   */
  void setChannels(const QVector<WavePlotChannel>& channels, double min_s,
                   double max_s);
  /** 恢复分析图的自动量程，保留游标和统计参数。 */
  void resetView();
  /** 返回当前分析图可编辑的数值轴和量程。 */
  QVector<WaveRangeAxis> rangeAxes();
  /** 设置直方图与频谱线宽及两轴刻度的小数位数。小数位数为 -1 时由 Qwt
   * 自动格式化。 */
  void setPlotFormat(double line_width, int x_decimals, int y_decimals);
  /** 更新图表颜色，保持分析参数、量程和游标。 */
  void setAppearance(const AppearanceTheme& theme);

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  struct State;
  std::unique_ptr<State> state_;
};
