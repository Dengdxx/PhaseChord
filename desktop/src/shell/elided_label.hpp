/** @file elided_label.hpp
 *  @brief 显示单行状态与来源文字，保留可查阅的全文。
 */

#pragma once

#include <QEvent>
#include <QLabel>

// 单行标签按可用宽度省略文字，避免长消息撑开布局。
class ElidedLabel final : public QLabel {
 public:
  explicit ElidedLabel(Qt::TextElideMode mode, QWidget* parent = nullptr)
      : QLabel(parent), mode_(mode) {
    setTextFormat(Qt::PlainText);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  }

  // 更新显示的文字。即使显示被省略，提示和无障碍描述也保留全文。
  void setFullText(const QString& text) {
    if (full_text_ == text) {
      return;
    }
    full_text_ = text;
    setToolTip(text);
    setAccessibleDescription(text);
    updateText();
  }

  // 返回省略前的完整文字。
  const QString& fullText() const { return full_text_; }

 protected:
  void resizeEvent(QResizeEvent* event) override {
    QLabel::resizeEvent(event);
    updateText();
  }

  void changeEvent(QEvent* event) override {
    QLabel::changeEvent(event);
    if (event->type() == QEvent::FontChange ||
        event->type() == QEvent::StyleChange) {
      updateText();
    }
  }

 private:
  void updateText() {
    const int width = contentsRect().width() - 2 * margin();
    auto line = full_text_;
    line.replace(u'\r', u' ').replace(u'\n', u' ');
    setText(fontMetrics().elidedText(line, mode_, width));
  }

  const Qt::TextElideMode mode_;
  QString full_text_;
};
