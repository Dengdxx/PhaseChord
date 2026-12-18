/** @file win_frameless_helper.hpp
 *  @brief 工作台顶层 QQuickWindow 无边框与 Windows 原生标题栏交互辅助器。
 */

#pragma once

#include <QtQml/qqmlregistration.h>

#include <QAbstractNativeEventFilter>
#include <QColor>
#include <QObject>
#include <QPointer>

class QEvent;
class QQuickItem;
class QQuickWindow;

/** @brief 在 Windows 平台为 QQuickWindow 提供原生无边框拉伸、圆角、Snap Layouts
 * 与自绘顶栏状态同步。 */
class WinFramelessHelper final : public QObject,
                                 public QAbstractNativeEventFilter {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Provided by app")

  Q_PROPERTY(bool usesIntegratedChrome READ usesIntegratedChrome CONSTANT)
  Q_PROPERTY(bool maximized READ maximized NOTIFY stateChanged)
  Q_PROPERTY(bool maximizeHovered READ maximizeHovered NOTIFY stateChanged)
  Q_PROPERTY(bool maximizePressed READ maximizePressed NOTIFY stateChanged)
  Q_PROPERTY(int frameInset READ frameInset NOTIFY stateChanged)

 public:
  explicit WinFramelessHelper(QObject* parent = nullptr);
  ~WinFramelessHelper() override;

  bool usesIntegratedChrome() const;
  bool maximized() const;
  bool maximizeHovered() const { return maximize_hovered_; }
  bool maximizePressed() const { return maximize_pressed_; }
  int frameInset() const { return frame_inset_; }

  /** 绑定顶层 QQuickWindow；须在窗口首次 show() 之前调用。 */
  void attach(QQuickWindow* window);
  /** 设置 Windows 11 DWM 原生边框色与内缘补边；无效颜色交回系统默认。 */
  void setFrameBorderColor(const QColor& color);

  /** 在 QML 完成加载后登记顶栏与交互控件边界，供原生 WM_NCHITTEST 判定。 */
  Q_INVOKABLE void registerChrome(QQuickItem* banner, QQuickItem* navigation,
                                  QQuickItem* maximize_button,
                                  QQuickItem* window_controls);
  Q_INVOKABLE void minimizeWindow();
  Q_INVOKABLE void toggleMaximize();
  Q_INVOKABLE void closeWindow();

  bool eventFilter(QObject* watched, QEvent* event) override;
  bool nativeEventFilter(const QByteArray& event_type, void* message,
                         qintptr* result) override;

 signals:
  void stateChanged();

 private:
  void applyNativeWindowStyle();
  void applyFrameBorderColor();
  void updateFrameInset();
  void setMaximizeHoverPress(bool hovered, bool pressed);

  QPointer<QQuickWindow> window_;
  QPointer<QQuickItem> banner_;
  QPointer<QQuickItem> navigation_;
  QPointer<QQuickItem> maximize_button_;
  QPointer<QQuickItem> window_controls_;
  QColor frame_border_color_;
  int frame_inset_ = 0;
  bool native_frame_ready_ = false;
  bool filter_installed_ = false;
  bool maximize_hovered_ = false;
  bool maximize_pressed_ = false;
};
