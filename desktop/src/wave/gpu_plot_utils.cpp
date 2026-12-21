/** @file gpu_plot_utils.cpp
 *  @brief 实现纯 QSGGeometryNode RHI 矢量三角网格合批绘制与软件回退渲染。
 */

#include "gpu_plot_utils.hpp"

#include <QImage>
#include <QLineF>
#include <QPainter>
#include <QPen>
#include <QPolygonF>
#include <QQuickWindow>
#include <QSGClipNode>
#include <QSGFlatColorMaterial>
#include <QSGGeometry>
#include <QSGGeometryNode>
#include <QSGRendererInterface>
#include <QSGSimpleTextureNode>
#include <QSGTexture>
#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

namespace wave_gpu {
namespace {

struct VertexBatch {
  QColor color;
  std::vector<QPointF> tris;  // 每 3 个点构成一个三角形

  void addQuad(QPointF a, QPointF b, QPointF c, QPointF d) {
    tris.push_back(a);
    tris.push_back(b);
    tris.push_back(c);
    tris.push_back(a);
    tris.push_back(c);
    tris.push_back(d);
  }

  void addRect(const QRectF& r) {
    if (r.width() <= 0.0 || r.height() <= 0.0) {
      return;
    }
    addQuad(r.topLeft(), r.topRight(), r.bottomRight(), r.bottomLeft());
  }

  void addSegment(QPointF p0, QPointF p1, qreal width) {
    const double dx = p1.x() - p0.x();
    const double dy = p1.y() - p0.y();
    const double len = std::hypot(dx, dy);
    const double half = std::max(0.5, width * 0.5);
    if (len < 1e-4) {
      addRect({p0.x() - half, p0.y() - half, half * 2.0, half * 2.0});
      return;
    }
    const double nx = -dy / len * half;
    const double ny = dx / len * half;
    addQuad({p0.x() + nx, p0.y() + ny}, {p1.x() + nx, p1.y() + ny},
            {p1.x() - nx, p1.y() - ny}, {p0.x() - nx, p0.y() - ny});
  }

  void addPolylineSolid(const QVector<QPointF>& pts, qreal width) {
    for (qsizetype i = 0; i + 1 < pts.size(); ++i) {
      addSegment(pts[i], pts[i + 1], width);
    }
  }

  void addPolylineDashed(const QVector<QPointF>& pts, qreal width) {
    const double dash_len = std::max(4.0, width * 5.0);
    const double gap_len = std::max(3.0, width * 3.0);
    const double period = dash_len + gap_len;
    double phase = 0.0;
    for (qsizetype i = 0; i + 1 < pts.size(); ++i) {
      const QPointF p0 = pts[i];
      const QPointF p1 = pts[i + 1];
      const double dx = p1.x() - p0.x();
      const double dy = p1.y() - p0.y();
      const double len = std::hypot(dx, dy);
      if (len < 1e-4) {
        continue;
      }
      double pos = 0.0;
      while (pos < len) {
        const bool drawing = phase < dash_len;
        const double step = std::min(
            len - pos, drawing ? (dash_len - phase) : (period - phase));
        if (drawing && step > 0.2) {
          const double t0 = pos / len;
          const double t1 = (pos + step) / len;
          addSegment({p0.x() + dx * t0, p0.y() + dy * t0},
                     {p0.x() + dx * t1, p0.y() + dy * t1}, width);
        }
        pos += step;
        phase = std::fmod(phase + step, period);
        if (std::abs(phase) < 1e-6 || period - phase < 1e-6) {
          phase = 0.0;
        }
      }
    }
  }

  void addCircle(QPointF c, qreal r) {
    constexpr int kSides = 12;
    constexpr double kTwoPi = 6.283185307179586;
    QPointF prev(c.x() + r, c.y());
    for (int s = 1; s <= kSides; ++s) {
      const double a = kTwoPi * s / kSides;
      const QPointF next(c.x() + std::cos(a) * r, c.y() + std::sin(a) * r);
      tris.push_back(c);
      tris.push_back(prev);
      tris.push_back(next);
      prev = next;
    }
  }
};

using BatchVector = std::vector<VertexBatch>;

VertexBatch& findOrCreateBatch(BatchVector& batches, const QColor& color) {
  for (auto& b : batches) {
    if (b.color == color) {
      return b;
    }
  }
  batches.push_back({color, {}});
  return batches.back();
}

void updateBatchNode(QSGGeometryNode* node, const VertexBatch& batch) {
  const int count = static_cast<int>(batch.tris.size());
  auto* geom = node->geometry();
  if (geom->vertexCount() != count) {
    geom->allocate(count);
  }
  auto* pts = geom->vertexDataAsPoint2D();
  for (int i = 0; i < count; ++i) {
    pts[i].set(static_cast<float>(batch.tris[static_cast<size_t>(i)].x()),
               static_cast<float>(batch.tris[static_cast<size_t>(i)].y()));
  }
  node->markDirty(QSGNode::DirtyGeometry);

  auto* mat = static_cast<QSGFlatColorMaterial*>(node->material());
  if (mat->color() != batch.color) {
    mat->setColor(batch.color);
    node->markDirty(QSGNode::DirtyMaterial);
  }
}

QSGGeometryNode* makeBatchNode(const VertexBatch& batch) {
  auto* node = new QSGGeometryNode;
  auto* geom = new QSGGeometry(QSGGeometry::defaultAttributes_Point2D(),
                               static_cast<int>(batch.tris.size()));
  geom->setDrawingMode(QSGGeometry::DrawTriangles);
  node->setGeometry(geom);
  node->setFlag(QSGNode::OwnsGeometry);

  auto* mat = new QSGFlatColorMaterial;
  mat->setColor(batch.color);
  node->setMaterial(mat);
  node->setFlag(QSGNode::OwnsMaterial);
  updateBatchNode(node, batch);
  return node;
}

class RhiPlotRoot final : public QSGClipNode {
 public:
  RhiPlotRoot() { setIsRectangular(true); }
};

class SoftwarePlotNode final : public QSGSimpleTextureNode {
 public:
  QImage buffer;
};

void DrawRasterPolyline(QPainter& painter, const QVector<QPointF>& pixels) {
  // 分批控制边数与走线总长，避免大量竖边一次进入 Qt 光栅描边触发二次方退化。
  constexpr qsizetype kBatchEdges = 16;
  constexpr double kBatchPixels = 1024.0;
  auto pen = painter.pen();
  const auto pattern = pen.dashPattern();
  const double period =
      pen.style() == Qt::SolidLine
          ? 0.0
          : std::accumulate(pattern.cbegin(), pattern.cend(), 0.0);
  double phase = pen.dashOffset();
  for (qsizetype begin = 0; begin + 1 < pixels.size();) {
    const auto end_limit = std::min(begin + kBatchEdges, pixels.size() - 1);
    auto end = begin;
    double budget_used = 0.0;
    double distance = 0.0;
    while (end < end_limit && budget_used < kBatchPixels) {
      const auto delta = pixels[end + 1] - pixels[end];
      budget_used += std::abs(delta.x()) + std::abs(delta.y());
      if (period > 0.0) {
        distance += std::hypot(delta.x(), delta.y());
      }
      ++end;
    }
    painter.drawPolyline(pixels.constData() + begin,
                         static_cast<int>(end - begin + 1));
    if (period > 0.0 && end + 1 < pixels.size()) {
      phase = std::fmod(phase + distance / std::max(0.5, pen.widthF()), period);
      pen.setDashOffset(phase);
      painter.setPen(pen);
    }
    begin = end;
  }
}

void DrawDenseSolidRaster(QPainter& painter, const QVector<QPointF>& pixels) {
  // 同一像素列的多条竖直折线覆盖同一包络区间，合并相邻等高包络为实心矩形。
  const auto pen = painter.pen();
  const auto brush = painter.brush();
  const double width = pen.widthF();
  const double half = width * 0.5;
  QVector<QRectF> spans;
  QVector<QLineF> joins;
  bool previous_span = false;
  for (qsizetype first = 0; first < pixels.size();) {
    const QPointF start = pixels[first];
    double top = start.y();
    double bottom = start.y();
    qsizetype last = first;
    while (last + 1 < pixels.size() && pixels[last + 1].x() == start.x()) {
      const double value = pixels[++last].y();
      top = std::min(top, value);
      bottom = std::max(bottom, value);
    }
    const double snapped_top = std::floor(top + 0.5);
    const double snapped_bottom = std::floor(bottom + 0.5);
    const QRectF span(start.x() - half, snapped_top - half, width,
                      snapped_bottom - snapped_top + width);
    const bool has_span = last > first;
    const bool merge = has_span && previous_span &&
                       spans.last().top() == span.top() &&
                       spans.last().bottom() == span.bottom() &&
                       spans.last().right() >= span.left();
    if (merge) {
      spans.last().setRight(span.right());
    } else {
      if (has_span) {
        spans.append(span);
      }
      if (first > 0) {
        joins.append(QLineF(pixels[first - 1], start));
      }
    }
    previous_span = has_span;
    first = last + 1;
  }
  painter.setPen(Qt::NoPen);
  painter.setBrush(pen.brush());
  painter.drawRects(spans);
  painter.setBrush(brush);
  painter.setPen(pen);
  painter.drawLines(joins);
}

QSGNode* renderWithSoftware(QQuickWindow* window, QSGNode* old_node,
                            const QSizeF& size, const PlotDrawList& list) {
  auto* tex_node = dynamic_cast<SoftwarePlotNode*>(old_node);
  if (!tex_node) {
    delete old_node;
    tex_node = new SoftwarePlotNode;
    tex_node->setOwnsTexture(true);
  }
  const qreal dpr = std::max<qreal>(1.0, window->effectiveDevicePixelRatio());
  const QSize px_size(qRound(size.width() * dpr), qRound(size.height() * dpr));
  if (tex_node->buffer.size() != px_size ||
      tex_node->buffer.format() != QImage::Format_ARGB32_Premultiplied) {
    tex_node->buffer = QImage(px_size, QImage::Format_ARGB32_Premultiplied);
  }
  QImage& img = tex_node->buffer;
  img.setDevicePixelRatio(dpr);
  img.fill(list.canvasBackground.isValid() ? list.canvasBackground : Qt::white);

  QPainter painter(&img);
  painter.setRenderHint(QPainter::Antialiasing, true);

  for (const auto& g : list.gridLines) {
    QPen pen(g.color, g.width);
    if (g.dashed) {
      pen.setStyle(Qt::DashLine);
    }
    painter.setPen(pen);
    painter.drawLine(g.p0, g.p1);
  }
  for (const auto& fill : list.fills) {
    if (fill.vertices.size() < 2) {
      continue;
    }
    QPolygonF poly = fill.vertices;
    poly.append({fill.vertices.last().x(), fill.baselineY});
    poly.append({fill.vertices.first().x(), fill.baselineY});
    painter.setPen(Qt::NoPen);
    painter.setBrush(fill.color);
    painter.drawPolygon(poly);
  }
  for (const auto& r : list.rects) {
    painter.setPen(Qt::NoPen);
    painter.setBrush(r.color);
    painter.drawRect(r.rect);
  }
  for (const auto& pl : list.polylines) {
    if (pl.points.size() < 2) {
      continue;
    }
    QPen pen(pl.color, pl.width);
    if (pl.dashed) {
      pen.setStyle(Qt::CustomDashLine);
      pen.setDashPattern({5.0, 3.0});
    }
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    double vertical_travel = 0.0;
    for (qsizetype i = 1; i < pl.points.size(); ++i) {
      vertical_travel += std::abs(pl.points[i].y() - pl.points[i - 1].y());
    }
    const bool heavy_stroke = vertical_travel > 32.0 * size.width();
    if (heavy_stroke) {
      painter.setRenderHint(QPainter::Antialiasing, false);
    }
    if (heavy_stroke && !pl.dashed && pl.color.alpha() == 255) {
      DrawDenseSolidRaster(painter, pl.points);
    } else {
      DrawRasterPolyline(painter, pl.points);
    }
    if (heavy_stroke) {
      painter.setRenderHint(QPainter::Antialiasing, true);
    }
  }
  for (const auto& ml : list.markerLines) {
    QPen pen(ml.color, ml.width);
    if (ml.dashed) {
      pen.setStyle(Qt::DashLine);
    }
    painter.setPen(pen);
    painter.drawLine(ml.p0, ml.p1);
  }
  for (const auto& dot : list.dots) {
    painter.setPen(dot.border.isValid() && dot.border.alpha() > 0
                       ? QPen(dot.border, 1.2)
                       : Qt::NoPen);
    painter.setBrush(dot.fill);
    painter.drawEllipse(dot.center, dot.radius, dot.radius);
  }
  if (list.borderColor.isValid() && list.borderColor.alpha() > 0) {
    painter.setPen(QPen(list.borderColor, 1.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(QRectF(0.5, 0.5, size.width() - 1.0, size.height() - 1.0));
  }
  painter.end();

  tex_node->setTexture(window->createTextureFromImage(img));
  tex_node->setRect(0, 0, size.width(), size.height());
  return tex_node;
}

}  // namespace

QSGNode* updatePlotSceneGraphNode(QQuickWindow* window, QSGNode* old_node,
                                  const QSizeF& size,
                                  const PlotDrawList& list) {
  if (!window || size.width() < 2.0 || size.height() < 2.0) {
    delete old_node;
    return nullptr;
  }

  const auto* ri = window->rendererInterface();
  if (ri && ri->graphicsApi() == QSGRendererInterface::Software) {
    return renderWithSoftware(window, old_node, size, list);
  }

  auto* root = dynamic_cast<RhiPlotRoot*>(old_node);
  if (!root) {
    delete old_node;
    root = new RhiPlotRoot;
  }
  root->setClipRect(QRectF(0, 0, size.width(), size.height()));

  BatchVector batches;
  if (list.canvasBackground.isValid() && list.canvasBackground.alpha() > 0) {
    findOrCreateBatch(batches, list.canvasBackground)
        .addRect({0.0, 0.0, size.width(), size.height()});
  }
  for (const auto& g : list.gridLines) {
    auto& b = findOrCreateBatch(batches, g.color);
    if (g.dashed) {
      b.addPolylineDashed({g.p0, g.p1}, g.width);
    } else {
      b.addSegment(g.p0, g.p1, g.width);
    }
  }
  for (const auto& fill : list.fills) {
    if (fill.vertices.size() < 2) {
      continue;
    }
    auto& b = findOrCreateBatch(batches, fill.color);
    for (qsizetype i = 0; i + 1 < fill.vertices.size(); ++i) {
      const QPointF& p0 = fill.vertices[i];
      const QPointF& p1 = fill.vertices[i + 1];
      b.addQuad(p0, p1, {p1.x(), fill.baselineY}, {p0.x(), fill.baselineY});
    }
  }
  for (const auto& r : list.rects) {
    findOrCreateBatch(batches, r.color).addRect(r.rect);
  }
  for (const auto& pl : list.polylines) {
    if (pl.points.size() < 2) {
      continue;
    }
    auto& b = findOrCreateBatch(batches, pl.color);
    if (pl.dashed) {
      b.addPolylineDashed(pl.points, pl.width);
    } else {
      b.addPolylineSolid(pl.points, pl.width);
    }
  }
  for (const auto& ml : list.markerLines) {
    auto& b = findOrCreateBatch(batches, ml.color);
    if (ml.dashed) {
      b.addPolylineDashed({ml.p0, ml.p1}, ml.width);
    } else {
      b.addSegment(ml.p0, ml.p1, ml.width);
    }
  }
  for (const auto& dot : list.dots) {
    if (dot.border.isValid() && dot.border.alpha() > 0) {
      findOrCreateBatch(batches, dot.border)
          .addCircle(dot.center, dot.radius + 1.0);
    }
    findOrCreateBatch(batches, dot.fill).addCircle(dot.center, dot.radius);
  }
  if (list.borderColor.isValid() && list.borderColor.alpha() > 0) {
    auto& b = findOrCreateBatch(batches, list.borderColor);
    const qreal w = size.width();
    const qreal h = size.height();
    b.addRect({0.0, 0.0, w, 1.0});
    b.addRect({0.0, h - 1.0, w, 1.0});
    b.addRect({0.0, 0.0, 1.0, h});
    b.addRect({w - 1.0, 0.0, 1.0, h});
  }

  QSGNode* cursor = root->firstChild();
  for (const auto& batch : batches) {
    if (batch.tris.empty()) {
      continue;
    }
    if (cursor) {
      updateBatchNode(static_cast<QSGGeometryNode*>(cursor), batch);
      cursor = cursor->nextSibling();
    } else {
      root->appendChildNode(makeBatchNode(batch));
    }
  }
  while (cursor) {
    QSGNode* next = cursor->nextSibling();
    root->removeChildNode(cursor);
    delete cursor;
    cursor = next;
  }
  return root;
}

}  // namespace wave_gpu
