/** @file proportional_ui.cpp
 *  @brief 缓存原生界面设计度量并合并处理窗口缩放和动态控件创建。
 */

#include "proportional_ui.hpp"

#include <QChildEvent>
#include <QCoreApplication>
#include <QDialog>
#include <QFont>
#include <QFormLayout>
#include <QGridLayout>
#include <QHash>
#include <QLayout>
#include <QRegularExpression>
#include <QSpacerItem>
#include <QTimer>
#include <QVariant>
#include <QWidget>
#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace {
int Scaled(int value, qreal factor) { return qRound(value * factor); }

QSize Scaled(QSize size, qreal factor) {
  return {Scaled(size.width(), factor), Scaled(size.height(), factor)};
}

QString ScaledSheet(const QString& sheet, qreal factor) {
  static const QRegularExpression pixels(
      QStringLiteral(R"((-?\d+(?:\.\d+)?)px\b)"));
  QString result;
  qsizetype offset = 0;
  auto matches = pixels.globalMatch(sheet);
  while (matches.hasNext()) {
    const auto match = matches.next();
    result += sheet.mid(offset, match.capturedStart() - offset);
    result += QString::number(match.captured(1).toDouble() * factor, 'f', 3);
    result += QStringLiteral("px");
    offset = match.capturedEnd();
  }
  return result + sheet.mid(offset);
}

auto FontSizeMask() {
  static const auto mask = [] {
    QFont font;
    font.setPixelSize(1);
    return font.resolveMask();
  }();
  return mask;
}

QFont DesignFont(QWidget* widget, bool font_root) {
  auto font = widget->font();
  if (!font_root && widget->parentWidget()) {
    const auto inherited = widget->parentWidget()->font();
    const bool same_pixels =
        font.pixelSize() > 0 && font.pixelSize() == inherited.pixelSize();
    const bool same_points = font.pixelSize() < 0 &&
                             inherited.pixelSize() < 0 &&
                             font.pointSizeF() == inherited.pointSizeF();
    // Qt 的公开掩码包含祖先字号；相同字号交给继承，避免动态加粗标签重复缩放。
    if (same_pixels || same_points)
      font.setResolveMask(font.resolveMask() & ~FontSizeMask());
  }
  return font;
}

QFont ScaledFont(QFont font, qreal factor, bool font_root) {
  if (font_root || (font.resolveMask() & FontSizeMask())) {
    if (font.pixelSize() > 0)
      font.setPixelSize(std::max(1, Scaled(font.pixelSize(), factor)));
    else
      font.setPointSizeF(font.pointSizeF() * factor);
  }
  return font;
}
}  // namespace

struct ProportionalUi::Impl {
  struct Widget {
    QSize minimum, maximum, icon, dialog_size;
    std::optional<QFont> font;
    std::optional<qreal> dialog_factor;
    bool font_root = false;
    bool dialog = false;
  };
  struct Layout {
    QMargins margins;
    int horizontal, vertical;
    QHash<QSpacerItem*, QSize> spacers;
  };

  Impl(ProportionalUi* owner, QWidget* root)
      : owner(owner), root(root), resize_timer(owner) {
    resize_timer.setSingleShot(true);
    resize_timer.setInterval(80);
    QObject::connect(&resize_timer, &QTimer::timeout, owner,
                     [this] { this->owner->refresh(); });
  }

  qreal targetFactor() const {
    return std::min(root->contentsRect().width() / 1280.0,
                    root->contentsRect().height() / 720.0);
  }

  bool excluded(QObject* object) const {
    for (auto* current = object; current; current = current->parent()) {
      if (auto* widget = qobject_cast<QWidget*>(current)) {
        if (widget->windowType() == Qt::Popup ||
            widget->windowType() == Qt::ToolTip)
          return true;
        if (current != object &&
            widget->property("ownsProportionalMetrics").toBool())
          return true;
      }
      if (current == root) break;
    }
    return false;
  }

  void capture(QObject* object) {
    if (!qobject_cast<QWidget*>(object) && !qobject_cast<QLayout*>(object))
      return;
    if (excluded(object)) return;
    object->installEventFilter(owner);
    if (auto* widget = qobject_cast<QWidget*>(object)) {
      if (!widgets.contains(widget)) {
        Widget design;
        design.minimum = widget->minimumSize();
        design.maximum = widget->maximumSize();
        design.icon = widget->property("iconSize").toSize();
        design.dialog = qobject_cast<QDialog*>(widget) != nullptr;
        design.font_root = widget == root || design.dialog;
        if (design.font_root || widget->testAttribute(Qt::WA_SetFont))
          design.font = DesignFont(widget, design.font_root);
        if (design.dialog && widget->testAttribute(Qt::WA_Resized))
          design.dialog_size = widget->size();
        widgets.insert(widget, design);
        metrics_dirty = true;
        QObject::connect(widget, &QObject::destroyed, owner,
                         [this, widget] { widgets.remove(widget); });
      }
      if (widget->property("ownsProportionalMetrics").toBool()) return;
    }
    if (auto* layout = qobject_cast<QLayout*>(object);
        layout && !layouts.contains(layout)) {
      int horizontal = layout->spacing(), vertical = horizontal;
      if (auto* grid = qobject_cast<QGridLayout*>(layout)) {
        horizontal = grid->horizontalSpacing();
        vertical = grid->verticalSpacing();
      } else if (auto* form = qobject_cast<QFormLayout*>(layout)) {
        horizontal = form->horizontalSpacing();
        vertical = form->verticalSpacing();
      }
      layouts.insert(layout,
                     {layout->contentsMargins(), horizontal, vertical, {}});
      metrics_dirty = true;
      QObject::connect(layout, &QObject::destroyed, owner,
                       [this, layout] { layouts.remove(layout); });
    }
    if (auto* layout = qobject_cast<QLayout*>(object)) {
      auto& design = layouts[layout];
      QHash<QSpacerItem*, QSize> spacers;
      for (int i = 0; i < layout->count(); ++i) {
        if (auto* spacer = layout->itemAt(i)->spacerItem())
          spacers.insert(spacer,
                         design.spacers.value(spacer, spacer->sizeHint()));
      }
      if (design.spacers != spacers) metrics_dirty = true;
      design.spacers = std::move(spacers);
    }
    for (auto* child : object->children()) capture(child);
  }

  void schedule() {
    if (applying) return;
    resize_timer.stop();
    if (pending) return;
    pending = true;
    QTimer::singleShot(0, owner, [this] {
      pending = false;
      owner->refresh();
    });
  }

  ProportionalUi* owner;
  QWidget* root;
  QTimer resize_timer;
  QHash<QWidget*, Widget> widgets;
  QHash<QLayout*, Layout> layouts;
  QString sheet;
  qreal factor = 1.0;
  bool metrics_dirty = true;
  bool pending = false, applying = false;
};

ProportionalUi::ProportionalUi(QWidget* root)
    : QObject(root), impl_(std::make_unique<Impl>(this, root)) {
  // QSS 默认隔断父字体传播；统一比例依赖普通控件继续继承根字体。
  QCoreApplication::setAttribute(Qt::AA_UseStyleSheetPropagationInWidgetStyles,
                                 true);
  impl_->capture(root);
}

ProportionalUi::~ProportionalUi() = default;

void ProportionalUi::setStyleSheet(const QString& design_sheet) {
  impl_->sheet = design_sheet;
  impl_->schedule();
}

qreal ProportionalUi::factor() const { return impl_->factor; }

qreal ProportionalUi::factorFor(const QWidget* widget) {
  for (auto* ancestor = widget; ancestor; ancestor = ancestor->parentWidget()) {
    if (const auto* controller = ancestor->findChild<ProportionalUi*>(
            QString{}, Qt::FindDirectChildrenOnly))
      return controller->factor();
  }
  return 1.0;
}

QString ProportionalUi::scaledStyleSheet(const QString& design_sheet,
                                         qreal factor) {
  Q_ASSERT(std::isfinite(factor) && factor > 0.0);
  return ScaledSheet(design_sheet, factor);
}

void ProportionalUi::refresh() {
  auto& state = *impl_;
  state.resize_timer.stop();
  if (state.applying || state.root->contentsRect().isEmpty()) return;
  state.applying = true;
  state.capture(state.root);
  const auto factor = state.targetFactor();
  const auto sheet = scaledStyleSheet(state.sheet, factor);
  if (!state.metrics_dirty && factor == state.factor &&
      state.root->styleSheet() == sheet) {
    state.applying = false;
    return;
  }
  state.factor = factor;
  if (const auto font = state.widgets.value(state.root).font)
    state.root->setFont(ScaledFont(*font, state.factor, true));
  if (state.root->styleSheet() != sheet) state.root->setStyleSheet(sheet);
  for (auto it = state.layouts.cbegin(); it != state.layouts.cend(); ++it) {
    if (state.excluded(it.key())) continue;
    const auto& design = it.value();
    const auto margins = design.margins;
    it.key()->setContentsMargins(Scaled(margins.left(), state.factor),
                                 Scaled(margins.top(), state.factor),
                                 Scaled(margins.right(), state.factor),
                                 Scaled(margins.bottom(), state.factor));
    const auto spacing = [&](int value) {
      return value < 0 ? value : Scaled(value, state.factor);
    };
    if (auto* grid = qobject_cast<QGridLayout*>(it.key())) {
      grid->setHorizontalSpacing(spacing(design.horizontal));
      grid->setVerticalSpacing(spacing(design.vertical));
    } else if (auto* form = qobject_cast<QFormLayout*>(it.key())) {
      form->setHorizontalSpacing(spacing(design.horizontal));
      form->setVerticalSpacing(spacing(design.vertical));
    } else {
      it.key()->setSpacing(spacing(design.horizontal));
    }
    for (auto spacer = design.spacers.cbegin(); spacer != design.spacers.cend();
         ++spacer) {
      const auto size = Scaled(spacer.value(), state.factor);
      const auto policy = spacer.key()->sizePolicy();
      spacer.key()->changeSize(size.width(), size.height(),
                               policy.horizontalPolicy(),
                               policy.verticalPolicy());
    }
    it.key()->invalidate();
  }
  for (auto it = state.widgets.cbegin(); it != state.widgets.cend(); ++it) {
    auto* widget = it.key();
    if (state.excluded(widget)) continue;
    const auto& design = it.value();
    if (widget != state.root && design.font)
      widget->setFont(ScaledFont(*design.font, state.factor, design.font_root));
    // 默认零/无限约束由当前 QSS 决定，不用初始默认值覆盖样式产生的约束。
    const auto minimum = [&](int value, int current) {
      return value == 0 ? current : Scaled(value, state.factor);
    };
    widget->setMinimumSize(
        minimum(design.minimum.width(), widget->minimumWidth()),
        minimum(design.minimum.height(), widget->minimumHeight()));
    const auto maximum = [&](int value, int current) {
      return value == QWIDGETSIZE_MAX ? current : Scaled(value, state.factor);
    };
    widget->setMaximumSize(
        maximum(design.maximum.width(), widget->maximumWidth()),
        maximum(design.maximum.height(), widget->maximumHeight()));
    if (design.icon.isValid())
      widget->setProperty("iconSize", Scaled(design.icon, state.factor));
  }
  for (auto it = state.widgets.begin(); it != state.widgets.end(); ++it) {
    auto& design = it.value();
    if (design.dialog && !state.excluded(it.key())) {
      if (design.dialog_size.isValid()) {
        if (!design.dialog_factor || *design.dialog_factor != state.factor) {
          it.key()->resize(Scaled(design.dialog_size, state.factor));
          design.dialog_factor = state.factor;
        }
      } else {
        it.key()->adjustSize();
      }
    }
  }
  state.metrics_dirty = false;
  state.applying = false;
  emit updated(state.factor);
}

bool ProportionalUi::eventFilter(QObject* watched, QEvent* event) {
  // 文档内部对象不承载设计度量，其增删不能触发整窗重排。
  if (!qobject_cast<QWidget*>(watched) && !qobject_cast<QLayout*>(watched))
    return QObject::eventFilter(watched, event);
  if (auto* widget = qobject_cast<QWidget*>(watched);
      widget && widget != impl_->root &&
      widget->property("ownsProportionalMetrics").toBool())
    return QObject::eventFilter(watched, event);
  if (!impl_->applying && !impl_->excluded(watched)) {
    if (event->type() == QEvent::ChildAdded) {
      // ChildAdded 时派生类可能尚未构造，先监听，延后读取其设计属性。
      static_cast<QChildEvent*>(event)->child()->installEventFilter(this);
      impl_->schedule();
    } else if (event->type() == QEvent::Polish) {
      // 在 QSS 将最小尺寸写回控件前缓存，避免动态控件重复乘比例。
      impl_->capture(watched);
      impl_->schedule();
    } else if (watched == impl_->root && event->type() == QEvent::Resize) {
      // 原生布局随拖动伸缩，昂贵的整窗样式只在尺寸停稳后更新。
      if (!impl_->pending) {
        if (impl_->targetFactor() != impl_->factor)
          impl_->resize_timer.start();
        else
          impl_->resize_timer.stop();
      }
    } else if (event->type() == QEvent::Show &&
               (watched == impl_->root ||
                !impl_->widgets.contains(qobject_cast<QWidget*>(watched)))) {
      impl_->schedule();
    }
  }
  return QObject::eventFilter(watched, event);
}
