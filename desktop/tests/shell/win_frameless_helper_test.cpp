/** @file win_frameless_helper_test.cpp
 *  @brief 验证 WinFramelessHelper 最大化切换及 Windows 原生消息过滤空 result
 * 指针安全性。
 */

#include "shell/win_frameless_helper.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QGuiApplication>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <cstdio>
#include <cstdlib>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

using namespace Qt::StringLiterals;

namespace {

void Require(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
  }
}

template <typename Predicate>
bool WaitUntil(Predicate predicate, int timeout_ms = 1000) {
  QElapsedTimer timer;
  timer.start();
  while (!predicate() && timer.elapsed() < timeout_ms) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
  }
  return predicate();
}

void TestToggleMaximize(WinFramelessHelper& chrome, QQuickWindow& window) {
  Require(!chrome.maximized(), "window should start unmaximized");
  chrome.toggleMaximize();
  QCoreApplication::processEvents();
  Require(WaitUntil([&] {
            return chrome.maximized() &&
                   window.windowStates().testFlag(Qt::WindowMaximized);
          }),
          "toggleMaximize must maximize window");
  chrome.toggleMaximize();
  QCoreApplication::processEvents();
  Require(WaitUntil([&] {
            return !chrome.maximized() &&
                   window.visibility() == QWindow::Windowed;
          }),
          "toggleMaximize must restore window");
}

#ifdef Q_OS_WIN
MSG MakeMsg(HWND hwnd, UINT message, WPARAM w_param = 0, LPARAM l_param = 0) {
  MSG msg{};
  msg.hwnd = hwnd;
  msg.message = message;
  msg.wParam = w_param;
  msg.lParam = l_param;
  return msg;
}

void TestDirectNativeEventFilter(WinFramelessHelper& chrome,
                                 QQuickWindow& window) {
  const auto hwnd = reinterpret_cast<HWND>(window.winId());
  Require(hwnd != nullptr, "window must have a non-null winId");
  const QByteArray event_type = "windows_generic_MSG";

  // 1. 排队 WM_NCLBUTTONDOWN + WM_NCLBUTTONUP（result == nullptr）最大化。
  MSG down = MakeMsg(hwnd, WM_NCLBUTTONDOWN, HTMAXBUTTON, 0);
  MSG up = MakeMsg(hwnd, WM_NCLBUTTONUP, HTMAXBUTTON, 0);
  Require(chrome.nativeEventFilter(event_type, &down, nullptr),
          "queued WM_NCLBUTTONDOWN on HTMAXBUTTON must be consumed");
  Require(chrome.maximizePressed(),
          "WM_NCLBUTTONDOWN on HTMAXBUTTON must set maximizePressed");
  Require(chrome.nativeEventFilter(event_type, &up, nullptr),
          "queued WM_NCLBUTTONUP on HTMAXBUTTON must be consumed");
  Require(!chrome.maximizePressed() && !chrome.maximizeHovered(),
          "WM_NCLBUTTONUP must clear maximize hover and press state");
  Require(WaitUntil([&] { return chrome.maximized(); }),
          "queued HTMAXBUTTON click must maximize window");

  // 2. 排队 WM_NCLBUTTONDBLCLK + WM_NCLBUTTONUP（result == nullptr）还原。
  MSG dbl = MakeMsg(hwnd, WM_NCLBUTTONDBLCLK, HTMAXBUTTON, 0);
  Require(chrome.nativeEventFilter(event_type, &dbl, nullptr),
          "queued WM_NCLBUTTONDBLCLK on HTMAXBUTTON must be consumed");
  Require(chrome.maximizePressed(),
          "WM_NCLBUTTONDBLCLK on HTMAXBUTTON must set maximizePressed");
  Require(chrome.nativeEventFilter(event_type, &up, nullptr),
          "queued WM_NCLBUTTONUP after dblclk must be consumed");
  Require(WaitUntil([&] { return !chrome.maximized(); }),
          "queued HTMAXBUTTON dblclk release must restore window");

  // 3. WndProc 非空 result 路径应写入 0。
  qintptr result = -1;
  Require(chrome.nativeEventFilter(event_type, &down, &result),
          "WM_NCLBUTTONDOWN with non-null result must be consumed");
  Require(result == 0, "WM_NCLBUTTONDOWN must write *result = 0");
  result = -1;
  Require(chrome.nativeEventFilter(event_type, &up, &result),
          "WM_NCLBUTTONUP with non-null result must be consumed");
  Require(result == 0, "WM_NCLBUTTONUP must write *result = 0");
  Require(WaitUntil([&] { return chrome.maximized(); }),
          "non-null result HTMAXBUTTON click must maximize window");
  chrome.toggleMaximize();
  Require(WaitUntil([&] { return !chrome.maximized(); }),
          "toggleMaximize must restore window after native click test");

  // 4. HTCAPTION 的按下与双击应放行给系统。
  MSG cap_down = MakeMsg(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
  MSG cap_dbl = MakeMsg(hwnd, WM_NCLBUTTONDBLCLK, HTCAPTION, 0);
  Require(!chrome.nativeEventFilter(event_type, &cap_down, nullptr),
          "WM_NCLBUTTONDOWN on HTCAPTION must pass through");
  Require(!chrome.nativeEventFilter(event_type, &cap_dbl, nullptr),
          "WM_NCLBUTTONDBLCLK on HTCAPTION must pass through");
  Require(!chrome.maximizePressed(),
          "HTCAPTION messages must not set maximizePressed");

  // 5. WM_NCCALCSIZE / WM_NCHITTEST 在 result == nullptr 时不得解引用。
  NCCALCSIZE_PARAMS params{};
  MSG calc_size =
      MakeMsg(hwnd, WM_NCCALCSIZE, TRUE, reinterpret_cast<LPARAM>(&params));
  MSG hit_test = MakeMsg(hwnd, WM_NCHITTEST, 0, 0);
  Require(!chrome.nativeEventFilter(event_type, &calc_size, nullptr),
          "WM_NCCALCSIZE with null result must pass through safely");
  Require(!chrome.nativeEventFilter(event_type, &hit_test, nullptr),
          "WM_NCHITTEST with null result must pass through safely");
}

void TestLiveWin32Queue(WinFramelessHelper& chrome, QQuickWindow& window) {
  window.show();
  Require(WaitUntil([&] { return window.isVisible() && window.handle(); }),
          "window must become visible under windows QPA");
  const auto hwnd = reinterpret_cast<HWND>(window.winId());
  Require(hwnd != nullptr, "visible window must have a valid HWND");
  Require(!chrome.maximized(), "live window must start unmaximized");

  Require(PostMessageW(hwnd, WM_NCLBUTTONDOWN, HTMAXBUTTON, 0) != FALSE,
          "PostMessageW WM_NCLBUTTONDOWN failed");
  Require(WaitUntil([&] { return chrome.maximizePressed(); }),
          "live queued WM_NCLBUTTONDOWN must set maximizePressed");

  Require(PostMessageW(hwnd, WM_NCLBUTTONUP, HTMAXBUTTON, 0) != FALSE,
          "PostMessageW WM_NCLBUTTONUP failed");
  Require(WaitUntil(
              [&] { return !chrome.maximizePressed() && chrome.maximized(); }),
          "live queued WM_NCLBUTTONUP must maximize window");

  Require(PostMessageW(hwnd, WM_NCLBUTTONDBLCLK, HTMAXBUTTON, 0) != FALSE,
          "PostMessageW WM_NCLBUTTONDBLCLK failed");
  Require(PostMessageW(hwnd, WM_NCLBUTTONUP, HTMAXBUTTON, 0) != FALSE,
          "PostMessageW WM_NCLBUTTONUP after dblclk failed");
  Require(WaitUntil([&] {
            return !chrome.maximized() &&
                   window.visibility() == QWindow::Windowed;
          }),
          "live queued HTMAXBUTTON dblclk must restore window");

  window.close();
}
#endif

}  // namespace

int main(int argc, char** argv) {
  QGuiApplication app(argc, argv);
  if (QGuiApplication::platformName() == u"offscreen"_s) {
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
  }
  QQuickWindow window;
  window.resize(640, 480);
  WinFramelessHelper chrome;
  chrome.attach(&window);
  window.create();

  TestToggleMaximize(chrome, window);
#ifdef Q_OS_WIN
  TestDirectNativeEventFilter(chrome, window);
  if (chrome.usesIntegratedChrome()) {
    TestLiveWin32Queue(chrome, window);
  }
#endif
  return 0;
}
