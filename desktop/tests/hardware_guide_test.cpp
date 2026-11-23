/** @file hardware_guide_test.cpp
 *  @brief 验证内置测点、动画切换和 Qt 画布上的落点。
 */

#include <QApplication>
#include <QImage>
#include <QLabel>
#include <QProxyStyle>
#include <QPushButton>
#include <QVariantAnimation>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "hardware_guide_page.hpp"

using namespace Qt::StringLiterals;

namespace {
const QColor kOutline("#83e9f0");
const QColor kBlackRing("#f6fbf8");
const QColor kRedRing("#ff9c93");

void Require(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", message);
    std::exit(1);
  }
}

template <typename T>
T* Find(const HardwareGuidePage& page, const QString& name) {
  auto* child = page.findChild<T*>(name);
  Require(child != nullptr, "missing guide widget");
  return child;
}

QImage Render(QWidget* view) {
  QImage image(view->size(), QImage::Format_ARGB32_Premultiplied);
  image.fill(Qt::transparent);
  view->render(&image);
  return image;
}

QPointF Project(const QSize& view, const QRectF& source, const QPointF& point) {
  const double s =
      std::min(view.width() / source.width(), view.height() / source.height());
  return QPointF(view.width() / 2.0, view.height() / 2.0) +
         (point - source.center()) * s;
}

bool HasColorNear(const QImage& image, const QPointF& point,
                  const QColor& target) {
  const auto center = point.toPoint();
  for (int y = center.y() - 2; y <= center.y() + 2; ++y) {
    for (int x = center.x() - 2; x <= center.x() + 2; ++x) {
      const auto color = image.pixelColor(x, y);
      if (std::abs(color.red() - target.red()) < 14 &&
          std::abs(color.green() - target.green()) < 14 &&
          std::abs(color.blue() - target.blue()) < 14) {
        return true;
      }
    }
  }
  return false;
}

bool ShowsRing(const QImage& image, QRectF roi, const QPointF& pad,
               const QColor& color) {
  // 最终镜头留白 1.25 倍。圆环左侧避开从右侧进入的探针。
  const auto center = roi.center();
  roi.setSize(roi.size() * 1.25);
  roi.moveCenter(center);
  return HasColorNear(image, Project(image.size(), roi, pad) - QPointF(10, 0),
                      color);
}

bool ShowsOutline(QWidget* board, const QPointF& roi_top) {
  const auto image = Render(board);
  return HasColorNear(
      image, Project(image.size(), QRectF(0, 0, 600, 600), roi_top), kOutline);
}

class ReducedMotionStyle : public QProxyStyle {
 public:
  ReducedMotionStyle() : QProxyStyle(u"Fusion"_s) {}

  int styleHint(StyleHint hint, const QStyleOption* option,
                const QWidget* widget, QStyleHintReturn* data) const override {
    if (hint == SH_Widget_Animation_Duration) {
      return 0;
    }
    return QProxyStyle::styleHint(hint, option, widget, data);
  }
};
}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  app.setStyle(u"Fusion"_s);
  HardwareGuidePage page;
  page.resize(1100, 650);
  page.show();
  app.processEvents();

  auto* animation = Find<QVariantAnimation>(page, u"guideAnimation"_s);
  auto* play = Find<QPushButton>(page, u"primary"_s);
  auto* replay = Find<QPushButton>(page, u"guideReplay"_s);
  auto* sample = Find<QPushButton>(page, u"guideTest-current-sense"_s);
  auto* aux = Find<QPushButton>(page, u"guideTest-aux-power"_s);
  auto* active_face = Find<QLabel>(page, u"guideActiveFace"_s);
  auto* phase = Find<QLabel>(page, u"guidePhase"_s);
  auto* detail = Find<QWidget>(page, u"guideDetail"_s);
  auto* front = Find<QWidget>(page, u"guideOverview-front"_s);
  auto* back = Find<QWidget>(page, u"guideOverview-back"_s);

  const auto pos = [&page](QWidget* view) {
    return view->mapTo(&page, QPoint{});
  };
  Require(pos(front).x() > pos(detail).x() && pos(back).y() > pos(front).y(),
          "overviews not stacked to the right");
  Require(ShowsOutline(front, QPointF(205, 275)) &&
              !ShowsOutline(back, QPointF(210, 140)),
          "initial overview highlight is wrong");
  Require(animation->state() == QAbstractAnimation::Running &&
              active_face->text() == u"正面"_s,
          "logic-power guide did not start");
  play->click();
  animation->setCurrentTime(1600);
  Require(animation->state() == QAbstractAnimation::Paused &&
              phase->text().contains(u"放大"_s),
          "pause or zoom phase failed");

  const QRectF logic_roi(105, 275, 200, 150);
  animation->setCurrentTime(4300);
  const auto black_only = Render(detail);
  Require(ShowsRing(black_only, logic_roi, QPointF(245, 380), kBlackRing) &&
              !ShowsRing(black_only, logic_roi, QPointF(165, 320), kRedRing),
          "black probe must arrive first at its pad");
  play->click();
  Require(animation->state() == QAbstractAnimation::Running &&
              animation->currentTime() == 4300,
          "resume lost its position");
  page.hide();
  page.show();
  Require(animation->state() == QAbstractAnimation::Paused,
          "hidden guide did not pause");
  play->click();
  animation->setCurrentTime(animation->duration());
  const auto final = Render(detail);
  Require(ShowsRing(final, logic_roi, QPointF(245, 380), kBlackRing) &&
              ShowsRing(final, logic_roi, QPointF(165, 320), kRedRing),
          "final probes not projected onto both front pads");
  Require(animation->state() == QAbstractAnimation::Stopped,
          "guide must not loop");

  replay->click();
  Require(animation->state() == QAbstractAnimation::Running &&
              animation->currentTime() == 0 &&
              phase->text().contains(u"框选"_s),
          "replay did not restart at the full board");

  sample->click();
  Require(sample->isChecked() && ShowsOutline(front, QPointF(395, 275)),
          "sampling scene did not move the front outline");
  animation->setCurrentTime(5000);
  aux->click();
  Require(animation->currentTime() == 0 && aux->isChecked() &&
              !sample->isChecked() && active_face->text() == u"背面"_s &&
              phase->text().contains(u"框选"_s),
          "switching faces left old animation state");
  Require(!ShowsOutline(front, QPointF(395, 275)) &&
              ShowsOutline(back, QPointF(210, 140)),
          "overview outline did not follow the active face");

  page.resize(520, 600);
  app.processEvents();
  Require(pos(front).y() > pos(detail).y() && pos(back).y() > pos(front).y(),
          "narrow layout did not stack the detail and overview");
  Require(page.showFinalFrame(), "could not show final frame");
  const QRectF aux_roi(110, 140, 200, 160);
  const auto back_probes = Render(detail);
  Require(ShowsRing(back_probes, aux_roi, QPointF(250, 250), kBlackRing) &&
              ShowsRing(back_probes, aux_roi, QPointF(170, 190), kRedRing),
          "back probes do not match the pads after resizing");

  app.setStyle(new ReducedMotionStyle);
  HardwareGuidePage reduced;
  reduced.show();
  auto* reduced_animation =
      Find<QVariantAnimation>(reduced, u"guideAnimation"_s);
  Require(reduced_animation->state() == QAbstractAnimation::Stopped &&
              reduced_animation->currentTime() == reduced_animation->duration(),
          "reduced motion did not show the final frame");
}
