/** @file hardware_guide_page.cpp
 *  @brief
 * 设备调试子工作区实现：标定校准、电机试转、故障排查与只读工程板图指引。
 */

#include "hardware_guide_page.hpp"

#include <QBoxLayout>
#include <QButtonGroup>
#include <QComboBox>
#include <QFile>
#include <QFrame>
#include <QHBoxLayout>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QResizeEvent>
#include <QResource>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <optional>
#include <utility>

#include "appearance/appearance.hpp"
#include "guide_calibration_panel.hpp"
#include "guide_library_panel.hpp"
#include "guide_measurement_labels.hpp"
#include "guide_page_stack.hpp"
#include "guide_spin_panel.hpp"
#include "packed_pcb_image.hpp"

using namespace Qt::StringLiterals;

namespace {
const QString kResourceRoot = u":/hardware-guide/"_s;
const std::array<QString, 2> kFaceKeys{u"front"_s, u"back"_s};

struct Face {
  QString label;
  QString asset;
  QSize size;
  QImage image;
};

QImage LoadFaceImage(const Face& face) {
  return DecodePackedPcbImage(QResource(face.asset).uncompressedData(),
                              face.size);
}

struct Probe {
  QPointF point;
  QString label;
  QString description;
};

struct Scene {
  QString id;
  QString title;
  QString region;
  size_t face;
  QRectF roi;
  Probe black;
  Probe red;
  QString instructions;
  bool precise = true;
};

struct Guide {
  QString notice;
  std::array<Face, 2> faces;
  QList<Scene> scenes;
  QMap<QString, QRectF> local_views;
  double padding;
};

Probe ReadProbe(const QJsonObject& object, const QJsonObject& map,
                const QString& face) {
  const auto reference = object.value(u"component"_s).toString();
  const auto component =
      map.value(u"components"_s).toObject().value(reference).toObject();
  const auto pad = component.value(u"pads"_s)
                       .toObject()
                       .value(object.value(u"pad_id"_s).toString())
                       .toObject();
  const auto pin = object.value(u"pin"_s).toString();
  const auto net = object.value(u"net"_s).toString();
  // 使用露出金属的接触点，避免探针指向被元件本体遮住的焊盘中心。
  const auto point = pad.value(u"contact_image_px"_s).toArray();
  // 只接受工程中同面、同引脚且原理图与 PCB 网名一致的焊盘，防止沿用旧测点。
  if (reference.isEmpty() || pin.isEmpty() || net.isEmpty() ||
      component.value(u"face"_s).toString() != face ||
      pad.value(u"pin"_s).toString() != pin ||
      pad.value(u"net"_s).toString() != net ||
      pad.value(u"schematic_net"_s).toString() != net || point.size() != 2) {
    return {};
  }
  return {{point[0].toDouble(-1), point[1].toDouble(-1)},
          u"%1.%2 · %3"_s.arg(reference, pin, net),
          u"%1 / %2 · %3：%4"_s.arg(map.value(u"schematic"_s).toString(),
                                    component.value(u"sheet"_s).toString(),
                                    component.value(u"model"_s).toString(),
                                    object.value(u"description"_s).toString())};
}

QString LoadGuide(Guide& guide) {
  struct CachedGuide {
    Guide guide;
    QString error;
  };
  // 复用 guide_catalog 已解析好的内置 JSON，并对 Guide 结果做进程级只读缓存。
  static const CachedGuide cached = [] {
    CachedGuide result;
    const auto& json = guide::builtInGuideJson();
    if (json.isEmpty()) {
      result.error = u"缺少内置测点配置。"_s;
      return result;
    }
    if (json.value(u"schema_version"_s).toInt() != 2) {
      result.error = u"测点配置格式无效。"_s;
      return result;
    }
    result.guide.notice = json.value(u"notice"_s).toString();
    const auto board = json.value(u"board"_s).toObject();
    const auto viewports = board.value(u"local_view_px"_s).toObject();
    for (auto it = viewports.begin(); it != viewports.end(); ++it) {
      const auto box = it.value().toArray();
      if (box.size() == 4)
        result.guide.local_views.insert(
            it.key(), QRectF(box[0].toDouble(), box[1].toDouble(),
                             box[2].toDouble(), box[3].toDouble()));
    }
    const auto mapName = board.value(u"component_map"_s).toString();
    const auto& map = guide::builtInComponentsJson();
    if (result.guide.notice.isEmpty() || mapName != u"components.json"_s ||
        map.isEmpty()) {
      result.error = u"缺少板图来源说明或元件对应表。"_s;
      return result;
    }
    if (map.value(u"schema_version"_s).toInt() != 1) {
      result.error = u"元件对应表格式无效。"_s;
      return result;
    }
    const auto image_size = map.value(u"image_size"_s).toArray();
    const auto faces = board.value(u"faces"_s).toObject();
    for (size_t i = 0; i < kFaceKeys.size(); ++i) {
      const auto config = faces.value(kFaceKeys[i]).toObject();
      auto& face = result.guide.faces[i];
      face.label = config.value(u"label"_s).toString();
      face.asset =
          kResourceRoot + config.value(u"asset"_s).toString() + u".argb32rle"_s;
      face.size = QSize(config.value(u"width"_s).toInt(),
                        config.value(u"height"_s).toInt());
      const auto size = face.size;
      if (face.label.isEmpty() || size.isEmpty() || image_size.size() != 2 ||
          image_size[0].toInt() != size.width() ||
          image_size[1].toInt() != size.height() ||
          QResource(face.asset).uncompressedSize() <= kPackedPcbHeaderSize) {
        result.error = u"%1 板图缺失或尺寸与测点配置不符。"_s.arg(kFaceKeys[i]);
        return result;
      }
    }

    result.guide.padding = json.value(u"animation"_s)
                               .toObject()
                               .value(u"focus_padding"_s)
                               .toDouble();
    if (result.guide.padding < 1) {
      result.error = u"板图局部留白无效。"_s;
      return result;
    }

    const auto scenes = json.value(u"tests"_s).toArray();
    for (const auto value : scenes) {
      const auto config = value.toObject();
      const auto face = config.value(u"face"_s).toString();
      const auto index = std::find(kFaceKeys.begin(), kFaceKeys.end(), face);
      if (index == kFaceKeys.end()) {
        result.error = u"测试项目引用了未知板面：%1。"_s.arg(face);
        return result;
      }
      const auto roi = config.value(u"roi"_s).toObject();
      const auto probes = config.value(u"probes"_s).toObject();
      Scene scene{
          config.value(u"id"_s).toString(),
          config.value(u"title"_s).toString(),
          config.value(u"region_name"_s).toString(),
          static_cast<size_t>(index - kFaceKeys.begin()),
          {roi.value(u"x"_s).toDouble(-1), roi.value(u"y"_s).toDouble(-1),
           roi.value(u"width"_s).toDouble(), roi.value(u"height"_s).toDouble()},
          ReadProbe(probes.value(u"black"_s).toObject(), map, face),
          ReadProbe(probes.value(u"red"_s).toObject(), map, face),
          config.value(u"instructions"_s).toString()};
      const QRectF board(0, 0, image_size[0].toInt(), image_size[1].toInt());
      if (scene.id.isEmpty() || scene.title.isEmpty() ||
          scene.region.isEmpty() || scene.roi.isEmpty() ||
          !board.contains(scene.roi) ||
          !scene.roi.contains(scene.black.point) ||
          !scene.roi.contains(scene.red.point) || scene.black.label.isEmpty() ||
          scene.red.label.isEmpty() || scene.instructions.isEmpty()) {
        result.error =
            u"测试项目「%1」的区域无效，或焊盘与板面、引脚、原理图网络不符。"_s
                .arg(scene.title);
        return result;
      }
      result.guide.scenes.append(std::move(scene));
    }
    if (result.guide.scenes.isEmpty()) {
      result.error = u"内置配置没有测试项目。"_s;
    }
    return result;
  }();
  if (!cached.error.isEmpty()) return cached.error;
  guide = cached.guide;
  return {};
}

QTransform BoardTransform(const QSizeF& view, const QRectF& area,
                          double padding = 1) {
  const double scale =
      std::min(view.width() / area.width(), view.height() / area.height()) /
      padding;
  return QTransform::fromTranslate(view.width() / 2, view.height() / 2)
      .scale(scale, scale)
      .translate(-area.center().x(), -area.center().y());
}

void DrawRegion(QPainter& painter, const QRectF& rect, bool precise) {
  const QColor border("#d97757");
  painter.setPen(QPen(border, 1.5, precise ? Qt::SolidLine : Qt::DashLine));
  painter.setBrush(QColor(217, 119, 87, 56));
  painter.drawRect(rect);
}

void DrawProbe(QPainter& painter, const QSize& view, const QPointF& point,
               const QString& label, bool red) {
  const QColor ink(red ? "#b93e36" : "#29312e");
  const double scale = std::clamp(view.height() / 560.0, .35, .75);
  const QPointF end =
      point +
      QPointF(point.x() < view.width() / 2.0 ? 104 : -104, red ? -64 : 64) *
          scale;
  const QSizeF box(200 * scale, 44 * scale);
  const double left = std::clamp(end.x() - box.width() / 2.0, 2.0,
                                 std::max(2.0, view.width() - box.width() - 2));
  const double top = std::clamp(end.y() - (red ? box.height() : 0.0), 2.0,
                                std::max(2.0, view.height() - box.height() - 2));
  painter.save();
  painter.setPen(QPen(Qt::white, 13 * scale, Qt::SolidLine, Qt::RoundCap));
  painter.drawLine(point, end);
  painter.setPen(QPen(ink, 7 * scale, Qt::SolidLine, Qt::RoundCap));
  painter.drawLine(point, end);
  painter.setPen(QPen(Qt::white, 3 * scale));
  painter.setBrush(ink);
  painter.drawEllipse(point, 8 * scale, 8 * scale);
  const QRectF label_box(QPointF(left, top), box);
  painter.setPen(QPen(ink, 2 * scale));
  painter.setBrush(QColor("#fffefb"));
  painter.drawRoundedRect(label_box, 4 * scale, 4 * scale);
  auto font = painter.font();
  font.setPixelSize(qRound(27 * scale));
  painter.setFont(font);
  painter.drawText(label_box, Qt::AlignCenter, label);
  painter.restore();
}

/**
 * 缓存整数 DPR 下当前视角的板图底图。
 *
 * 缓存按绘制目标的物理像素生成。绘制变换和平滑设置与该帧直接绘制一致，
 * 区域框和测点叠加因此仍落在原来的像素上。缓存只覆盖当前视口，
 * 不复制整张板图。源图 cacheKey、逻辑尺寸、DPR 或变换任一变化都会重建，
 * 连续尺寸变化仍需要重建。
 *
 * 调用前提：source 为原分辨率 ARGB32 板图，本帧 painter 未施加额外变换。
 * 结果以 drawImage(QPointF{}, image) 贴回，图像带相同设备像素比。
 */
class BoardBackgroundCache {
 public:
  const QImage& Ensure(const QImage& source, const QTransform& map,
                       const QSizeF& viewport, qreal dpr) {
    if (!source.isNull() && source.cacheKey() == source_key_ && map == map_ &&
        viewport == viewport_ && dpr == dpr_) {
      return image_;
    }
    source_key_ = source.isNull() ? 0 : source.cacheKey();
    map_ = map;
    viewport_ = viewport;
    dpr_ = dpr;
    image_ = QImage(
        QSize(qRound(viewport.width() * dpr), qRound(viewport.height() * dpr)),
        QImage::Format_ARGB32_Premultiplied);
    image_.setDevicePixelRatio(dpr);
    image_.fill(Qt::transparent);
    if (source.isNull() || image_.isNull()) return image_;
    QPainter painter(&image_);
    painter.setRenderHints(QPainter::Antialiasing |
                           QPainter::SmoothPixmapTransform);
    painter.drawImage(map.mapRect(QRectF(QPointF{}, source.size())), source);
    return image_;
  }

 private:
  QImage image_;
  qint64 source_key_ = 0;
  QTransform map_;
  QSizeF viewport_;
  qreal dpr_ = 1;
};

class MinimapOverlay : public QWidget {
 public:
  explicit MinimapOverlay(std::function<void()> on_toggle, QWidget* parent)
      : QWidget(parent), on_toggle_(std::move(on_toggle)) {
    setObjectName(u"guideMinimap"_s);
    setAccessibleName(u"整板缩略导航"_s);
    setToolTip(u"点击切换整板与局部视图"_s);
    setCursor(Qt::PointingHandCursor);
  }

  void setViewState(const QImage& image, const std::optional<QRectF>& roi,
                    bool precise) {
    image_ = image;
    roi_ = roi;
    precise_ = precise;
    update();
  }

  void setBorderColor(const QColor& color) {
    border_ = color;
    update();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    if (size().isEmpty()) {
      return;
    }
    QPainter painter(this);
    painter.setRenderHints(QPainter::Antialiasing |
                           QPainter::SmoothPixmapTransform);
    painter.fillRect(rect(), QColor("#f2f0e8"));
    if (!image_.isNull()) {
      const QRectF board(QPointF{}, image_.size());
      const auto map = BoardTransform(size(), board);
      const qreal dpr = painter.device()->devicePixelRatioF();
      // 非整数 DPR 下父布局偏移会造成二次采样，沿用原图直接绘制。
      if (dpr != std::round(dpr)) {
        painter.drawImage(map.mapRect(board), image_);
      } else {
        painter.drawImage(QPointF{},
                          background_.Ensure(image_, map, size(), dpr));
      }
      if (roi_) DrawRegion(painter, map.mapRect(*roi_), precise_);
    }
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(border_, 1));
    painter.drawRect(QRectF(0.5, 0.5, width() - 1.0, height() - 1.0));
  }

  void mouseReleaseEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton && rect().contains(event->pos()) &&
        on_toggle_) {
      on_toggle_();
      event->accept();
      return;
    }
    QWidget::mouseReleaseEvent(event);
  }

 private:
  std::function<void()> on_toggle_;
  QImage image_;
  BoardBackgroundCache background_;
  std::optional<QRectF> roi_;
  bool precise_ = false;
  QColor border_{"#c9c6b9"};
};

class BoardView : public QWidget {
 public:
  explicit BoardView(const Guide& guide) : guide_(guide) {
    setProperty("guideCanvas", true);
    setAttribute(Qt::WA_StyledBackground);
    minimap_ = new MinimapOverlay([this] { toggleOverview(); }, this);
    tag_ = new QLabel(this);
    tag_->setObjectName(u"guideBoardTag"_s);
    tag_->setTextFormat(Qt::PlainText);
    tag_->setAttribute(Qt::WA_TransparentForMouseEvents);
    zoom_out_ = new QPushButton(u"查看整板"_s, this);
    zoom_out_->setObjectName(u"guideZoomOut"_s);
    zoom_out_->setAccessibleName(u"整板视角"_s);
    zoom_out_->setToolTip(u"整板视角"_s);
    zoom_out_->setCheckable(true);
    zoom_in_ = new QPushButton(u"查看局部"_s, this);
    zoom_in_->setObjectName(u"guideZoomIn"_s);
    zoom_in_->setAccessibleName(u"局部视角"_s);
    zoom_in_->setToolTip(u"局部放大"_s);
    zoom_in_->setCheckable(true);
    zoom_in_->setChecked(true);
    QObject::connect(zoom_out_, &QPushButton::clicked, this,
                     [this] { setOverview(true); });
    QObject::connect(zoom_in_, &QPushButton::clicked, this,
                     [this] { setOverview(false); });
  }

  QWidget* minimap() const { return minimap_; }

  void addToolbar(QHBoxLayout* row, QWidget* face_controls) {
    row->addWidget(tag_, 1);
    row->addWidget(face_controls);
    row->addWidget(zoom_out_);
    row->addWidget(zoom_in_);
  }

  // 板面和测点由页面持有。板面像素在首次显示该面时解码，供后续翻面复用。
  void setScene(Face& face, const Scene* scene, bool wrong_face = false,
                const QString& tag_text = {}) {
    face_ = &face;
    scene_ = scene;
    wrong_face_ = wrong_face;
    tag_->setText(tag_text);
    tag_->setVisible(!tag_text.isEmpty());
    if (isVisible()) loadFace();
    syncMinimap();
    update();
  }

  bool overview() const { return overview_; }
  bool hasImage() const { return face_ && !face_->image.isNull(); }

  void setOverview(bool overview) {
    overview_ = overview;
    zoom_out_->setChecked(overview_);
    zoom_in_->setChecked(!overview_);
    syncMinimap();
    update();
  }

  void toggleOverview() { setOverview(!overview_); }

  void setOverlayTheme(const AppearanceTheme& theme) {
    minimap_->setBorderColor(theme.panelMuted(QColor("#c9c6b9")));
  }

 protected:
  void showEvent(QShowEvent* event) override {
    QWidget::showEvent(event);
    loadFace();
    syncMinimap();
  }

  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    if (!hasImage()) {
      painter.drawText(rect(), Qt::AlignCenter, u"无法读取工程板图"_s);
      return;
    }
    const QRectF board(QPointF{}, face_->image.size());
    const bool local = !overview_ && scene_ && !wrong_face_;
    const QRectF view = local ? guide_.local_views.value(scene_->id) : board;
    const auto map = view.isEmpty()
                         ? BoardTransform(size(), scene_->roi, guide_.padding)
                         : BoardTransform(size(), view);
    painter.setRenderHints(QPainter::Antialiasing |
                           QPainter::SmoothPixmapTransform);
    const qreal dpr = painter.device()->devicePixelRatioF();
    // 非整数 DPR 下父布局偏移会造成二次采样，沿用原图直接绘制。
    if (dpr != std::round(dpr)) {
      painter.drawImage(map.mapRect(board), face_->image);
    } else {
      painter.drawImage(QPointF{},
                        background_.Ensure(face_->image, map, size(), dpr));
    }
    if (!scene_ || wrong_face_) {
      return;
    }

    DrawRegion(painter, map.mapRect(scene_->roi), scene_->precise);
    if (!scene_->precise) return;
    for (const auto* probe : {&scene_->black, &scene_->red}) {
      const auto at = map.map(probe->point);
      const bool red = probe == &scene_->red;
      if (local) {
        DrawProbe(painter, size(), at, probe->label, red);
      } else {
        painter.setPen(QPen(Qt::white, 1));
        painter.setBrush(QColor(red ? "#e44843" : "#202a30"));
        painter.drawEllipse(at, 3, 3);
      }
    }
  }

 private:
  void loadFace() {
    if (face_ && face_->image.isNull()) face_->image = LoadFaceImage(*face_);
  }

  void syncMinimap() {
    const bool located = scene_ && !wrong_face_;
    minimap_->setVisible(located && !overview_ && hasImage());
    minimap_->setViewState(
        face_ ? face_->image : QImage{},
        located ? std::optional<QRectF>(scene_->roi) : std::nullopt,
        located && scene_->precise);
    zoom_in_->setVisible(located && overview_);
    zoom_out_->setVisible(located && !overview_);
    setFixedHeight(overview_ ? 276 : 246);
  }

  const Guide& guide_;
  BoardBackgroundCache background_;
  Face* face_ = nullptr;
  const Scene* scene_ = nullptr;
  bool overview_ = false;
  bool wrong_face_ = false;
  MinimapOverlay* minimap_ = nullptr;
  QLabel* tag_ = nullptr;
  QPushButton* zoom_out_ = nullptr;
  QPushButton* zoom_in_ = nullptr;
};

QLabel* Line(const QString& text, const QString& role = {}) {
  auto* label = new QLabel(text);
  label->setObjectName(role);
  label->setTextFormat(Qt::PlainText);
  return label;
}

QFrame* Card(const QString& role = u"card"_s) {
  auto* frame = new QFrame;
  frame->setObjectName(role);
  return frame;
}

using WorkspaceStack = GuidePageStack;

QIcon SectionIcon(int index, const AppearanceTheme& theme) {
  QIcon icon;
  for (const bool checked : {false, true}) {
    QPixmap pixmap(36, 36);
    pixmap.setDevicePixelRatio(2);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    p.scale(.75, .75);
    const auto ink = checked
                         ? theme.semanticInk(theme.accent(), theme.background())
                         : theme.panelMuted(QColor("#4d4c46"));
    p.setPen(QPen(ink, 1.65, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    QPainterPath path;
    switch (index) {
      case 0:
        // 标定校准：调节滑块图标。
        p.drawLine(QPointF(3, 7), QPointF(10, 7));
        p.drawEllipse(QPointF(13, 7), 2.5, 2.5);
        p.drawLine(QPointF(16, 7), QPointF(21, 7));
        p.drawLine(QPointF(3, 17), QPointF(6, 17));
        p.drawEllipse(QPointF(9, 17), 2.5, 2.5);
        p.drawLine(QPointF(12, 17), QPointF(21, 17));
        break;
      case 1:
        // 电机试转：旋转箭头图标。
        path.moveTo(12, 4);
        path.arcTo(4, 4, 16, 16, 90, -250);
        path.moveTo(9, 2);
        path.lineTo(13, 4);
        path.lineTo(10, 7);
        p.drawEllipse(QPointF(12, 12), 2.5, 2.5);
        break;
      default:
        // 故障排查：脉冲波形图标。
        path.moveTo(2, 12);
        path.lineTo(7, 12);
        path.lineTo(10, 4);
        path.lineTo(14, 20);
        path.lineTo(17, 12);
        path.lineTo(22, 12);
        break;
    }
    p.drawPath(path);
    p.end();
    icon.addPixmap(pixmap, QIcon::Normal, checked ? QIcon::On : QIcon::Off);
  }
  return icon;
}

// 为板卡测量点的文字卡片左侧绘制红/黑表笔双色指示条。
class ProbeIndicatorStrip : public QWidget {
 public:
  explicit ProbeIndicatorStrip(QWidget* parent = nullptr) : QWidget(parent) {
    setFixedWidth(6);
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const int h = height();
    const int half = std::max(4, (h - 4) / 2);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(u"#c84b42"_s));
    painter.drawRoundedRect(QRectF(0, 1, 4, half), 2, 2);
    painter.setBrush(QColor(u"#2b302c"_s));
    painter.drawRoundedRect(QRectF(0, h - half - 1, 4, half), 2, 2);
  }
};

using guide::FindPowerMeta;
}  // namespace

struct HardwareGuidePage::Ui {
  enum class Section { Calibration = 0, Spin = 1, Diagnose = 2 };
  Section section = Section::Calibration;
  explicit Ui(HardwareGuidePage* page) : owner(page) {}

  void setup(QVBoxLayout* layout) {
    auto* nav = new QFrame;
    nav->setObjectName(u"guideNavBar"_s);
    nav->setFixedHeight(32);
    auto* top_row = new QHBoxLayout(nav);
    top_row->setContentsMargins(20, 0, 20, 0);
    top_row->setSpacing(4);
    tabs = new QButtonGroup(owner);
    tabs->setObjectName(u"guideSections"_s);
    const std::array<const char16_t*, 3> names{u"标定校准", u"电机试转",
                                               u"故障排查"};
    for (int i = 0; i < 3; ++i) {
      auto* button = new QPushButton(QString::fromUtf16(names[i]));
      button->setProperty("workspaceNav", true);
      button->setCheckable(true);
      button->setIconSize(QSize(16, 16));
      button->setIcon(SectionIcon(i, appearance));
      tabs->addButton(button, i);
      top_row->addWidget(button);
    }
    top_row->addStretch();
    layout->addWidget(nav);

    status_notice = Line({}, u"guideSessionStatus"_s);
    status_notice->setWordWrap(true);
    status_notice->hide();
    layout->addWidget(status_notice);

    workspace = new WorkspaceStack;
    workspace->setObjectName(u"guideWorkspace"_s);
    calibration = new GuideCalibrationPanel;
    workspace->addWidget(calibration);
    spin = new GuideSpinPanel;
    spin->setObjectName(u"guideSpinPanel"_s);
    workspace->addWidget(spin);
    browser_slot = new QWidget;
    auto* browser_layout = new QVBoxLayout(browser_slot);
    browser_layout->setContentsMargins(0, 0, 0, 0);
    browser_layout->setSpacing(0);
    workspace->addWidget(browser_slot);

    detail_slot = new QWidget;
    auto* detail_slot_layout = new QVBoxLayout(detail_slot);
    detail_slot_layout->setContentsMargins(0, 0, 0, 0);
    detail_slot_layout->setSpacing(0);
    workspace->addWidget(detail_slot);

    inset = new QVBoxLayout;
    inset->setContentsMargins(16, 8, 16, 8);
    inset->addWidget(workspace);
    layout->addLayout(inset, 1);

    connectWorkspace();
    refreshCalibration();
    if (spin) spin->setConnectionState(false, false, false, false);
    showSection(Section::Calibration);
  }

  void ensureBrowser() {
    if (browser || !browser_slot) return;
    browser = new GuideLibraryPanel(catalog);
    browser_slot->layout()->addWidget(browser);
    QObject::connect(browser, &GuideLibraryPanel::taskRequested, owner,
                     [this](const QString& id, const QString& m) {
                       routeTask(id, m, false);
                     });
    QObject::connect(browser, &GuideLibraryPanel::statusRequested, owner,
                     &HardwareGuidePage::statusDetailsRequested);
  }

  void ensureDetailPage() {
    if (detailPage || !detail_slot) return;
    // ── 只读单栏：PCB 触点定位与排查指引页 ──
    detailPage = new QWidget;
    detail_layout = new QVBoxLayout(detailPage);
    detail_layout->setContentsMargins(0, 4, 0, 12);
    detail_layout->setSpacing(14);

    auto* back = new QPushButton(u"← 返回"_s);
    back->setObjectName(u"guideBack"_s);
    auto* detail_heading = new QHBoxLayout;
    detail_heading->setSpacing(16);
    detail_heading->addWidget(back, 0, Qt::AlignTop);
    auto* title_col = new QVBoxLayout;
    title_col->setSpacing(3);
    region = Line({}, u"muted"_s);
    region->setWordWrap(true);
    task_title = Line({}, u"guideTaskTitle"_s);
    task_title->setWordWrap(true);
    title_col->addWidget(region);
    title_col->addWidget(task_title);
    detail_heading->addLayout(title_col, 1);
    measurement_label = Line(u"测项"_s, u"muted"_s);
    detail_heading->addWidget(measurement_label, 0, Qt::AlignVCenter);
    measurements = new QComboBox;
    measurements->setObjectName(u"guideMeasurements"_s);
    measurements->setSizeAdjustPolicy(
        QComboBox::AdjustToMinimumContentsLengthWithIcon);
    measurements->setMinimumContentsLength(10);
    detail_heading->addWidget(measurements, 0, Qt::AlignVCenter);
    detail_layout->addLayout(detail_heading);
    QObject::connect(back, &QPushButton::clicked, owner, [this] { goBack(); });

    stage_panel = Card();
    stage_panel->setObjectName(u"card"_s);
    auto* stage_layout = new QVBoxLayout(stage_panel);
    stage_layout->setContentsMargins(16, 12, 16, 12);
    stage_layout->setSpacing(10);

    auto* header_row = new QHBoxLayout;
    header_row->setSpacing(8);
    method_heading = Line(u"本项检查"_s, u"heading"_s);
    header_row->addWidget(method_heading);
    header_row->addStretch();
    reference_toggle = new QToolButton;
    reference_toggle->setObjectName(u"guideReferenceToggle"_s);
    reference_toggle->setText(u"查看参考板图"_s);
    reference_toggle->setCheckable(true);
    header_row->addWidget(reference_toggle);
    stage_layout->addLayout(header_row);

    task_context = Line({}, u"guideTaskContext"_s);
    task_context->setWordWrap(true);
    stage_layout->addWidget(task_context);
    measurement_description = Line({}, u"guideMeasurementDescription"_s);
    measurement_description->setWordWrap(true);
    stage_layout->addWidget(measurement_description);

    face_controls = new QWidget;
    auto* face_row = new QHBoxLayout(face_controls);
    face_row->setContentsMargins(0, 0, 0, 0);
    face_row->setSpacing(4);
    face_front = new QPushButton(u"正面"_s);
    face_front->setObjectName(u"guideFaceFront"_s);
    face_front->setCheckable(true);
    face_back = new QPushButton(u"背面"_s);
    face_back->setObjectName(u"guideFaceBack"_s);
    face_back->setCheckable(true);
    auto* face_group = new QButtonGroup(owner);
    face_group->addButton(face_front, 0);
    face_group->addButton(face_back, 1);
    face_front->setChecked(true);
    face_row->addWidget(face_front);
    face_row->addWidget(face_back);

    detail = new BoardView(guide);
    detail->setObjectName(u"guideDetail"_s);
    detail->setFixedHeight(216);
    detail->setAccessibleName(u"板卡局部与探头位置"_s);

    board_area = Card(u"guideBoardBox"_s);
    auto* board_layout = new QVBoxLayout(board_area);
    board_layout->setContentsMargins(0, 0, 0, 0);
    board_layout->setSpacing(0);
    auto* board_tools = new QHBoxLayout;
    board_tools->setContentsMargins(8, 8, 8, 8);
    board_tools->setSpacing(6);
    detail->addToolbar(board_tools, face_controls);
    board_layout->addLayout(board_tools);
    auto* board_row = new QHBoxLayout;
    board_row->setSpacing(0);
    board_row->addWidget(detail, 69);
    board_row->addWidget(detail->minimap(), 31);
    board_layout->addLayout(board_row, 1);

    face = Line({}, u"guideActiveFace"_s);
    face->setParent(detail->minimap());
    face->setAttribute(Qt::WA_TransparentForMouseEvents);
    face->move(8, 4);

    auto* board_notice = Line(
        u"%1 / %2 工程板图 · 尚未实板核对"_s.arg(
            catalog.pcb()["board"].toString(), catalog.pcb()["pcb"].toString()),
        u"guideNotice"_s);
    board_notice->setWordWrap(true);
    board_layout->addWidget(board_notice);
    stage_layout->addWidget(board_area);

    probe_card = Card(u"guideProbeCard"_s);
    auto* probe_row = new QHBoxLayout(probe_card);
    probe_row->setContentsMargins(10, 8, 12, 8);
    probe_row->setSpacing(8);
    probe_row->addWidget(new ProbeIndicatorStrip(probe_card));
    probe_details = Line({}, u"guideProbeDetails"_s);
    probe_details->setWordWrap(true);
    probe_row->addWidget(probe_details, 1);
    instructions = Line({}, u"guideInstructions"_s);
    instructions->setWordWrap(true);
    stage_layout->addWidget(probe_card);
    stage_layout->addWidget(instructions);

    reference_box = Card(u"guideSubtleBox"_s);
    auto* ref_layout = new QVBoxLayout(reference_box);
    ref_layout->setContentsMargins(12, 10, 12, 10);
    ref_layout->setSpacing(4);
    reference_info = Line({}, u"guideReferenceInfo"_s);
    reference_info->setWordWrap(true);
    ref_layout->addWidget(reference_info);
    stage_layout->addWidget(reference_box);
    stage_layout->addStretch(1);

    detail_layout->addWidget(stage_panel, 1);
    detail_slot->layout()->addWidget(detailPage);
    connectControls(face_group);
    detail->setOverlayTheme(appearance);
    refreshNavigationLock();
  }

  static QString jsonText(const QJsonObject& object) {
    return QString::fromUtf8(
        QJsonDocument(object).toJson(QJsonDocument::Indented));
  }

  static QStringList strings(const QJsonValue& value) {
    QStringList result;
    for (const auto& item : value.toArray()) result.append(item.toString());
    return result;
  }

  void notify(const QString& message) {
    status_notice->setText(message);
    status_notice->setVisible(!message.isEmpty() &&
                              workspace->currentWidget() != calibration &&
                              workspace->currentWidget() != spin);
    if (workspace->currentWidget() == calibration) {
      calibration->showMessage(message);
    } else if (workspace->currentWidget() == spin) {
      spin->showMessage(message);
    }
  }

  void connectControls(QButtonGroup* face_group) {
    QObject::connect(reference_toggle, &QToolButton::toggled, owner,
                     [this] { chooseMeasurement(); });
    QObject::connect(face_group, &QButtonGroup::idClicked, owner,
                     [this](int face_idx) {
                       display_face = static_cast<size_t>(face_idx);
                       updateBoardScene();
                     });
    QObject::connect(measurements, &QComboBox::currentIndexChanged, owner,
                     [this] { chooseMeasurement(); });
  }

  void connectWorkspace() {
    QObject::connect(calibration, &GuideCalibrationPanel::cancelRequested,
                     owner, &HardwareGuidePage::cancelRequested);
    QObject::connect(tabs, &QButtonGroup::idClicked, owner, [this](int index) {
      showSection(static_cast<Section>(index));
    });
    QObject::connect(spin, &GuideSpinPanel::statusDetailsRequested, owner,
                     &HardwareGuidePage::statusDetailsRequested);
  }

  bool selectNode(const QString& id, const QString& measurement) {
    const auto* task = catalog.task(id);
    if (!task || busy || spin_busy) return false;
    if (!measurement.isEmpty() &&
        std::none_of(task->measurements.cbegin(), task->measurements.cend(),
                     [&](const auto& m) { return m.id == measurement; })) {
      return false;
    }
    ensureDetailPage();
    if (id != current_task) chooseTask(id);
    if (!measurement.isEmpty()) {
      const QSignalBlocker blocker(measurements);
      measurements->setCurrentIndex(measurements->findData(measurement));
    }
    chooseMeasurement();
    return true;
  }

  bool openDetail(const QString& id, const QString& measurement) {
    if (!selectNode(id, measurement)) return false;
    workspace->setCurrentWidget(detail_slot);
    updateResponsiveLayout();
    return true;
  }

  bool routeTask(const QString& id, const QString& measurement,
                 bool fromStatus) {
    if (busy || spin_busy) return false;
    if (calibration->selectTask(id)) {
      showSection(Section::Calibration);
      return true;
    }
    if (id == u"config.save"_s) {
      showSection(Section::Calibration);
      return true;
    }
    if (id == u"config.bench-params"_s) {
      showSection(Section::Calibration);
      calibration->openParametersDialog();
      return true;
    }
    if (id == u"current.step"_s) {
      showSection(Section::Spin);
      spin->selectMode(guide::SpinMode::Current);
      return true;
    }
    if (id == u"config.position-params"_s || id == u"position.hold"_s ||
        id == u"position.small-move"_s) {
      showSection(Section::Spin);
      spin->selectMode(guide::SpinMode::Outer);
      return true;
    }
    const bool wasDetail =
        detail_slot && workspace->currentWidget() == detail_slot;
    const QString oldTask = wasDetail ? current_task : QString{};
    const QString oldMeasure = wasDetail && measurements
                                   ? measurements->currentData().toString()
                                   : QString{};
    if (!openDetail(id, measurement)) return false;
    returnToStatus = fromStatus;
    returnTask = fromStatus ? oldTask : QString{};
    returnMeasurement = fromStatus ? oldMeasure : QString{};
    return true;
  }

  void goBack() {
    if (busy || spin_busy) return;
    const bool reopenStatus = returnToStatus;
    const QString oldTask = returnTask;
    const QString oldMeasurement = returnMeasurement;
    showSection(section);
    if (reopenStatus) {
      if (!oldTask.isEmpty()) openDetail(oldTask, oldMeasurement);
      emit owner->statusDetailsRequested();
    }
  }

  void chooseTask(const QString& id) {
    const auto* task = catalog.task(id);
    if (!task) return;
    current_task = id;
    const QString setupText = task->bench[u"setup"_s].toString();
    task_context->setText(setupText.isEmpty() ? QString{}
                                              : u"台架　%1"_s.arg(setupText));
    task_context->setVisible(!setupText.isEmpty());
    {
      const QSignalBlocker blocker(measurements);
      const auto prev_m = measurements->currentData().toString();
      measurements->clear();
      for (const auto& m : task->measurements) {
        const auto* meta =
            id == u"power.first-dcbus"_s ? FindPowerMeta(m.id) : nullptr;
        const QString text = meta ? QString::fromUtf16(meta->label)
                                  : m.id + u" · "_s + m.description;
        measurements->addItem(text, m.id);
        measurements->setItemData(measurements->count() - 1, m.id,
                                  Qt::ToolTipRole);
      }
      const int idx = measurements->findData(prev_m);
      if (idx >= 0) measurements->setCurrentIndex(idx);
    }
    const QSignalBlocker refBlocker(reference_toggle);
    reference_toggle->setChecked(false);
    chooseMeasurement();
  }

  void chooseMeasurement() {
    const auto* task = catalog.task(current_task);
    if (!task) return;
    const auto id = measurements->currentData().toString();
    for (const auto& m : task->measurements) {
      if (m.id != id) continue;
      const bool reference_task =
          task->id == u"fw.flash"_s || task->id == u"sense.static"_s;
      reference_toggle->setVisible(reference_task);
      QString scene_id = m.scene;
      if (reference_task && reference_toggle->isChecked()) {
        scene_id =
            task->id == u"fw.flash"_s ? u"aux-power"_s : u"current-sense"_s;
      }
      const auto* meta =
          task->id == u"power.first-dcbus"_s ? FindPowerMeta(id) : nullptr;
      task_title->setText(
          meta                             ? QString::fromUtf16(meta->label)
          : task->measurements.size() == 1 ? task->title
          : m.id.startsWith(u"channel-"_s)
              ? u"通道 %1"_s.arg(m.id.sliced(8))
              : m.description.section(u'：', 0, 0).section(u'；', 0, 0));
      QString parent_title =
          task->measurements.size() == 1 ? task->id : task->title;
      if (meta) {
        parent_title = meta->in_vgs_group ? u"首次供电 / 六路 Vgs 静态关断"_s
                       : m.unit == u"V"_s ? u"首次供电 / 电源轨"_s
                                          : u"首次供电"_s;
      }
      region->setText(parent_title);
      region->setToolTip(task->id);
      measurement_label->setVisible(task->measurements.size() > 1);
      measurements->setVisible(task->measurements.size() > 1);
      measurement_description->setText(m.description);
      current = -1;
      candidate.reset();
      const auto* scene = catalog.scene(scene_id);
      board_area->setVisible(scene != nullptr);
      method_heading->setText(scene && !reference_task ? u"测点定位"_s
                                                       : u"本项检查"_s);
      measurement_description->setVisible(scene != nullptr);
      face_controls->setVisible(scene != nullptr);
      if (scene) {
        bool foundStatic = false;
        for (int i = 0; i < guide.scenes.size(); ++i) {
          if (guide.scenes[i].id == scene_id) {
            select(i);
            foundStatic = true;
            break;
          }
        }
        if (!foundStatic) {
          display_face = scene->face == u"back"_s ? 1u : 0u;
          candidate =
              Scene{scene->id,    scene->title,      scene->red.component,
                    display_face, scene->roi,        {},
                    {},           scene->limitation, false};
          detail->setOverview(false);
          probe_details->setText(
              u"红：%1.%2 / %3\n黑：%4.%5 / %6\n无可靠 contact，仅作元件区域定位。"_s
                  .arg(scene->red.component, scene->red.pin,
                       scene->red.schematic_net, scene->black.component,
                       scene->black.pin, scene->black.schematic_net));
          instructions->setText(scene->limitation);
          updateBoardScene();
          detail->setAccessibleDescription(probe_details->text() + u"\n"_s +
                                           instructions->text());
        }
      } else {
        detail->setOverview(true);
        probe_details->setText(m.localization_required
                                   ? u"无可靠工程触点，映射未齐全。"_s
                                   : QString{});
        instructions->setText(m.description);
        updateBoardScene();
        detail->setAccessibleDescription(probe_details->text() + u"\n"_s +
                                         instructions->text());
      }
      const bool show_probe = !probe_details->text().isEmpty();
      probe_details->setVisible(show_probe);
      if (probe_card) probe_card->setVisible(show_probe);

      QStringList refLines;
      const auto limits = task->bench[u"limitations"_s].toString();
      if (!limits.isEmpty()) refLines << u"台架限制："_s + limits;
      const auto instruments = strings(task->bench[u"instruments"_s]);
      if (!instruments.isEmpty())
        refLines << u"测量仪器："_s + instruments.join(u"；"_s);
      const auto benchRef = task->bench[u"reference"_s].toString();
      if (!benchRef.isEmpty()) refLines << u"参考资料："_s + benchRef;
      const auto manualPrep = strings(task->prepare[u"manual"_s]);
      if (!manualPrep.isEmpty())
        refLines << u"人工准备："_s + manualPrep.join(u"；"_s);
      const auto devPrep = strings(task->prepare[u"device"_s]);
      if (!devPrep.isEmpty())
        refLines << u"设备条件："_s + devPrep.join(u"；"_s);
      if (!task->parameter_keys.isEmpty())
        refLines << u"相关参数键："_s + task->parameter_keys.join(u", "_s);
      reference_info->setText(refLines.join(u"\n"_s));
      reference_box->setVisible(!refLines.isEmpty());
      return;
    }
  }

  void updateBoardScene() {
    const Scene* active_scene =
        current >= 0 ? &guide.scenes[current]
                     : (candidate ? &*candidate : nullptr);
    const size_t target_face = active_scene ? active_scene->face : 0u;
    const bool wrong_face = active_scene && display_face != target_face;
    face->setText(u"整板位置 · %1"_s.arg(guide.faces[display_face].label));
    face->adjustSize();
    face->show();
    detail->minimap()->setAccessibleDescription(face->text());
    face_front->setChecked(display_face == 0);
    face_back->setChecked(display_face == 1);
    QString tag;
    if (!active_scene) {
      tag = u"%1 · 不可板图定位（无可靠映射）"_s.arg(
          guide.faces[display_face].label);
    } else if (wrong_face) {
      tag = u"当前显示%1；本测点位于%2"_s.arg(guide.faces[display_face].label,
                                              guide.faces[target_face].label);
    } else if (active_scene->precise) {
      const auto red = active_scene->red.label.section(u'.', 0, 0);
      const auto black = active_scene->black.label.section(u'.', 0, 0);
      tag = u"工程触点 · "_s + (red == black ? red : red + u" / "_s + black);
    } else {
      tag = u"候选区域 · "_s + active_scene->region;
    }
    detail->setScene(guide.faces[display_face], active_scene, wrong_face, tag);
  }

  void applyAppearance() {
    if (detail) detail->setOverlayTheme(appearance);
    if (spin) spin->setAppearance(appearance);
    if (calibration) calibration->setAppearance(appearance);
  }

  void refreshCalibration() {
    if (calibration) {
      calibration->setState(deviceReadback, connection_available,
                            busy || spin_busy, output_unknown, quietOperation);
    }
  }

  void refreshNavigationLock() {
    const bool navLocked = busy || spin_busy;
    for (auto* button : tabs->buttons()) button->setEnabled(!navLocked);
    if (measurements) measurements->setEnabled(!navLocked);
  }

  void updateResponsiveLayout() {
    const int page_width = owner->width();
    const bool narrow = page_width > 0 && page_width < 860;
    const int side_margin = narrow ? 12 : 16;
    inset->setContentsMargins(side_margin, 8, side_margin, 8);
    if (owner->viewport()) {
      const int available =
          std::max(0, owner->viewport()->width() - 2 * side_margin);
      if (spin) spin->setAvailableWidth(available);
      if (detail_layout) {
        const int extra = std::max(0, (available - 960) / 2);
        detail_layout->setContentsMargins(extra, 4, extra, 12);
      }
    }
  }

  void showSection(Section next) {
    section = next;
    returnToStatus = false;
    returnTask.clear();
    returnMeasurement.clear();
    status_notice->clear();
    status_notice->hide();
    if (next == Section::Diagnose) ensureBrowser();
    workspace->setCurrentIndex(static_cast<int>(next));
    tabs->button(static_cast<int>(next))->setChecked(true);
    updateResponsiveLayout();
    if (next == Section::Spin) emit owner->spinSectionEntered();
    if (next == Section::Calibration && !calibration->hasFreshSnapshot())
      emit calibration->readRequested();
  }

  void select(int index) {
    current = index;
    const auto& scene = guide.scenes[current];
    display_face = scene.face;
    detail->setOverview(false);
    const auto binding = u"红：%1　%2\n黑：%3　%4"_s.arg(
        scene.red.label, scene.red.description, scene.black.label,
        scene.black.description);
    probe_details->setText(binding);
    instructions->setText(scene.instructions);
    detail->setAccessibleDescription(binding + u"\n"_s + scene.instructions);
    updateBoardScene();
  }

  HardwareGuidePage* owner;
  WorkspaceStack* workspace = nullptr;
  QVBoxLayout* inset = nullptr;
  QVBoxLayout* detail_layout = nullptr;
  QButtonGroup* tabs = nullptr;
  GuideCalibrationPanel* calibration = nullptr;
  GuideSpinPanel* spin = nullptr;
  QWidget* browser_slot = nullptr;
  GuideLibraryPanel* browser = nullptr;
  QWidget* detail_slot = nullptr;
  QWidget* detailPage = nullptr;
  QLabel* status_notice = nullptr;
  QJsonObject deviceReadback;
  bool returnToStatus = false;
  QString returnTask;
  QString returnMeasurement;
  bool connection_available = false;
  bool connection_simulation = false;
  bool busy = false;
  bool spin_busy = false;
  bool output_unknown = false;
  bool quietOperation = false;
  std::optional<Scene> candidate;
  size_t display_face = 0;
  QComboBox* measurements = nullptr;
  QLabel* method_heading = nullptr;
  QLabel* measurement_label = nullptr;
  QLabel* measurement_description = nullptr;
  QFrame* reference_box = nullptr;
  QLabel* reference_info = nullptr;
  Guide guide;
  ::guide::Catalog catalog;
  QFrame* stage_panel = nullptr;
  QLabel* task_title = nullptr;
  QLabel* task_context = nullptr;
  QString current_task;
  QWidget* board_area = nullptr;
  QWidget* face_controls = nullptr;
  QToolButton* reference_toggle = nullptr;
  QPushButton* face_front = nullptr;
  QPushButton* face_back = nullptr;
  BoardView* detail = nullptr;
  QLabel* region = nullptr;
  QLabel* face = nullptr;
  QFrame* probe_card = nullptr;
  QLabel* probe_details = nullptr;
  QLabel* instructions = nullptr;
  int current = -1;
  AppearanceTheme appearance;
};

HardwareGuidePage::HardwareGuidePage(QWidget* parent) : QScrollArea(parent) {
  setObjectName(u"guidePage"_s);
  setFrameShape(QFrame::NoFrame);
  setWidgetResizable(true);
  setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  viewport()->setObjectName(u"scrollViewport"_s);
  auto* content = new QWidget;
  content->setObjectName(u"scrollContent"_s);
  auto* layout = new QVBoxLayout(content);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(4);
  auto ui = std::make_unique<Ui>(this);
  auto error = LoadGuide(ui->guide);
  if (error.isEmpty() && !ui->catalog.loadBuiltIn()) {
    error = ui->catalog.errors().first().message;
  }
  if (error.isEmpty()) {
    ui->setup(layout);
    ui->applyAppearance();
    ui_ = std::move(ui);
  } else {
    layout->addWidget(Line(u"硬件测试引导"_s, u"title"_s));
    layout->addWidget(Line(u"无法载入硬件测试引导：%1"_s.arg(error)));
    layout->addStretch();
  }
  setWidget(content);
}

HardwareGuidePage::~HardwareGuidePage() = default;

bool HardwareGuidePage::showFinalFrame() {
  return ui_ &&
         (!ui_->detail || !ui_->detail->isVisible() || ui_->detail->hasImage());
}

void HardwareGuidePage::setAnimationsEnabled(bool) {}

void HardwareGuidePage::setAppearance(const AppearanceTheme& theme) {
  if (!ui_) return;
  ui_->appearance = theme;
  for (auto* button : ui_->tabs->buttons())
    button->setIcon(SectionIcon(ui_->tabs->id(button), theme));
  ui_->applyAppearance();
}

bool HardwareGuidePage::selectTask(const QString& id) {
  return ui_ && ui_->openDetail(id, {});
}

bool HardwareGuidePage::selectMeasurement(const QString& id) {
  if (!ui_ || ui_->busy || ui_->spin_busy || !ui_->measurements) return false;
  const int index = ui_->measurements->findData(id);
  if (index < 0) return false;
  ui_->measurements->setCurrentIndex(index);
  ui_->chooseMeasurement();
  return true;
}

QString HardwareGuidePage::selectedTask() const {
  return ui_ ? ui_->current_task : QString{};
}

QString HardwareGuidePage::selectedMeasurement() const {
  return ui_ && ui_->measurements ? ui_->measurements->currentData().toString()
                                  : QString{};
}

const guide::Catalog& HardwareGuidePage::catalog() const {
  return ui_->catalog;
}

void HardwareGuidePage::setConnection(bool available, bool simulation) {
  if (!ui_) return;
  setDeviceState(available, simulation, ui_->busy, ui_->output_unknown,
                 ui_->busy, {});
}

void HardwareGuidePage::setDeviceState(bool available, bool simulation,
                                       bool busy, bool unknown,
                                       bool spinExternalBusy,
                                       const QString& linkLabel,
                                       bool statusOrLocalWrite,
                                       bool spinExternalUnknown) {
  if (!ui_) return;
  if ((ui_->connection_available && !available && !busy) ||
      simulation != ui_->connection_simulation) {
    ui_->calibration->setSnapshot({});
    ui_->calibration->showMessage({});
  }
  ui_->connection_available = available;
  ui_->connection_simulation = simulation;
  ui_->output_unknown = unknown;
  ui_->quietOperation = statusOrLocalWrite;
  if (ui_->busy != busy) {
    ui_->busy = busy;
    ui_->refreshNavigationLock();
  }
  ui_->refreshCalibration();
  if (ui_->spin) {
    ui_->spin->setConnectionState(available || ui_->spin_busy, simulation,
                                  spinExternalBusy, spinExternalUnknown,
                                  linkLabel, statusOrLocalWrite);
  }
}

void HardwareGuidePage::setSpinBusy(bool active) {
  if (!ui_ || ui_->spin_busy == active) return;
  ui_->spin_busy = active;
  ui_->refreshNavigationLock();
  ui_->refreshCalibration();
}

GuideSpinPanel* HardwareGuidePage::spinPanel() const {
  return ui_ ? ui_->spin : nullptr;
}

GuideCalibrationPanel* HardwareGuidePage::calibrationPanel() const {
  return ui_ ? ui_->calibration : nullptr;
}

void HardwareGuidePage::updateProgress(const QJsonObject& progress) {
  if (!ui_) return;
  const auto state = progress.value("state").toString();
  if (state == "calibration" && progress["cal_progress"].isDouble()) {
    ui_->notify(u"标定进度 %1%"_s.arg(100 * progress["cal_progress"].toDouble(),
                                      0, 'f', 1));
  } else if (!state.isEmpty()) {
    ui_->notify(u"当前动作状态："_s + state);
  }
  ui_->status_notice->setToolTip(Ui::jsonText(progress));
}

void HardwareGuidePage::setDeviceReadback(const QJsonObject& info,
                                          const QJsonObject& status,
                                          const QJsonObject& readiness) {
  if (!ui_) return;
  ui_->deviceReadback = {
      {u"info"_s, info}, {u"status"_s, status}, {u"readiness"_s, readiness}};
  if (ui_->spin) ui_->spin->setDeviceReadback(info, status, readiness);
  ui_->refreshCalibration();
}

bool HardwareGuidePage::openTaskFromStatus(const QString& task_id,
                                           const QString& measurement_id) {
  if (!ui_) return false;
  return ui_->routeTask(task_id, measurement_id, true);
}

QString HardwareGuidePage::taskForReason(const QString& reason) {
  const QMap<QString, QString> tasks{
      {u"bus_voltage"_s, u"power.first-dcbus"_s},
      {u"current_zero"_s, u"sense.zero"_s},
      {u"current_sample"_s, u"sense.trust"_s},
      {u"sample_stale"_s, u"sense.static"_s},
      {u"encoder_sample"_s, u"encoder.handturn"_s},
      {u"phase_resistance"_s, u"cal.r"_s},
      {u"phase_inductance"_s, u"cal.l"_s},
      {u"commutation"_s, u"cal.commutation"_s},
      {u"board_fault"_s, u"protection.prepare"_s},
      {u"axis_fault"_s, u"protection.prepare"_s},
      {u"break_active"_s, u"protection.prepare"_s},
      {u"overcurrent"_s, u"protection.prepare"_s},
      {u"position_reference"_s, u"config.position-params"_s},
      {u"position_kp"_s, u"config.position-params"_s},
      {u"torque_constant"_s, u"config.position-params"_s},
      {u"pole_pairs"_s, u"config.bench-params"_s},
      {u"current_limit"_s, u"config.bench-params"_s},
      {u"trip_current"_s, u"config.bench-params"_s},
      {u"calibration_voltage"_s, u"config.bench-params"_s},
      {u"calibration_voltage_headroom"_s, u"config.bench-params"_s},
      {u"calibration_current"_s, u"config.bench-params"_s},
      {u"calibration_settle"_s, u"config.bench-params"_s},
      {u"calibration_speed"_s, u"config.bench-params"_s},
      {u"torque_limit"_s, u"config.position-params"_s},
      {u"velocity_limit"_s, u"config.position-params"_s}};
  return tasks.value(reason);
}

void HardwareGuidePage::navigateReason(const QString& reason) {
  if (!ui_ || ui_->busy || ui_->spin_busy) return;
  if (reason == u"current_limit"_s || reason == u"trip_current"_s ||
      reason == u"pole_pairs"_s) {
    ui_->showSection(Ui::Section::Spin);
    ui_->spin->openBenchDialog();
    ui_->notify(u"设备返回原因："_s + reason);
    return;
  }
  if (reason == u"calibration_voltage"_s ||
      reason == u"calibration_voltage_headroom"_s ||
      reason == u"calibration_current"_s || reason == u"calibration_settle"_s ||
      reason == u"calibration_speed"_s) {
    ui_->showSection(Ui::Section::Calibration);
    ui_->calibration->openParametersDialog();
    ui_->notify(u"设备返回原因："_s + reason);
    return;
  }
  const auto task = taskForReason(reason);
  if (!task.isEmpty()) {
    ui_->routeTask(task, {}, false);
  } else {
    ui_->showSection(Ui::Section::Diagnose);
  }
  ui_->notify(u"设备返回原因："_s + reason);
}

void HardwareGuidePage::resizeEvent(QResizeEvent* event) {
  QScrollArea::resizeEvent(event);
  if (ui_) ui_->updateResponsiveLayout();
}
