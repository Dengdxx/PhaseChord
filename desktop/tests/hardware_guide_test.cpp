/** @file hardware_guide_test.cpp
 *  @brief 验证工程元件映射、动画切换和 Qt 画布上的焊盘落点。
 */

#include <QApplication>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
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

QJsonObject ReadJson(const QString& path) {
  QFile file(u":/hardware-guide/"_s + path);
  Require(file.open(QIODevice::ReadOnly), "missing guide data");
  const auto data = QJsonDocument::fromJson(file.readAll());
  Require(data.isObject(), "invalid guide JSON");
  return data.object();
}

struct Fixture {
  QJsonObject guide = ReadJson(u"guide.json"_s);
  QJsonObject map = ReadJson(u"components.json"_s);

  QJsonObject scene(const QString& id) const {
    for (const auto value : guide.value(u"tests"_s).toArray()) {
      if (value.toObject().value(u"id"_s).toString() == id) {
        return value.toObject();
      }
    }
    Require(false, "missing guide scene");
    return {};
  }

  QJsonObject pad(const QJsonObject& probe) const {
    return map.value(u"components"_s)
        .toObject()
        .value(probe.value(u"component"_s).toString())
        .toObject()
        .value(u"pads"_s)
        .toObject()
        .value(probe.value(u"pad_id"_s).toString())
        .toObject();
  }

  QPointF point(const QJsonObject& scene, const QString& color) const {
    const auto probe =
        scene.value(u"probes"_s).toObject().value(color).toObject();
    const auto point = pad(probe).value(u"contact_image_px"_s).toArray();
    return {point[0].toDouble(), point[1].toDouble()};
  }

  QRectF roi(const QJsonObject& scene) const {
    const auto r = scene.value(u"roi"_s).toObject();
    return {r.value(u"x"_s).toDouble(), r.value(u"y"_s).toDouble(),
            r.value(u"width"_s).toDouble(), r.value(u"height"_s).toDouble()};
  }
};

void VerifyMapping(const Fixture& fixture) {
  Require(fixture.guide.value(u"schema_version"_s).toInt() == 2 &&
              fixture.map.value(u"board"_s).toString() == u"Board1_1"_s &&
              fixture.map.value(u"pcb"_s).toString() == u"PCB1_1"_s,
          "wrong board or guide schema");
  const auto components = fixture.map.value(u"components"_s).toObject();
  Require(components.size() == 144, "component map is incomplete");
  int pad_count = 0;
  int contact_count = 0;
  const auto board_center = fixture.map.value(u"board_outline"_s)
                                .toObject()
                                .value(u"center_mil"_s)
                                .toArray();
  for (const auto value : components) {
    const auto component = value.toObject();
    const auto face = component.value(u"face"_s).toString();
    const bool back = face == u"back"_s;
    const auto matrix =
        fixture.map.value(u"projection"_s).toObject().value(face).toArray();
    Require(matrix.size() == 6 && matrix[0].toDouble() * (back ? -1 : 1) > 0 &&
                matrix[3].toDouble() < 0,
            "bottom must use the flipped-board projection");
    Require(std::abs(board_center[0].toDouble() * matrix[0].toDouble() +
                     matrix[4].toDouble() - 1400) < 0.00001 &&
                std::abs(board_center[1].toDouble() * matrix[3].toDouble() +
                         matrix[5].toDouble() - 1400) < 0.00001,
            "board outline must be centered on both images");
    const auto position = component.value(u"position_mil"_s).toArray();
    const double angle =
        component.value(u"rotation_deg"_s).toDouble() * std::acos(-1.0) / 180;
    for (const auto pad_value : component.value(u"pads"_s).toObject()) {
      const auto pad = pad_value.toObject();
      const auto local = pad.value(u"local_mil"_s).toArray();
      const double x = local[0].toDouble();
      const double y = local[1].toDouble() * (back ? -1 : 1);
      const QPointF world(
          position[0].toDouble() + x * std::cos(angle) - y * std::sin(angle),
          position[1].toDouble() + x * std::sin(angle) + y * std::cos(angle));
      const auto stored = pad.value(u"pcb_mil"_s).toArray();
      Require(std::abs(world.x() - stored[0].toDouble()) < 0.00001 &&
                  std::abs(world.y() - stored[1].toDouble()) < 0.00001,
              "pad rotation or bottom footprint transform is wrong");
      const auto image = pad.value(u"image_px"_s).toArray();
      Require(
          std::abs(world.x() * matrix[0].toDouble() + matrix[4].toDouble() -
                   image[0].toDouble()) < 0.00001 &&
              std::abs(world.y() * matrix[3].toDouble() + matrix[5].toDouble() -
                       image[1].toDouble()) < 0.00001,
          "pad does not project onto its source image coordinate");
      if (pad.contains(u"contact_local_mil"_s)) {
        const auto contact = pad.value(u"contact_local_mil"_s).toArray();
        const auto contact_world = pad.value(u"contact_pcb_mil"_s).toArray();
        const auto contact_image = pad.value(u"contact_image_px"_s).toArray();
        Require(contact.size() == 2 && contact_world.size() == 2 &&
                    contact_image.size() == 2,
                "contact coordinates are incomplete");
        const double lx = contact[0].toDouble();
        const double ly = contact[1].toDouble() * (back ? -1 : 1);
        const QPointF world_contact(
            position[0].toDouble() + lx * std::cos(angle) -
                ly * std::sin(angle),
            position[1].toDouble() + lx * std::sin(angle) +
                ly * std::cos(angle));
        Require(std::abs(world_contact.x() - contact_world[0].toDouble()) <
                        0.00001 &&
                    std::abs(world_contact.y() - contact_world[1].toDouble()) <
                        0.00001 &&
                    std::abs(world_contact.x() * matrix[0].toDouble() +
                             matrix[4].toDouble() -
                             contact_image[0].toDouble()) < 0.00001 &&
                    std::abs(world_contact.y() * matrix[3].toDouble() +
                             matrix[5].toDouble() -
                             contact_image[1].toDouble()) < 0.00001,
                "contact must use the same footprint and image projection as "
                "its pad");
        const double pad_angle =
            -pad.value(u"rotation_deg"_s).toDouble() * std::acos(-1.0) / 180;
        const double dx = contact[0].toDouble() - local[0].toDouble();
        const double dy = contact[1].toDouble() - local[1].toDouble();
        const double px = dx * std::cos(pad_angle) - dy * std::sin(pad_angle);
        const double py = dx * std::sin(pad_angle) + dy * std::cos(pad_angle);
        const auto shape = pad.value(u"shape"_s).toArray();
        // 当前八个触点使用矩形焊盘；保留 2 mil 边距，避免落在轮廓或圆角边缘。
        Require(shape[0].toString() == u"RECT"_s &&
                    std::abs(px) < shape[1].toDouble() / 2 - 2 &&
                    std::abs(py) < shape[2].toDouble() / 2 - 2,
                "contact must lie inside its own electrical pad");
        ++contact_count;
      }
      ++pad_count;
    }
  }
  Require(pad_count == 506 && contact_count == 8,
          "electrical pad map or guide contact map is incomplete");
  const auto faces =
      fixture.guide.value(u"board"_s).toObject().value(u"faces"_s).toObject();
  for (auto it = faces.begin(); it != faces.end(); ++it) {
    const auto face = it.value().toObject();
    QImage image(u":/hardware-guide/"_s + face.value(u"asset"_s).toString());
    Require(image.size() == QSize(2800, 2800) &&
                image.width() == face.value(u"width"_s).toInt() &&
                image.height() == face.value(u"height"_s).toInt(),
            "engineering image dimensions do not match the guide");
    const auto transparent_band = [&image](int begin, int end) {
      for (int y = begin; y < end; ++y) {
        for (int x = 0; x < image.width(); ++x) {
          if (image.pixelColor(x, y).alpha() != 0) {
            return false;
          }
        }
      }
      return true;
    };
    Require(image.hasAlphaChannel() && image.pixelColor(0, 0).alpha() == 0 &&
                transparent_band(0, 64) && transparent_band(2736, 2800),
            "board background and former header/footer must be transparent");
    const auto matrix =
        fixture.map.value(u"projection"_s).toObject().value(it.key()).toArray();
    const auto power = components.value(u"Power_24V"_s).toObject();
    const auto point = power.value(u"position_mil"_s).toArray();
    const QPoint center(qRound(point[0].toDouble() * matrix[0].toDouble() +
                               matrix[4].toDouble()),
                        qRound(point[1].toDouble() * matrix[3].toDouble() +
                               matrix[5].toDouble()));
    const auto not_visible = [&image](const QPoint& point) {
      return !image.rect().contains(point) ||
             image.pixelColor(point).alpha() == 0;
    };
    Require(not_visible(center), "XT30 body must not appear outside the board");
    for (const auto value : power.value(u"pads"_s).toObject()) {
      const auto pad = value.toObject();
      if (pad.value(u"pin"_s).toString() == u"3"_s ||
          pad.value(u"pin"_s).toString() == u"4"_s) {
        const auto world = pad.value(u"pcb_mil"_s).toArray();
        Require(not_visible(
                    QPoint(qRound(world[0].toDouble() * matrix[0].toDouble() +
                                  matrix[4].toDouble()),
                           qRound(world[1].toDouble() * matrix[3].toDouble() +
                                  matrix[5].toDouble()))),
                "XT30 off-board mounting pads must not remain visible");
      }
    }
  }
  for (const auto value : fixture.guide.value(u"tests"_s).toArray()) {
    const auto scene = value.toObject();
    for (const auto color : {u"red"_s, u"black"_s}) {
      const auto probe =
          scene.value(u"probes"_s).toObject().value(color).toObject();
      const auto pad = fixture.pad(probe);
      const auto component =
          components.value(probe.value(u"component"_s).toString()).toObject();
      Require(component.value(u"face"_s) == scene.value(u"face"_s) &&
                  component.value(u"sheet"_s).toString().startsWith(u"P"_s) &&
                  pad.value(u"pin"_s) == probe.value(u"pin"_s) &&
                  pad.value(u"net"_s) == probe.value(u"net"_s) &&
                  pad.value(u"schematic_net"_s) == probe.value(u"net"_s) &&
                  fixture.roi(scene).contains(fixture.point(scene, color)),
              "probe must bind to a same-face schematic and PCB pad");
      const auto face =
          faces.value(scene.value(u"face"_s).toString()).toObject();
      const QImage image(u":/hardware-guide/"_s +
                         face.value(u"asset"_s).toString());
      const QPoint contact = fixture.point(scene, color).toPoint();
      for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
          const auto pixel = image.pixelColor(contact + QPoint(dx, dy));
          const auto near = [&pixel](const QColor& metal) {
            return std::abs(pixel.red() - metal.red()) < 8 &&
                   std::abs(pixel.green() - metal.green()) < 8 &&
                   std::abs(pixel.blue() - metal.blue()) < 8;
          };
          Require(pixel.alpha() == 255 &&
                      (near(QColor("#d2bd80")) || near(QColor("#a7b0b5"))),
                  "probe must touch exposed metal, not a body, label or hole");
        }
      }
    }
  }
  const auto logic =
      fixture.scene(u"logic-power"_s).value(u"probes"_s).toObject();
  const auto sample =
      fixture.scene(u"current-sense"_s).value(u"probes"_s).toObject();
  Require(
      logic.value(u"red"_s).toObject().value(u"component"_s).toString() ==
              u"C27"_s &&
          logic.value(u"red"_s).toObject().value(u"pin"_s).toString() ==
              u"1"_s &&
          logic.value(u"red"_s).toObject().value(u"net"_s).toString() ==
              u"VCC"_s &&
          sample.value(u"red"_s).toObject().value(u"component"_s).toString() ==
              u"R37"_s &&
          sample.value(u"red"_s).toObject().value(u"pin"_s).toString() ==
              u"2"_s &&
          sample.value(u"red"_s).toObject().value(u"net"_s).toString() ==
              u"IA"_s,
      "real power and logical A current anchors were replaced");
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
  return HasColorNear(image,
                      Project(image.size(), QRectF(0, 0, 2800, 2800), roi_top),
                      kOutline);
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
  const Fixture fixture;
  VerifyMapping(fixture);
  const auto logic_scene = fixture.scene(u"logic-power"_s);
  const auto sample_scene = fixture.scene(u"current-sense"_s);
  const auto aux_scene = fixture.scene(u"aux-power"_s);
  const auto analog_scene = fixture.scene(u"analog-reference"_s);
  const QRectF logic_roi = fixture.roi(logic_scene);
  const QRectF aux_roi = fixture.roi(aux_scene);
  const auto logic_red = fixture.point(logic_scene, u"red"_s);
  const auto logic_black = fixture.point(logic_scene, u"black"_s);
  const auto aux_red = fixture.point(aux_scene, u"red"_s);
  const auto aux_black = fixture.point(aux_scene, u"black"_s);
  HardwareGuidePage page;
  page.resize(1100, 650);
  page.show();
  app.processEvents();

  auto* animation = Find<QVariantAnimation>(page, u"guideAnimation"_s);
  auto* play = Find<QPushButton>(page, u"primary"_s);
  auto* replay = Find<QPushButton>(page, u"guideReplay"_s);
  auto* sample = Find<QPushButton>(page, u"guideTest-current-sense"_s);
  auto* aux = Find<QPushButton>(page, u"guideTest-aux-power"_s);
  auto* analog = Find<QPushButton>(page, u"guideTest-analog-reference"_s);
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
  auto* details = Find<QLabel>(page, u"guideProbeDetails"_s);
  auto* instructions = Find<QLabel>(page, u"guideInstructions"_s);
  auto* notice = Find<QLabel>(page, u"guideNotice"_s);
  Require(notice->text().contains(u"PCB1_1"_s) &&
              notice->text().contains(u"尚未实板核对"_s) &&
              !notice->text().contains(u"占位"_s) &&
              details->text().contains(u"C27.1 · VCC"_s) &&
              details->text().contains(u"Schematic1_1 / P2"_s),
          "engineering source and component binding must be visible");
  Require(
      ShowsOutline(front, QPointF(logic_roi.center().x(), logic_roi.top())) &&
          !ShowsOutline(back, QPointF(aux_roi.center().x(), aux_roi.top())),
      "initial overview highlight is wrong");
  Require(animation->state() == QAbstractAnimation::Running &&
              active_face->text() == u"正面"_s,
          "logic-power guide did not start");
  play->click();
  animation->setCurrentTime(1600);
  Require(animation->state() == QAbstractAnimation::Paused &&
              phase->text().contains(u"放大"_s),
          "pause or zoom phase failed");

  animation->setCurrentTime(4300);
  const auto black_only = Render(detail);
  Require(ShowsRing(black_only, logic_roi, logic_black, kBlackRing) &&
              !ShowsRing(black_only, logic_roi, logic_red, kRedRing),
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
  Require(ShowsRing(final, logic_roi, logic_black, kBlackRing) &&
              ShowsRing(final, logic_roi, logic_red, kRedRing),
          "final probes not projected onto both front pads");
  Require(animation->state() == QAbstractAnimation::Stopped,
          "guide must not loop");

  replay->click();
  Require(animation->state() == QAbstractAnimation::Running &&
              animation->currentTime() == 0 &&
              phase->text().contains(u"框选"_s),
          "replay did not restart at the full board");

  sample->click();
  const auto sample_roi = fixture.roi(sample_scene);
  Require(sample->isChecked() &&
              ShowsOutline(
                  front, QPointF(sample_roi.center().x(), sample_roi.top())) &&
              details->text().contains(u"R37.2 · IA"_s) &&
              details->text().contains(u"Schematic1_1 / P1"_s) &&
              instructions->text().contains(u"PWM 关闭"_s),
          "sampling scene must show the real schematic signal and conditions");
  Require(page.showFinalFrame(), "could not show sampling pads");
  const auto sample_probes = Render(detail);
  Require(ShowsRing(sample_probes, sample_roi,
                    fixture.point(sample_scene, u"black"_s), kBlackRing) &&
              ShowsRing(sample_probes, sample_roi,
                        fixture.point(sample_scene, u"red"_s), kRedRing),
          "sampling probes must land on C10.2 and R37.2");
  animation->setCurrentTime(5000);
  aux->click();
  Require(animation->currentTime() == 0 && aux->isChecked() &&
              !sample->isChecked() &&
              active_face->text() == u"背面（翻板视角）"_s &&
              phase->text().contains(u"框选"_s),
          "switching faces left old animation state");
  Require(
      !ShowsOutline(front,
                    QPointF(sample_roi.center().x(), sample_roi.top())) &&
          ShowsOutline(back, QPointF(aux_roi.center().x(), aux_roi.top())) &&
          details->text().contains(u"U12.1 · VCC"_s) &&
          details->text().contains(u"U12.2 · GND"_s),
      "overview and connector identity did not follow the flipped face");

  page.resize(520, 600);
  app.processEvents();
  Require(pos(front).y() > pos(detail).y() && pos(back).y() > pos(front).y(),
          "narrow layout did not stack the detail and overview");
  Require(page.showFinalFrame(), "could not show final frame");
  const auto back_probes = Render(detail);
  Require(ShowsRing(back_probes, aux_roi, aux_black, kBlackRing) &&
              ShowsRing(back_probes, aux_roi, aux_red, kRedRing),
          "back probes do not match the pads after resizing");

  analog->click();
  Require(page.showFinalFrame() && active_face->text() == u"正面"_s &&
              details->text().contains(u"C21.1 · VCCA"_s) &&
              details->text().contains(u"C21.2 · GND"_s),
          "ADC reference must remain distinct from digital VCC");
  const auto analog_probes = Render(detail);
  Require(ShowsRing(analog_probes, fixture.roi(analog_scene),
                    fixture.point(analog_scene, u"black"_s), kBlackRing) &&
              ShowsRing(analog_probes, fixture.roi(analog_scene),
                        fixture.point(analog_scene, u"red"_s), kRedRing),
          "ADC reference probes do not match C21 pads on the narrow layout");

  app.setStyle(new ReducedMotionStyle);
  HardwareGuidePage reduced;
  reduced.show();
  auto* reduced_animation =
      Find<QVariantAnimation>(reduced, u"guideAnimation"_s);
  Require(reduced_animation->state() == QAbstractAnimation::Stopped &&
              reduced_animation->currentTime() == reduced_animation->duration(),
          "reduced motion did not show the final frame");
}
