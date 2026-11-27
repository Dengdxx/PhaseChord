/** @file hardware_guide_test.cpp
 *  @brief 验证工程元件映射、动画切换和 Qt 画布上的焊盘落点。
 */

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QLineF>
#include <QMouseEvent>
#include <QPainter>
#include <QProxyStyle>
#include <QPushButton>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVariantAnimation>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "hardware_guide/hardware_guide_page.hpp"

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

bool NearColor(const QColor& pixel, const QColor& color, int tolerance = 4) {
  return pixel.alpha() == 255 &&
         std::abs(pixel.red() - color.red()) < tolerance &&
         std::abs(pixel.green() - color.green()) < tolerance &&
         std::abs(pixel.blue() - color.blue()) < tolerance;
}

bool RasterOutlineMatches(const QImage& image, double expected_radius) {
  // 从画布中心沿四条对角射线寻找板框色，避开下方 USB1；不使用 JSON 定位搜索点。
  const QPointF origin(image.width() / 2.0, image.height() / 2.0);
  const std::array<QPointF, 4> directions{QPointF(1, 1), QPointF(-1, 1),
                                          QPointF(-1, -1), QPointF(1, -1)};
  std::array<QPointF, 4> outline;
  for (size_t i = 0; i < directions.size(); ++i) {
    QPointF sum;
    int count = 0;
    for (int r = image.width() * 0.4; r < image.width() / 2; ++r) {
      const QPoint point =
          (origin + directions[i] * (r / std::sqrt(2.0))).toPoint();
      if (NearColor(image.pixelColor(point), QColor("#9ca580"))) {
        sum += point;
        ++count;
      }
    }
    if (count == 0) {
      return false;
    }
    outline[i] = sum / count;
  }
  // 两条正交弦的中点分别给出圆心在弦上的投影，相加即可还原光栅圆心。
  const QPointF center =
      (outline[0] + outline[2] + outline[1] + outline[3]) / 2 - origin;
  double radius = 0;
  for (const auto& point : outline) {
    radius += QLineF(center, point).length() / outline.size();
  }
  return QLineF(center, origin).length() < 3 &&
         std::abs(radius - expected_radius) < 3;
}

bool OutsideBoardIsTransparent(const QImage& image, double radius,
                               const QList<QRectF>& visible_components) {
  const QPointF center(image.width() / 2.0, image.height() / 2.0);
  // 仅豁免板框的描边/抗锯齿余量，以及真实可见器件的包围盒。
  const double outside_radius_squared = (radius + 6) * (radius + 6);
  for (int y = 0; y < image.height(); ++y) {
    const auto* row = reinterpret_cast<const QRgb*>(image.constScanLine(y));
    for (int x = 0; x < image.width(); ++x) {
      if (qAlpha(row[x]) == 0 || (x - center.x()) * (x - center.x()) +
                                         (y - center.y()) * (y - center.y()) <=
                                     outside_radius_squared) {
        continue;
      }
      const QPointF point(x, y);
      if (std::none_of(
              visible_components.begin(), visible_components.end(),
              [point](const QRectF& rect) { return rect.contains(point); })) {
        return false;
      }
    }
  }
  return true;
}

bool Xt30RegionIsClear(const QImage& image, const QRectF& region, double radius,
                       const QList<QRectF>& visible_components) {
  const QRect pixels = region.toAlignedRect().intersected(image.rect());
  if (pixels.isEmpty()) {
    return false;
  }
  const QPointF center(image.width() / 2.0, image.height() / 2.0);
  for (int y = pixels.top(); y <= pixels.bottom(); ++y) {
    for (int x = pixels.left(); x <= pixels.right(); ++x) {
      // 背面的 U10 与 XT30 包围盒重叠；不能把应保留的连接器本体当成残留。
      if (std::any_of(visible_components.begin(), visible_components.end(),
                      [x, y](const QRectF& rect) {
                        return rect.contains(QPointF(x, y));
                      })) {
        continue;
      }
      const auto pixel = image.pixelColor(x, y);
      if (NearColor(pixel, QColor("#c4c1ae")) ||
          NearColor(pixel, QColor("#162b31")) ||
          (pixel.alpha() != 0 &&
           QLineF(center, QPointF(x, y)).length() > radius + 6)) {
        return false;
      }
    }
  }
  return true;
}

bool PowerPadRingIsVisible(const QImage& image, const QPointF& center,
                           double radius) {
  for (const auto direction :
       {QPointF(1, 0), QPointF(-1, 0), QPointF(0, 1), QPointF(0, -1)}) {
    const QPoint point = (center + direction * radius).toPoint();
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dx = -1; dx <= 1; ++dx) {
        const QPoint sample = point + QPoint(dx, dy);
        if (!image.rect().contains(sample) ||
            !NearColor(image.pixelColor(sample), QColor("#d2bd80"), 8)) {
          return false;
        }
      }
    }
  }
  return image.rect().contains(center.toPoint()) &&
         image.pixelColor(center.toPoint()).alpha() == 0;
}

void VerifyRaster(const QImage& image, const QJsonObject& map,
                  const QString& face) {
  const auto matrix =
      map.value(u"projection"_s).toObject().value(face).toArray();
  const double radius = map.value(u"board_outline"_s)
                            .toObject()
                            .value(u"radius_mil"_s)
                            .toDouble() *
                        std::abs(matrix[0].toDouble());
  Require(image.hasAlphaChannel() && RasterOutlineMatches(image, radius),
          "PNG board outline must be centered and match the mapped radius");
  const auto components = map.value(u"components"_s).toObject();
  const auto bounds = [](const QJsonObject& component) {
    const auto b = component.value(u"bounds_px"_s).toObject();
    return QRectF(b.value(u"x"_s).toDouble(), b.value(u"y"_s).toDouble(),
                  b.value(u"width"_s).toDouble(),
                  b.value(u"height"_s).toDouble());
  };
  QList<QRectF> visible_components;
  for (auto it = components.begin(); it != components.end(); ++it) {
    const auto component = it.value().toObject();
    if (it.key() != u"Power_24V"_s &&
        component.value(u"face"_s).toString() == face) {
      // 元件阴影偏移 3 mil，再计入描边和抗锯齿，当前投影需要 6 px 外扩。
      visible_components.append(bounds(component).adjusted(-6, -6, 6, 6));
    }
  }
  Require(OutsideBoardIsTransparent(image, radius, visible_components),
          "PNG background including former header/footer must be transparent");
  const auto power = components.value(u"Power_24V"_s).toObject();
  QRectF power_region = bounds(power);
  if (face == u"back"_s) {
    power_region.moveLeft(image.width() - power_region.right());
  }
  Require(Xt30RegionIsClear(image, power_region, radius, visible_components),
          "XT30 body or label remains in the on-canvas footprint region");
  int power_pads = 0;
  for (const auto value : power.value(u"pads"_s).toObject()) {
    const auto pad = value.toObject();
    const auto world = pad.value(u"pcb_mil"_s).toArray();
    const QPointF center(
        world[0].toDouble() * matrix[0].toDouble() + matrix[4].toDouble(),
        world[1].toDouble() * matrix[3].toDouble() + matrix[5].toDouble());
    const double pad_radius = pad.value(u"shape"_s).toArray()[1].toDouble() /
                              2 * std::abs(matrix[0].toDouble());
    if (pad.value(u"pin"_s).toString() == u"3"_s ||
        pad.value(u"pin"_s).toString() == u"4"_s) {
      // 板外安装孔整个包围盒都在画布外，这里只验证几何关系，不宣称检测了像素。
      Require(
          !QRectF(QPointF{}, image.size())
               .intersects(QRectF(center.x() - pad_radius,
                                  center.y() - pad_radius, 2 * pad_radius,
                                  2 * pad_radius)),
          "XT30 off-board mounting pads must lie wholly outside the canvas");
      continue;
    }
    const double ring_radius = pad_radius - 5 * std::abs(matrix[0].toDouble());
    Require(
        PowerPadRingIsVisible(image, center, ring_radius),
        "XT30 pins 1/2 must retain visible metal rings and transparent holes");
    ++power_pads;
    QImage erased = image;
    {
      QPainter painter(&erased);
      painter.setCompositionMode(QPainter::CompositionMode_Clear);
      painter.setPen(Qt::NoPen);
      painter.setBrush(Qt::black);
      painter.drawEllipse(center, pad_radius + 1, pad_radius + 1);
    }
    Require(!PowerPadRingIsVisible(erased, center, ring_radius),
            "missing power pad must be rejected even with unchanged metadata");
  }
  Require(power_pads == 2, "both XT30 on-board power pads must be checked");

  // 反例直接修改 PNG 像素而保持映射不变，证明图像断言能发现不同步及可见残留。
  QImage shifted(image.size(), image.format());
  shifted.fill(Qt::transparent);
  {
    QPainter painter(&shifted);
    painter.drawImage(QPoint(10, 0), image);
  }
  Require(!RasterOutlineMatches(shifted, radius),
          "shifted PNG must fail the raster centering check");
  QImage resized(image.size(), image.format());
  resized.fill(Qt::transparent);
  {
    QPainter painter(&resized);
    painter.translate(image.width() / 2.0, image.height() / 2.0);
    painter.scale(0.99, 0.99);
    painter.translate(-image.width() / 2.0, -image.height() / 2.0);
    painter.drawImage(QPoint{}, image);
  }
  Require(!RasterOutlineMatches(resized, radius),
          "resized PNG must fail the raster radius check");
  for (const auto color : {QColor("#c4c1ae"), QColor("#162b31")}) {
    QImage residue = image;
    // 此处在板框内且属于原 XT30 包围盒；透明背景检查本身不能检出这种残留。
    const QPoint point(face == u"front"_s ? 220 : image.width() - 220,
                       image.height() / 2);
    {
      QPainter painter(&residue);
      painter.fillRect(QRect(point, QSize(12, 12)), color);
    }
    Require(
        !Xt30RegionIsClear(residue, power_region, radius, visible_components),
        "on-canvas XT30 body/label residue must be rejected");
  }
  for (const auto point : {QPoint(500, 180), QPoint(700, 2680)}) {
    QImage caption = image;
    {
      QPainter painter(&caption);
      painter.setPen(Qt::white);
      painter.drawText(point, u"old header/footer"_s);
    }
    Require(!OutsideBoardIsTransparent(caption, radius, visible_components),
            "restored subtitle or footer outside the old 64px bands must be "
            "rejected");
  }
}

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
    const QImage image =
        QImage(u":/hardware-guide/"_s + face.value(u"asset"_s).toString())
            .convertToFormat(QImage::Format_ARGB32);
    Require(image.size() == QSize(2800, 2800) &&
                image.width() == face.value(u"width"_s).toInt() &&
                image.height() == face.value(u"height"_s).toInt(),
            "engineering image dimensions do not match the guide");
    VerifyRaster(image, fixture.map, it.key());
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

void VerifyWorkflowRegressions(QApplication& app) {
  HardwareGuidePage page;
  page.resize(1280, 800);
  page.show();
  app.processEvents();

  auto* record_btn = Find<QPushButton>(page, u"guideRecord"_s);
  auto* verdict = Find<QComboBox>(page, u"guideVerdict"_s);
  auto* stop_confirmed = Find<QCheckBox>(page, u"guideStopConfirmed"_s);
  auto* execute_btn = Find<QPushButton>(page, u"guideExecute"_s);

  Require(page.selectTask(u"pwm.complementary"_s),
          "controlled task pwm.complementary must be selectable");
  app.processEvents();
  Require(record_btn->isVisible() && verdict->isVisible() &&
              stop_confirmed->isVisible() && execute_btn->isVisible() &&
              !record_btn->property("guidePrimary").toBool(),
          "controlled task must retain post-execution record controls while "
          "keeping execute as primary");

  Require(page.selectTask(u"power.first-dcbus"_s) &&
              page.selectMeasurement(u"vgs-high-a"_s),
          "power.first-dcbus / vgs-high-a must be selectable");
  Require(record_btn->isVisible() &&
              record_btn->property("guidePrimary").toBool() &&
              !execute_btn->isVisible(),
          "manual task must restore record button as primary CTA");

  QTemporaryDir root;
  Require(root.isValid(), "temporary directory unavailable");
  guide::Context context;
  context.simulation = true;
  context.board_id = u"manual-board-A"_s;
  context.pcb_revision = u"unverified-engineering"_s;
  context.firmware = u"manual-build"_s;
  context.assembly = {{u"motor"_s, u"manual-motor-A"_s},
                      {u"encoder"_s, u"manual-encoder-A"_s}};
  context.supply = {{u"configuration"_s, u"manual, no approved range"_s}};
  context.mechanical = {{u"fixture"_s, u"manual-fixture"_s}};
  QString error;
  Require(page.createSession(root.path() + u"/session"_s, context, &error),
          "create session for sidebar regression failed");
  Require(page.selectTask(u"power.first-dcbus"_s) &&
              page.selectMeasurement(u"vgs-high-a"_s),
          "reselect vgs-high-a after creating session");

  auto* tasks = Find<QTreeWidget>(page, u"guideTasks"_s);
  QTreeWidgetItem* vgs_group = nullptr;
  QTreeWidgetItem* vgs_high_a_item = nullptr;
  for (QTreeWidgetItemIterator it(tasks); *it; ++it) {
    if ((*it)->data(0, Qt::UserRole + 3).toString() == u"vgs6"_s) {
      vgs_group = *it;
    }
    if ((*it)->data(0, Qt::UserRole + 2).toString() == u"vgs-high-a"_s) {
      vgs_high_a_item = *it;
    }
  }
  Require(vgs_group && vgs_high_a_item &&
              vgs_group->text(0).contains(u"（0/6）"_s) &&
              vgs_high_a_item->text(0).startsWith(u"○ "_s),
          "initial vgs6 count and leaf prefix must be 0/6 and unrecorded");

  guide::EvidenceRecord record;
  record.reading = 0.0;
  record.unit = u"V"_s;
  record.verdict = u"pending"_s;
  Require(page.recordMeasurement(record, &error),
          "record initial vgs-high-a evidence failed");
  Require(vgs_group->text(0).contains(u"（1/6）"_s) &&
              vgs_high_a_item->text(0).startsWith(u"… "_s) &&
              tasks->currentItem() == vgs_high_a_item,
          "sidebar must update vgs6 count and pending prefix in-place");

  record.observed_out_of_limit = true;
  record.verdict = u"fail"_s;
  Require(page.recordMeasurement(record, &error),
          "record failed vgs-high-a retest failed");
  Require(vgs_group->text(0).contains(u"（1/6）"_s) &&
              vgs_high_a_item->text(0).startsWith(u"✕ "_s) &&
              tasks->currentItem() == vgs_high_a_item,
          "sidebar must update failed retest prefix in-place without clearing selection");
}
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
  page.resize(1280, 800);
  page.show();
  app.processEvents();

  auto* purpose = Find<QComboBox>(page, u"guidePurpose"_s);
  const QStringList entries{u"首次上板"_s, u"测量指定信号"_s, u"排查异常"_s,
                            u"继续上次测试"_s, u"已验收板卡换机"_s};
  Require(purpose->count() == entries.size(), "missing task entry");
  for (int i = 0; i < entries.size(); ++i) {
    Require(purpose->itemText(i) == entries[i], "incorrect task entry");
  }

  auto* tasks = Find<QTreeWidget>(page, u"guideTasks"_s);
  QTreeWidgetItem* power_task = nullptr;
  for (QTreeWidgetItemIterator item(tasks); *item; ++item) {
    if ((*item)->data(0, Qt::UserRole).toString() == u"power.first-dcbus"_s) {
      power_task = *item;
    }
  }
  Require(power_task &&
              (power_task->text(0).contains(u"供电"_s) ||
               power_task->text(0).contains(u"上电"_s)) &&
              !power_task->text(0).contains(u"P0"_s),
          "task list must expose first power without requiring a legacy stage");

  QTreeWidgetItem* vgs_group = nullptr;
  int power_leaves = 0;
  for (int i = 0; i < power_task->childCount(); ++i) {
    auto* child = power_task->child(i);
    if (child->text(0).contains(u"六路 Vgs"_s)) {
      vgs_group = child;
      power_leaves += child->childCount();
    } else {
      ++power_leaves;
    }
  }
  Require(vgs_group && !vgs_group->isExpanded() && vgs_group->childCount() == 6 &&
              power_leaves == 13,
          "power.first-dcbus must group 6 Vgs measurements under a collapsed subgroup totaling 13 items");

  auto* animation = Find<QVariantAnimation>(page, u"guideAnimation"_s);
  auto* play = Find<QPushButton>(page, u"guidePlayToggle"_s);
  auto* replay = Find<QPushButton>(page, u"guideReplay"_s);
  auto* sample = Find<QPushButton>(page, u"guideTest-current-sense"_s);
  auto* aux = Find<QPushButton>(page, u"guideTest-aux-power"_s);
  auto* analog = Find<QPushButton>(page, u"guideTest-analog-reference"_s);
  auto* active_face = Find<QLabel>(page, u"guideActiveFace"_s);
  auto* phase = Find<QLabel>(page, u"guidePhase"_s);
  auto* detail = Find<QWidget>(page, u"guideDetail"_s);
  auto* minimap = Find<QWidget>(page, u"guideMinimap"_s);
  auto* zoom_out = Find<QPushButton>(page, u"guideZoomOut"_s);
  auto* zoom_in = Find<QPushButton>(page, u"guideZoomIn"_s);
  auto* face_front = Find<QPushButton>(page, u"guideFaceFront"_s);
  auto* face_back = Find<QPushButton>(page, u"guideFaceBack"_s);
  auto* board_tag = Find<QLabel>(page, u"guideBoardTag"_s);
  auto* record_btn = Find<QPushButton>(page, u"guideRecord"_s);
  auto* search = Find<QLineEdit>(page, u"guideSignalSearch"_s);
  auto* stack = Find<QStackedWidget>(page, u"guideStageStack"_s);

  const auto pos = [&page](QWidget* view) {
    return view->mapTo(&page, QPoint{});
  };
  Require(pos(tasks).x() < pos(detail).x() &&
              pos(detail).x() < pos(record_btn).x(),
          "wide layout must display three columns in order");
  Require(minimap->isVisible() && detail->rect().contains(minimap->geometry()),
          "minimap overlay must sit cleanly inside the board canvas");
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
      ShowsOutline(minimap, QPointF(logic_roi.center().x(), logic_roi.top())),
      "initial minimap overview highlight is wrong");
  Require(animation->duration() == 1120 &&
              animation->state() == QAbstractAnimation::Running &&
              active_face->text() == u"正面"_s,
          "logic-power 1120ms guide did not start");
  play->click();
  animation->setCurrentTime(380);
  Require(animation->state() == QAbstractAnimation::Paused &&
              phase->text().contains(u"放大"_s),
          "pause or zoom phase failed");

  animation->setCurrentTime(728);
  const auto black_only = Render(detail);
  Require(ShowsRing(black_only, logic_roi, logic_black, kBlackRing) &&
              !ShowsRing(black_only, logic_roi, logic_red, kRedRing),
          "black probe must arrive before red probe");
  play->click();
  Require(animation->state() == QAbstractAnimation::Running &&
              animation->currentTime() == 728,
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

  zoom_out->click();
  Require(zoom_out->isChecked() && !zoom_in->isChecked() &&
              !ShowsRing(Render(detail), logic_roi, logic_red, kRedRing) &&
              ShowsOutline(detail, QPointF(logic_roi.center().x(), logic_roi.top())),
          "overview zoom toggle did not reveal full board ROI");
  QMouseEvent mini_press(QEvent::MouseButtonPress, QPointF(10, 10),
                         minimap->mapToGlobal(QPointF(10, 10)),
                         Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
  QMouseEvent mini_release(QEvent::MouseButtonRelease, QPointF(10, 10),
                           minimap->mapToGlobal(QPointF(10, 10)),
                           Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
  QApplication::sendEvent(minimap, &mini_press);
  QApplication::sendEvent(minimap, &mini_release);
  Require(!zoom_out->isChecked() && zoom_in->isChecked() &&
              ShowsRing(Render(detail), logic_roi, logic_red, kRedRing),
          "clicking minimap must toggle back to local probe zoom");

  replay->click();
  Require(animation->state() == QAbstractAnimation::Running &&
              animation->currentTime() == 0 &&
              phase->text().contains(u"框选"_s),
          "replay did not restart at the full board");

  sample->click();
  const auto sample_roi = fixture.roi(sample_scene);
  Require(sample->isChecked() &&
              ShowsOutline(
                  minimap, QPointF(sample_roi.center().x(), sample_roi.top())) &&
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
  animation->setCurrentTime(900);
  aux->click();
  Require(animation->currentTime() == 0 && aux->isChecked() &&
              !sample->isChecked() &&
              active_face->text() == u"背面（翻板视角）"_s &&
              phase->text().contains(u"框选"_s),
          "switching faces left old animation state");
  Require(
      ShowsOutline(minimap, QPointF(aux_roi.center().x(), aux_roi.top())) &&
          details->text().contains(u"U12.1 · VCC"_s) &&
          details->text().contains(u"U12.2 · GND"_s),
      "minimap and connector identity did not follow the flipped face");
  Require(page.showFinalFrame(), "could not finish aux animation");
  face_front->click();
  Require(active_face->text() == u"正面"_s &&
              board_tag->text().contains(u"背面"_s) &&
              !ShowsRing(Render(detail), aux_roi, aux_red, kRedRing),
          "flipping to opposite face manually must warn and hide back probes");
  face_back->click();
  Require(active_face->text() == u"背面（翻板视角）"_s &&
              ShowsRing(Render(detail), aux_roi, aux_red, kRedRing),
          "switching back to target face must restore back probes");

  search->setText(u"Q7"_s);
  app.processEvents();
  Require(page.selectedTask() == u"power.first-dcbus"_s &&
              page.selectedMeasurement() == u"vgs-high-a"_s,
          "searching Q7 must expand Vgs subgroup and select vgs-high-a");
  search->clear();
  app.processEvents();

  Require(page.selectTask(u"config.bench-params"_s) && stack->currentIndex() == 1,
          "parameter task did not activate RAM stage");
  const auto* beta_ratio = Find<QLineEdit>(
      page, u"guideRam-calibration_resistance_max_beta_ratio"_s);
  Require(beta_ratio->accessibleName() == u"测阻正交电流比上限"_s,
          "resistance calibration field must name the measured current ratio");
  const auto* position_gain = Find<QLineEdit>(page, u"guideRam-position_kp"_s);
  const auto position_labels =
      position_gain->parentWidget()->findChildren<QLabel*>();
  Require(std::any_of(position_labels.begin(), position_labels.end(),
                      [](const QLabel* label) {
                        return label->text() == u"N·m/turn"_s;
                      }),
          "position proportional gain must display its physical unit");
  auto* bus_edit = Find<QLineEdit>(page, u"guideRam-bus_voltage_v"_s);
  bus_edit->setText(u"12.5"_s);
  Require(page.selectTask(u"config.save"_s) && stack->currentIndex() == 2 &&
              !Find<QCheckBox>(page, u"guideRebootConfirmed"_s)->isChecked(),
          "save task did not show unchecked reboot verification stage");
  Require(page.selectTask(u"config.bench-params"_s) &&
              bus_edit->text() == u"12.5"_s,
          "switching tasks discarded unfinished RAM parameter draft");
  Require(page.selectTask(u"power.first-dcbus"_s) && stack->currentIndex() == 0,
          "power task did not return to PCB stage");
  aux->click();

  page.resize(720, 650);
  app.processEvents();
  Require(pos(detail).y() > pos(tasks).y() &&
              pos(record_btn).y() > pos(detail).y(),
          "narrow layout did not stack task tree, board view, and operations");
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

  VerifyWorkflowRegressions(app);

  app.setStyle(new ReducedMotionStyle);
  HardwareGuidePage reduced;
  reduced.show();
  auto* reduced_animation =
      Find<QVariantAnimation>(reduced, u"guideAnimation"_s);
  Require(reduced_animation->state() == QAbstractAnimation::Stopped &&
              reduced_animation->currentTime() == reduced_animation->duration(),
          "reduced motion did not show the final frame");
}
