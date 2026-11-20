/** @file window_controls.hpp
 *  @brief 工作台顶栏的最小化、最大化和关闭控件。
 */

#pragma once

#include <QWidget>

class QAbstractButton;
class QColor;

// 工作台顶栏的窗口操作。window 为所属顶层窗口，须在本组件存活期间保持有效。
class WindowControls : public QWidget {
 public:
  WindowControls(QWidget* window, QWidget* parent);

  // 返回供原生窗口命中测试使用的最大化按钮，所有权仍属于本组件。
  QAbstractButton* maximizeButton() const;
  void setColors(const QColor& background, const QColor& ink, const QColor& focus);

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  class CaptionButton;

  void UpdateMaximizeButton();

  QWidget* window_;
  CaptionButton* minimize_;
  CaptionButton* maximize_;
  CaptionButton* close_;
};
