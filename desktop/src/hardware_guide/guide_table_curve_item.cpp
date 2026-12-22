/** @file guide_table_curve_item.cpp
 *  @brief 实现 256 点校准查找表的 GPU 场景图绘制与悬停插值读数。
 */

#include "hardware_guide/guide_table_curve_item.hpp"

#include <QHoverEvent>
#include <algorithm>
#include <cmath>

#include "wave/gpu_plot_utils.hpp"

using namespace Qt::StringLiterals;

GpuTableCurveItem::GpuTableCurveItem(QQuickItem* parent) : QQuickItem(parent) {
  setFlag(ItemHasContents, true);
  setAcceptHoverEvents(true);
}

void GpuTableCurveItem::setNodes(const QVariantList& nodes) {
  if (nodes_ == nodes) return;
  nodes_ = nodes;
  hover_index_ = -1;
  emit curveChanged();
  emit hoverChanged();
  update();
}

void GpuTableCurveItem::setScale(double scale) {
  if (scale_ == scale) return;
  scale_ = scale;
  emit curveChanged();
  emit hoverChanged();
  update();
}

void GpuTableCurveItem::setFullScale(double full_scale) {
  if (full_scale_ == full_scale) return;
  full_scale_ = full_scale;
  emit curveChanged();
  emit hoverChanged();
  update();
}

void GpuTableCurveItem::setEncoder(bool encoder) {
  if (encoder_ == encoder) return;
  encoder_ = encoder;
  emit curveChanged();
  emit hoverChanged();
  update();
}

void GpuTableCurveItem::setLineColor(const QColor& color) {
  if (line_color_ == color) return;
  line_color_ = color;
  emit curveChanged();
  update();
}

void GpuTableCurveItem::setGridColor(const QColor& color) {
  if (grid_color_ == color) return;
  grid_color_ = color;
  emit curveChanged();
  update();
}

void GpuTableCurveItem::setZeroLineColor(const QColor& color) {
  if (zero_line_color_ == color) return;
  zero_line_color_ = color;
  emit curveChanged();
  update();
}

void GpuTableCurveItem::setCanvasColor(const QColor& color) {
  if (canvas_color_ == color) return;
  canvas_color_ = color;
  emit curveChanged();
  update();
}

QString GpuTableCurveItem::hoverReadout() const {
  if (nodes_.size() == 256 && hover_index_ >= 0 && hover_index_ < 256) {
    const double denom = full_scale_ > 0.0 ? full_scale_ : 32767.0;
    const double deg = hover_index_ * 360.0 / 256.0;
    const double val = scale_ * nodes_[hover_index_].toInt() / denom;
    return u"θ = %1° (#%2) · %3%4 %5"_s.arg(deg, 0, 'f', 1)
        .arg(hover_index_)
        .arg(val >= 0.0 ? u"+"_s : QString{})
        .arg(val, 0, 'f', encoder_ ? 2 : 1)
        .arg(encoder_ ? u"°"_s : u"mA"_s);
  }
  return u"机械角度 · 256 点"_s;
}

void GpuTableCurveItem::hoverMoveEvent(QHoverEvent* event) {
  const double w = width();
  if (nodes_.size() == 256 && w > 0.0) {
    const double ratio = std::clamp(event->position().x() / w, 0.0, 1.0);
    const int next = std::clamp(int(std::lround(ratio * 255.0)), 0, 255);
    if (next != hover_index_) {
      hover_index_ = next;
      emit hoverChanged();
      update();
    }
  }
  QQuickItem::hoverMoveEvent(event);
}

void GpuTableCurveItem::hoverLeaveEvent(QHoverEvent* event) {
  if (hover_index_ >= 0) {
    hover_index_ = -1;
    emit hoverChanged();
    update();
  }
  QQuickItem::hoverLeaveEvent(event);
}

QSGNode* GpuTableCurveItem::updatePaintNode(QSGNode* oldNode,
                                            UpdatePaintNodeData*) {
  const QSizeF sz = size();
  if (!window() || sz.width() < 2.0 || sz.height() < 2.0) {
    delete oldNode;
    return nullptr;
  }

  const qreal w = sz.width();
  const qreal h = sz.height();
  const qreal pad_y = 2.0;
  const qreal mid = h * 0.5;
  const qreal amp = std::max(1.0, mid - pad_y);

  wave_gpu::PlotDrawList list;
  list.canvasBackground = canvas_color_;
  list.borderColor = grid_color_;

  // 横向参考线（+1 / 0 虚线 / -1）及 45°/90° 竖向四分线
  list.gridLines.append(
      {{0.0, mid - amp}, {w, mid - amp}, grid_color_, 1.0, false});
  list.gridLines.append({{0.0, mid}, {w, mid}, zero_line_color_, 1.0, true});
  list.gridLines.append(
      {{0.0, mid + amp}, {w, mid + amp}, grid_color_, 1.0, false});
  for (int i = 1; i <= 3; ++i) {
    const qreal x = w * i / 4.0;
    list.gridLines.append({{x, 0.0}, {x, h}, grid_color_, 1.0, false});
  }

  if (nodes_.size() == 256) {
    const double denom = full_scale_ > 0.0 ? full_scale_ : 32767.0;
    QVector<QPointF> pts;
    pts.reserve(257);
    for (int i = 0; i <= 256; ++i) {
      const double y =
          mid - (scale_ == 0.0 ? 0.0 : amp * nodes_[i % 256].toInt() / denom);
      pts.append({w * i / 256.0, y});
    }

    QColor fill = line_color_;
    fill.setAlpha(24);
    list.fills.append({pts, mid, fill});
    list.polylines.append({pts, line_color_, 2.0, false});

    if (hover_index_ >= 0 && hover_index_ < 256) {
      const qreal hx = w * hover_index_ / 256.0;
      const qreal hy =
          mid -
          (scale_ == 0.0 ? 0.0 : amp * nodes_[hover_index_].toInt() / denom);
      list.markerLines.append({{hx, 0.0}, {hx, h}, line_color_, 1.0, true});
      list.dots.append({{hx, hy}, line_color_, canvas_color_, 3.5});
    }
  }

  return wave_gpu::updatePlotSceneGraphNode(window(), oldNode, sz, list);
}
