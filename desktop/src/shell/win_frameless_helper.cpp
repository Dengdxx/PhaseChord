/** @file win_frameless_helper.cpp
 *  @brief 实现工作台 QQuickWindow 在 Windows 下的无边框样式、DWM 圆角与 Snap
 * Layouts 命中测试。
 */

#include "shell/win_frameless_helper.hpp"

#include <QCoreApplication>
#include <QEvent>
#include <QGuiApplication>
#include <QPlatformSurfaceEvent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QtMath>

#ifdef Q_OS_WIN
#include <dwmapi.h>
#include <qt_windows.h>
#include <windowsx.h>
#endif

using namespace Qt::StringLiterals;

WinFramelessHelper::WinFramelessHelper(QObject* parent) : QObject(parent) {}

WinFramelessHelper::~WinFramelessHelper() {
  if (window_) {
    window_->removeEventFilter(this);
  }
  if (filter_installed_) {
    if (auto* app = QCoreApplication::instance()) {
      app->removeNativeEventFilter(this);
    }
    filter_installed_ = false;
  }
}

bool WinFramelessHelper::usesIntegratedChrome() const {
#ifdef Q_OS_WIN
  return QGuiApplication::platformName() == u"windows"_s;
#else
  return false;
#endif
}

bool WinFramelessHelper::maximized() const {
  // 任务栏自动隐藏时 rcWork == rcMonitor，Qt 会给无边框最大化窗口同时置上
  // WindowFullScreen，visibility() 会返回 FullScreen，故须检查状态位。
  return window_ && window_->windowStates().testFlag(Qt::WindowMaximized);
}

void WinFramelessHelper::attach(QQuickWindow* window) {
  if (window_ == window) {
    return;
  }
  if (window_) {
    window_->removeEventFilter(this);
  }
  window_ = window;
  native_frame_ready_ = false;
  if (!window_) {
    updateFrameInset();
    return;
  }
  if (usesIntegratedChrome()) {
    window_->setFlags(Qt::Window | Qt::FramelessWindowHint |
                      Qt::WindowSystemMenuHint | Qt::WindowMinimizeButtonHint |
                      Qt::WindowMaximizeButtonHint | Qt::WindowCloseButtonHint);
    window_->installEventFilter(this);
    if (!filter_installed_) {
      if (auto* app = QCoreApplication::instance()) {
        app->installNativeEventFilter(this);
        filter_installed_ = true;
      }
    }
    connect(window_, &QWindow::visibleChanged, this, [this](bool visible) {
      if (visible) {
        applyNativeWindowStyle();
      }
    });
    connect(window_, &QWindow::screenChanged, this,
            [this] { updateFrameInset(); });
    if (window_->isVisible() && window_->handle()) {
      applyNativeWindowStyle();
    }
  }
  connect(window_, &QWindow::visibilityChanged, this, [this] {
    updateFrameInset();
    emit stateChanged();
  });
  connect(window_, &QWindow::windowStateChanged, this, [this] {
    updateFrameInset();
    emit stateChanged();
  });
}

void WinFramelessHelper::setFrameBorderColor(const QColor& color) {
  if (frame_border_color_ == color) {
    return;
  }
  frame_border_color_ = color;
  applyFrameBorderColor();
  updateFrameInset();
}

void WinFramelessHelper::registerChrome(QQuickItem* banner,
                                        QQuickItem* navigation,
                                        QQuickItem* maximize_button,
                                        QQuickItem* window_controls) {
  banner_ = banner;
  navigation_ = navigation;
  maximize_button_ = maximize_button;
  window_controls_ = window_controls;
}

void WinFramelessHelper::minimizeWindow() {
  if (window_) {
    window_->showMinimized();
  }
}

void WinFramelessHelper::toggleMaximize() {
  if (!window_) {
    return;
  }
  if (maximized()) {
    window_->showNormal();
  } else {
    window_->showMaximized();
  }
}

void WinFramelessHelper::closeWindow() {
  if (window_) {
    window_->close();
  }
}

void WinFramelessHelper::applyNativeWindowStyle() {
#ifdef Q_OS_WIN
  if (!window_ || !window_->handle() || !usesIntegratedChrome()) {
    return;
  }
  const auto hwnd = reinterpret_cast<HWND>(window_->winId());
  const auto style = GetWindowLongPtrW(hwnd, GWL_STYLE);
  if (native_frame_ready_ && (style & WS_THICKFRAME) != 0) {
    return;
  }
  native_frame_ready_ = true;
  // Qt
  // 无边框标志负责客户区几何，补回系统管理窗口样式，确保原生圆角、描边与缩放就位。
  SetWindowLongPtrW(
      hwnd, GWL_STYLE,
      style | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
  SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
               SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                   SWP_FRAMECHANGED);
  const DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_ROUND;
  DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corners,
                        sizeof(corners));
  applyFrameBorderColor();
  updateFrameInset();
#endif
}

void WinFramelessHelper::applyFrameBorderColor() {
#ifdef Q_OS_WIN
  if (!window_ || !window_->handle() || !native_frame_ready_) {
    return;
  }
  const auto hwnd = reinterpret_cast<HWND>(window_->winId());
  const COLORREF border =
      frame_border_color_.isValid()
          ? RGB(frame_border_color_.red(), frame_border_color_.green(),
                frame_border_color_.blue())
          : DWMWA_COLOR_DEFAULT;
  DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &border, sizeof(border));
#endif
}

void WinFramelessHelper::updateFrameInset() {
  int next_inset = 0;
#ifdef Q_OS_WIN
  if (window_ && window_->handle() && native_frame_ready_ &&
      frame_border_color_.isValid() && !maximized() &&
      window_->visibility() != QWindow::FullScreen) {
    const auto hwnd = reinterpret_cast<HWND>(window_->winId());
    UINT thickness = 0;
    if (!IsZoomed(hwnd) && SUCCEEDED(DwmGetWindowAttribute(
                               hwnd, DWMWA_VISIBLE_FRAME_BORDER_THICKNESS,
                               &thickness, sizeof(thickness)))) {
      next_inset = qCeil((thickness + 1) / window_->devicePixelRatio());
    }
  }
#endif
  if (frame_inset_ != next_inset) {
    frame_inset_ = next_inset;
    emit stateChanged();
  }
}

bool WinFramelessHelper::eventFilter(QObject* watched, QEvent* event) {
  if (watched == window_ && event) {
    switch (event->type()) {
      case QEvent::Show:
      case QEvent::Expose:
        if (usesIntegratedChrome()) {
          applyNativeWindowStyle();
        }
        break;
      case QEvent::PlatformSurface:
        if (static_cast<QPlatformSurfaceEvent*>(event)->surfaceEventType() ==
            QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed) {
          native_frame_ready_ = false;
        }
        break;
      case QEvent::WindowStateChange:
      case QEvent::DevicePixelRatioChange:
        updateFrameInset();
        break;
      default:
        break;
    }
  }
  return QObject::eventFilter(watched, event);
}

void WinFramelessHelper::setMaximizeHoverPress(bool hovered, bool pressed) {
  if (maximize_hovered_ == hovered && maximize_pressed_ == pressed) {
    return;
  }
  maximize_hovered_ = hovered;
  maximize_pressed_ = pressed;
  emit stateChanged();
}

bool WinFramelessHelper::nativeEventFilter(const QByteArray& event_type,
                                           void* message, qintptr* result) {
#ifdef Q_OS_WIN
  // 在 QWindow::create() 完成前 handle() 仍为空；若调用 winId() 会重入
  // CreateWindowEx 并触发 platformWindow 断言。
  if (!window_ || !window_->handle() || event_type != "windows_generic_MSG") {
    return false;
  }
  const auto* event = static_cast<const MSG*>(message);
  const auto hwnd = reinterpret_cast<HWND>(window_->winId());
  if (!hwnd || event->hwnd != hwnd) {
    return false;
  }

  // QEventDispatcherWin32::processEvents 过滤排队消息（如 WM_NCLBUTTONDOWN、
  // WM_NCLBUTTONUP、WM_NCLBUTTONDBLCLK）时 result 可能为空；仅 WndProc 传入
  // 非空 LRESULT*。
  switch (event->message) {
    case WM_NCCALCSIZE:
      if (event->wParam && result) {
        auto& client =
            reinterpret_cast<NCCALCSIZE_PARAMS*>(event->lParam)->rgrc[0];
        if (IsZoomed(hwnd)) {
          MONITORINFO monitor{sizeof(MONITORINFO)};
          if (GetMonitorInfoW(
                  MonitorFromRect(&client, MONITOR_DEFAULTTONEAREST),
                  &monitor)) {
            client = monitor.rcWork;
          }
        }
        *result = 0;
        return true;
      }
      break;
    case WM_DPICHANGED:
      updateFrameInset();
      break;
    case WM_NCHITTEST: {
      if (!result) {
        return false;
      }
      POINT point{GET_X_LPARAM(event->lParam), GET_Y_LPARAM(event->lParam)};
      ScreenToClient(hwnd, &point);
      const bool zoomed = IsZoomed(hwnd) != FALSE;
      const bool fullscreen =
          !zoomed && window_->visibility() == QWindow::FullScreen;
      if (!zoomed && !fullscreen) {
        RECT client{};
        GetClientRect(hwnd, &client);
        const UINT dpi = GetDpiForWindow(hwnd);
        const int padding = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
        const int horizontal =
            GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) + padding;
        const int vertical =
            GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + padding;
        const bool left = window_->minimumWidth() != window_->maximumWidth() &&
                          point.x < horizontal;
        const bool right = window_->minimumWidth() != window_->maximumWidth() &&
                           point.x >= client.right - horizontal;
        const bool top = window_->minimumHeight() != window_->maximumHeight() &&
                         point.y < vertical;
        const bool bottom =
            window_->minimumHeight() != window_->maximumHeight() &&
            point.y >= client.bottom - vertical;
        if (left || right || top || bottom) {
          if (left) {
            *result = top ? HTTOPLEFT : bottom ? HTBOTTOMLEFT : HTLEFT;
          } else if (right) {
            *result = top ? HTTOPRIGHT : bottom ? HTBOTTOMRIGHT : HTRIGHT;
          } else {
            *result = top ? HTTOP : HTBOTTOM;
          }
          return true;
        }
      }
      const qreal scale = window_->devicePixelRatio();
      const QPointF scene_pos(point.x / scale, point.y / scale);
      *result = HTCLIENT;
      if (!fullscreen && banner_ && banner_->isVisible()) {
        const QRectF banner_rect = banner_->mapRectToScene(
            QRectF(0.0, 0.0, banner_->width(), banner_->height()));
        if (banner_rect.contains(scene_pos)) {
          auto contains_item = [&](QQuickItem* item) {
            if (!item || !item->isVisible()) {
              return false;
            }
            return item
                ->mapRectToScene(
                    QRectF(0.0, 0.0, item->width(), item->height()))
                .contains(scene_pos);
          };
          if (maximize_button_ && maximize_button_->isEnabled() &&
              contains_item(maximize_button_)) {
            *result = HTMAXBUTTON;
            return true;
          }
          if (contains_item(navigation_) || contains_item(window_controls_)) {
            return true;
          }
          *result = HTCAPTION;
        }
      }
      return true;
    }
    case WM_NCMOUSEMOVE: {
      const bool over_max = event->wParam == HTMAXBUTTON;
      if (over_max && !maximize_hovered_) {
        TRACKMOUSEEVENT tracking{sizeof(TRACKMOUSEEVENT),
                                 TME_LEAVE | TME_NONCLIENT, hwnd, 0};
        TrackMouseEvent(&tracking);
      }
      setMaximizeHoverPress(over_max, over_max ? maximize_pressed_ : false);
      break;
    }
    case WM_NCLBUTTONDOWN:
    case WM_NCLBUTTONDBLCLK:
      // 拦截 HTMAXBUTTON 双击，避免快速连点最大化/还原时落入 DefWindowProc。
      if (event->wParam == HTMAXBUTTON) {
        setMaximizeHoverPress(true, true);
        if (result) {
          *result = 0;
        }
        return true;
      }
      break;
    case WM_NCLBUTTONUP:
      if (maximize_pressed_) {
        const bool over_max = event->wParam == HTMAXBUTTON;
        // 尺寸变化后窗口可能离开光标位置，抬起时统一清除悬停态。
        setMaximizeHoverPress(false, false);
        if (over_max) {
          toggleMaximize();
        }
        if (result) {
          *result = 0;
        }
        return true;
      }
      break;
    case WM_MOUSEMOVE:
    case WM_NCMOUSELEAVE:
    case WM_CANCELMODE:
      setMaximizeHoverPress(false, false);
      break;
    default:
      break;
  }
#else
  Q_UNUSED(event_type)
  Q_UNUSED(message)
  Q_UNUSED(result)
#endif
  return false;
}
