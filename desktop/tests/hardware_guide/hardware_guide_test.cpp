/** @file hardware_guide_test.cpp
 *  @brief 验证工程元件映射、静态板图、探头落点和测项记录归属。
 */

#include <QCoreApplication>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineF>
#include <QMouseEvent>
#include <QPainter>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickView>
#include <QQuickWindow>
#include <QResource>
#include <QSGRendererInterface>
#include <QVariantAnimation>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "appearance/appearance_model.hpp"
#include "hardware_guide/hardware_guide_view_model.hpp"
#include "hardware_guide/packed_pcb_image.hpp"

using namespace Qt::StringLiterals;

namespace {
const QColor kOutline("#d97757");
const QColor kBlackContact("#29312e");
const QColor kRedContact("#b93e36");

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

void SettleEvents(int passes = 6) {
  for (int i = 0; i < passes; ++i) {
    QCoreApplication::sendPostedEvents();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
  }
}

QQuickItem* FindVisualItem(QQuickItem* parent, const QString& name) {
  if (!parent) return nullptr;
  if (parent->objectName() == name) return parent;
  for (QQuickItem* child : parent->childItems()) {
    if (auto* hit = FindVisualItem(child, name)) {
      return hit;
    }
  }
  return nullptr;
}

QQuickItem* Item(QQuickItem* root, const QString& name) {
  auto* item = FindVisualItem(root, name);
  if (!item && root) {
    item = root->findChild<QQuickItem*>(name);
  }
  Require(item != nullptr, qPrintable(u"missing guide item: %1"_s.arg(name)));
  return item;
}

void ClickItem(QQuickWindow& win, QQuickItem* item) {
  Require(item != nullptr && item->isVisible() && item->isEnabled(),
          "clickable guide item must be visible and enabled");
  const QPointF scene_pos =
      item->mapToScene(QPointF(item->width() * 0.5, item->height() * 0.5));
  const QPointF global_pos = win.mapToGlobal(scene_pos);
  QMouseEvent press(QEvent::MouseButtonPress, scene_pos, global_pos,
                    Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
  QMouseEvent release(QEvent::MouseButtonRelease, scene_pos, global_pos,
                      Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
  QCoreApplication::sendEvent(&win, &press);
  QCoreApplication::sendEvent(&win, &release);
  SettleEvents();
}

QString ItemText(const QQuickItem* item) {
  return item->property("text").toString();
}

bool ItemChecked(const QQuickItem* item) {
  return item->property("checked").toBool();
}

const QImage& GuideFaceImage(const QString& side) {
  static const QImage front = QImage(u":/hardware-guide/assets/pcb-front.png"_s)
                                  .convertToFormat(QImage::Format_ARGB32);
  static const QImage back = QImage(u":/hardware-guide/assets/pcb-back.png"_s)
                                 .convertToFormat(QImage::Format_ARGB32);
  return side == u"front"_s ? front : back;
}

QImage GrabItem(QQuickWindow& win, QQuickItem* item) {
  Require(item != nullptr && item->width() >= 2.0 && item->height() >= 2.0,
          "board grab target must have valid dimensions");
  SettleEvents();
  const QImage full = win.grabWindow();
  Require(!full.isNull(), "QQuickWindow::grabWindow returned null image");
  const qreal dpr = win.effectiveDevicePixelRatio();
  const QPointF top_left = item->mapToScene(QPointF(0.0, 0.0));
  const QRect pixel_rect(qRound(top_left.x() * dpr), qRound(top_left.y() * dpr),
                         qRound(item->width() * dpr),
                         qRound(item->height() * dpr));
  QImage cropped = full.copy(pixel_rect)
                       .convertToFormat(QImage::Format_ARGB32_Premultiplied);
  cropped.setDevicePixelRatio(dpr);
  return cropped;
}

QPointF Project(const QSizeF& view, const QRectF& source,
                const QPointF& point) {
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
      if (!image.rect().contains(x, y)) continue;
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

bool ShowsContact(const QImage& image, const QRectF& view, const QPointF& pad,
                  const QColor& color) {
  return HasColorNear(image, Project(image.size(), view, pad), color);
}

/**
 * 逐像素核对板图底图与同变换直接绘制一致。
 *
 * 只比较底图完全不透明的像素：非目标板面状态不绘制区域框和测点，底图因此
 * 可与直接 drawImage 结果对比；尺寸、板面或视图不刷新都会在此暴露。
 */
void RequireBoardLayerMatches(QQuickWindow& win, QQuickItem* target,
                              const QImage& source) {
  const auto actual = GrabItem(win, target);
  const qreal dpr = actual.devicePixelRatio();
  QImage reference(actual.size(), QImage::Format_ARGB32_Premultiplied);
  reference.setDevicePixelRatio(dpr);
  reference.fill(Qt::transparent);
  QPainter painter(&reference);
  painter.setRenderHints(QPainter::Antialiasing |
                         QPainter::SmoothPixmapTransform);
  const QSizeF view = target->size();
  const QRectF area(QPointF{}, source.size());
  const double scale =
      std::min(view.width() / area.width(), view.height() / area.height());
  const QTransform map =
      QTransform::fromTranslate(view.width() / 2.0, view.height() / 2.0)
          .scale(scale, scale)
          .translate(-area.center().x(), -area.center().y());
  painter.drawImage(map.mapRect(area), source);
  painter.end();

  int compared = 0;
  for (int y = 0; y < actual.height(); ++y) {
    const auto* want =
        reinterpret_cast<const QRgb*>(reference.constScanLine(y));
    const auto* got = reinterpret_cast<const QRgb*>(actual.constScanLine(y));
    for (int x = 0; x < actual.width(); ++x) {
      if (qAlpha(want[x]) != 255) continue;
      ++compared;
      Require(want[x] == got[x],
              "cached board layer must match direct drawing pixel for pixel");
    }
  }
  Require(
      compared > qRound(view.width() * dpr) * qRound(view.height() * dpr) / 10,
      "board layer comparison covered too few pixels");
}

bool ShowsOutline(QQuickWindow& win, QQuickItem* board, const QRectF& roi,
                  bool back = false) {
  const auto actual = GrabItem(win, board);
  const QSize size = actual.size();
  const QRectF source(0, 0, 2800, 2800);
  const auto project = [&](const QPointF& point) {
    return Project(size, source, point);
  };
  static const QImage front_image(u":/hardware-guide/assets/pcb-front.png"_s);
  static const QImage back_image(u":/hardware-guide/assets/pcb-back.png"_s);
  const QColor bg = actual.width() > 4 && actual.height() > 4
                        ? actual.pixelColor(2, 2)
                        : QColor("#f2f0e8");
  QImage bare(size, QImage::Format_ARGB32_Premultiplied);
  bare.fill(bg);
  QPainter base(&bare);
  base.setRenderHint(QPainter::SmoothPixmapTransform);
  base.drawImage(
      QRectF(project(source.topLeft()), project(source.bottomRight())),
      back ? back_image : front_image);
  base.end();
  QImage expected = bare.copy();
  QPainter line(&expected);
  line.setRenderHint(QPainter::Antialiasing);
  line.setPen(QPen(kOutline, 1.5 * actual.devicePixelRatio()));
  line.setBrush(QColor(217, 119, 87, 56));
  line.drawRect(QRectF(project(roi.topLeft()), project(roi.bottomRight())));
  line.end();
  // 细线可能完全落在亚像素上；用同位置的带框/无框底图比较抗锯齿后的颜色。
  const auto distance = [](const QColor& a, const QColor& b) {
    return std::max({std::abs(a.red() - b.red()),
                     std::abs(a.green() - b.green()),
                     std::abs(a.blue() - b.blue())});
  };
  const auto center = project(QPointF(roi.center().x(), roi.top())).toPoint();
  for (int y = center.y() - 1; y <= center.y() + 1; ++y)
    for (int x = center.x() - 2; x <= center.x() + 2; ++x) {
      if (!actual.rect().contains(x, y)) continue;
      const auto color = expected.pixelColor(x, y);
      if (distance(color, bare.pixelColor(x, y)) > 32 &&
          distance(color, actual.pixelColor(x, y)) < 8)
        return true;
    }
  return false;
}

/**
 * 高 DPI 子进程：在指定 QT_SCALE_FACTOR 下重新校验翻面定位与底图像素。
 *
 * 控件缩放比例只能在 QGuiApplication 创建前设定，
 * 主进程因此在末尾以环境变量重跑本程序。
 * 这里核对背面测点仍落在 U12 焊盘上，
 * 并且翻到非目标板面后的底图与同变换直接绘制逐像素一致。
 */
void VerifyHighDpiFaceFlip(qreal expected_dpr) {
  const Fixture fixture;
  const auto scene = fixture.scene(u"aux-power"_s);
  const auto boxes = ReadJson(u"guide.json"_s)[u"board"_s]
                         .toObject()[u"local_view_px"_s]
                         .toObject()[u"aux-power"_s]
                         .toArray();
  Require(boxes.size() == 4, "missing static viewport");
  const QRectF view(boxes[0].toDouble(), boxes[1].toDouble(),
                    boxes[2].toDouble(), boxes[3].toDouble());

  ThemeManager theme;
  ThemeManager::setGlobalInstance(&theme);
  HardwareGuideViewModel guide;
  {
    QQmlEngine engine;
    QQuickWindow parent;
    parent.resize(1400, 900);
    parent.show();
    QQmlComponent component(&engine, u"PhaseChord"_s, u"HardwareGuidePage"_s);
    Require(!component.isError(), qPrintable(component.errorString()));
    std::unique_ptr<QQuickItem> page(
        qobject_cast<QQuickItem*>(component.createWithInitialProperties(
            {{u"viewModel"_s, QVariant::fromValue(&guide)}})));
    Require(page != nullptr, "cannot create HardwareGuidePage QML item");
    page->setParentItem(parent.contentItem());
    page->setSize(QSizeF(1280, 800));
    SettleEvents();
    Require(qFuzzyCompare(parent.effectiveDevicePixelRatio(), expected_dpr),
            "high dpi scaling did not take effect for this run");
    Require(guide.selectTask(u"fw.flash"_s), "cannot open firmware task");
    auto* reference = Item(page.get(), u"guideReferenceToggle"_s);
    auto* face_front = Item(page.get(), u"guideFaceFront"_s);
    ClickItem(parent, reference);
    Require(guide.showFinalFrame(), "cannot show final frame");
    SettleEvents();
    auto* detail = Item(page.get(), u"guideDetail"_s);
    const auto back = GrabItem(parent, detail);
    Require(qFuzzyCompare(back.devicePixelRatio(), expected_dpr) &&
                back.width() == qRound(detail->width() * expected_dpr) &&
                ShowsContact(back, view, fixture.point(scene, u"black"_s),
                             kBlackContact) &&
                ShowsContact(back, view, fixture.point(scene, u"red"_s),
                             kRedContact),
            "high dpi back probes must land on both U12 pads");
    ClickItem(parent, face_front);
    const auto wrong = GrabItem(parent, detail);
    Require(
        !ShowsContact(wrong, view, fixture.point(scene, u"red"_s), kRedContact),
        "high dpi flip must hide back probes on the front face");
    // 父布局的逻辑偏移在非整数 DPR 下会成为分数物理像素，验证缓存纹理对齐。
    for (const auto viewport : {QSize(1280, 800), QSize(720, 650)}) {
      page->setSize(viewport);
      SettleEvents();
      RequireBoardLayerMatches(parent, detail, GuideFaceImage(u"front"_s));
      for (const auto offset :
           {QPoint(0, 0), QPoint(1, 1), QPoint(2, 3), QPoint(3, 2)}) {
        page->setPosition(offset);
        SettleEvents();
        RequireBoardLayerMatches(parent, detail, GuideFaceImage(u"front"_s));
      }
    }
  }
  ThemeManager::setGlobalInstance(nullptr);
}

}  // namespace

int main(int argc, char** argv) {
  QQuickStyle::setStyle(u"Basic"_s);
  QGuiApplication app(argc, argv);
  if (QGuiApplication::platformName() == u"offscreen"_s) {
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
  }
  if (qEnvironmentVariableIsSet("PHASECHORD_GUIDE_DPR")) {
    VerifyHighDpiFaceFlip(
        qEnvironmentVariable("PHASECHORD_GUIDE_DPR").toDouble());
    return 0;
  }
  for (const auto& side : {u"front"_s, u"back"_s}) {
    const auto path = u":/hardware-guide/assets/pcb-%1.png"_s.arg(side);
    const auto image = QImage(path).convertToFormat(QImage::Format_ARGB32);
    const auto packed = QResource(path + u".argb32rle"_s).uncompressedData();
    const auto decoded = DecodePackedPcbImage(packed, image.size());
    Require(!image.isNull() && decoded.size() == image.size() &&
                std::memcmp(decoded.constBits(), image.constBits(),
                            image.sizeInBytes()) == 0,
            "packed board image preserves every source channel");
  }
  const Fixture fixture;
  VerifyMapping(fixture);
  const auto logic_scene = fixture.scene(u"logic-power"_s);
  const auto sample_scene = fixture.scene(u"current-sense"_s);
  const auto aux_scene = fixture.scene(u"aux-power"_s);
  const auto analog_scene = fixture.scene(u"analog-reference"_s);
  const QRectF logic_roi = fixture.roi(logic_scene);
  const QRectF aux_roi = fixture.roi(aux_scene);
  const auto viewports =
      ReadJson(u"guide.json"_s)["board"].toObject()["local_view_px"].toObject();
  auto viewport = [&](const QString& id) {
    const auto box = viewports[id].toArray();
    Require(box.size() == 4, "missing static viewport");
    return QRectF(box[0].toDouble(), box[1].toDouble(), box[2].toDouble(),
                  box[3].toDouble());
  };
  const auto logic_view = viewport(u"logic-power"_s);
  const auto sample_view = viewport(u"current-sense"_s);
  const auto aux_view = viewport(u"aux-power"_s);
  const auto analog_view = viewport(u"analog-reference"_s);
  const auto logic_red = fixture.point(logic_scene, u"red"_s);
  const auto logic_black = fixture.point(logic_scene, u"black"_s);
  const auto aux_red = fixture.point(aux_scene, u"red"_s);
  const auto aux_black = fixture.point(aux_scene, u"black"_s);

  ThemeManager theme;
  ThemeManager::setGlobalInstance(&theme);
  HardwareGuideViewModel guide;
  {
    QQuickView view;
    view.setResizeMode(QQuickView::SizeRootObjectToView);
    view.setInitialProperties({{u"viewModel"_s, QVariant::fromValue(&guide)}});
    view.loadFromModule(u"PhaseChord"_s, u"HardwareGuidePage"_s);
    Require(view.status() == QQuickView::Ready,
            "HardwareGuidePage QML failed to load");
    view.resize(1280, 800);
    view.show();
    SettleEvents();
    auto* root = view.rootObject();
    Require(root != nullptr, "missing HardwareGuidePage root item");

    Require(guide.selectTask(u"power.first-dcbus"_s) &&
                guide.selectMeasurement(u"vcc"_s),
            "open the digital supply measurement");
    SettleEvents();
    Require(!root->findChild<QVariantAnimation*>() &&
                !FindVisualItem(root, u"guideReplay"_s),
            "board localization must have no playback clock or controls");
    auto* reference = Item(root, u"guideReferenceToggle"_s);
    auto* active_face = Item(root, u"guideActiveFace"_s);
    auto* detail = Item(root, u"guideDetail"_s);
    auto* minimap = Item(root, u"guideMinimap"_s);
    auto* zoom_out = Item(root, u"guideZoomOut"_s);
    auto* zoom_in = Item(root, u"guideZoomIn"_s);
    auto* face_front = Item(root, u"guideFaceFront"_s);
    auto* face_back = Item(root, u"guideFaceBack"_s);
    auto* board_tag = Item(root, u"guideBoardTag"_s);
    auto* reference_info = Item(root, u"guideReferenceInfo"_s);

    Require(FindVisualItem(root, u"guideTabCalibration"_s) != nullptr &&
                FindVisualItem(root, u"guideTabSpin"_s) != nullptr &&
                FindVisualItem(root, u"guideTabDiagnose"_s) != nullptr &&
                !FindVisualItem(root, u"guideRecord"_s) &&
                !FindVisualItem(root, u"guideExecute"_s) &&
                !FindVisualItem(root, u"guideVerdict"_s),
            "streamlined guide page has 3 tabs and read-only detail view "
            "without record/approval forms");
    Require(face_front->isVisible() && face_back->isVisible(),
            "board face toggle must be directly visible on the board toolbar");
    Require(!ItemText(reference_info).isEmpty(),
            "read-only reference info box displays task bench/instrument "
            "metadata");

    const auto pos = [](const QQuickItem* item) {
      return item->mapToScene(QPointF(0.0, 0.0));
    };
    Require(minimap->isVisible() &&
                pos(minimap).x() >= pos(detail).x() + detail->width(),
            "local view must show the whole-board locator beside it");
    auto* details = Item(root, u"guideProbeDetails"_s);
    auto* instructions = Item(root, u"guideInstructions"_s);
    auto* notice = Item(root, u"guideNotice"_s);
    Require(ItemText(notice).contains(u"PCB1_1"_s) &&
                ItemText(notice).contains(u"尚未实板核对"_s) &&
                !ItemText(notice).contains(u"占位"_s) &&
                ItemText(details).contains(u"C27.1 · VCC"_s) &&
                ItemText(details).contains(u"Schematic1_1 / P2"_s),
            "engineering source and component binding must be visible");
    Require(ShowsOutline(view, minimap, logic_roi),
            "initial minimap overview highlight is wrong");
    const auto final = GrabItem(view, detail);
    Require(ShowsContact(final, logic_view, logic_black, kBlackContact) &&
                ShowsContact(final, logic_view, logic_red, kRedContact),
            "final probes not projected onto both front pads");
    ClickItem(view, zoom_out);
    Require(ItemChecked(zoom_out) && !ItemChecked(zoom_in) &&
                !ShowsContact(GrabItem(view, detail), logic_view, logic_red,
                              kRedContact) &&
                ShowsOutline(view, detail, logic_roi),
            "overview zoom toggle did not reveal full board ROI");
    ClickItem(view, zoom_in);
    Require(!ItemChecked(zoom_out) && ItemChecked(zoom_in) &&
                ShowsContact(GrabItem(view, detail), logic_view, logic_red,
                             kRedContact),
            "local view must restore the static contact labels immediately");

    Require(guide.selectTask(u"sense.static"_s) && reference->isVisible() &&
                !ItemChecked(reference) && !detail->isVisible(),
            "sampling reference map must open only on request");
    ClickItem(view, reference);
    const auto sample_roi = fixture.roi(sample_scene);
    Require(ItemChecked(reference), "sampling reference must stay open");
    Require(ShowsOutline(view, minimap, sample_roi),
            "sampling overview rectangle must match the engineering region");
    Require(ItemText(details).contains(u"R37.2 · IA"_s) &&
                ItemText(details).contains(u"Schematic1_1 / P1"_s),
            "sampling reference must show the identified source");
    Require(ItemText(instructions).contains(u"PWM 关闭"_s),
            "sampling reference must retain the idle precondition");
    Require(guide.showFinalFrame(), "could not show sampling pads");
    const auto sample_probes = GrabItem(view, detail);
    Require(
        ShowsContact(sample_probes, sample_view,
                     fixture.point(sample_scene, u"black"_s), kBlackContact) &&
            ShowsContact(sample_probes, sample_view,
                         fixture.point(sample_scene, u"red"_s), kRedContact),
        "sampling probes must land on C10.2 and R37.2");
    Require(guide.selectTask(u"fw.flash"_s) && !ItemChecked(reference) &&
                !detail->isVisible(),
            "firmware checklist must not imply a supply measurement");
    ClickItem(view, reference);
    Require(guide.selectedTask() == u"fw.flash"_s &&
                guide.selectedMeasurement() == u"result"_s &&
                ItemText(active_face).contains(u"背面（翻板视角）"_s),
            "optional reference map must preserve record ownership and switch "
            "face");
    Require(ShowsOutline(view, minimap, aux_roi, true) &&
                ItemText(details).contains(u"U12.1 · VCC"_s) &&
                ItemText(details).contains(u"U12.2 · GND"_s),
            "minimap and connector identity did not follow the flipped face");
    Require(guide.showFinalFrame(), "could not finish aux animation");
    ClickItem(view, face_front);
    Require(
        ItemText(active_face).contains(u"正面"_s) &&
            ItemText(board_tag).contains(u"背面"_s) &&
            !ShowsContact(GrabItem(view, detail), aux_view, aux_red,
                          kRedContact),
        "flipping to opposite face manually must warn and hide back probes");
    // 非目标板面只绘制底图，整帧应与同变换直接绘制一致。
    RequireBoardLayerMatches(view, detail, GuideFaceImage(u"front"_s));
    ClickItem(view, face_back);
    Require(ItemText(active_face).contains(u"背面（翻板视角）"_s) &&
                ShowsContact(GrabItem(view, detail), aux_view, aux_red,
                             kRedContact),
            "switching back to target face must restore back probes");

    view.resize(720, 650);
    SettleEvents();
    Require(pos(details).y() > pos(detail).y(),
            "narrow layout keeps probe details below board view");
    Require(guide.showFinalFrame(), "could not show final frame");
    const auto back_probes = GrabItem(view, detail);
    Require(ShowsContact(back_probes, aux_view, aux_black, kBlackContact) &&
                ShowsContact(back_probes, aux_view, aux_red, kRedContact),
            "back probes do not match the pads after resizing");
    // 尺寸变化后底图缓存必须按新视口重建，不能重整旧尺寸的图像。
    ClickItem(view, face_front);
    RequireBoardLayerMatches(view, detail, GuideFaceImage(u"front"_s));
    ClickItem(view, face_back);

    Require(guide.selectTask(u"power.first-dcbus"_s) &&
                guide.selectMeasurement(u"vcca"_s),
            "open analog supply measurement");
    SettleEvents();
    Require(guide.showFinalFrame() &&
                ItemText(active_face).contains(u"正面"_s) &&
                ItemText(details).contains(u"C21.1 · VCCA"_s) &&
                ItemText(details).contains(u"C21.2 · GND"_s),
            "ADC reference must remain distinct from digital VCC");
    const auto analog_probes = GrabItem(view, detail);
    Require(
        ShowsContact(analog_probes, analog_view,
                     fixture.point(analog_scene, u"black"_s), kBlackContact) &&
            ShowsContact(analog_probes, analog_view,
                         fixture.point(analog_scene, u"red"_s), kRedContact),
        "ADC reference probes do not match C21 pads on the narrow layout");

    guide.setAnimationsEnabled(false);
    Require(
        guide.showFinalFrame() &&
            ShowsContact(GrabItem(view, detail), analog_view,
                         fixture.point(analog_scene, u"red"_s), kRedContact),
        "legacy capture API must preserve static contacts");
  }
  ThemeManager::setGlobalInstance(nullptr);

  // 控件缩放比例只能在启动前设定；非整数 DPR 还会圆整物理图像尺寸。
  for (qreal dpr : {1.25, 1.5, 1.75, 2.0}) {
    QProcess high_dpi;
    auto environment = QProcessEnvironment::systemEnvironment();
    const auto scale = QString::number(dpr);
    environment.insert(u"QT_SCALE_FACTOR"_s, scale);
    environment.insert(u"PHASECHORD_GUIDE_DPR"_s, scale);
    high_dpi.setProcessEnvironment(environment);
    high_dpi.start(QCoreApplication::applicationFilePath(), QStringList{});
    Require(high_dpi.waitForFinished(180000),
            "high dpi face-flip check did not finish");
    Require(high_dpi.exitStatus() == QProcess::NormalExit &&
                high_dpi.exitCode() == 0,
            "high dpi face-flip check failed");
  }
}
