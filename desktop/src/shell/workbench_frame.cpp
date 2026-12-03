/** @file workbench_frame.cpp
 *  @brief 实现工作台顶层窗口及 Windows 自绘标题栏的系统交互。
 */

#include "workbench_frame.hpp"

#include <QAbstractButton>
#include <QEvent>
#include <QGuiApplication>
#include <QPainter>
#include <QRegion>
#include <QShowEvent>
#include <QVariant>
#include <QtMath>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <dwmapi.h>
#include <windowsx.h>
#endif

using namespace Qt::StringLiterals;

WorkbenchFrame::WorkbenchFrame() {
  if (usesIntegratedChrome()) {
    setWindowFlags(Qt::Window | Qt::FramelessWindowHint | Qt::WindowSystemMenuHint |
                   Qt::WindowMinimizeButtonHint | Qt::WindowMaximizeButtonHint | Qt::WindowCloseButtonHint);
  }
}

bool WorkbenchFrame::hasHeightForWidth() const { return false; }

int WorkbenchFrame::heightForWidth(int) const { return -1; }

bool WorkbenchFrame::usesIntegratedChrome() const {
#ifdef Q_OS_WIN
  return QGuiApplication::platformName() == u"windows"_s;
#else
  return false;
#endif
}

void WorkbenchFrame::installChrome(QWidget* banner, QWidget* navigation, QAbstractButton* maximize_button) {
  banner_ = banner;
  navigation_ = navigation;
  maximize_button_ = maximize_button;
}

void WorkbenchFrame::setFrameBorderColor(const QColor& color) {
  frame_border_color_ = color;
  applyFrameBorderColor();
  updateFrameInset();
  update();
}

void WorkbenchFrame::applyFrameBorderColor() {
#ifdef Q_OS_WIN
  if (!native_frame_ready_) { return; }
  const auto window = reinterpret_cast<HWND>(winId());
  const COLORREF border = frame_border_color_.isValid()
      ? RGB(frame_border_color_.red(), frame_border_color_.green(), frame_border_color_.blue())
      : DWMWA_COLOR_DEFAULT;
  DwmSetWindowAttribute(window, DWMWA_BORDER_COLOR, &border, sizeof(border));
#endif
}

void WorkbenchFrame::updateFrameInset() {
#ifdef Q_OS_WIN
  if (!native_frame_ready_) { return; }
  int inset = 0;
  if (frame_border_color_.isValid() && !isMaximized() && !isFullScreen()) {
    const auto window = reinterpret_cast<HWND>(winId());
    UINT thickness = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_VISIBLE_FRAME_BORDER_THICKNESS, &thickness, sizeof(thickness)))) {
      // 系统边线的宽度只读。用同色客户区内沿加宽约一像素，圆角仍由 DWM 裁切。
      inset = qCeil((thickness + 1) / devicePixelRatioF());
    }
  }
  setContentsMargins(inset, inset, inset, inset);
#endif
}

bool WorkbenchFrame::event(QEvent* event) {
  const auto type = event->type();
  const bool handled = QWidget::event(event);
  if (type == QEvent::WindowStateChange || type == QEvent::DevicePixelRatioChange) { updateFrameInset(); }
  return handled;
}

void WorkbenchFrame::paintEvent(QPaintEvent* event) {
  QWidget::paintEvent(event);
  if (contentsMargins().isNull()) { return; }
  QPainter painter(this);
  painter.setClipRegion(QRegion(rect()).subtracted(contentsRect()));
  painter.fillRect(rect(), frame_border_color_);
}

void WorkbenchFrame::showEvent(QShowEvent* event) {
#ifdef Q_OS_WIN
  if (banner_ && !native_frame_ready_) {
    native_frame_ready_ = true;
    const auto window = reinterpret_cast<HWND>(winId());
    const auto style = GetWindowLongPtrW(window, GWL_STYLE);
    // Qt 的无边框标志负责客户区几何，补回系统管理窗口状态和缩放所需的样式位。
    SetWindowLongPtrW(window, GWL_STYLE, style | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
    SetWindowPos(window, nullptr, 0, 0, 0, 0,
                 SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    const DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_ROUND;
    DwmSetWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));
    applyFrameBorderColor();
    updateFrameInset();
  }
#endif
  QWidget::showEvent(event);
}

void WorkbenchFrame::setNativeMaximizeState(const char* property, bool value) {
  if (maximize_button_->property(property).toBool() == value) { return; }
  maximize_button_->setProperty(property, value);
  maximize_button_->update();
}

bool WorkbenchFrame::nativeEvent(const QByteArray& event_type, void* message, qintptr* result) {
#ifdef Q_OS_WIN
  if (banner_ && event_type == "windows_generic_MSG") {
    const auto* event = static_cast<const MSG*>(message);
    const auto window = event->hwnd;
    switch (event->message) {
      case WM_NCCALCSIZE:
        if (event->wParam) {
          auto& client = reinterpret_cast<NCCALCSIZE_PARAMS*>(event->lParam)->rgrc[0];
          if (IsZoomed(window)) {
            MONITORINFO monitor{sizeof(MONITORINFO)};
            if (GetMonitorInfoW(MonitorFromRect(&client, MONITOR_DEFAULTTONEAREST), &monitor)) {
              client = monitor.rcWork;
            }
          }
          *result = 0;
          return true;
        }
        break;
      case WM_NCHITTEST: {
        POINT point{GET_X_LPARAM(event->lParam), GET_Y_LPARAM(event->lParam)};
        ScreenToClient(window, &point);
        const bool maximized = IsZoomed(window);
        // 自动隐藏任务栏时，Qt 也可能把铺满屏幕的最大化窗口报告为全屏。
        const bool fullscreen = !maximized && isFullScreen();
        if (!maximized && !fullscreen) {
          RECT client{};
          GetClientRect(window, &client);
          const UINT dpi = GetDpiForWindow(window);
          const int padding = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
          const int horizontal = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) + padding;
          const int vertical = GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + padding;
          const bool left = minimumWidth() != maximumWidth() && point.x < horizontal;
          const bool right = minimumWidth() != maximumWidth() && point.x >= client.right - horizontal;
          const bool top = minimumHeight() != maximumHeight() && point.y < vertical;
          const bool bottom = minimumHeight() != maximumHeight() && point.y >= client.bottom - vertical;
          if (left || right || top || bottom) {
            if (left) { *result = top ? HTTOPLEFT : bottom ? HTBOTTOMLEFT : HTLEFT; }
            else if (right) { *result = top ? HTTOPRIGHT : bottom ? HTBOTTOMRIGHT : HTRIGHT; }
            else { *result = top ? HTTOP : HTBOTTOM; }
            return true;
          }
        }
        const qreal scale = devicePixelRatioF();
        const QPoint local(qFloor(point.x / scale), qFloor(point.y / scale));
        *result = HTCLIENT;
        if (!fullscreen && banner_->isVisible() && banner_->geometry().contains(local)) {
          auto* target = childAt(local);
          for (; target && target != banner_; target = target->parentWidget()) {
            if (target == maximize_button_ && maximize_button_->isEnabled()) {
              *result = HTMAXBUTTON;
              return true;
            }
            if (target == navigation_ || qobject_cast<QAbstractButton*>(target)) { return true; }
          }
          *result = HTCAPTION;
        }
        return true;
      }
      case WM_NCMOUSEMOVE: {
        const bool over_maximize = event->wParam == HTMAXBUTTON;
        if (over_maximize && !maximize_button_->property("nativeHover").toBool()) {
          TRACKMOUSEEVENT tracking{sizeof(TRACKMOUSEEVENT), TME_LEAVE | TME_NONCLIENT, window, 0};
          TrackMouseEvent(&tracking);
        }
        setNativeMaximizeState("nativeHover", over_maximize);
        if (!over_maximize) { setNativeMaximizeState("nativePress", false); }
        break;
      }
      case WM_NCLBUTTONDOWN:
        if (event->wParam == HTMAXBUTTON) {
          setNativeMaximizeState("nativePress", true);
          *result = 0;
          return true;
        }
        break;
      case WM_NCLBUTTONUP:
        if (maximize_button_->property("nativePress").toBool()) {
          setNativeMaximizeState("nativePress", false);
          if (event->wParam == HTMAXBUTTON) { maximize_button_->click(); }
          *result = 0;
          return true;
        }
        break;
      case WM_MOUSEMOVE:
      case WM_NCMOUSELEAVE:
      case WM_CANCELMODE:
        setNativeMaximizeState("nativeHover", false);
        setNativeMaximizeState("nativePress", false);
        break;
      default:
        break;
    }
  }
#endif
  return QWidget::nativeEvent(event_type, message, result);
}
