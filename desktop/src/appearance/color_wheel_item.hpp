/** @file color_wheel_item.hpp
 *  @brief 基于 Qt Quick 场景图的四色色轮选择控件。
 */

#pragma once

#include <QtQml/qqmlregistration.h>

#include <QColor>
#include <QImage>
#include <QPointF>
#include <QQuickItem>
#include <QVariantList>
#include <array>

/** @brief 渲染四通道配色色轮并处理色点碰撞错位、联动旋转与键盘微调。 */
class ColorWheelItem : public QQuickItem {
  Q_OBJECT
  QML_ELEMENT
  Q_PROPERTY(QVariantList colors READ colors WRITE setColors NOTIFY
                 colorsPropertyChanged)
  Q_PROPERTY(int activeIndex READ activeIndex WRITE setActiveIndex NOTIFY
                 activeIndexChanged)
  Q_PROPERTY(bool linkedHues READ linkedHues WRITE setLinkedHues NOTIFY
                 appearancePropsChanged)
  Q_PROPERTY(int hueAnchor READ hueAnchor WRITE setHueAnchor NOTIFY
                 appearancePropsChanged)
  Q_PROPERTY(QColor borderColor READ borderColor WRITE setBorderColor NOTIFY
                 appearancePropsChanged)
  Q_PROPERTY(QColor focusColor READ focusColor WRITE setFocusColor NOTIFY
                 appearancePropsChanged)

 public:
  static constexpr int kColorCount = 4;

  explicit ColorWheelItem(QQuickItem* parent = nullptr);

  QVariantList colors() const;
  void setColors(const QVariantList& colors);

  int activeIndex() const { return active_; }
  void setActiveIndex(int index);

  bool linkedHues() const { return linked_hues_; }
  void setLinkedHues(bool linked);

  int hueAnchor() const { return hue_anchor_; }
  void setHueAnchor(int index);

  QColor borderColor() const { return border_color_; }
  void setBorderColor(const QColor& color);

  QColor focusColor() const { return focus_color_; }
  void setFocusColor(const QColor& color);

 signals:
  void colorsPropertyChanged();
  void colorsEdited(const QVariantList& colors, bool harmonyRotation);
  void activeIndexChanged();
  void appearancePropsChanged();

 protected:
  QSGNode* updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*) override;
  void itemChange(ItemChange change, const ItemChangeData& value) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;

 private:
  struct HsvColor {
    float hue = 0.0f;
    float saturation = 0.0f;
    float value = 1.0f;
  };
  struct Handle {
    QPointF anchor;
    QPointF center;
  };
  enum class WheelMode { Independent, Linked, Anchored };

  QPointF centerPoint() const;
  qreal wheelRadius() const;
  WheelMode modeForActiveColor() const;
  std::array<Handle, kColorCount> computeHandles() const;
  void setPoint(const QPointF& point);
  void applyPosition(float hue, float saturation, WheelMode mode);
  void readColorToHsv(int index, const QColor& color);

  std::array<QColor, kColorCount> colors_{};
  std::array<HsvColor, kColorCount> hsv_{};
  int active_ = 3;
  bool linked_hues_ = false;
  int hue_anchor_ = -1;
  QColor border_color_{QStringLiteral("#c9c6b9")};
  QColor focus_color_{QStringLiteral("#d97757")};

  WheelMode gesture_mode_ = WheelMode::Independent;
  bool pressed_ = false;
  bool dragging_ = false;
  QPointF press_position_;
  QPointF drag_offset_;
  QPointF handle_offset_;

  QImage disc_cache_;
  QSizeF disc_size_;
  qreal disc_dpr_ = 0.0;
  QColor disc_border_;
  bool wheel_dirty_ = true;
  QSizeF last_paint_size_;
  qreal last_paint_dpr_ = 0.0;
  bool last_paint_focus_ = false;
};
