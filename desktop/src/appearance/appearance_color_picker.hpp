/** @file appearance_color_picker.hpp
 *  @brief 工作台选色控件的配色编辑接口。
 */

#pragma once

#include <QColor>
#include <QWidget>

#include <array>

class QLabel;
class QSlider;

// 四项界面色共用一个色轮。选择色点只切换明度和色阶所针对的颜色。
class AppearanceColorPicker : public QWidget {
  Q_OBJECT

 public:
  static constexpr int ColorCount = 4;
  using Colors = std::array<QColor, ColorCount>;
  enum class ColorEdit { Manual, HarmonyRotation };

  explicit AppearanceColorPicker(QWidget* parent = nullptr);

  // 同步四个有效的不透明颜色，不发信号。RGB 相同的色点保留取色坐标。
  void setColors(const Colors& colors);
  // index 为界面颜色行的零基下标，不发信号。
  void setActiveColor(int index);
  // 更新底部明度滑块左侧显示的当前槽位名称（为空时显示“明度”）。
  void setActiveColorLabel(const QString& label);
  // 更新底部明度行右侧显示的实时对比度摘要文本。
  void setContrastSummary(const QString& summary);
  void setLinkedHues(bool linked);
  // 指定色轮上带动整套配色旋转的色点。index 是零基下标，-1 取消指定。
  void setHueAnchor(int index);
  // 返回色轮边长，单位为逻辑像素。
  int wheelSize() const;
  // 按逻辑像素设置色轮边长，并同步调整色阶高度。调用方应预留至少 184 px。
  void setWheelSize(int diameter);
  void setOutlineColors(const QColor& border, const QColor& focus);

 signals:
  void colorsChanged(const Colors& colors, ColorEdit edit);
  void activeColorChanged(int index);

 private:
  class ToneButton;
  class Wheel;
  enum class WheelMode { Independent, Linked, Anchored };

  struct Hsv {
    float hue = 0;
    float saturation = 0;
    float value = 1;
  };

  void ReadColor(int index, const QColor& color);
  WheelMode ModeForActiveColor() const;
  void SetPosition(float hue, float saturation, WheelMode mode);
  void SetValue(int value);
  void SetTone(int index);
  QColor Tone(int index) const;
  void ResetToneRamp(int index);
  void RefreshTones();
  void RefreshValue();
  void RefreshWheelDescription();

  static constexpr int ToneCount = 7;
  static constexpr int OriginalTone = ToneCount / 2;
  struct ToneRamp {
    QColor base{Qt::white};
    int selected = OriginalTone;
  };

  Colors colors_;
  std::array<Hsv, ColorCount> hsv_{};
  std::array<ToneRamp, ColorCount> tone_ramps_{};
  int active_ = 0;
  int hue_anchor_ = -1;
  bool linked_hues_ = false;
  QColor border_color_;
  QColor focus_color_;
  QWidget* tone_strip_;
  Wheel* wheel_;
  QSlider* value_;
  QLabel* value_label_ = nullptr;
  QLabel* contrast_label_ = nullptr;
  std::array<ToneButton*, ToneCount> tone_buttons_{};
};
