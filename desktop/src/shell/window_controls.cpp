/** @file window_controls.cpp
 *  @brief 绘制工作台顶栏的窗口按钮并处理窗口操作。
 */

#include "window_controls.hpp"

#include <QAbstractButton>
#include <QColor>
#include <QEvent>
#include <QHBoxLayout>
#include <QPalette>
#include <QPainter>
#include <QPolygonF>
#include <QVariant>

using namespace Qt::StringLiterals;

namespace {
enum class CaptionAction { Minimize, Maximize, Restore, Close };

QColor Blend(const QColor& background, const QColor& ink, qreal opacity) {
  const auto channel = [opacity](int base, int tone) { return qRound(base + (tone - base) * opacity); };
  return {channel(background.red(), ink.red()), channel(background.green(), ink.green()),
          channel(background.blue(), ink.blue())};
}
}  // namespace

class WindowControls::CaptionButton : public QAbstractButton {
 public:
  CaptionButton(CaptionAction action, const QString& name, const QString& label, QWidget* parent)
      : QAbstractButton(parent), action_(action) {
    setObjectName(name);
    setFocusPolicy(Qt::StrongFocus);
    setFixedSize(38, 26);
    SetAction(action, label);
  }

  void SetAction(CaptionAction action, const QString& label) {
    action_ = action;
    setAccessibleName(label);
    setToolTip(label);
    update();
  }

  void SetColors(const QColor& background, const QColor& ink, const QColor& focus) {
    hover_ = Blend(background, ink, 0.10);
    pressed_ = Blend(background, ink, 0.20);
    ink_ = ink;
    focus_ = focus;
    update();
  }

 protected:
  bool event(QEvent* event) override {
    const bool handled = QAbstractButton::event(event);
    if (event->type() == QEvent::Enter || event->type() == QEvent::Leave ||
        event->type() == QEvent::DynamicPropertyChange) {
      update();
    }
    return handled;
  }

  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF bounds = QRectF(rect()).adjusted(1, 1, -1, -1);
    const bool pressed = isDown() || property("nativePress").toBool();
    const bool highlight = underMouse() || property("nativeHover").toBool() || pressed;
    const bool close_highlight = highlight && action_ == CaptionAction::Close;
    if (highlight || hasFocus()) {
      const QColor close_background(pressed ? "#942520" : "#b32d28");
      const QColor background = close_highlight ? close_background : (pressed ? pressed_ : hover_);
      painter.setBrush(highlight ? QBrush(background) : QBrush(Qt::NoBrush));
      painter.setPen(hasFocus() ? QPen(close_highlight ? QColor(Qt::white) : focus_, 1.5) : QPen(Qt::NoPen));
      painter.drawRoundedRect(bounds, 5, 5);
    }

    painter.translate(bounds.center());
    const auto scale = height() / 26.0;
    painter.scale(scale, scale);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(close_highlight ? QColor(Qt::white) : ink_, 1.25, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    switch (action_) {
      case CaptionAction::Minimize:
        painter.drawLine(QPointF(-5.5, 0), QPointF(5.5, 0));
        break;
      case CaptionAction::Maximize:
        painter.drawRect(QRectF(-5.5, -5.5, 11, 11));
        break;
      case CaptionAction::Restore:
        painter.drawPolyline(QPolygonF{{-2.5, -2.5}, {-2.5, -5.5}, {5.5, -5.5}, {5.5, 2.5}, {2.5, 2.5}});
        painter.drawRect(QRectF(-5.5, -2.5, 8, 8));
        break;
      case CaptionAction::Close:
        painter.drawLine(QPointF(-5, -5), QPointF(5, 5));
        painter.drawLine(QPointF(-5, 5), QPointF(5, -5));
        break;
    }
  }

 private:
  CaptionAction action_;
  QColor hover_;
  QColor pressed_;
  QColor ink_;
  QColor focus_;
};

WindowControls::WindowControls(QWidget* window, QWidget* parent)
    : QWidget(parent), window_(window),
      minimize_(new CaptionButton(CaptionAction::Minimize, u"windowMinimize"_s, u"最小化"_s, this)),
      maximize_(new CaptionButton(CaptionAction::Maximize, u"windowMaximize"_s, u"最大化"_s, this)),
      close_(new CaptionButton(CaptionAction::Close, u"windowClose"_s, u"关闭"_s, this)) {
  auto* row = new QHBoxLayout(this);
  row->setContentsMargins(0, 0, 0, 0);
  row->setSpacing(2);
  row->addWidget(minimize_);
  row->addWidget(maximize_);
  row->addWidget(close_);

  connect(minimize_, &QAbstractButton::clicked, window_, &QWidget::showMinimized);
  connect(maximize_, &QAbstractButton::clicked, this, [this] {
    if (window_->isMaximized()) { window_->showNormal(); }
    else { window_->showMaximized(); }
  });
  connect(close_, &QAbstractButton::clicked, window_, &QWidget::close);
  window_->installEventFilter(this);
  UpdateMaximizeButton();
  setColors(palette().window().color(), palette().windowText().color(), palette().highlight().color());
}

QAbstractButton* WindowControls::maximizeButton() const { return maximize_; }

void WindowControls::setColors(const QColor& background, const QColor& ink, const QColor& focus) {
  for (auto* button : {minimize_, maximize_, close_}) { button->SetColors(background, ink, focus); }
}

bool WindowControls::eventFilter(QObject* watched, QEvent* event) {
  if (watched == window_ && event->type() == QEvent::WindowStateChange) { UpdateMaximizeButton(); }
  return QWidget::eventFilter(watched, event);
}

void WindowControls::UpdateMaximizeButton() {
  const bool maximized = window_->isMaximized();
  maximize_->SetAction(maximized ? CaptionAction::Restore : CaptionAction::Maximize,
                       maximized ? u"还原"_s : u"最大化"_s);
}
