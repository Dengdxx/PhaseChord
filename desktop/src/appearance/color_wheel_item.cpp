/** @file color_wheel_item.cpp
 *  @brief 实现 Qt Quick 色轮盘面渲染、手柄布局与交互逻辑。
 */

#include "color_wheel_item.hpp"

#include <QFont>
#include <QGuiApplication>
#include <QLineF>
#include <QPainter>
#include <QPainterPath>
#include <QQuickWindow>
#include <QSGSimpleTextureNode>
#include <QSGTexture>
#include <QStyleHints>
#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

namespace {

constexpr qreal kHandleRadius = 9.0;
constexpr qreal kHandleMargin = 13.0;
constexpr qreal kFullTurn = 6.283185307179586;

float WrapHue(float hue) { return hue - std::floor(hue); }

QPointF Direction(qreal turns) {
  return {std::cos(turns * kFullTurn), -std::sin(turns * kFullTurn)};
}

QColor InkOn(const QColor& color) {
  const auto linear = [](double c) {
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
  };
  const double luminance = 0.2126 * linear(color.redF()) +
                           0.7152 * linear(color.greenF()) +
                           0.0722 * linear(color.blueF());
  return luminance > 0.179 ? Qt::black : Qt::white;
}

QColor FromHsv(float hue, float saturation, float value) {
  return QColor::fromRgb(QColor::fromHsvF(hue, saturation, value).rgb());
}

}  // namespace

ColorWheelItem::ColorWheelItem(QQuickItem* parent) : QQuickItem(parent) {
  setFlag(ItemHasContents, true);
  setAcceptedMouseButtons(Qt::LeftButton);
  setActiveFocusOnTab(true);
  setCursor(Qt::CrossCursor);
  colors_.fill(Qt::white);
}

QVariantList ColorWheelItem::colors() const {
  QVariantList out;
  for (const auto& c : colors_) {
    out.append(c);
  }
  return out;
}

void ColorWheelItem::setColors(const QVariantList& colors) {
  if (colors.size() < kColorCount) {
    return;
  }
  bool changed = false;
  for (int i = 0; i < kColorCount; ++i) {
    const QColor next = colors[i].value<QColor>().toRgb();
    if (next.isValid() && next != colors_[i]) {
      readColorToHsv(i, next);
      changed = true;
    }
  }
  if (changed) {
    wheel_dirty_ = true;
    emit colorsPropertyChanged();
    update();
  }
}

void ColorWheelItem::setActiveIndex(int index) {
  if (index < 0 || index >= kColorCount || active_ == index) {
    return;
  }
  active_ = index;
  wheel_dirty_ = true;
  emit activeIndexChanged();
  update();
}

void ColorWheelItem::setLinkedHues(bool linked) {
  if (linked_hues_ == linked) {
    return;
  }
  linked_hues_ = linked;
  wheel_dirty_ = true;
  emit appearancePropsChanged();
  update();
}

void ColorWheelItem::setHueAnchor(int index) {
  if (hue_anchor_ == index) {
    return;
  }
  hue_anchor_ = index;
  wheel_dirty_ = true;
  emit appearancePropsChanged();
  update();
}

void ColorWheelItem::setBorderColor(const QColor& color) {
  if (border_color_ == color) {
    return;
  }
  border_color_ = color;
  wheel_dirty_ = true;
  emit appearancePropsChanged();
  update();
}

void ColorWheelItem::setFocusColor(const QColor& color) {
  if (focus_color_ == color) {
    return;
  }
  focus_color_ = color;
  wheel_dirty_ = true;
  emit appearancePropsChanged();
  update();
}

void ColorWheelItem::itemChange(ItemChange change,
                                const ItemChangeData& value) {
  if (change == ItemDevicePixelRatioHasChanged) {
    wheel_dirty_ = true;
    update();
  }
  QQuickItem::itemChange(change, value);
}

QPointF ColorWheelItem::centerPoint() const {
  return {width() / 2.0, height() / 2.0};
}

qreal ColorWheelItem::wheelRadius() const {
  return std::max(16.0, std::min(width(), height()) / 2.0 - kHandleMargin);
}

ColorWheelItem::WheelMode ColorWheelItem::modeForActiveColor() const {
  if (hue_anchor_ >= 0 && active_ == hue_anchor_) {
    return WheelMode::Anchored;
  }
  return linked_hues_ ? WheelMode::Linked : WheelMode::Independent;
}

void ColorWheelItem::readColorToHsv(int index, const QColor& color) {
  const auto normalized = color.toRgb();
  colors_[index] = normalized;
  float h = 0.0f;
  float s = 0.0f;
  float v = 0.0f;
  normalized.getHsvF(&h, &s, &v);
  // 黑白灰退化时保留上一次色相角度，避免拖入灰阶后跳回 0°。
  hsv_[index] = {h >= 0.0f ? h : hsv_[index].hue, std::max(0.0f, s),
                 std::max(0.0f, v)};
}

std::array<ColorWheelItem::Handle, ColorWheelItem::kColorCount>
ColorWheelItem::computeHandles() const {
  std::array<Handle, kColorCount> handles;
  std::array<bool, kColorCount> placed{};
  const QRectF bounds(kHandleMargin, kHandleMargin,
                      std::max(1.0, width() - 2 * kHandleMargin),
                      std::max(1.0, height() - 2 * kHandleMargin));
  const auto fits = [&bounds, &placed, &handles](const QPointF& pt) {
    if (!bounds.contains(pt)) {
      return false;
    }
    for (int i = 0; i < kColorCount; ++i) {
      if (placed[i] &&
          QLineF(pt, handles[i].center).length() < 2 * kHandleMargin) {
        return false;
      }
    }
    return true;
  };
  const QPointF center = centerPoint();
  const qreal radius = wheelRadius();
  for (int i = 0; i < kColorCount; ++i) {
    const auto& hsv = hsv_[i];
    const QPointF pt = center + Direction(hsv.hue) * (hsv.saturation * radius);
    handles[i] = {pt, pt};
  }
  if (dragging_) {
    auto& active = handles[active_];
    const QPointF pt = active.anchor + handle_offset_;
    active.center = {std::clamp(pt.x(), bounds.left(), bounds.right()),
                     std::clamp(pt.y(), bounds.top(), bounds.bottom())};
    placed[active_] = true;
  }
  for (int i = 0; i < kColorCount; ++i) {
    if (placed[i]) {
      continue;
    }
    auto& handle = handles[i];
    for (int ring = 1; ring <= 3 && !fits(handle.center); ++ring) {
      for (int dir = 0; dir < 8; ++dir) {
        const QPointF off =
            Direction((2 * i + dir) / 8.0) * (2 * kHandleMargin * ring);
        const QPointF candidate = handle.anchor + off;
        if (fits(candidate)) {
          handle.center = candidate;
          break;
        }
      }
    }
    placed[i] = true;
  }
  return handles;
}

void ColorWheelItem::mousePressEvent(QMouseEvent* event) {
  if (event->button() != Qt::LeftButton) {
    QQuickItem::mousePressEvent(event);
    return;
  }
  forceActiveFocus(Qt::MouseFocusReason);
  const QPointF position = event->position();
  const auto handles = computeHandles();
  int hit = -1;
  qreal best_dist = kHandleRadius + 3.0;
  for (int i = 0; i < kColorCount; ++i) {
    const qreal d = QLineF(position, handles[i].center).length();
    if (d < best_dist) {
      hit = i;
      best_dist = d;
    }
  }
  if (hit < 0 && QLineF(centerPoint(), position).length() > wheelRadius()) {
    event->ignore();
    return;
  }
  pressed_ = true;
  press_position_ = position;
  dragging_ = hit < 0;
  if (hit >= 0) {
    drag_offset_ = position - handles[hit].anchor;
    handle_offset_ = handles[hit].center - handles[hit].anchor;
    if (hit != active_) {
      setActiveIndex(hit);
    }
  } else {
    drag_offset_ = {};
    handle_offset_ = {};
  }
  // 拖动期间沿用按下时的模式，避免规则退回自定义后突然带动其余角色。
  gesture_mode_ = modeForActiveColor();
  if (hit < 0) {
    setPoint(position);
  }
  event->accept();
}

void ColorWheelItem::mouseMoveEvent(QMouseEvent* event) {
  if (!pressed_ || !event->buttons().testFlag(Qt::LeftButton)) {
    QQuickItem::mouseMoveEvent(event);
    return;
  }
  const int start_dist = QGuiApplication::styleHints()->startDragDistance();
  if (dragging_ ||
      (event->position() - press_position_).manhattanLength() >= start_dist) {
    dragging_ = true;
    setPoint(event->position() - drag_offset_);
  }
  event->accept();
}

void ColorWheelItem::mouseReleaseEvent(QMouseEvent* event) {
  if (!pressed_ || event->button() != Qt::LeftButton) {
    QQuickItem::mouseReleaseEvent(event);
    return;
  }
  if (dragging_) {
    setPoint(event->position() - drag_offset_);
  }
  pressed_ = false;
  dragging_ = false;
  wheel_dirty_ = true;
  update();
  event->accept();
}

void ColorWheelItem::keyPressEvent(QKeyEvent* event) {
  auto [hue, saturation, value] = hsv_[active_];
  const bool fast = event->modifiers().testFlag(Qt::ShiftModifier);
  const float hue_step = (fast ? 15.0f : 1.0f) / 360.0f;
  const float sat_step = fast ? 0.1f : 0.01f;
  switch (event->key()) {
    case Qt::Key_Left:
      hue -= hue_step;
      break;
    case Qt::Key_Right:
      hue += hue_step;
      break;
    case Qt::Key_Down:
      saturation -= sat_step;
      break;
    case Qt::Key_Up:
      saturation += sat_step;
      break;
    default:
      QQuickItem::keyPressEvent(event);
      return;
  }
  applyPosition(hue, saturation, modeForActiveColor());
  event->accept();
}

void ColorWheelItem::setPoint(const QPointF& point) {
  const QPointF offset = point - centerPoint();
  const double distance = std::hypot(offset.x(), offset.y());
  const float hue =
      distance > 0.0
          ? static_cast<float>(std::atan2(-offset.y(), offset.x()) / kFullTurn)
          : hsv_[active_].hue;
  applyPosition(hue, static_cast<float>(distance / wheelRadius()),
                gesture_mode_);
}

void ColorWheelItem::applyPosition(float hue, float saturation,
                                   WheelMode mode) {
  const float wrapped_hue = WrapHue(hue);
  const float clamped_sat = std::clamp(saturation, 0.0f, 1.0f);
  const float delta = wrapped_hue - hsv_[active_].hue;

  if (mode == WheelMode::Independent) {
    hsv_[active_].hue = wrapped_hue;
    hsv_[active_].saturation = clamped_sat;
    colors_[active_] = FromHsv(wrapped_hue, clamped_sat, hsv_[active_].value);
  } else {
    if (mode == WheelMode::Linked) {
      hsv_[active_].saturation = clamped_sat;
    }
    for (int i = 0; i < kColorCount; ++i) {
      hsv_[i].hue = WrapHue(hsv_[i].hue + delta);
      colors_[i] = FromHsv(hsv_[i].hue, hsv_[i].saturation, hsv_[i].value);
    }
  }
  wheel_dirty_ = true;
  emit colorsPropertyChanged();
  emit colorsEdited(colors(), mode == WheelMode::Anchored);
  update();
}

QSGNode* ColorWheelItem::updatePaintNode(QSGNode* oldNode,
                                         UpdatePaintNodeData*) {
  auto* win = window();
  const QSizeF sz = size();
  if (!win || sz.width() < 2.0 || sz.height() < 2.0) {
    delete oldNode;
    return nullptr;
  }
  const qreal dpr = std::max<qreal>(1.0, win->effectiveDevicePixelRatio());
  const bool has_focus = hasActiveFocus();
  auto* node = static_cast<QSGSimpleTextureNode*>(oldNode);
  if (node && !wheel_dirty_ && last_paint_size_ == sz &&
      qFuzzyCompare(last_paint_dpr_, dpr) && last_paint_focus_ == has_focus) {
    return node;
  }
  const QSize px_size(qRound(sz.width() * dpr), qRound(sz.height() * dpr));
  const QPointF center = centerPoint();
  const qreal radius = wheelRadius();

  if (disc_cache_.isNull() || disc_size_ != sz ||
      !qFuzzyCompare(disc_dpr_, dpr) || disc_border_ != border_color_) {
    disc_size_ = sz;
    disc_dpr_ = dpr;
    disc_border_ = border_color_;
    disc_cache_ = QImage(px_size, QImage::Format_ARGB32_Premultiplied);
    disc_cache_.setDevicePixelRatio(dpr);
    disc_cache_.fill(Qt::transparent);
    QPainter cp(&disc_cache_);
    cp.setRenderHint(QPainter::Antialiasing);
    QConicalGradient hues(center, 0);
    for (int s = 0; s < 6; ++s) {
      hues.setColorAt(s / 6.0, QColor::fromHsv(s * 60, 255, 255));
    }
    hues.setColorAt(1.0, Qt::red);
    cp.setPen(Qt::NoPen);
    cp.setBrush(hues);
    cp.drawEllipse(center, radius, radius);

    QRadialGradient sat(center, radius);
    sat.setColorAt(0.0, Qt::white);
    sat.setColorAt(1.0, QColor(255, 255, 255, 0));
    cp.setBrush(sat);
    cp.setPen(QPen(border_color_, 1.0));
    cp.drawEllipse(center, radius, radius);
  }

  QImage frame = disc_cache_;
  {
    QPainter painter(&frame);
    painter.setRenderHint(QPainter::Antialiasing);
    if (hasActiveFocus()) {
      painter.setBrush(Qt::NoBrush);
      painter.setPen(QPen(focus_color_, 1.5));
      painter.drawEllipse(center, radius + 3.0, radius + 3.0);
    }

    const auto handles = computeHandles();
    if (hue_anchor_ >= 0 || linked_hues_) {
      QPainterPath spokes;
      for (const auto& h : handles) {
        spokes.moveTo(center);
        spokes.lineTo(h.anchor);
      }
      painter.strokePath(spokes, QPen(QColor(26, 23, 28, 164), 2.75,
                                      Qt::SolidLine, Qt::RoundCap));
      painter.strokePath(spokes,
                         QPen(Qt::white, 1.25, Qt::SolidLine, Qt::RoundCap));
    }
    for (const auto& h : handles) {
      if (QLineF(h.anchor, h.center).length() < 1.0) {
        continue;
      }
      painter.setPen(QPen(Qt::black, 2.0));
      painter.drawLine(h.anchor, h.center);
      painter.setPen(QPen(Qt::white, 1.0));
      painter.drawLine(h.anchor, h.center);
      painter.setBrush(Qt::black);
      painter.drawEllipse(h.anchor, 2.0, 2.0);
    }

    QFont digits;
    digits.setPixelSize(11);
    digits.setWeight(QFont::DemiBold);
    painter.setFont(digits);
    for (int i = 0; i < kColorCount; ++i) {
      const QPointF pt = handles[i].center;
      const QColor c = colors_[i];
      painter.setBrush(Qt::NoBrush);
      if (i == active_) {
        painter.setPen(QPen(focus_color_, 2.0));
        painter.drawEllipse(pt, kHandleRadius + 3.0, kHandleRadius + 3.0);
      }
      painter.setPen(QPen(Qt::black, 2.5));
      painter.drawEllipse(pt, kHandleRadius, kHandleRadius);
      painter.setBrush(c);
      painter.setPen(QPen(Qt::white, 1.2));
      painter.drawEllipse(pt, kHandleRadius, kHandleRadius);
      painter.setPen(InkOn(c));
      const QRectF num(pt - QPointF(kHandleRadius, kHandleRadius),
                       QSizeF(2 * kHandleRadius, 2 * kHandleRadius));
      painter.drawText(num, Qt::AlignCenter, QString::number(i + 1));
    }
  }

  if (!node) {
    node = new QSGSimpleTextureNode;
    node->setOwnsTexture(true);
  }
  node->setTexture(win->createTextureFromImage(frame));
  node->setRect(0, 0, sz.width(), sz.height());
  wheel_dirty_ = false;
  last_paint_size_ = sz;
  last_paint_dpr_ = dpr;
  last_paint_focus_ = has_focus;
  return node;
}
