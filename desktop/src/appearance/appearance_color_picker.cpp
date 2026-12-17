/** @file appearance_color_picker.cpp
 *  @brief 实现工作台色轮、明度和色阶选择。
 */

#include "appearance_color_picker.hpp"

#include <QApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineF>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

namespace {
constexpr int kDefaultWheelSize = 190;
constexpr int kToneSpacing = 2;
constexpr qreal kHandleRadius = 9;
constexpr qreal kHandleMargin = 13;
constexpr qreal kFullTurn = 6.283185307179586;

float WrapHue(float hue) { return hue - std::floor(hue); }

QPointF Direction(qreal turns) {
  return {std::cos(turns * kFullTurn), -std::sin(turns * kFullTurn)};
}

QColor InkOn(const QColor& color) {
  const auto linear = [](double component) {
    return component <= 0.04045 ? component / 12.92
                                : std::pow((component + 0.055) / 1.055, 2.4);
  };
  const double luminance = 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) +
                           0.0722 * linear(color.blueF());
  return luminance > 0.179 ? Qt::black : Qt::white;
}

QColor Mix(const QColor& base, int end, qreal amount) {
  const auto channel = [end, amount](int value) { return qRound(value + (end - value) * amount); };
  return {channel(base.red()), channel(base.green()), channel(base.blue())};
}

QColor FromHsv(float hue, float saturation, float value) {
  return QColor::fromRgb(QColor::fromHsvF(hue, saturation, value).rgb());
}

// 直接自绘渐变槽与滑块手柄，避免拖动色轮时高频重建并重解析明度条 QSS。
class ValueSlider final : public QSlider {
 public:
  explicit ValueSlider(Qt::Orientation orientation, QWidget* parent)
      : QSlider(orientation, parent) {}

  void setGradientColors(const QColor& border, const QColor& peak,
                         const QColor& focus) {
    if (border_ == border && peak_ == peak && focus_ == focus) return;
    border_ = border;
    peak_ = peak;
    focus_ = focus;
    update();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QStyleOptionSlider opt;
    initStyleOption(&opt);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    const QRect groove = style()->subControlRect(QStyle::CC_Slider, &opt,
                                                 QStyle::SC_SliderGroove, this);
    const QRectF bar(groove.left() + 0.5, height() / 2.0 - 3.0,
                     std::max(1, groove.width() - 1), 6.0);
    QLinearGradient grad(bar.left(), 0.0, bar.right(), 0.0);
    grad.setColorAt(0.0, Qt::black);
    grad.setColorAt(1.0, peak_);
    painter.setBrush(grad);
    painter.setPen(QPen(border_, 1.0));
    painter.drawRoundedRect(bar, 4.0, 4.0);

    const QRect handleRect = style()->subControlRect(
        QStyle::CC_Slider, &opt, QStyle::SC_SliderHandle, this);
    const QPointF center = QRectF(handleRect).center();
    const bool focused = hasFocus();
    painter.setBrush(Qt::white);
    painter.setPen(
        QPen(focused ? focus_ : QColor(u"#292622"_s), focused ? 2.0 : 1.0));
    painter.drawEllipse(center, 6.0, 6.0);
  }

 private:
  QColor border_{u"#c9c6b9"_s};
  QColor peak_{Qt::white};
  QColor focus_{u"#d97757"_s};
};
}  // namespace

class AppearanceColorPicker::ToneButton : public QPushButton {
 public:
  explicit ToneButton(QWidget* parent) : QPushButton(parent) {
    setCheckable(true);
    setAutoDefault(false);
    setCursor(Qt::PointingHandCursor);
    // 色阶自行绘制，构造时清除工作台普通按钮的内边距与最小高度约束。
    setStyleSheet(
        u"QPushButton { background: transparent; border: none; min-height: 0px; padding: 0; }"_s);
  }

  void SetHeight(int height) { setFixedSize(30, height); }

  void SetColors(const QColor& color, const QColor& border, const QColor& focus) {
    color_ = color;
    border_ = border;
    focus_ = focus;
    update();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QColor ink = InkOn(color_);
    const auto area = QRectF(rect()).adjusted(1.5, 1.5, -1.5, -1.5);
    painter.setBrush(color_);
    painter.setPen(QPen(hasFocus() ? focus_ : underMouse() ? ink : border_, hasFocus() ? 2 : 1));
    painter.drawRoundedRect(area, 4, 4);
    if (isChecked()) {
      const auto center = area.center();
      QPainterPath check;
      check.moveTo(center + QPointF(-4, 0));
      check.lineTo(center + QPointF(-1, 3));
      check.lineTo(center + QPointF(5, -3));
      painter.strokePath(check, QPen(ink, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    }
  }

 private:
  QColor color_;
  QColor border_;
  QColor focus_;
};

class AppearanceColorPicker::Wheel : public QWidget {
 public:
  explicit Wheel(AppearanceColorPicker& picker) : QWidget(&picker), picker_(picker) {
    setObjectName(u"appearanceWheel"_s);
    setAccessibleName(u"配色色轮"_s);
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::CrossCursor);
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    const auto center = Center();
    const auto radius = Radius();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const qreal dpr = painter.device()->devicePixelRatioF();
    if (disc_cache_.isNull() || disc_size_ != size() ||
        !qFuzzyCompare(disc_dpr_, dpr) ||
        disc_border_ != picker_.border_color_) {
      disc_size_ = size();
      disc_dpr_ = dpr;
      disc_border_ = picker_.border_color_;
      const QSize pxSize(qRound(width() * dpr), qRound(height() * dpr));
      disc_cache_ = QPixmap(pxSize);
      disc_cache_.setDevicePixelRatio(dpr);
      disc_cache_.fill(Qt::transparent);
      QPainter cachePainter(&disc_cache_);
      cachePainter.setRenderHint(QPainter::Antialiasing);
      QConicalGradient hues(center, 0);
      for (int stop = 0; stop < 6; ++stop) {
        hues.setColorAt(stop / 6.0, QColor::fromHsv(stop * 60, 255, 255));
      }
      hues.setColorAt(1, Qt::red);
      cachePainter.setPen(Qt::NoPen);
      cachePainter.setBrush(hues);
      cachePainter.drawEllipse(center, radius, radius);

      QRadialGradient saturation(center, radius);
      saturation.setColorAt(0, Qt::white);
      saturation.setColorAt(1, QColor(255, 255, 255, 0));
      cachePainter.setBrush(saturation);
      cachePainter.setPen(QPen(picker_.border_color_, 1));
      cachePainter.drawEllipse(center, radius, radius);
    }
    painter.drawPixmap(QPointF{}, disc_cache_);
    if (hasFocus()) {
      painter.setBrush(Qt::NoBrush);
      painter.setPen(QPen(picker_.focus_color_, 1.5));
      painter.drawEllipse(center, radius + 3, radius + 3);
    }

    const auto handles = Handles();
    if (picker_.hue_anchor_ >= 0 || picker_.linked_hues_) {
      QPainterPath spokes;
      for (const auto& handle : handles) {
        spokes.moveTo(center);
        spokes.lineTo(handle.anchor);
      }
      painter.strokePath(spokes, QPen(QColor(26, 23, 28, 164), 2.75, Qt::SolidLine, Qt::RoundCap));
      painter.strokePath(spokes, QPen(Qt::white, 1.25, Qt::SolidLine, Qt::RoundCap));
    }
    for (const auto& handle : handles) {
      if (QLineF(handle.anchor, handle.center).length() < 1) { continue; }
      painter.setPen(QPen(Qt::black, 2));
      painter.drawLine(handle.anchor, handle.center);
      painter.setPen(QPen(Qt::white, 1));
      painter.drawLine(handle.anchor, handle.center);
      painter.setBrush(Qt::black);
      painter.drawEllipse(handle.anchor, 2, 2);
    }
    QFont digits = font();
    digits.setPixelSize(11);
    digits.setWeight(QFont::DemiBold);
    painter.setFont(digits);
    for (int index = 0; index < ColorCount; ++index) {
      const auto point = handles[index].center;
      const auto color = picker_.colors_[index];
      painter.setBrush(Qt::NoBrush);
      if (index == picker_.active_) {
        painter.setPen(QPen(picker_.focus_color_, 2));
        painter.drawEllipse(point, kHandleRadius + 3, kHandleRadius + 3);
      }
      painter.setPen(QPen(Qt::black, 2.5));
      painter.drawEllipse(point, kHandleRadius, kHandleRadius);
      painter.setBrush(color);
      painter.setPen(QPen(Qt::white, 1.2));
      painter.drawEllipse(point, kHandleRadius, kHandleRadius);
      painter.setPen(InkOn(color));
      const QRectF number(point - QPointF(kHandleRadius, kHandleRadius), QSizeF(2 * kHandleRadius, 2 * kHandleRadius));
      painter.drawText(number, Qt::AlignCenter, QString::number(index + 1));
    }
  }

  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() != Qt::LeftButton) { QWidget::mousePressEvent(event); return; }
    const auto position = event->position();
    const auto handles = Handles();
    int hit = -1;
    qreal distance = kHandleRadius + 3;
    for (int index = 0; index < ColorCount; ++index) {
      const auto candidate = QLineF(position, handles[index].center).length();
      if (candidate < distance) {
        hit = index;
        distance = candidate;
      }
    }
    if (hit < 0 && QLineF(Center(), position).length() > Radius()) {
      QWidget::mousePressEvent(event);
      return;
    }

    pressed_ = true;
    press_position_ = position;
    dragging_ = hit < 0;
    if (hit >= 0) {
      drag_offset_ = position - handles[hit].anchor;
      handle_offset_ = handles[hit].center - handles[hit].anchor;
      if (hit != picker_.active_) {
        picker_.setActiveColor(hit);
        emit picker_.activeColorChanged(hit);
      }
    } else {
      drag_offset_ = {};
      handle_offset_ = {};
    }
    // 拖动期间沿用按下时的模式，避免切回自定义后突然带动其他色点。
    gesture_mode_ = picker_.ModeForActiveColor();
    if (hit < 0) { SetPoint(position); }
    event->accept();
  }

  void mouseMoveEvent(QMouseEvent* event) override {
    if (!pressed_ || !event->buttons().testFlag(Qt::LeftButton)) { QWidget::mouseMoveEvent(event); return; }
    if (dragging_ || (event->position() - press_position_).manhattanLength() >= QApplication::startDragDistance()) {
      dragging_ = true;
      SetPoint(event->position() - drag_offset_);
    }
    event->accept();
  }

  void mouseReleaseEvent(QMouseEvent* event) override {
    if (!pressed_ || event->button() != Qt::LeftButton) { QWidget::mouseReleaseEvent(event); return; }
    if (dragging_) { SetPoint(event->position() - drag_offset_); }
    pressed_ = false;
    dragging_ = false;
    update();
    event->accept();
  }

  void keyPressEvent(QKeyEvent* event) override {
    auto [hue, saturation, value] = picker_.hsv_[picker_.active_];
    const bool fast = event->modifiers().testFlag(Qt::ShiftModifier);
    const float hue_step = (fast ? 15.0f : 1.0f) / 360.0f;
    const float saturation_step = fast ? 0.1f : 0.01f;
    switch (event->key()) {
      case Qt::Key_Left: hue -= hue_step; break;
      case Qt::Key_Right: hue += hue_step; break;
      case Qt::Key_Down: saturation -= saturation_step; break;
      case Qt::Key_Up: saturation += saturation_step; break;
      default: QWidget::keyPressEvent(event); return;
    }
    picker_.SetPosition(hue, saturation, picker_.ModeForActiveColor());
    event->accept();
  }

 private:
  struct Handle {
    QPointF anchor;
    QPointF center;
  };

  QPointF Center() const { return QRectF(rect()).center(); }
  qreal Radius() const { return qMin(width(), height()) / 2.0 - kHandleMargin; }

  std::array<Handle, ColorCount> Handles() const {
    std::array<Handle, ColorCount> handles;
    std::array<bool, ColorCount> placed{};
    const auto bounds = QRectF(rect()).adjusted(kHandleMargin, kHandleMargin, -kHandleMargin, -kHandleMargin);
    const auto fits = [&bounds, &placed, &handles](const QPointF& point) {
      if (!bounds.contains(point)) { return false; }
      for (int index = 0; index < ColorCount; ++index) {
        if (placed[index] && QLineF(point, handles[index].center).length() < 2 * kHandleMargin) { return false; }
      }
      return true;
    };
    for (int index = 0; index < ColorCount; ++index) {
      const auto& hsv = picker_.hsv_[index];
      const auto point = Center() + Direction(hsv.hue) * (hsv.saturation * Radius());
      handles[index] = {point, point};
    }

    if (dragging_) {
      auto& active = handles[picker_.active_];
      const auto point = active.anchor + handle_offset_;
      active.center = {std::clamp(point.x(), bounds.left(), bounds.right()),
                       std::clamp(point.y(), bounds.top(), bounds.bottom())};
      placed[picker_.active_] = true;
    }

    // 中心附近的色点容易重叠。把标签错开并保留指向真实坐标的引线。
    for (int index = 0; index < ColorCount; ++index) {
      if (placed[index]) { continue; }
      auto& handle = handles[index];
      for (int ring = 1; ring <= 3 && !fits(handle.center); ++ring) {
        for (int direction = 0; direction < 8; ++direction) {
          const QPointF offset = Direction((2 * index + direction) / 8.0) * (2 * kHandleMargin * ring);
          const auto point = handle.anchor + offset;
          if (fits(point)) { handle.center = point; break; }
        }
      }
      placed[index] = true;
    }
    return handles;
  }

  void SetPoint(const QPointF& point) {
    const auto offset = point - Center();
    const auto distance = std::hypot(offset.x(), offset.y());
    const auto hue = distance > 0 ? std::atan2(-offset.y(), offset.x()) / kFullTurn
                                  : picker_.hsv_[picker_.active_].hue;
    picker_.SetPosition(static_cast<float>(hue), static_cast<float>(distance / Radius()), gesture_mode_);
  }

  AppearanceColorPicker& picker_;
  QPointF press_position_;
  QPointF drag_offset_;
  QPointF handle_offset_;
  WheelMode gesture_mode_ = WheelMode::Independent;
  bool pressed_ = false;
  bool dragging_ = false;
  QPixmap disc_cache_;
  QSize disc_size_;
  qreal disc_dpr_ = 0.0;
  QColor disc_border_;
};

AppearanceColorPicker::AppearanceColorPicker(QWidget* parent)
    : QWidget(parent),
      border_color_(palette().mid().color()),
      focus_color_(palette().highlight().color()),
      tone_strip_(new QWidget(this)),
      wheel_(new Wheel(*this)),
      value_(new ValueSlider(Qt::Horizontal, this)) {
  colors_.fill(Qt::white);
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(5);
  tone_strip_->setObjectName(u"appearanceTones"_s);
  tone_strip_->setAccessibleName(u"当前颜色的色阶"_s);
  auto* tone_layout = new QVBoxLayout(tone_strip_);
  tone_layout->setContentsMargins(0, 0, 0, 0);
  tone_layout->setSpacing(kToneSpacing);
  for (int index = 0; index < ToneCount; ++index) {
    auto* button = new ToneButton(tone_strip_);
    tone_buttons_[index] = button;
    button->setObjectName(u"appearanceTone%1"_s.arg(index));
    tone_layout->addWidget(button);
    connect(button, &QPushButton::clicked, this, [this, index] { SetTone(index); });
  }
  auto* spectrum = new QHBoxLayout;
  spectrum->setSpacing(6);
  spectrum->addWidget(tone_strip_, 0, Qt::AlignVCenter);
  spectrum->addWidget(wheel_);
  layout->addLayout(spectrum);
  auto* value_row = new QHBoxLayout;
  value_row->setSpacing(6);
  value_label_ = new QLabel(u"明度"_s, this);
  value_label_->setObjectName(u"appearanceValueLabel"_s);
  value_label_->setBuddy(value_);
  value_->setObjectName(u"appearanceValue"_s);
  value_->setAccessibleName(value_label_->text());
  value_->setRange(0, 255);
  value_->setPageStep(16);
  value_->setFixedHeight(22);
  contrast_label_ = new QLabel(this);
  contrast_label_->setObjectName(u"appearanceContrastHint"_s);
  contrast_label_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  value_row->addWidget(value_label_);
  value_row->addWidget(value_, 1);
  value_row->addWidget(contrast_label_);
  layout->addLayout(value_row);
  connect(value_, &QSlider::valueChanged, this, &AppearanceColorPicker::SetValue);
  setWheelSize(kDefaultWheelSize);
  RefreshValue();
  RefreshTones();
  RefreshWheelDescription();
}

void AppearanceColorPicker::ReadColor(int index, const QColor& color) {
  colors_[index] = QColor::fromRgb(color.rgb());
  auto& hsv = hsv_[index];
  float hue;
  colors_[index].getHsvF(&hue, &hsv.saturation, &hsv.value);
  // 灰色没有色相，保留色点上一次的角度。
  if (hue >= 0) { hsv.hue = hue; }
}

void AppearanceColorPicker::setColors(const Colors& colors) {
  const bool active_changed = colors[active_].rgb() != colors_[active_].rgb();
  for (int index = 0; index < ColorCount; ++index) {
    if (colors[index].rgb() != colors_[index].rgb()) {
      ReadColor(index, colors[index]);
      ResetToneRamp(index);
    }
  }
  if (active_changed) {
    RefreshTones();
    RefreshValue();
  }
  wheel_->update();
}

void AppearanceColorPicker::setActiveColor(int index) {
  if (active_ == index) { return; }
  active_ = index;
  RefreshTones();
  RefreshValue();
  RefreshWheelDescription();
  wheel_->update();
}

void AppearanceColorPicker::setActiveColorLabel(const QString& label) {
  if (!value_label_) {
    return;
  }
  const QString next = label.isEmpty() ? u"明度"_s : u"明度 · %1"_s.arg(label);
  if (value_label_->text() != next) {
    value_label_->setText(next);
  }
}

void AppearanceColorPicker::setContrastSummary(const QString& summary) {
  if (!contrast_label_) {
    return;
  }
  if (contrast_label_->text() != summary) {
    contrast_label_->setText(summary);
  }
}

void AppearanceColorPicker::setLinkedHues(bool linked) {
  linked_hues_ = linked;
  wheel_->update();
}

void AppearanceColorPicker::setHueAnchor(int index) {
  hue_anchor_ = index;
  RefreshWheelDescription();
  wheel_->update();
}

int AppearanceColorPicker::wheelSize() const { return wheel_->minimumWidth(); }

void AppearanceColorPicker::setWheelSize(int diameter) {
  if (wheelSize() == diameter) { return; }
  wheel_->setFixedSize(diameter, diameter);
  const int gaps = (ToneCount - 1) * kToneSpacing;
  const int tone_height = (diameter - gaps) / ToneCount;
  for (auto* button : tone_buttons_) { button->SetHeight(tone_height); }
  tone_strip_->setFixedHeight(ToneCount * tone_height + gaps);
}

void AppearanceColorPicker::setOutlineColors(const QColor& border, const QColor& focus) {
  border_color_ = border;
  focus_color_ = focus;
  RefreshValue();
  RefreshTones();
  wheel_->update();
}

AppearanceColorPicker::WheelMode AppearanceColorPicker::ModeForActiveColor() const {
  if (active_ == hue_anchor_) { return WheelMode::Anchored; }
  return linked_hues_ ? WheelMode::Linked : WheelMode::Independent;
}

void AppearanceColorPicker::SetPosition(float hue, float saturation, WheelMode mode) {
  const auto previous = colors_;
  auto& active = hsv_[active_];
  const auto new_hue = WrapHue(hue);
  const bool anchored = mode == WheelMode::Anchored;
  const auto new_saturation = anchored ? active.saturation : std::clamp(saturation, 0.0f, 1.0f);
  const float rotation = new_hue - active.hue;
  if (anchored && rotation == 0) { return; }
  if (mode != WheelMode::Independent && rotation != 0) {
    for (int index = 0; index < ColorCount; ++index) {
      if (index == active_) { continue; }
      auto& hsv = hsv_[index];
      hsv.hue = WrapHue(hsv.hue + rotation);
      colors_[index] = FromHsv(hsv.hue, hsv.saturation, hsv.value);
    }
  }
  active.hue = new_hue;
  active.saturation = new_saturation;
  colors_[active_] = FromHsv(active.hue, active.saturation, active.value);
  for (int index = 0; index < ColorCount; ++index) {
    if (colors_[index] != previous[index]) { ResetToneRamp(index); }
  }
  if (colors_[active_] != previous[active_]) { RefreshTones(); }
  RefreshValue();
  wheel_->update();
  if (colors_ != previous) { emit colorsChanged(colors_, anchored ? ColorEdit::HarmonyRotation : ColorEdit::Manual); }
}

void AppearanceColorPicker::SetValue(int value) {
  auto& active = hsv_[active_];
  active.value = value / 255.0f;
  const QColor color = FromHsv(active.hue, active.saturation, active.value);
  if (color == colors_[active_]) { return; }
  colors_[active_] = color;
  ResetToneRamp(active_);
  RefreshTones();
  wheel_->update();
  emit colorsChanged(colors_, ColorEdit::Manual);
}

QColor AppearanceColorPicker::Tone(int index) const {
  const int step = index - OriginalTone;
  return Mix(tone_ramps_[active_].base, step < 0 ? 255 : 0, std::abs(step) * 0.20);
}

void AppearanceColorPicker::SetTone(int index) {
  tone_ramps_[active_].selected = index;
  const auto tone = Tone(index);
  RefreshTones();
  if (tone == colors_[active_]) { return; }
  ReadColor(active_, tone);
  RefreshValue();
  wheel_->update();
  emit colorsChanged(colors_, ColorEdit::Manual);
}

void AppearanceColorPicker::ResetToneRamp(int index) { tone_ramps_[index] = {colors_[index], OriginalTone}; }

void AppearanceColorPicker::RefreshWheelDescription() {
  wheel_->setAccessibleDescription(active_ == hue_anchor_
      ? u"左右键联动调整整套配色的色相"_s
      : u"选择色点后，左右键调节色相，上下键调节饱和度"_s);
}

void AppearanceColorPicker::RefreshTones() {
  for (int index = 0; index < ToneCount; ++index) {
    auto* button = tone_buttons_[index];
    const QColor color = Tone(index);
    const int step = index - OriginalTone;
    const QString label = step == 0 ? u"原色"_s :
        (step < 0 ? u"浅色 %1"_s.arg(-step) : u"深色 %1"_s.arg(step));
    const QString tip = label + u" "_s + color.name(QColor::HexRgb).toUpper();
    if (button->toolTip() != tip) {
      button->setToolTip(tip);
      button->setAccessibleName(tip);
    }
    button->setChecked(index == tone_ramps_[active_].selected);
    button->SetColors(color, border_color_, focus_color_);
  }
}

void AppearanceColorPicker::RefreshValue() {
  const QSignalBlocker blocked(value_);
  value_->setValue(colors_[active_].value());
  const auto& active = hsv_[active_];
  const auto color = FromHsv(active.hue, active.saturation, 1);
  static_cast<ValueSlider*>(value_)->setGradientColors(border_color_, color,
                                                       focus_color_);
}
