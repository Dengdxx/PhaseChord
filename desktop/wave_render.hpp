/** @file wave_render.hpp
 *  @brief 工作台波形画布的绘制后端。
 */

#pragma once

#include <QtTypes>

class QwtPlot;
class QWidget;

/** 设置新建画布是否允许探测并使用硬件 OpenGL。须在创建画布前由 GUI 线程调用。
 */
void setWaveCanvasHardwareEnabled(bool enabled);

/** 创建无边框画布。在原生平台且硬件 OpenGL 可用时使用 GPU 绘制。
 *  chart 必须非空，调用方须在 GUI 线程创建画布，再通过 QwtPlot::setCanvas
 *  接管。离屏运行、探测失败或实际 OpenGL 初始化失败时使用 Qwt 栅格绘制。
 */
QWidget* makeWaveCanvas(QwtPlot* chart);

/** 记录本次栅格绘制的可见点数，返回简化所用的屏幕列宽（逻辑像素）。
 *  在 GUI 线程的栅格绘制期间调用，visible_samples
 * 为本次实际绘制范围内的原始点数。
 *  全量绘制、无进行中的栅格帧或点数不足时返回 0。
 */
int waveRasterBucketWidth(QWidget* canvas, qsizetype visible_samples);
