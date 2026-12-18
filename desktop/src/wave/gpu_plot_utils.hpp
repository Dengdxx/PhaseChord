/** @file gpu_plot_utils.hpp
 *  @brief 通用 Qt Quick RHI 场景图与软件回退波形图元绘制接口。
 */

#pragma once

#include <QColor>
#include <QPointF>
#include <QRectF>
#include <QSizeF>
#include <QVector>

class QQuickWindow;
class QSGNode;

namespace wave_gpu {

/** 像素坐标系下的通用波形绘制列表，由各 QQuickItem 控制节点生成并提交给
 * RHI/软件后端。 */
struct PlotDrawList {
  struct LineSegment {
    QPointF p0;
    QPointF p1;
    QColor color;
    qreal width = 1.0;
    bool dashed = false;
  };
  struct Polyline {
    QVector<QPointF> points;  // 像素坐标，须含有限 X/Y
    QColor color;
    qreal width = 1.5;
    bool dashed = false;
  };
  struct FilledRect {
    QRectF rect;
    QColor color;
  };
  struct FilledPolygon {
    QVector<QPointF> vertices;  // 多边形外框顶点（自动以底座或底边三角形化）
    double baselineY = 0.0;
    QColor color;
  };
  struct Dot {
    QPointF center;
    QColor fill;
    QColor border;
    qreal radius = 3.0;
  };

  QColor canvasBackground;
  QColor borderColor;
  QVector<LineSegment> gridLines;
  QVector<FilledPolygon> fills;
  QVector<FilledRect> rects;
  QVector<Polyline> polylines;
  QVector<LineSegment> markerLines;
  QVector<Dot> dots;
};

/** 更新或创建 Qt Quick 场景图节点以渲染 PlotDrawList。
 *  - 在 D3D11/D3D12/Vulkan/OpenGL/Metal 等 RHI 后端直接生成 QSGGeometryNode
 * 三角网格；
 *  - 在 QSGRendererInterface::Software（无头离屏回归）下以高 DPI QPainter
 * 渲染至纹理节点。
 */
QSGNode* updatePlotSceneGraphNode(QQuickWindow* window, QSGNode* old_node,
                                  const QSizeF& size, const PlotDrawList& list);

}  // namespace wave_gpu
