/** @file wave_range_editor.hpp
 *  @brief 提供波形图共用的手动量程编辑对话框。
 */

#pragma once

#include <QString>
#include <QVector>
#include <functional>

class QWidget;

/** 可编辑的坐标轴与当前显示范围。label 应标明轴的单位。
 *  apply 接收按显示单位输入的下限和上限。无法设置时保持原量程并返回 false。
 */
struct WaveRangeAxis {
  QString label;
  double minimum;
  double maximum;
  std::function<bool(double, double)> apply;
};

/** 打开窗口模态的量程编辑器。parent 为所属窗口内的控件。
 *  对话框保存 axes 的副本。应用成功后关闭，取消或关闭时保持原量程。
 *  axes 为空时直接返回。输入不合法或轴不可用时在对话框内提示。
 */
void openWaveRangeEditor(QWidget* parent, const QVector<WaveRangeAxis>& axes);
