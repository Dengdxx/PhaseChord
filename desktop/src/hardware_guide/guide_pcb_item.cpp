/** @file guide_pcb_item.cpp
 *  @brief 实现 ARGB32RLE 板图解码缓存及 PCB 局部/缩略导航场景图纹理绘制。
 */

#include "hardware_guide/guide_pcb_item.hpp"

#include <QHash>
#include <QPainter>
#include <QPointer>
#include <QQuickWindow>
#include <QResource>
#include <QSGSimpleTextureNode>
#include <QTransform>
#include <algorithm>
#include <cmath>
#include <mutex>
#include <utility>

#include "hardware_guide/packed_pcb_image.hpp"

using namespace Qt::StringLiterals;

namespace {

QImage DecodeCachedPcbFace(const QString& asset, const QSize& size) {
  if (asset.isEmpty() || size.isEmpty()) {
    return {};
  }
  static std::mutex cache_mutex;
  static QHash<QString, QImage> cache;
  const QString key =
      u"%1@%2x%3"_s.arg(asset).arg(size.width()).arg(size.height());
  std::lock_guard<std::mutex> lock(cache_mutex);
  auto it = cache.constFind(key);
  if (it != cache.constEnd()) {
    return *it;
  }
  const QImage decoded =
      DecodePackedPcbImage(QResource(asset).uncompressedData(), size);
  it = cache.insert(key, decoded);
  return *it;
}

QTransform BoardTransform(const QSizeF& view, const QRectF& area,
                          double padding = 1.0) {
  if (area.width() <= 0.0 || area.height() <= 0.0 || view.width() <= 0.0 ||
      view.height() <= 0.0) {
    return {};
  }
  const double scale =
      std::min(view.width() / area.width(), view.height() / area.height()) /
      std::max(1.0, padding);
  return QTransform::fromTranslate(view.width() / 2.0, view.height() / 2.0)
      .scale(scale, scale)
      .translate(-area.center().x(), -area.center().y());
}

void DrawRegion(QPainter& painter, const QRectF& rect, bool precise) {
  const QColor border(u"#d97757"_s);
  painter.setPen(QPen(border, 1.5, precise ? Qt::SolidLine : Qt::DashLine));
  painter.setBrush(QColor(217, 119, 87, 56));
  painter.drawRect(rect);
}

void DrawProbe(QPainter& painter, const QSizeF& view, const QPointF& point,
               const QString& label, bool red) {
  const QColor ink(red ? u"#b93e36"_s : u"#29312e"_s);
  const double scale = std::clamp(view.height() / 560.0, 0.35, 0.75);
  const QPointF end =
      point + QPointF(point.x() < view.width() / 2.0 ? 104.0 : -104.0,
                      red ? -64.0 : 64.0) *
                  scale;
  const QSizeF box(200.0 * scale, 44.0 * scale);
  const double left =
      std::clamp(end.x() - box.width() / 2.0, 2.0,
                 std::max(2.0, view.width() - box.width() - 2.0));
  const double top =
      std::clamp(end.y() - (red ? box.height() : 0.0), 2.0,
                 std::max(2.0, view.height() - box.height() - 2.0));
  painter.save();
  painter.setPen(QPen(Qt::white, 13.0 * scale, Qt::SolidLine, Qt::RoundCap));
  painter.drawLine(point, end);
  painter.setPen(QPen(ink, 7.0 * scale, Qt::SolidLine, Qt::RoundCap));
  painter.drawLine(point, end);
  painter.setPen(QPen(Qt::white, 3.0 * scale));
  painter.setBrush(ink);
  painter.drawEllipse(point, 8.0 * scale, 8.0 * scale);
  const QRectF label_box(QPointF(left, top), box);
  painter.setPen(QPen(ink, 2.0 * scale));
  painter.setBrush(QColor(u"#fffefb"_s));
  painter.drawRoundedRect(label_box, 4.0 * scale, 4.0 * scale);
  QFont font = painter.font();
  font.setPixelSize(qRound(27.0 * scale));
  painter.setFont(font);
  painter.drawText(label_box, Qt::AlignCenter, label);
  painter.restore();
}

/**
 * 将场景图纹理矩形对齐到物理像素网格，避免非整数 DPR 下父布局偏移引入二次采样。
 */
QRectF SnappedLocalRect(const QPointF& scene_origin, const QSizeF& sz,
                        qreal dpr) {
  const int phys_x = qRound(scene_origin.x() * dpr);
  const int phys_y = qRound(scene_origin.y() * dpr);
  const int phys_w = qRound(sz.width() * dpr);
  const int phys_h = qRound(sz.height() * dpr);
  return QRectF(phys_x / dpr - scene_origin.x(),
                phys_y / dpr - scene_origin.y(), phys_w / dpr, phys_h / dpr);
}

/**
 * 记录存活的场景图纹理节点指针，节点随场景图销毁时自动清零，不持有项所有权。
 */
class TrackedTextureNode final : public QSGSimpleTextureNode {
 public:
  explicit TrackedTextureNode(std::shared_ptr<QSGSimpleTextureNode*> slot)
      : slot_(std::move(slot)) {
    if (slot_) *slot_ = this;
  }
  ~TrackedTextureNode() override {
    if (slot_ && *slot_ == this) *slot_ = nullptr;
  }

 private:
  std::shared_ptr<QSGSimpleTextureNode*> slot_;
};

}  // namespace

PcbBoardItem::PcbBoardItem(QQuickItem* parent) : QQuickItem(parent) {
  setFlag(ItemHasContents, true);
  connectWindow(window());
}

PcbBoardItem::~PcbBoardItem() { QObject::disconnect(before_sync_conn_); }

void PcbBoardItem::connectWindow(QQuickWindow* win) {
  QObject::disconnect(before_sync_conn_);
  if (!win) return;
  const QPointer<PcbBoardItem> self(this);
  before_sync_conn_ = QObject::connect(
      win, &QQuickWindow::beforeSynchronizing, this,
      [self] {
        if (!self) return;
        auto* node = self->live_node_ ? *self->live_node_ : nullptr;
        if (!node || self->last_canvas_size_.width() < 2.0 ||
            self->last_canvas_size_.height() < 2.0 || self->last_dpr_ <= 0.0) {
          return;
        }
        const QPointF origin = self->mapToScene(QPointF(0.0, 0.0));
        if (origin != self->last_scene_origin_) {
          self->last_scene_origin_ = origin;
          node->setRect(SnappedLocalRect(origin, self->last_canvas_size_,
                                         self->last_dpr_));
        }
      },
      Qt::DirectConnection);
}

void PcbBoardItem::itemChange(ItemChange change, const ItemChangeData& value) {
  if (change == ItemSceneChange) {
    connectWindow(value.window);
  } else if (change == ItemDevicePixelRatioHasChanged) {
    canvas_dirty_ = true;
    update();
  }
  QQuickItem::itemChange(change, value);
}

void PcbBoardItem::setFaceAsset(const QString& asset) {
  if (face_asset_ == asset) return;
  face_asset_ = asset;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbBoardItem::setFaceSize(const QSize& size) {
  if (face_size_ == size) return;
  face_size_ = size;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbBoardItem::setOverview(bool overview) {
  if (overview_ == overview) return;
  overview_ = overview;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbBoardItem::setWrongFace(bool wrong) {
  if (wrong_face_ == wrong) return;
  wrong_face_ = wrong;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbBoardItem::setHasScene(bool has_scene) {
  if (has_scene_ == has_scene) return;
  has_scene_ = has_scene;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbBoardItem::setPrecise(bool precise) {
  if (precise_ == precise) return;
  precise_ = precise;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbBoardItem::setRoi(const QRectF& roi) {
  if (roi_ == roi) return;
  roi_ = roi;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbBoardItem::setLocalView(const QRectF& view) {
  if (local_view_ == view) return;
  local_view_ = view;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbBoardItem::setPadding(double padding) {
  if (padding_ == padding) return;
  padding_ = padding;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbBoardItem::setRedPoint(const QPointF& pt) {
  if (red_point_ == pt) return;
  red_point_ = pt;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbBoardItem::setRedLabel(const QString& label) {
  if (red_label_ == label) return;
  red_label_ = label;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbBoardItem::setBlackPoint(const QPointF& pt) {
  if (black_point_ == pt) return;
  black_point_ = pt;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbBoardItem::setBlackLabel(const QString& label) {
  if (black_label_ == label) return;
  black_label_ = label;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbBoardItem::setFallbackTextColor(const QColor& color) {
  if (fallback_text_color_ == color) return;
  fallback_text_color_ = color;
  canvas_dirty_ = true;
  emit changed();
  update();
}

bool PcbBoardItem::hasImage() const {
  return !DecodeCachedPcbFace(face_asset_, face_size_).isNull();
}

QSGNode* PcbBoardItem::updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*) {
  auto* win = window();
  const QSizeF sz = size();
  if (!win || sz.width() < 2.0 || sz.height() < 2.0) {
    delete oldNode;
    return nullptr;
  }
  const qreal dpr = std::max<qreal>(1.0, win->effectiveDevicePixelRatio());
  auto* node = static_cast<TrackedTextureNode*>(oldNode);
  if (!node) {
    node = new TrackedTextureNode(live_node_);
    node->setOwnsTexture(true);
  }
  const bool need_rasterize = !oldNode || canvas_dirty_ ||
                              last_canvas_size_ != sz ||
                              !qFuzzyCompare(last_dpr_, dpr);
  if (need_rasterize) {
    QImage canvas(QSize(qRound(sz.width() * dpr), qRound(sz.height() * dpr)),
                  QImage::Format_ARGB32_Premultiplied);
    canvas.setDevicePixelRatio(dpr);
    canvas.fill(Qt::transparent);

    QPainter painter(&canvas);
    painter.setRenderHints(QPainter::Antialiasing |
                           QPainter::SmoothPixmapTransform);
    const QImage source = DecodeCachedPcbFace(face_asset_, face_size_);
    if (source.isNull()) {
      painter.setPen(fallback_text_color_);
      painter.drawText(QRectF(QPointF{}, sz), Qt::AlignCenter,
                       u"无法读取工程板图"_s);
    } else {
      const QRectF board(QPointF{}, source.size());
      const bool local = !overview_ && has_scene_ && !wrong_face_;
      const QRectF view = local ? local_view_ : board;
      const QTransform map =
          view.isEmpty()
              ? BoardTransform(sz, roi_.isEmpty() ? board : roi_, padding_)
              : BoardTransform(sz, view);
      painter.drawImage(map.mapRect(board), source);
      if (has_scene_ && !wrong_face_) {
        DrawRegion(painter, map.mapRect(roi_), precise_);
        if (precise_) {
          for (const bool red : {false, true}) {
            const QPointF at = map.map(red ? red_point_ : black_point_);
            const QString& lbl = red ? red_label_ : black_label_;
            if (local) {
              DrawProbe(painter, sz, at, lbl, red);
            } else {
              painter.setPen(QPen(Qt::white, 1.0));
              painter.setBrush(QColor(red ? u"#e44843"_s : u"#202a30"_s));
              painter.drawEllipse(at, 3.0, 3.0);
            }
          }
        }
      }
    }
    painter.end();

    node->setTexture(win->createTextureFromImage(canvas));
    canvas_dirty_ = false;
    last_canvas_size_ = sz;
    last_dpr_ = dpr;
  }
  last_scene_origin_ = mapToScene(QPointF(0.0, 0.0));
  node->setRect(SnappedLocalRect(last_scene_origin_, sz, dpr));
  return node;
}

// ============================================================================

PcbMinimapItem::PcbMinimapItem(QQuickItem* parent) : QQuickItem(parent) {
  setFlag(ItemHasContents, true);
  setAcceptedMouseButtons(Qt::LeftButton);
  setCursor(Qt::PointingHandCursor);
}

void PcbMinimapItem::itemChange(ItemChange change,
                                const ItemChangeData& value) {
  if (change == ItemDevicePixelRatioHasChanged) {
    canvas_dirty_ = true;
    update();
  }
  QQuickItem::itemChange(change, value);
}

void PcbMinimapItem::setFaceAsset(const QString& asset) {
  if (face_asset_ == asset) return;
  face_asset_ = asset;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbMinimapItem::setFaceSize(const QSize& size) {
  if (face_size_ == size) return;
  face_size_ = size;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbMinimapItem::setHasScene(bool has_scene) {
  if (has_scene_ == has_scene) return;
  has_scene_ = has_scene;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbMinimapItem::setPrecise(bool precise) {
  if (precise_ == precise) return;
  precise_ = precise;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbMinimapItem::setRoi(const QRectF& roi) {
  if (roi_ == roi) return;
  roi_ = roi;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbMinimapItem::setBorderColor(const QColor& color) {
  if (border_color_ == color) return;
  border_color_ = color;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbMinimapItem::setBackgroundColor(const QColor& color) {
  if (background_color_ == color) return;
  background_color_ = color;
  canvas_dirty_ = true;
  emit changed();
  update();
}

void PcbMinimapItem::mouseReleaseEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton &&
      boundingRect().contains(event->position())) {
    emit clicked();
    event->accept();
    return;
  }
  QQuickItem::mouseReleaseEvent(event);
}

QSGNode* PcbMinimapItem::updatePaintNode(QSGNode* oldNode,
                                         UpdatePaintNodeData*) {
  auto* win = window();
  const QSizeF sz = size();
  if (!win || sz.width() < 2.0 || sz.height() < 2.0) {
    delete oldNode;
    return nullptr;
  }
  const qreal dpr = std::max<qreal>(1.0, win->effectiveDevicePixelRatio());
  auto* node = static_cast<QSGSimpleTextureNode*>(oldNode);
  if (!node) {
    node = new QSGSimpleTextureNode;
    node->setOwnsTexture(true);
  }
  const bool need_rasterize = !oldNode || canvas_dirty_ ||
                              last_canvas_size_ != sz ||
                              !qFuzzyCompare(last_dpr_, dpr);
  if (need_rasterize) {
    QImage canvas(QSize(qRound(sz.width() * dpr), qRound(sz.height() * dpr)),
                  QImage::Format_ARGB32_Premultiplied);
    canvas.setDevicePixelRatio(dpr);
    canvas.fill(background_color_);

    QPainter painter(&canvas);
    painter.setRenderHints(QPainter::Antialiasing |
                           QPainter::SmoothPixmapTransform);
    const QImage source = DecodeCachedPcbFace(face_asset_, face_size_);
    if (!source.isNull()) {
      const QRectF board(QPointF{}, source.size());
      const QTransform map = BoardTransform(sz, board);
      painter.drawImage(map.mapRect(board), source);
      if (has_scene_) {
        DrawRegion(painter, map.mapRect(roi_), precise_);
      }
    }
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(border_color_, 1.0));
    painter.drawRect(QRectF(0.5, 0.5, sz.width() - 1.0, sz.height() - 1.0));
    painter.end();

    node->setTexture(win->createTextureFromImage(canvas));
    canvas_dirty_ = false;
    last_canvas_size_ = sz;
    last_dpr_ = dpr;
  }
  node->setRect(SnappedLocalRect(mapToScene(QPointF(0.0, 0.0)), sz, dpr));
  return node;
}
