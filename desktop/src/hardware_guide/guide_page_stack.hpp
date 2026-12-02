/** @file guide_page_stack.hpp
 *  @brief 仅由当前页决定尺寸的引导页面容器。
 */

#pragma once

#include <QVBoxLayout>
#include <QWidget>

/** 切换页面时只让当前页参与布局，避免隐藏参数页撑高试转界面。 */
class GuidePageStack final : public QWidget {
 public:
  GuidePageStack() : pages_(new QVBoxLayout(this)) {
    pages_->setContentsMargins(0, 0, 0, 0);
    pages_->setSpacing(0);
  }
  QWidget* currentWidget() const { return current_; }
  /** 接管 page 的 Qt 父子关系，首个页面默认可见。page 须非空。 */
  void addWidget(QWidget* page) {
    pages_->addWidget(page);
    if (!current_) current_ = page;
    page->setVisible(page == current_);
  }
  /** 显示已添加的页面；index 须在页面范围内。 */
  void setCurrentIndex(int index) {
    setCurrentWidget(pages_->itemAt(index)->widget());
  }
  /** 显示已添加的 page；调用前须至少添加一个页面。 */
  void setCurrentWidget(QWidget* page) {
    if (current_ == page) return;
    current_->hide();
    current_ = page;
    page->show();
    updateGeometry();
  }

 private:
  QVBoxLayout* pages_;
  QWidget* current_ = nullptr;
};
