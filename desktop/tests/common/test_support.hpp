/** @file test_support.hpp
 *  @brief 桌面测试共享的断言、事件泵与 QQuickItem 查找辅助函数。
 */

#pragma once

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QList>
#include <QString>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

#ifdef QT_QUICK_LIB
#include <QQuickItem>
#endif

namespace test_support {

inline void Require(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", message);
    std::exit(1);
  }
}

inline void Require(bool condition, const QString& message) {
  if (!condition) {
    const QByteArray utf8 = message.toUtf8();
    std::fprintf(stderr, "%s\n", utf8.constData());
    std::exit(1);
  }
}

inline void RequireOrThrow(bool condition, const QString& message) {
  if (!condition) {
    throw std::runtime_error(message.toStdString());
  }
}

inline void SettleEvents(int passes = 6) {
  for (int i = 0; i < passes; ++i) {
    QCoreApplication::sendPostedEvents();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
  }
}

template <typename Pred>
inline bool WaitUntil(Pred&& pred, int timeoutMs = 5000) {
  QElapsedTimer timer;
  timer.start();
  while (!pred() && timer.elapsed() < timeoutMs) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
  }
  return pred();
}

#ifdef QT_QUICK_LIB
inline QQuickItem* FindVisualItem(QQuickItem* parent, const QString& name) {
  if (!parent) return nullptr;
  if (parent->objectName() == name) return parent;
  for (QQuickItem* child : parent->childItems()) {
    if (auto* hit = FindVisualItem(child, name)) {
      return hit;
    }
  }
  return nullptr;
}

inline void CollectVisualItems(QQuickItem* parent, const QString& name,
                               QList<QQuickItem*>& out) {
  if (!parent) return;
  if (parent->objectName() == name) out.append(parent);
  for (QQuickItem* child : parent->childItems()) {
    CollectVisualItems(child, name, out);
  }
}
#endif

}  // namespace test_support
