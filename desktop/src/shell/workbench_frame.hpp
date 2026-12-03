/** @file workbench_frame.hpp
 *  @brief 工作台顶层窗口及自绘标题栏的集成接口。
 */

#pragma once

#include <QColor>
#include <QWidget>

class QAbstractButton;
class QPaintEvent;
class QShowEvent;

// 工作台的顶层窗口。在 Windows 上由工作台绘制标题栏，系统负责窗口移动和缩放。
class WorkbenchFrame : public QWidget {
 public:
  WorkbenchFrame();
  // 顶层窗口不由子页的 heightForWidth 接管系统缩放，避免撑高窗口或阻碍缩高。
  bool hasHeightForWidth() const override;
  int heightForWidth(int width) const override;

 protected:
  bool usesIntegratedChrome() const;

  // 显示前登记顶栏及其中的交互控件。控件应在整个窗口生命周期内存活。
  void installChrome(QWidget* banner, QWidget* navigation, QAbstractButton* maximize_button);
  // Windows 支持自定义边框时，使用指定颜色；无效颜色交回系统决定。
  void setFrameBorderColor(const QColor& color);

  bool event(QEvent* event) override;
  void paintEvent(QPaintEvent* event) override;
  void showEvent(QShowEvent* event) override;
  bool nativeEvent(const QByteArray& event_type, void* message, qintptr* result) override;

 private:
  void applyFrameBorderColor();
  void updateFrameInset();
  void setNativeMaximizeState(const char* property, bool value);

  QWidget* banner_ = nullptr;
  QWidget* navigation_ = nullptr;
  QAbstractButton* maximize_button_ = nullptr;
  QColor frame_border_color_;
  bool native_frame_ready_ = false;
};
