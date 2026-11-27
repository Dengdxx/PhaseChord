/** @file hardware_guide_page.cpp
 *  @brief 共用任务目录的准备、测量记录和单项请求，保留工程板图定位动画。
 */

#include "hardware_guide_page.hpp"

#include <QBoxLayout>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHideEvent>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStyle>
#include <QToolButton>
#include <QTreeWidget>
#include <QVariantAnimation>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <stdexcept>
#include <utility>

#include "appearance/appearance.hpp"
#include "guide_catalog.hpp"
#include "guide_execution_limits.hpp"

#ifdef Q_OS_WIN
#include <qt_windows.h>

#include <QGuiApplication>
#endif

using namespace Qt::StringLiterals;

namespace {
const QString kResourceRoot = u":/hardware-guide/"_s;
const std::array<QString, 2> kFaceKeys{u"front"_s, u"back"_s};

struct Face {
  QString label;
  QImage image;
};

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

struct Interval {
  double start;
  double end;

  double progress(double position) const {
    const double t = std::clamp((position - start) / (end - start), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
  }
};

struct Guide {
  QString notice;
  std::array<Face, 2> faces;
  QList<Scene> scenes;
  int duration_ms;
  double padding;
  double highlight_end;
  double locate_end;
  Interval zoom;
  Interval black;
  Interval red;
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
  QFile file(kResourceRoot + u"guide.json"_s);
  if (!file.open(QIODevice::ReadOnly)) {
    return u"缺少内置测点配置。"_s;
  }
  const auto json = QJsonDocument::fromJson(file.readAll()).object();
  if (json.value(u"schema_version"_s).toInt() != 2) {
    return u"测点配置格式无效。"_s;
  }
  guide.notice = json.value(u"notice"_s).toString();
  const auto board = json.value(u"board"_s).toObject();
  QFile map_file(kResourceRoot + board.value(u"component_map"_s).toString());
  if (guide.notice.isEmpty() || !map_file.open(QIODevice::ReadOnly)) {
    return u"缺少板图来源说明或元件对应表。"_s;
  }
  const auto map = QJsonDocument::fromJson(map_file.readAll()).object();
  if (map.value(u"schema_version"_s).toInt() != 1) {
    return u"元件对应表格式无效。"_s;
  }
  const auto image_size = map.value(u"image_size"_s).toArray();
  const auto faces = board.value(u"faces"_s).toObject();
  for (size_t i = 0; i < kFaceKeys.size(); ++i) {
    const auto config = faces.value(kFaceKeys[i]).toObject();
    auto& face = guide.faces[i];
    face.label = config.value(u"label"_s).toString();
    const QSize size(config.value(u"width"_s).toInt(),
                     config.value(u"height"_s).toInt());
    if (face.label.isEmpty() ||
        !face.image.load(kResourceRoot + config.value(u"asset"_s).toString()) ||
        face.image.size() != size || image_size.size() != 2 ||
        image_size[0].toInt() != size.width() ||
        image_size[1].toInt() != size.height()) {
      return u"%1 板图缺失或尺寸与测点配置不符。"_s.arg(kFaceKeys[i]);
    }
  }

  const auto animation = json.value(u"animation"_s).toObject();
  const auto phases = animation.value(u"phases"_s).toObject();
  auto phase = [&](const QString& key) {
    return phases.value(key).toDouble(-1);
  };
  guide.duration_ms = animation.value(u"duration_ms"_s).toInt();
  guide.padding = animation.value(u"focus_padding"_s).toDouble();
  guide.highlight_end = phase(u"highlight_end"_s);
  guide.locate_end = phase(u"locate_end"_s);
  guide.zoom = {phase(u"zoom_start"_s), phase(u"zoom_end"_s)};
  guide.black = {phase(u"black_start"_s), phase(u"black_end"_s)};
  guide.red = {phase(u"red_start"_s), phase(u"red_end"_s)};
  const bool monotonic_base =
      0.0 < guide.highlight_end && guide.highlight_end <= guide.locate_end &&
      guide.locate_end <= guide.zoom.start && guide.zoom.start < guide.zoom.end &&
      guide.zoom.end <= guide.black.start && guide.black.start < guide.black.end &&
      guide.black.end <= 1.0 &&
      guide.black.start <= guide.red.start && guide.red.start < guide.red.end &&
      guide.red.end <= 1.0;
  if (guide.duration_ms <= 0 || guide.padding < 1 || !monotonic_base) {
    return u"动画时序或局部留白无效。"_s;
  }

  const auto scenes = json.value(u"tests"_s).toArray();
  for (const auto value : scenes) {
    const auto config = value.toObject();
    const auto face = config.value(u"face"_s).toString();
    const auto index = std::find(kFaceKeys.begin(), kFaceKeys.end(), face);
    if (index == kFaceKeys.end()) {
      return u"测试项目引用了未知板面：%1。"_s.arg(face);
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
    const QRectF board(QPointF{}, guide.faces[scene.face].image.size());
    if (scene.id.isEmpty() || scene.title.isEmpty() || scene.region.isEmpty() ||
        scene.roi.isEmpty() || !board.contains(scene.roi) ||
        !scene.roi.contains(scene.black.point) ||
        !scene.roi.contains(scene.red.point) || scene.black.label.isEmpty() ||
        scene.red.label.isEmpty() || scene.instructions.isEmpty()) {
      return u"测试项目「%1」的区域无效，或焊盘与板面、引脚、原理图网络不符。"_s
          .arg(scene.title);
    }
    guide.scenes.append(std::move(scene));
  }
  return guide.scenes.isEmpty() ? u"内置配置没有测试项目。"_s : QString{};
}

struct Frame {
  double outline = 1;
  double zoom = 0;
  double black = 0;
  double red = 0;
};

// 整板与局部相机保持相同的视口宽高比，只需插值宽度和中心。
QTransform BoardTransform(const QSizeF& view, const QRectF& board,
                          const QRectF& roi, double padding, double zoom) {
  const double aspect = view.width() / view.height();
  const auto fit_width = [aspect](const QRectF& area) {
    return std::max(area.width(), area.height() * aspect);
  };
  const double full_width = fit_width(board);
  const double scale =
      view.width() /
      (full_width + (padding * fit_width(roi) - full_width) * zoom);
  const QPointF center =
      board.center() + (roi.center() - board.center()) * zoom;
  return QTransform::fromTranslate(view.width() / 2, view.height() / 2)
      .scale(scale, scale)
      .translate(-center.x(), -center.y());
}

void DrawProbe(QPainter& painter, const QSize& view, const QPointF& point,
               const QString& label, double amount, bool red) {
  if (amount == 0) {
    return;
  }
  const QColor body(red ? "#e44843" : "#202a30");
  const QColor ring(red ? "#ff9c93" : "#f6fbf8");
  painter.save();
  painter.setOpacity(std::min(amount * 2.0, 1.0));
  painter.setPen(QPen(ring, 2));
  painter.setBrush(Qt::NoBrush);
  painter.drawEllipse(point, 10, 10);
  painter.setBrush(body);
  painter.drawEllipse(point, 4, 4);

  // 探针以逻辑像素进入画面，落位时尖端与原图焊盘的投影重合。
  painter.save();
  painter.translate(point + QPointF(58, red ? -68 : 68) * (1 - amount));
  painter.rotate(red ? 38 : 136);
  if (view.width() < 400) {
    painter.scale(0.8, 0.8);
  }
  painter.setPen(QPen(QColor("#eef2f3"), 3.5, Qt::SolidLine, Qt::RoundCap));
  painter.drawLine(QPointF(0, -29), QPointF(0, 0));
  painter.setPen(QPen(ring, 1));
  painter.drawRoundedRect(QRectF(-7, -91, 14, 64), 4, 4);
  painter.drawRoundedRect(QRectF(-11, -36, 22, 8), 3, 3);
  painter.setPen(QPen(body, 4, Qt::SolidLine, Qt::RoundCap));
  painter.drawLine(QPointF(0, -98), QPointF(0, -92));
  painter.restore();

  if (amount > 0.62) {
    const QString role = red ? u"红 · 测量端"_s : u"黑 · 参考端"_s;
    const auto fm = painter.fontMetrics();
    const int w =
        std::max(fm.horizontalAdvance(role), fm.horizontalAdvance(label)) + 20;
    const int h = fm.lineSpacing() * 2 + 10;
    const double x = std::clamp(point.x() - w - 21, 8.0,
                                std::max(8.0, view.width() - w - 8.0));
    const double y = std::clamp(point.y() + (red ? -h - 11 : 12), 8.0,
                                std::max(8.0, view.height() - h - 8.0));
    const QRectF callout(x, y, w, h);
    painter.setOpacity((amount - 0.62) / 0.38);
    painter.setPen(QPen(ring, 1.5));
    painter.drawLine(
        point, QPointF(callout.right(), red ? callout.bottom() - 9 : y + 9));
    painter.setPen(QPen(body, 1.2));
    painter.setBrush(QColor("#fffefb"));
    painter.drawRoundedRect(callout, 6, 6);
    painter.setPen(QColor("#141413"));
    painter.drawText(QPointF(x + 10, y + 5 + fm.ascent()), role);
    painter.drawText(QPointF(x + 10, y + 5 + fm.ascent() + fm.lineSpacing()),
                     label);
  }
  painter.restore();
}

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
                    const QRectF& camera) {
    image_ = image;
    roi_ = roi;
    camera_ = camera;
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
      const auto map = BoardTransform(size(), board, {}, 1.0, 0.0);
      painter.drawImage(map.mapRect(board), image_);
      if (roi_) {
        painter.setPen(QPen(QColor("#83e9f0"), 2));
        painter.setBrush(QColor(131, 233, 240, 38));
        painter.drawRect(map.mapRect(*roi_));
      }
      if (!camera_.isEmpty()) {
        const auto cam = map.mapRect(camera_);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(QColor("#fffefb"), 2.4));
        painter.drawRect(cam);
        painter.setPen(QPen(QColor("#141413"), 1.2));
        painter.drawRect(cam);
      }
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
  std::optional<QRectF> roi_;
  QRectF camera_;
  QColor border_{"#c9c6b9"};
};

class BoardView : public QWidget {
 public:
  explicit BoardView(double padding) : padding_(padding) {
    setProperty("guideCanvas", true);
    setAttribute(Qt::WA_StyledBackground);
    minimap_ = new MinimapOverlay([this] { toggleOverview(); }, this);
    tag_ = new QLabel(this);
    tag_->setObjectName(u"guideBoardTag"_s);
    tag_->setTextFormat(Qt::PlainText);
    tag_->setAttribute(Qt::WA_TransparentForMouseEvents);
    zoom_out_ = new QPushButton(u"−"_s, this);
    zoom_out_->setObjectName(u"guideZoomOut"_s);
    zoom_out_->setAccessibleName(u"整板视角"_s);
    zoom_out_->setToolTip(u"整板视角"_s);
    zoom_out_->setCheckable(true);
    zoom_in_ = new QPushButton(u"+"_s, this);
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

  void setSkipCallback(std::function<void()> on_skip) {
    on_skip_ = std::move(on_skip);
  }

  // 板图和场景均来自页面持有的只读 Guide，在使用期间不会替换。
  void setScene(const Face& face, const Scene* scene, bool wrong_face = false,
                const QString& tag_text = {}) {
    image_ = face.image;
    scene_ = scene;
    wrong_face_ = wrong_face;
    tag_->setText(tag_text);
    tag_->setVisible(!tag_text.isEmpty());
    layoutOverlays();
    syncMinimap();
    update();
  }

  void setFrame(Frame frame) {
    frame_ = frame;
    syncMinimap();
    update();
  }

  bool overview() const { return overview_; }

  void setOverview(bool overview) {
    overview_ = overview;
    zoom_out_->setChecked(overview_);
    zoom_in_->setChecked(!overview_);
    syncMinimap();
    update();
  }

  void toggleOverview() { setOverview(!overview_); }

  void setOverlayTheme(const AppearanceTheme& theme) {
    const auto border = theme.panelMuted(QColor("#c9c6b9"));
    tag_->setStyleSheet(
        u"background: %1; color: %2; border: 1px solid %3; border-radius: 4px; padding: 3px 8px; font-size: 12px;"_s
            .arg(theme.surface().name(), theme.panelText(theme.text()).name(),
                 border.name()));
    minimap_->setBorderColor(border);
    layoutOverlays();
  }

 protected:
  void resizeEvent(QResizeEvent* event) override {
    QWidget::resizeEvent(event);
    layoutOverlays();
    syncMinimap();
  }

  void mouseReleaseEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton && on_skip_) {
      on_skip_();
    }
    QWidget::mouseReleaseEvent(event);
  }

  void paintEvent(QPaintEvent*) override {
    if (image_.isNull() || size().isEmpty()) {
      return;
    }
    const QRectF board(QPointF{}, image_.size());
    const double effective_zoom =
        (overview_ || !scene_ || wrong_face_) ? 0.0 : frame_.zoom;
    const auto map = BoardTransform(
        size(), board, (scene_ && !wrong_face_) ? scene_->roi : QRectF(),
        padding_, effective_zoom);
    QPainter painter(this);
    painter.setRenderHints(QPainter::Antialiasing |
                           QPainter::SmoothPixmapTransform);
    painter.drawImage(map.mapRect(board), image_);
    if (!scene_ || wrong_face_) {
      return;
    }

    if (scene_->precise) {
      painter.setOpacity(overview_ ? 1.0 : frame_.outline);
      painter.setPen(QPen(QColor("#83e9f0"), 2));
      painter.setBrush(QColor(128, 228, 237, 28));
      painter.drawRoundedRect(map.mapRect(scene_->roi), 4, 4);
      painter.setOpacity(1);
      if (overview_) {
        return;
      }
      DrawProbe(painter, size(), map.map(scene_->black.point),
                scene_->black.label, frame_.black, false);
      DrawProbe(painter, size(), map.map(scene_->red.point), scene_->red.label,
                frame_.red, true);
      return;
    }

    // 候选区域未完成实物接触点核对：仅绘制虚线定位框，绝不伪造红/黑探头。
    painter.setOpacity(overview_ ? 0.92 : std::max(0.55, frame_.outline));
    painter.setPen(QPen(QColor("#d97757"), 2.2, Qt::DashLine));
    painter.setBrush(QColor(217, 119, 87, 30));
    painter.drawRoundedRect(map.mapRect(scene_->roi), 5, 5);
  }

 private:
  void layoutOverlays() {
    if (size().isEmpty()) {
      return;
    }
    const int pad = 10;
    const int mini = std::clamp(qRound(std::min(width(), height()) * 0.23), 72, 108);
    minimap_->setGeometry(pad, std::max(pad, height() - mini - pad), mini, mini);
    tag_->adjustSize();
    const int max_w = std::max(140, width() - 2 * pad);
    tag_->setGeometry(pad, pad, std::min(tag_->sizeHint().width() + 2, max_w),
                      tag_->sizeHint().height());
    zoom_out_->setGeometry(width() - pad - 58, height() - pad - 26, 28, 24);
    zoom_in_->setGeometry(width() - pad - 28, height() - pad - 26, 28, 24);
  }

  void syncMinimap() {
    if (image_.isNull() || size().isEmpty()) {
      minimap_->setViewState(image_, std::nullopt, {});
      return;
    }
    const QRectF board(QPointF{}, image_.size());
    const double effective_zoom =
        (overview_ || !scene_ || wrong_face_) ? 0.0 : frame_.zoom;
    const auto map = BoardTransform(
        size(), board, (scene_ && !wrong_face_) ? scene_->roi : QRectF(),
        padding_, effective_zoom);
    const QRectF visible =
        map.inverted().mapRect(QRectF(QPointF{}, size())).intersected(board);
    const std::optional<QRectF> roi =
        (scene_ && !wrong_face_) ? std::optional<QRectF>(scene_->roi)
                                  : std::nullopt;
    minimap_->setViewState(image_, roi, visible);
  }

  const double padding_;
  QImage image_;
  const Scene* scene_ = nullptr;
  Frame frame_;
  bool overview_ = false;
  bool wrong_face_ = false;
  MinimapOverlay* minimap_ = nullptr;
  QLabel* tag_ = nullptr;
  QPushButton* zoom_out_ = nullptr;
  QPushButton* zoom_in_ = nullptr;
  std::function<void()> on_skip_;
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

bool AnimationsEnabled(const QWidget& widget) {
#ifdef Q_OS_WIN
  // Fusion 不读取 Windows 的「动画效果」设置，需要直接检查系统首选项。
  BOOL enabled = TRUE;
  if (QGuiApplication::platformName() == u"windows"_s &&
      SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0) &&
      !enabled) {
    return false;
  }
#endif
  return widget.style()->styleHint(QStyle::SH_Widget_Animation_Duration,
                                   nullptr, &widget) > 0;
}

enum TreeRoles {
  kTaskRole = Qt::UserRole,
  kChildTaskRole = Qt::UserRole + 1,
  kMeasurementRole = Qt::UserRole + 2,
  kGroupRole = Qt::UserRole + 3,
};

struct ParamSpec {
  const char16_t* key;
  const char16_t* label;
  const char16_t* unit;
};

constexpr std::array<ParamSpec, 10> kBenchParams{{
    {u"bus_voltage_v", u"母线电压", u"V"},
    {u"current_limit_a", u"电流上限", u"A"},
    {u"trip_current_a", u"过流阈值", u"A"},
    {u"pole_pairs", u"电机极对数", u""},
    {u"calibration_voltage_v", u"校准电压上限", u"V"},
    {u"calibration_current_a", u"校准电流上限", u"A"},
    {u"calibration_resistance_target_a", u"测阻目标电流", u"A"},
    {u"calibration_resistance_max_beta_ratio", u"测阻正交电流比上限", u""},
    {u"calibration_settle_s", u"校准稳定等待", u"s"},
    {u"calibration_speed_turns_s", u"换相扫描转速", u"r/s"},
}};

constexpr std::array<ParamSpec, 4> kPositionParams{{
    {u"torque_constant_nm_per_a", u"力矩常数", u"N·m/A"},
    {u"torque_limit_nm", u"力矩上限", u"N·m"},
    {u"velocity_limit_turns_s", u"速度上限", u"r/s"},
    {u"position_kp", u"位置比例增益", u"N·m/turn"},
}};

struct PowerMeasureMeta {
  const char16_t* id;
  const char16_t* label;
  const char16_t* tokens;
  bool in_vgs_group;
};

constexpr std::array<PowerMeasureMeta, 13> kPowerMeta{{
    {u"dcbus", u"DCBUS 母线电压", u"DCBUS PGND C1 MT2492", false},
    {u"5v", u"5V 供电", u"5V GND C20 U20", false},
    {u"vcc", u"VCC 数字供电", u"VCC GND C27 U3 3.3V", false},
    {u"vcca", u"VCCA 模拟供电", u"VCCA GND C21 U7 VDDA VREF+", false},
    {u"vgs-supply", u"VGS 驱动电源", u"VGS GND C72 U20", false},
    {u"static-current", u"静态母线电流", u"I_BUS 静态电流", false},
    {u"vgs-low-a", u"A 相低侧 Vgs（Q10）", u"Q10 C47 D10 PGND 低侧 六路", true},
    {u"vgs-low-b", u"B 相低侧 Vgs（Q11）", u"Q11 C43 D5 PGND 低侧 六路", true},
    {u"vgs-low-c", u"C 相低侧 Vgs（Q12）", u"Q12 C29 D2 PGND 低侧 六路", true},
    {u"vgs-high-a", u"A 相高侧 Vgs（Q7）", u"Q7 C45 D9 IC+ 高侧 六路", true},
    {u"vgs-high-b", u"B 相高侧 Vgs（Q8）", u"Q8 C44 D8 IB+ 高侧 六路", true},
    {u"vgs-high-c", u"C 相高侧 Vgs（Q9）", u"Q9 C28 D1 IA+ 高侧 六路", true},
    {u"safe-end", u"断电与安全结束", u"断电 安全结束 OFF", false},
}};

const PowerMeasureMeta* FindPowerMeta(const QString& id) {
  for (const auto& entry : kPowerMeta) {
    if (id == QString::fromUtf16(entry.id)) {
      return &entry;
    }
  }
  return nullptr;
}
}  // namespace

struct HardwareGuidePage::Ui {
  explicit Ui(HardwareGuidePage* page) : owner(page), animation(page) {}

  void setup(QVBoxLayout* layout) {
    // 顶部栏：保留工程真实来源声明、会话入口与场景/范围切换，避免窄窗横向裁切。
    auto* top_row = new QHBoxLayout;
    top_row->setSpacing(8);
    top_row->addWidget(Line(u"硬件测试引导"_s, u"title"_s));
    top_row->addStretch(1);

    top_row->addWidget(Line(u"测试目的"_s, u"muted"_s));
    purpose = new QComboBox;
    purpose->setObjectName(u"guidePurpose"_s);
    purpose->setAccessibleName(u"测试目的"_s);
    purpose->addItem(u"首次上板"_s, u"bringup"_s);
    purpose->addItem(u"测量指定信号"_s, u"signal"_s);
    purpose->addItem(u"排查异常"_s, u"diagnose"_s);
    purpose->addItem(u"继续上次测试"_s, u"resume"_s);
    purpose->addItem(u"已验收板卡换机"_s, u"swap"_s);
    top_row->addWidget(purpose);

    scope = new QComboBox;
    scope->setObjectName(u"guideScope"_s);
    scope->addItem(u"基础调试"_s, u"bringup"_s);
    scope->addItem(u"板型验收"_s, u"acceptance"_s);
    scope->addItem(u"算法调试"_s, u"algorithm"_s);
    scope->addItem(u"全部任务"_s, QString{});
    top_row->addWidget(scope);

    session_dialog_button = new QPushButton(u"会话 / 工况…"_s);
    session_dialog_button->setObjectName(u"guideSessionButton"_s);
    top_row->addWidget(session_dialog_button);
    layout->addLayout(top_row);

    auto* source_note = Line(guide.notice, u"guideNotice"_s);
    source_note->setWordWrap(true);
    layout->addWidget(source_note);

    session_status =
        Line(u"尚未创建/打开会话；未知 UID 时填写人工 board_id。"_s,
             u"guideSessionStatus"_s);
    session_status->setWordWrap(true);
    layout->addWidget(session_status);

    entry_notice = Line({}, u"guideEntryNotice"_s);
    entry_notice->setWordWrap(true);
    layout->addWidget(entry_notice);

    unknown_banner = Card(u"guideBanner"_s);
    unknown_banner->setProperty("tone", u"danger"_s);
    auto* unknown_layout = new QHBoxLayout(unknown_banner);
    unknown_layout->setContentsMargins(10, 6, 10, 6);
    unknown_label = Line(
        u"输出状态未知：请先切断台架独立主电源，再用新连接完成只读核对并人工确认恢复。"_s,
        u"guideUnknownLabel"_s);
    unknown_label->setWordWrap(true);
    unknown_layout->addWidget(unknown_label, 1);
    unknown_banner->setVisible(false);
    layout->addWidget(unknown_banner);

    // 三栏主工作区：窄屏自动堆叠，宽屏 18 : 56 : 26。
    columns = new QBoxLayout(QBoxLayout::LeftToRight);
    columns->setSpacing(12);
    layout->addLayout(columns, 1);

    // ==================== 左栏：任务目录与搜索（18） ====================
    nav_panel = Card();
    nav_panel->setObjectName(u"card"_s);
    nav_panel->setMinimumWidth(190);
    auto* nav_layout = new QVBoxLayout(nav_panel);
    nav_layout->setContentsMargins(10, 10, 10, 10);
    nav_layout->setSpacing(8);
    search = new QLineEdit;
    search->setObjectName(u"guideSignalSearch"_s);
    search->setPlaceholderText(u"搜索信号 / 元件 (Q7) / ID"_s);
    search->setClearButtonEnabled(true);
    nav_layout->addWidget(search);

    tasks = new QTreeWidget;
    tasks->setObjectName(u"guideTasks"_s);
    tasks->setHeaderHidden(true);
    tasks->setIndentation(14);
    tasks->setAccessibleName(u"测量任务目录"_s);
    nav_layout->addWidget(tasks, 1);
    columns->addWidget(nav_panel, 18);

    // ==================== 中栏：主舞台栈（PCB / RAM 参数 / 保存核对，56） ====================
    stage_panel = Card();
    stage_panel->setObjectName(u"card"_s);
    stage_panel->setMinimumWidth(340);
    auto* stage_layout = new QVBoxLayout(stage_panel);
    stage_layout->setContentsMargins(12, 10, 12, 10);
    stage_layout->setSpacing(8);

    auto* stage_header = new QHBoxLayout;
    stage_header->setSpacing(8);
    auto* title_col = new QVBoxLayout;
    title_col->setSpacing(2);
    task_title = Line({}, u"guideTaskTitle"_s);
    task_title->setWordWrap(true);
    region = Line({}, u"heading"_s);
    title_col->addWidget(region);
    title_col->addWidget(task_title);
    stage_header->addLayout(title_col, 1);

    face = Line({}, u"guideActiveFace"_s);
    stage_header->addWidget(face);

    auto* face_row = new QHBoxLayout;
    face_row->setSpacing(2);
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
    stage_header->addLayout(face_row);
    stage_layout->addLayout(stage_header);

    auto* measure_row = new QHBoxLayout;
    measure_row->setSpacing(6);
    measurements = new QComboBox;
    measurements->setObjectName(u"guideMeasurements"_s);
    measurements->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    measurements->setMinimumContentsLength(10);
    measure_row->addWidget(measurements, 1);

    scene_group = new QButtonGroup(owner);
    for (int i = 0; i < guide.scenes.size(); ++i) {
      const auto& scene = guide.scenes[i];
      auto* choice = new QPushButton(scene.title);
      choice->setObjectName(u"guideTest-"_s + scene.id);
      choice->setProperty("guideTest", true);
      choice->setCheckable(true);
      choice->setToolTip(
          u"%1 · %2"_s.arg(guide.faces[scene.face].label, scene.region));
      scene_group->addButton(choice, i);
      measure_row->addWidget(choice);
    }
    scene_group->button(0)->setChecked(true);
    stage_layout->addLayout(measure_row);

    stage_stack = new QStackedWidget;
    stage_stack->setObjectName(u"guideStageStack"_s);
    stage_layout->addWidget(stage_stack, 1);

    // ----- 舞台 0：工程 PCB 视图与触点定位 -----
    auto* pcb_page = new QWidget;
    auto* pcb_layout = new QVBoxLayout(pcb_page);
    pcb_layout->setContentsMargins(0, 0, 0, 0);
    pcb_layout->setSpacing(8);

    detail = new BoardView(guide.padding);
    detail->setObjectName(u"guideDetail"_s);
    detail->setMinimumHeight(280);
    detail->setAccessibleName(u"板卡局部与探头位置"_s);
    detail->setSkipCallback([this] {
      if (animation.state() == QAbstractAnimation::Running) {
        finish();
      }
    });
    pcb_layout->addWidget(detail, 1);

    auto* controls = new QHBoxLayout;
    controls->setSpacing(6);
    phase = Line({}, u"guidePhase"_s);
    status = Line({}, u"guideStatus"_s);
    status->setWordWrap(true);
    auto* replay = new QPushButton(u"重播"_s);
    replay->setObjectName(u"guideReplay"_s);
    auto* final_frame = new QPushButton(u"最终落点"_s);
    final_frame->setObjectName(u"guideFinalFrame"_s);
    auto* reduced_motion = new QCheckBox(u"关闭动画"_s);
    reduced_motion->setObjectName(u"guideReducedMotion"_s);
    toggle = new QPushButton(u"播放指引"_s);
    toggle->setObjectName(u"guidePlayToggle"_s);
    controls->addWidget(phase);
    controls->addWidget(status, 1);
    controls->addWidget(replay);
    controls->addWidget(final_frame);
    controls->addWidget(reduced_motion);
    controls->addWidget(toggle);
    pcb_layout->addLayout(controls);

    auto* probe_box = Card(u"guideSubtleBox"_s);
    auto* probe_box_layout = new QVBoxLayout(probe_box);
    probe_box_layout->setContentsMargins(10, 8, 10, 8);
    probe_box_layout->setSpacing(4);
    probe_details = Line({}, u"guideProbeDetails"_s);
    probe_details->setWordWrap(true);
    instructions = Line({}, u"guideInstructions"_s);
    instructions->setWordWrap(true);
    task_context = Line({}, u"guideTaskContext"_s);
    task_context->setWordWrap(true);
    probe_box_layout->addWidget(probe_details);
    probe_box_layout->addWidget(instructions);
    probe_box_layout->addWidget(task_context);
    pcb_layout->addWidget(probe_box);
    stage_stack->addWidget(pcb_page);

    // ----- 舞台 1：台架 / 校准 10 键与位置 4 键 RAM 编辑 -----
    auto* param_scroll = new QScrollArea;
    param_scroll->setFrameShape(QFrame::NoFrame);
    param_scroll->setWidgetResizable(true);
    auto* param_body = new QWidget;
    auto* param_layout = new QVBoxLayout(param_body);
    param_layout->setContentsMargins(0, 0, 0, 0);
    param_layout->setSpacing(10);
    param_layout->addWidget(
        Line(u"逐键写入 RAM 并执行 get 浮点读回比对；编辑草稿在切换任务后保留，不自动写入 Flash。"_s,
             u"muted"_s));

    const auto buildParamSection = [&](const QString& title_text,
                                       const auto& specs) {
      auto* card = Card(u"guideParamCard"_s);
      auto* card_layout = new QVBoxLayout(card);
      card_layout->setContentsMargins(10, 8, 10, 8);
      card_layout->setSpacing(6);
      card_layout->addWidget(Line(title_text, u"heading"_s));
      auto* grid = new QGridLayout;
      grid->setHorizontalSpacing(10);
      grid->setVerticalSpacing(6);
      int row = 0;
      for (const auto& spec : specs) {
        const QString key = QString::fromUtf16(spec.key);
        const QString label = QString::fromUtf16(spec.label);
        const QString unit = QString::fromUtf16(spec.unit);
        auto* name_lbl = Line(label, u"fieldValue"_s);
        name_lbl->setToolTip(key);
        auto* readback_lbl = Line(u"读回：—"_s, u"muted"_s);
        auto* field = new QLineEdit;
        field->setObjectName(u"guideRam-"_s + key);
        field->setPlaceholderText(u"留空不写"_s);
        field->setAccessibleName(label);
        parameter_fields.insert(key, field);
        parameter_readbacks.insert(key, readback_lbl);
        QObject::connect(field, &QLineEdit::textChanged, owner,
                         [this, key](const QString& text) {
                           param_drafts.insert(key, text);
                         });
        grid->addWidget(name_lbl, row, 0);
        grid->addWidget(readback_lbl, row, 1);
        grid->addWidget(field, row, 2);
        grid->addWidget(Line(unit, u"muted"_s), row, 3);
        ++row;
      }
      grid->setColumnStretch(0, 2);
      grid->setColumnStretch(1, 2);
      grid->setColumnStretch(2, 2);
      card_layout->addLayout(grid);
      return card;
    };
    param_layout->addWidget(buildParamSection(u"台架与校准参数（10 键）"_s, kBenchParams));
    param_layout->addWidget(buildParamSection(u"位置闭环参数（4 键）"_s, kPositionParams));
    param_layout->addStretch();
    param_scroll->setWidget(param_body);
    stage_stack->addWidget(param_scroll);

    // ----- 舞台 2：保存整份 RAM 与重启后全量读回核对 -----
    auto* save_page = new QWidget;
    auto* save_layout = new QVBoxLayout(save_page);
    save_layout->setContentsMargins(0, 0, 0, 0);
    save_layout->setSpacing(10);

    auto* step1_card = Card(u"guideSubtleBox"_s);
    auto* step1_layout = new QVBoxLayout(step1_card);
    step1_layout->setContentsMargins(12, 10, 12, 10);
    step1_layout->setSpacing(4);
    step1_layout->addWidget(Line(u"1. 保存整份 RAM 到 Flash"_s, u"heading"_s));
    auto* step1_desc = Line(
        u"轴处于空闲关桥时执行。save 会持久化整份 RAM（含 64 个标量及两张 256 点表，先归档全量快照）；固件返回 ok 不等于跨重启验证。"_s);
    step1_desc->setWordWrap(true);
    step1_layout->addWidget(step1_desc);
    save_layout->addWidget(step1_card);

    auto* step2_card = Card(u"guideSubtleBox"_s);
    auto* step2_layout = new QVBoxLayout(step2_card);
    step2_layout->setContentsMargins(12, 10, 12, 10);
    step2_layout->setSpacing(8);
    step2_layout->addWidget(Line(u"2. 人工重启后全量读回核对"_s, u"heading"_s));
    auto* step2_desc = Line(
        u"人工切断并恢复供电、用新连接读取整份配置与保存前快照逐键比对，零差异才可判定跨重启验证通过。"_s);
    step2_desc->setWordWrap(true);
    step2_layout->addWidget(step2_desc);
    reboot_confirmed =
        new QCheckBox(u"已人工重启并重连，现核对保存前后的完整配置（不自动重启）"_s);
    reboot_confirmed->setObjectName(u"guideRebootConfirmed"_s);
    reboot_confirmed->setChecked(false);
    step2_layout->addWidget(reboot_confirmed);
    verify_save_button = new QPushButton(u"重启后全量读回并核对"_s);
    verify_save_button->setObjectName(u"guideVerifySave"_s);
    operation_buttons.append(verify_save_button);
    step2_layout->addWidget(verify_save_button, 0, Qt::AlignLeft);
    save_layout->addWidget(step2_card);
    save_layout->addStretch();
    stage_stack->addWidget(save_page);

    columns->addWidget(stage_panel, 56);

    // ==================== 右栏：四门控与紧凑操作面板（26） ====================
    op_scroll = new QScrollArea;
    op_scroll->setFrameShape(QFrame::NoFrame);
    op_scroll->setWidgetResizable(true);
    op_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    op_panel = Card();
    op_panel->setObjectName(u"card"_s);
    op_panel->setMinimumWidth(250);
    auto* op_layout = new QVBoxLayout(op_panel);
    op_layout->setContentsMargins(10, 10, 10, 10);
    op_layout->setSpacing(8);

    // 门控 1：人工准备声明（默认不勾选）
    auto* prep_row = new QHBoxLayout;
    prep_row->addWidget(Line(u"操作与准入"_s, u"heading"_s));
    prep_row->addStretch();
    approval_badge = Line(u"批准未载入"_s, u"muted"_s);
    prep_row->addWidget(approval_badge);
    op_layout->addLayout(prep_row);

    manual_confirmation =
        new QCheckBox(u"已核对本次人工准备（默认未勾选）"_s);
    manual_confirmation->setObjectName(u"guideManualConfirmation"_s);
    manual_confirmation->setToolTip(
        u"逐项确认本次列出的人工准备（不生成设备读回或批准）"_s);
    manual_confirmation->setChecked(false);
    op_layout->addWidget(manual_confirmation);

    preparation_text = Line({}, u"guidePreparation"_s);
    preparation_text->setWordWrap(true);
    op_layout->addWidget(preparation_text);

    // 门控 2 & 3：设备只读核对 / 批准入口 / 未知恢复
    auto* gate_btns = new QHBoxLayout;
    gate_btns->setSpacing(6);
    inspect_button = new QPushButton(u"只读核对"_s);
    inspect_button->setObjectName(u"guideInspect"_s);
    operation_buttons.append(inspect_button);
    auto* approval_trigger = new QPushButton(u"载入批准…"_s);
    approval_trigger->setObjectName(u"guideOpenApproval"_s);
    recovery_button = new QPushButton(u"核对后恢复"_s);
    recovery_button->setObjectName(u"guideRecover"_s);
    operation_buttons.append(recovery_button);
    gate_btns->addWidget(inspect_button);
    gate_btns->addWidget(approval_trigger);
    gate_btns->addWidget(recovery_button);
    op_layout->addLayout(gate_btns);

    evaluation_banner = Card(u"guideBanner"_s);
    evaluation_banner->setProperty("tone", u"info"_s);
    auto* eval_box = new QVBoxLayout(evaluation_banner);
    eval_box->setContentsMargins(8, 6, 8, 6);
    evaluation_text = Line({}, u"guideEvaluation"_s);
    evaluation_text->setWordWrap(true);
    eval_box->addWidget(evaluation_text);
    op_layout->addWidget(evaluation_banner);

    // 核心读数输入 + 人工判定 / 一次性执行确认
    auto* reading_row = new QHBoxLayout;
    reading_row->setSpacing(6);
    auto* reading_input = new QLineEdit;
    reading_input->setObjectName(u"guideRecord-reading"_s);
    reading_input->setPlaceholderText(u"人工读数（留空待补）"_s);
    record_fields.insert(u"reading"_s, reading_input);
    auto* unit_input = new QLineEdit;
    unit_input->setObjectName(u"guideRecord-unit"_s);
    unit_input->setFixedWidth(56);
    unit_input->setPlaceholderText(u"单位"_s);
    record_fields.insert(u"unit"_s, unit_input);
    reading_row->addWidget(reading_input, 1);
    reading_row->addWidget(unit_input);
    op_layout->addLayout(reading_row);

    verdict = new QComboBox;
    verdict->setObjectName(u"guideVerdict"_s);
    verdict->addItem(u"待补证据"_s, u"pending"_s);
    verdict->addItem(u"人工判据通过（仍由会话核验）"_s, u"pass"_s);
    verdict->addItem(u"失败 / 已观测越限"_s, u"fail"_s);
    op_layout->addWidget(verdict);

    stop_confirmed = new QCheckBox(u"已安全结束：人工断电 / 关桥"_s);
    stop_confirmed->setObjectName(u"guideStopConfirmed"_s);
    stop_confirmed->setToolTip(
        u"附安全结束证据：人工断电 / 设备关桥；仅勾选不代替附件"_s);
    stop_confirmed->setChecked(false);
    op_layout->addWidget(stop_confirmed);

    action_confirmation =
        new QCheckBox(u"一次性确认：仅批准本次单项限时执行"_s);
    action_confirmation->setObjectName(u"guideActionConfirmation"_s);
    action_confirmation->setChecked(false);
    op_layout->addWidget(action_confirmation);

    exec_bar = new QWidget;
    auto* exec_row = new QHBoxLayout(exec_bar);
    exec_row->setContentsMargins(0, 0, 0, 0);
    exec_row->setSpacing(6);
    execute_button = new QPushButton(u"执行本次单项"_s);
    execute_button->setObjectName(u"guideExecute"_s);
    execute_button->setProperty("guidePrimary", true);
    operation_buttons.append(execute_button);

    save_button = new QPushButton(u"保存整份 RAM"_s);
    save_button->setObjectName(u"guideSave"_s);
    save_button->setProperty("guidePrimary", true);
    operation_buttons.append(save_button);

    exec_row->addWidget(execute_button, 1);
    exec_row->addWidget(save_button, 1);
    op_layout->addWidget(exec_bar);

    auto* cta_row = new QHBoxLayout;
    cta_row->setSpacing(6);
    record_button = new QPushButton(u"追加本测项记录"_s);
    record_button->setObjectName(u"guideRecord"_s);
    record_button->setProperty("guidePrimary", true);
    operation_buttons.append(record_button);

    cancel_button = new QPushButton(u"取消 / 收尾"_s);
    cancel_button->setObjectName(u"guideCancel"_s);
    operation_buttons.append(cancel_button);

    cta_row->addWidget(record_button, 1);
    cta_row->addWidget(cancel_button);
    op_layout->addLayout(cta_row);

    auto* secondary_row = new QHBoxLayout;
    secondary_row->setSpacing(6);
    auto* detail_button = new QPushButton(u"附件与详细字段…"_s);
    detail_button->setObjectName(u"guideEvidenceDetails"_s);
    waves_button = new QPushButton(u"打开录波"_s);
    waves_button->setObjectName(u"guideWaves"_s);
    operation_buttons.append(waves_button);
    secondary_row->addWidget(detail_button, 1);
    secondary_row->addWidget(waves_button);
    op_layout->addLayout(secondary_row);

    history = new QPlainTextEdit;
    history->setReadOnly(true);
    history->setObjectName(u"guideHistory"_s);
    history->setMinimumHeight(88);
    history->setPlaceholderText(u"按次追加的历史记录（只读）"_s);
    op_layout->addWidget(history, 1);

    op_scroll->setWidget(op_panel);
    columns->addWidget(op_scroll, 26);

    setupDialogs(approval_trigger, detail_button);
    connectControls(replay, final_frame, reduced_motion, face_group);
    reloadTasks();
    selectPowerInitial();
  }

  void selectPowerInitial() {
    for (int i = 0; i < tasks->topLevelItemCount(); ++i) {
      auto* item = tasks->topLevelItem(i);
      if (item->data(0, kTaskRole).toString() != u"power.first-dcbus"_s)
        continue;
      {
        const QSignalBlocker tasks_blocker(tasks);
        tasks->setCurrentItem(item);
      }
      chooseTask(u"power.first-dcbus"_s);
      const int vcc_index = measurements->findData(u"vcc"_s);
      if (vcc_index >= 0) {
        const QSignalBlocker m_blocker(measurements);
        measurements->setCurrentIndex(vcc_index);
      }
      chooseMeasurement();
      break;
    }
    select(0);
    started = false;
  }

  void setupDialogs(QPushButton* approval_trigger, QPushButton* detail_button) {
    // 拥有于 owner 的次级弹窗：保证测试 findChild 始终可访问所有合规字段。
    context_dialog = new QDialog(owner);
    context_dialog->setWindowTitle(u"会话身份、人工工况与维护者批准"_s);
    context_dialog->resize(560, 440);
    auto* ctx_layout = new QVBoxLayout(context_dialog);
    ctx_layout->addWidget(Line(
        u"人工上下文 JSON：board_id / pcb_revision / firmware / assembly / supply / mechanical / 仪器配置。批准另载入，参数由设备读回。"_s));
    context_editor = new QPlainTextEdit(context_dialog);
    context_editor->setObjectName(u"guideContext"_s);
    context_editor->setPlainText(
        jsonText(::guide::contextJson(::guide::Context{})));
    ctx_layout->addWidget(context_editor, 1);
    auto* ctx_btns = new QHBoxLayout;
    auto addDlgBtn = [&](QHBoxLayout* row, QDialog* dlg, const QString& text,
                         const QString& name, auto callback) {
      auto* button = new QPushButton(text, dlg);
      button->setObjectName(name);
      row->addWidget(button);
      operation_buttons.append(button);
      QObject::connect(button, &QPushButton::clicked, owner, callback);
      return button;
    };
    const auto editContext = [this]() {
      const auto doc =
          QJsonDocument::fromJson(context_editor->toPlainText().toUtf8());
      if (!doc.isObject()) throw std::runtime_error("上下文必须是 JSON 对象");
      auto value = ::guide::parseContext(doc.object());
      value.approvals = session ? session->context().approvals : QJsonObject{};
      value.parameters =
          session ? session->context().parameters : QJsonObject{};
      return value;
    };
    addDlgBtn(
        ctx_btns, context_dialog, u"创建会话"_s, u"guideCreate"_s,
        [this, editContext] {
          try {
            const auto context = editContext();
            const auto dir =
                QFileDialog::getExistingDirectory(owner, u"选择新会话目录"_s);
            QString error;
            if (!dir.isEmpty() && !owner->createSession(dir, context, &error))
              showError(error);
          } catch (const std::exception& error) {
            showError(QString::fromUtf8(error.what()));
          }
        });
    addDlgBtn(ctx_btns, context_dialog, u"打开 / 继续"_s, u"guideOpen"_s,
              [this] {
                const auto dir = QFileDialog::getExistingDirectory(
                    owner, u"选择 session.json 所在目录"_s);
                QString error;
                if (!dir.isEmpty() && !owner->openSession(dir, &error))
                  showError(error);
              });
    addDlgBtn(
        ctx_btns, context_dialog, u"更新人工工况"_s, u"guideUpdateContext"_s,
        [this, editContext] {
          try {
            QString error;
            if (!owner->updateSessionContext(editContext(), &error))
              showError(error);
          } catch (const std::exception& error) {
            showError(QString::fromUtf8(error.what()));
          }
        });
    load_approval_button = addDlgBtn(
        ctx_btns, context_dialog, u"载入维护者批准 JSON"_s,
        u"guideLoadApproval"_s, [this] {
          const auto file = QFileDialog::getOpenFileName(
              owner, u"批准配置（空示例不放行）"_s, {}, u"JSON (*.json)"_s);
          QString error;
          if (!file.isEmpty() && !owner->loadApprovalFile(file, &error))
            showError(error);
        });
    ctx_layout->addLayout(ctx_btns);

    evidence_dialog = new QDialog(owner);
    evidence_dialog->setWindowTitle(u"判据详情、证据附件与单项选项"_s);
    evidence_dialog->resize(560, 580);
    auto* ev_layout = new QVBoxLayout(evidence_dialog);
    criteria_text = Line({}, u"guideCriteria"_s);
    criteria_text->setWordWrap(true);
    ev_layout->addWidget(criteria_text);
    auto* form = new QFormLayout;
    const QList<QPair<QString, QString>> secondary_fields{
        {u"instrument"_s, u"仪器 / 量程 / 带宽"_s},
        {u"probe"_s, u"探头 / 差分隔离 / 共模"_s},
        {u"point"_s, u"测量点身份"_s},
        {u"reference"_s, u"参考点（GND ≠ PGND）"_s},
        {u"attachments"_s, u"附件路径（分号分隔）"_s},
        {u"interval"_s, u"实际采样间隔 s"_s},
        {u"dropped"_s, u"丢样数"_s},
        {u"events"_s, u"覆盖事件（分号分隔）"_s},
        {u"attempt"_s, u"关联执行 attempt ID（被动重测留空）"_s},
        {u"related"_s, u"基线 / 候选 attempt ID（分号分隔）"_s},
        {u"note"_s, u"结果 / 异常 / 安全结束说明"_s}};
    for (const auto& field : secondary_fields) {
      auto* input = new QLineEdit(evidence_dialog);
      input->setObjectName(u"guideRecord-"_s + field.first);
      record_fields.insert(field.first, input);
      form->addRow(field.second, input);
    }
    ev_layout->addLayout(form);
    out_of_limit = new QCheckBox(
        u"已实际观测越限（不因缺阈值掩盖失败）"_s, evidence_dialog);
    out_of_limit->setChecked(false);
    ev_layout->addWidget(out_of_limit);
    ev_layout->addWidget(Line(
        u"单项选项（原 trial 下划线键）；白名单外候选参数只走 CLI，再只读核对。"_s));
    options_editor = new QPlainTextEdit(evidence_dialog);
    options_editor->setObjectName(u"guideActionOptions"_s);
    options_editor->setMaximumHeight(90);
    ev_layout->addWidget(options_editor);
    auto* close_ev = new QPushButton(u"关闭"_s, evidence_dialog);
    QObject::connect(close_ev, &QPushButton::clicked, evidence_dialog,
                     &QDialog::accept);
    ev_layout->addWidget(close_ev, 0, Qt::AlignRight);

    QObject::connect(session_dialog_button, &QPushButton::clicked, owner,
                     [this] {
                       context_dialog->show();
                       context_dialog->raise();
                     });
    QObject::connect(approval_trigger, &QPushButton::clicked, owner,
                     [this] { load_approval_button->click(); });
    QObject::connect(detail_button, &QPushButton::clicked, owner, [this] {
      evidence_dialog->show();
      evidence_dialog->raise();
    });
  }

  void connectControls(QPushButton* replay, QPushButton* final_frame,
                       QCheckBox* reduced_motion, QButtonGroup* face_group) {
    animation.setObjectName(u"guideAnimation"_s);
    animation.setStartValue(0.0);
    animation.setEndValue(1.0);
    animation.setDuration(guide.duration_ms);
    QObject::connect(
        &animation, &QVariantAnimation::valueChanged, owner,
        [this](const QVariant& value) { render(value.toDouble()); });
    QObject::connect(&animation, &QVariantAnimation::stateChanged, owner,
                     [this] { updateToggle(); });
    QObject::connect(scene_group, &QButtonGroup::idClicked, owner,
                     [this](int index) {
                       select(index);
                       play();
                     });
    QObject::connect(face_group, &QButtonGroup::idClicked, owner,
                     [this](int face_idx) {
                       display_face = static_cast<size_t>(face_idx);
                       updateBoardScene();
                     });
    QObject::connect(replay, &QPushButton::clicked, owner, [this] {
      reset();
      play();
    });
    QObject::connect(final_frame, &QPushButton::clicked, owner,
                     [this] { finish(); });
    QObject::connect(reduced_motion, &QCheckBox::toggled, owner,
                     [this](bool disabled) {
                       animations_enabled = !disabled;
                       if (disabled) finish();
                     });
    QObject::connect(toggle, &QPushButton::clicked, owner, [this] {
      if (animation.state() == QAbstractAnimation::Running) {
        animation.pause();
      } else {
        play();
      }
    });
    QObject::connect(
        tasks, &QTreeWidget::currentItemChanged, owner,
        [this](QTreeWidgetItem* item) {
          if (!item) return;
          const auto top_id = item->data(0, kTaskRole).toString();
          if (!top_id.isEmpty()) {
            chooseTask(top_id);
            return;
          }
          const auto child_task = item->data(0, kChildTaskRole).toString();
          const auto meas_id = item->data(0, kMeasurementRole).toString();
          const auto group_id = item->data(0, kGroupRole).toString();
          if (child_task.isEmpty()) return;
          chooseTask(child_task);
          if (group_id == u"vgs6"_s) {
            item->setExpanded(true);
            return;
          }
          if (!meas_id.isEmpty()) {
            const int idx = measurements->findData(meas_id);
            if (idx >= 0) {
              measurements->setCurrentIndex(idx);
              chooseMeasurement();
            }
          }
        });
    QObject::connect(purpose, &QComboBox::currentIndexChanged, owner,
                     [this] { reloadTasks(); });
    QObject::connect(scope, &QComboBox::currentIndexChanged, owner,
                     [this] { reloadTasks(); });
    QObject::connect(search, &QLineEdit::textChanged, owner,
                     [this] { reloadTasks(); });
    QObject::connect(measurements, &QComboBox::currentIndexChanged, owner,
                     [this] { chooseMeasurement(); });
    QObject::connect(inspect_button, &QPushButton::clicked, owner, [this] {
      QString error;
      if (!owner->requestPreparation(manual_confirmation->isChecked(), &error))
        showError(error);
    });
    QObject::connect(recovery_button, &QPushButton::clicked, owner, [this] {
      QString error;
      if (!owner->acknowledgeRecovery(&error)) showError(error);
    });

    const auto execute = [this] {
      const auto doc =
          QJsonDocument::fromJson(options_editor->toPlainText().toUtf8());
      if (!doc.isObject()) {
        showError(u"动作选项须为 JSON 对象。"_s);
        return;
      }
      auto options = doc.object();
      const auto* task = catalog.task(current_task);
      if (task && task->action[u"trial"_s].toString() == u"parameters"_s) {
        auto values = options[u"values"_s].toObject();
        for (auto it = parameter_fields.cbegin(); it != parameter_fields.cend();
             ++it) {
          if (!it.value()->isEnabled() ||
              it.value()->text().trimmed().isEmpty())
            continue;
          bool ok = false;
          const auto value = it.value()->text().toDouble(&ok);
          if (!ok || !std::isfinite(value)) {
            showError(u"RAM 参数须为有限数值。"_s);
            return;
          }
          values.insert(it.key(), value);
        }
        options.insert(u"values"_s, values);
      }
      QString error;
      if (!owner->requestExecution(options, action_confirmation->isChecked(),
                                   &error))
        showError(error);
    };
    QObject::connect(execute_button, &QPushButton::clicked, owner, execute);
    QObject::connect(save_button, &QPushButton::clicked, owner, execute);
    QObject::connect(cancel_button, &QPushButton::clicked, owner,
                     [this] { emit owner->cancelRequested(); });
    QObject::connect(verify_save_button, &QPushButton::clicked, owner, [this] {
      QString attempt = record_fields[u"attempt"_s]->text().trimmed();
      if (attempt.isEmpty() && session) {
        for (auto it = session->attempts().crbegin();
             it != session->attempts().crend(); ++it) {
          if (it->task_id == u"config.save"_s) {
            attempt = it->id;
            break;
          }
        }
      }
      QString error;
      if (!owner->requestSaveVerification(
              attempt, reboot_confirmed->isChecked(), &error))
        showError(error);
    });
    QObject::connect(record_button, &QPushButton::clicked, owner, [this] {
      ::guide::EvidenceRecord record;
      record.verdict = verdict->currentData().toString();
      record.instrument = record_fields[u"instrument"_s]->text();
      record.probe = record_fields[u"probe"_s]->text();
      record.point = record_fields[u"point"_s]->text();
      record.reference = record_fields[u"reference"_s]->text();
      record.unit = record_fields[u"unit"_s]->text();
      record.note = record_fields[u"note"_s]->text();
      record.attempt_id = record_fields[u"attempt"_s]->text();
      record.attachments = record_fields[u"attachments"_s]->text().split(
          u';', Qt::SkipEmptyParts);
      record.events =
          record_fields[u"events"_s]->text().split(u';', Qt::SkipEmptyParts);
      record.related_attempts = record_fields[u"related"_s]->text().split(
          u';', Qt::SkipEmptyParts);
      record.stop_confirmed = stop_confirmed->isChecked();
      record.observed_out_of_limit = out_of_limit->isChecked();
      const auto readNumber = [this](const QString& key,
                                     std::optional<double>& value) {
        const auto text = record_fields[key]->text().trimmed();
        if (text.isEmpty()) return true;
        bool ok = false;
        const auto number = text.toDouble(&ok);
        if (!ok || !std::isfinite(number)) return false;
        value = number;
        return true;
      };
      if (!readNumber(u"reading"_s, record.reading) ||
          !readNumber(u"interval"_s, record.actual_interval_s)) {
        showError(u"读数或实际采样间隔无效。"_s);
        return;
      }
      if (!record_fields[u"dropped"_s]->text().trimmed().isEmpty()) {
        bool ok = false;
        const int n = record_fields[u"dropped"_s]->text().toInt(&ok);
        if (!ok || n < 0) {
          showError(u"丢样数无效。"_s);
          return;
        }
        record.dropped_samples = n;
      }
      QString error;
      if (!owner->recordMeasurement(record, &error)) showError(error);
    });
    QObject::connect(waves_button, &QPushButton::clicked, owner, [this] {
      const auto baseline =
          QFileDialog::getExistingDirectory(owner, u"基线 trial 目录"_s);
      if (baseline.isEmpty()) return;
      const auto candidate =
          QFileDialog::getExistingDirectory(owner, u"候选 trial 目录（可取消）"_s);
      emit owner->waveRequested(baseline, candidate);
    });
  }

  QString measurementPrefix(const QString& task_id, const QString& m_id) const {
    if (!session) return u"○"_s;
    bool has_evidence = false;
    for (const auto& attempt : session->attempts()) {
      if (attempt.task_id != task_id) continue;
      for (const auto& ev : attempt.evidence) {
        if (ev.measurement_id == m_id) {
          has_evidence = true;
          break;
        }
      }
      if (has_evidence) break;
    }
    const auto st = session->evaluateMeasurement(task_id, m_id).state;
    if (st == ::guide::State::Pass) return u"✓"_s;
    if (st == ::guide::State::Fail || st == ::guide::State::Unknown)
      return u"✕"_s;
    if (!has_evidence) return u"○"_s;
    if (st == ::guide::State::PendingEvidence || st == ::guide::State::Blocked)
      return u"…"_s;
    return u"○"_s;
  }

  int recordedVgs6Count() const {
    if (!session) return 0;
    QSet<QString> recorded;
    for (const auto& entry : kPowerMeta) {
      if (!entry.in_vgs_group) continue;
      const auto id = QString::fromUtf16(entry.id);
      for (const auto& attempt : session->attempts()) {
        if (attempt.task_id != u"power.first-dcbus"_s) continue;
        for (const auto& ev : attempt.evidence) {
          if (ev.measurement_id == id) recorded.insert(id);
        }
      }
    }
    return recorded.size();
  }

  void refreshSidebarStatuses() {
    // 阻塞目录信号，原地刷新测项前缀与 Vgs 计数，保留当前选中项和展开状态。
    const QSignalBlocker blocker(tasks);
    for (int i = 0; i < tasks->topLevelItemCount(); ++i) {
      auto* top = tasks->topLevelItem(i);
      if (top->data(0, kTaskRole).toString() != u"power.first-dcbus"_s)
        continue;
      const int vgs_count = recordedVgs6Count();
      for (QTreeWidgetItemIterator it(top); *it; ++it) {
        auto* item = *it;
        if (item == top) continue;
        if (item->data(0, kGroupRole).toString() == u"vgs6"_s) {
          item->setText(0, u"六路 Vgs 静态关断（%1/6）"_s.arg(vgs_count));
          continue;
        }
        const auto m_id = item->data(0, kMeasurementRole).toString();
        if (m_id.isEmpty()) continue;
        const auto* meta = FindPowerMeta(m_id);
        const QString m_label = meta ? QString::fromUtf16(meta->label) : m_id;
        item->setText(
            0, u"%1 %2"_s.arg(measurementPrefix(u"power.first-dcbus"_s, m_id),
                              m_label));
      }
    }
  }

  void clearDrafts() {
    param_drafts.clear();
    for (auto* field : parameter_fields) {
      const QSignalBlocker blocker(field);
      field->clear();
    }
  }

  void reloadTasks() {
    const auto previous_task = current_task;
    const auto previous_measure = measurements->currentData().toString();
    const QSignalBlocker blocker(tasks);
    tasks->clear();
    const auto entry = purpose->currentData().toString();
    const auto selected_scope = scope->currentData().toString();
    const auto query = search->text().trimmed();
    QTreeWidgetItem* restore_item = nullptr;
    QTreeWidgetItem* search_match_child = nullptr;
    QTreeWidgetItem* vgs_group_to_expand = nullptr;

    for (const auto& task : catalog.tasks()) {
      if (!selected_scope.isEmpty() && task.scope != selected_scope) continue;
      if (entry == u"resume"_s && session) {
        bool attempted = false;
        for (const auto& attempt : session->attempts())
          attempted |= attempt.task_id == task.id;
        if (!attempted && !session->nextTasks(selected_scope).contains(task.id))
          continue;
      }
      // 换机仍须重测受装配影响的前置，不能只显示校准叶任务而隐藏补证入口。
      if (entry == u"swap"_s &&
          !(task.scope == u"bringup"_s || task.id.startsWith(u"cal."_s) ||
            task.id.startsWith(u"encoder."_s)))
        continue;
      QString searchable = task.id + u" "_s + task.title;
      for (const auto& m : task.measurements) {
        searchable += u" "_s + m.id + u" "_s + m.description;
        if (task.id == u"power.first-dcbus"_s) {
          if (const auto* meta = FindPowerMeta(m.id)) {
            searchable += u" "_s + QString::fromUtf16(meta->label) + u" "_s +
                          QString::fromUtf16(meta->tokens);
          }
        }
        if (const auto* scene = catalog.scene(m.scene)) {
          searchable += u" "_s + scene->title + u" "_s + scene->red.component +
                        u" "_s + scene->red.schematic_net + u" "_s +
                        scene->black.schematic_net;
        }
      }
      if (!query.isEmpty() && !searchable.contains(query, Qt::CaseInsensitive))
        continue;
      const QString display =
          task.id == u"power.first-dcbus"_s ? u"首次供电 · 13项"_s : task.title;
      auto* item = new QTreeWidgetItem(tasks, {display});
      item->setData(0, kTaskRole, task.id);
      item->setToolTip(
          0, task.id + u"\n"_s + task.bench.value(u"setup"_s).toString());
      if (task.id == previous_task) restore_item = item;

      if (task.id == u"power.first-dcbus"_s) {
        auto* vgs_group = new QTreeWidgetItem(
            {u"六路 Vgs 静态关断（%1/6）"_s.arg(recordedVgs6Count())});
        vgs_group->setData(0, kChildTaskRole, task.id);
        vgs_group->setData(0, kGroupRole, u"vgs6"_s);
        bool group_inserted = false;
        for (const auto& m : task.measurements) {
          const auto* meta = FindPowerMeta(m.id);
          const QString m_label =
              meta ? QString::fromUtf16(meta->label) : m.id;
          const bool in_vgs = meta && meta->in_vgs_group;
          auto* parent = in_vgs ? vgs_group : item;
          if (!in_vgs && m.id == u"safe-end"_s && !group_inserted) {
            item->addChild(vgs_group);
            group_inserted = true;
          }
          auto* child = new QTreeWidgetItem(
              {u"%1 %2"_s.arg(measurementPrefix(task.id, m.id), m_label)});
          child->setData(0, kChildTaskRole, task.id);
          child->setData(0, kMeasurementRole, m.id);
          child->setToolTip(0, m.description);
          parent->addChild(child);

          QString child_search = m.id + u" "_s + m_label + u" "_s + m.description;
          if (meta) child_search += u" "_s + QString::fromUtf16(meta->tokens);
          if (!query.isEmpty() &&
              child_search.contains(query, Qt::CaseInsensitive) &&
              !search_match_child) {
            search_match_child = child;
            if (in_vgs) vgs_group_to_expand = vgs_group;
          }
          if (task.id == previous_task && m.id == previous_measure) {
            restore_item = child;
            if (in_vgs) vgs_group_to_expand = vgs_group;
          }
        }
        if (!group_inserted) item->addChild(vgs_group);
        vgs_group->setExpanded(vgs_group_to_expand == vgs_group);
        item->setExpanded(task.id == previous_task || search_match_child != nullptr);
      }
    }

    if (search_match_child) {
      tasks->setCurrentItem(search_match_child);
    } else if (restore_item) {
      tasks->setCurrentItem(restore_item);
    } else if (tasks->topLevelItemCount() > 0) {
      tasks->setCurrentItem(tasks->topLevelItem(0));
    }
    updateEntryNotice();
    if (auto* current_item = tasks->currentItem()) {
      const auto top_id = current_item->data(0, kTaskRole).toString();
      const auto child_task = current_item->data(0, kChildTaskRole).toString();
      const auto meas_id = current_item->data(0, kMeasurementRole).toString();
      chooseTask(!top_id.isEmpty() ? top_id : child_task);
      if (!meas_id.isEmpty()) {
        const int idx = measurements->findData(meas_id);
        if (idx >= 0) {
          measurements->setCurrentIndex(idx);
          chooseMeasurement();
        }
      }
    } else {
      clearPreparation();
      current_task.clear();
      measurements->clear();
      task_title->setText(u"当前筛选无任务"_s);
      task_context->clear();
      refreshWorkflow();
    }
  }

  void updateEntryNotice() {
    const auto entry = purpose->currentData().toString();
    QString text;
    if (entry == u"signal"_s)
      text =
          u"按原理图信号/元件搜索；GND 与 PGND 不合并。工程定位不是实板验收。"_s;
    if (entry == u"diagnose"_s)
      text = u"从设备 ready reason 导航；桥关仅证明停机，不代表故障已排除。"_s +
             diagnosis;
    if (entry == u"resume"_s)
      text =
          u"打开 session.json 所在目录；保留历史，不自动续跑。开始无终态须新连接核对后人工恢复。"_s;
    if (entry == u"swap"_s)
      text =
          u"换机前提：适用的同板卡/PCB 修订电气验收及批准证据，不要求新电机已完成验收。受装配影响的前置、校准及电机证据须重测；不能由勾选制造验收。"_s;
    entry_notice->setText(text);
    entry_notice->setVisible(!text.isEmpty());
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
  void showError(const QString& error) { session_status->setText(error); }

  void clearPreparation() {
    prepared_task.clear();
    requested_task.clear();
    requested_context = {};
    preparation = {};
    manual_confirmation->setChecked(false);
    action_confirmation->setChecked(false);
    reboot_confirmed->setChecked(false);
    if (session) {
      session->setReadback({});
      if (!current_task.isEmpty())
        session->confirmPreparation(current_task, {}, {});
    }
  }

  int stageIndexForTask(const QString& id) const {
    if (id == u"config.bench-params"_s || id == u"config.position-params"_s)
      return 1;
    if (id == u"config.save"_s) return 2;
    return 0;
  }

  void syncParameterStage(const QString& id) {
    const auto params = session ? session->context().parameters : QJsonObject{};
    for (auto it = parameter_fields.begin(); it != parameter_fields.end();
         ++it) {
      const QString& key = it.key();
      {
        const QSignalBlocker blocker(it.value());
        it.value()->setText(param_drafts.value(key));
      }
      const bool position = key == u"torque_constant_nm_per_a"_s ||
                            key == u"torque_limit_nm"_s ||
                            key == u"velocity_limit_turns_s"_s ||
                            key == u"position_kp"_s;
      it.value()->setEnabled(position ? id == u"config.position-params"_s
                                      : id == u"config.bench-params"_s);
      if (auto* rb = parameter_readbacks.value(key)) {
        rb->setText(params.contains(key)
                        ? u"读回：%1"_s.arg(params.value(key).toVariant().toString())
                        : u"读回：—"_s);
      }
    }
  }

  void chooseTask(const QString& id) {
    const auto* task = catalog.task(id);
    if (!task) return;
    if (current_task != id) {
      clearPreparation();
      active_attempt.clear();
    }
    current_task = id;
    stage_stack->setCurrentIndex(stageIndexForTask(id));
    task_title->setText(task->title + u" · "_s + task->id);
    task_context->setText(u"台架：%1 · 参考：%2 · 仪器：%3 · 限制：%4"_s.arg(
        task->bench[u"setup"_s].toString(),
        task->bench[u"reference"_s].toString(),
        strings(task->bench[u"instruments"_s]).join(u"；"_s),
        task->bench[u"limitations"_s].toString()));
    {
      const QSignalBlocker blocker(measurements);
      const auto prev_m = measurements->currentData().toString();
      measurements->clear();
      for (const auto& m : task->measurements) {
        const auto* meta =
            id == u"power.first-dcbus"_s ? FindPowerMeta(m.id) : nullptr;
        const QString text = meta
                                 ? u"%1（%2）"_s.arg(
                                       QString::fromUtf16(meta->label), m.id)
                                 : u"%1 · %2"_s.arg(m.id, m.description);
        measurements->addItem(text, m.id);
      }
      const int idx = measurements->findData(prev_m);
      if (idx >= 0) measurements->setCurrentIndex(idx);
    }
    options_editor->setPlainText(
        jsonText(task->action[u"defaults"_s].toObject()));
    syncParameterStage(id);
    record_fields[u"attempt"_s]->clear();
    chooseMeasurement();
    refreshWorkflow();
  }

  void syncSidebarSelection() {
    if (current_task != u"power.first-dcbus"_s) return;
    const auto id = measurements->currentData().toString();
    const QSignalBlocker blocker(tasks);
    for (int i = 0; i < tasks->topLevelItemCount(); ++i) {
      auto* top = tasks->topLevelItem(i);
      if (top->data(0, kTaskRole).toString() != current_task) continue;
      for (QTreeWidgetItemIterator it(top); *it; ++it) {
        if ((*it)->data(0, kMeasurementRole).toString() != id) continue;
        top->setExpanded(true);
        if (auto* p = (*it)->parent(); p && p != top) p->setExpanded(true);
        tasks->setCurrentItem(*it);
        return;
      }
    }
  }

  void chooseMeasurement() {
    const auto* task = catalog.task(current_task);
    if (!task) return;
    const auto id = measurements->currentData().toString();
    syncSidebarSelection();
    for (const auto& m : task->measurements) {
      if (m.id != id) continue;
      record_fields[u"unit"_s]->setText(m.unit);
      record_fields[u"reading"_s]->clear();
      record_fields[u"point"_s]->clear();
      record_fields[u"reference"_s]->clear();
      verdict->setCurrentIndex(0);
      out_of_limit->setChecked(false);
      stop_confirmed->setChecked(false);
      const auto criterion = task->criteria[m.criterion].toObject();
      const auto approval_key = criterion[u"approval_key"_s].toString();
      const auto approval =
          session ? session->context().approvals[approval_key].toObject()
                  : QJsonObject{};
      criteria_text->setText(
          u"测项：%1\n判据来源键：%2\n设计目标仅供展示，不生成容差。缺维护者批准/阈值/定位或分辨率，结果保持 pending。\n判据：%3\n批准配置：%4"_s
              .arg(m.description, approval_key, jsonText(criterion),
                   jsonText(approval)));
      for (int i = 0; i < guide.scenes.size(); ++i) {
        if (guide.scenes[i].id == m.scene) {
          select(i);
          refreshWorkflow();
          return;
        }
      }
      animation.stop();
      current = -1;
      candidate.reset();
      if (auto* checked = scene_group->checkedButton()) {
        scene_group->setExclusive(false);
        checked->setChecked(false);
        scene_group->setExclusive(true);
      }
      const auto* scene = catalog.scene(m.scene);
      if (scene) {
        const auto face_index = scene->face == u"back"_s ? 1u : 0u;
        candidate = Scene{scene->id,  scene->title,      scene->title,
                          face_index, scene->roi,        {},
                          {},         scene->limitation, false};
        display_face = face_index;
        detail->setOverview(false);
        region->setText(scene->title);
        probe_details->setText(
            u"红：%1.%2 / %3\n黑：%4.%5 / %6\n无可靠 contact：只作元件/区域定位，待实物核对。"_s
                .arg(scene->red.component, scene->red.pin,
                     scene->red.schematic_net, scene->black.component,
                     scene->black.pin, scene->black.schematic_net));
        instructions->setText(scene->instruments.join(u"；"_s) + u"\n"_s +
                              scene->limitation);
      } else {
        display_face = m.id.startsWith(u"vgs-"_s) ? 1u : 0u;
        detail->setOverview(true);
        region->setText(u"人工测项：无可靠测点映射"_s);
        probe_details->setText(
            u"缺少定位证据；六路 Vgs 红端网络/接触点未齐全，不补造匿名网映射或假尖端。"_s);
        instructions->setText(
            m.description +
            u"\n高侧/浮动参考只用差分或隔离探头，禁用普通接地示波器探头。"_s);
      }
      updateBoardScene();
      detail->setAccessibleDescription(probe_details->text() + u"\n"_s +
                                       instructions->text());
      finish();
      refreshWorkflow();
      return;
    }
  }

  void updateBoardScene() {
    const Scene* active_scene =
        current >= 0 ? &guide.scenes[current]
                     : (candidate ? &*candidate : nullptr);
    const size_t target_face = active_scene ? active_scene->face : 0u;
    const bool wrong_face = active_scene && display_face != target_face;
    face->setText(guide.faces[display_face].label);
    face_front->setChecked(display_face == 0);
    face_back->setChecked(display_face == 1);
    QString tag;
    if (!active_scene) {
      tag = u"%1 · 不可板图定位（无可靠映射）"_s.arg(guide.faces[display_face].label);
    } else if (wrong_face) {
      tag = u"当前显示%1；本测点位于%2"_s.arg(
          guide.faces[display_face].label, guide.faces[target_face].label);
    } else if (active_scene->precise) {
      tag = u"%1 · %2（工程触点，未实物核对）"_s.arg(
          guide.faces[display_face].label, active_scene->region);
    } else {
      tag = u"%1 · %2（候选区域，无精确触点）"_s.arg(
          guide.faces[display_face].label, active_scene->region);
    }
    detail->setScene(guide.faces[display_face], active_scene, wrong_face, tag);
  }

  bool swapPermitted() const {
    return purpose->currentData().toString() != u"swap"_s ||
           (session &&
            session->conclusion(u"board-acceptance"_s).hardware_pass);
  }

  void applyAppearance() {
    detail->setOverlayTheme(appearance);
    const auto updateBanner = [&](QFrame* frame, const QString& tone) {
      QColor bg = appearance.subtleBackground();
      QColor border = appearance.panelMuted(QColor("#e2e0d6"));
      QColor ink = appearance.panelText(appearance.text());
      if (tone == u"ok"_s) {
        bg = appearance.statusSuccessBg();
        ink = appearance.statusSuccessInk();
      } else if (tone == u"warning"_s) {
        bg = appearance.statusWarningBg();
        border = appearance.statusWarningBorder();
        ink = appearance.statusWarningInk();
      } else if (tone == u"danger"_s) {
        bg = appearance.statusDangerBg();
        border = appearance.statusDangerBorder();
        ink = appearance.statusDangerInk();
      }
      frame->setStyleSheet(
          u"QFrame#guideBanner { background: %1; border: 1px solid %2; border-radius: 6px; }"
          u" QFrame#guideBanner QLabel { color: %3; }"_s
              .arg(bg.name(), border.name(), ink.name()));
    };
    updateBanner(unknown_banner, u"danger"_s);
    const QString eval_tone = evaluation_banner->property("tone").toString();
    updateBanner(evaluation_banner, eval_tone);
    const QColor muted = appearance.panelMuted(QColor("#66645c"));
    approval_badge->setStyleSheet(u"color: %1;"_s.arg(
        (session && !session->context().approvals.isEmpty()
             ? appearance.statusSuccessInk()
             : muted)
            .name()));
  }

  void refreshWorkflow() {
    const auto* task = catalog.task(current_task);
    unknown_banner->setVisible(session && session->outputUnknown());
    refreshSidebarStatuses();
    if (!task) {
      inspect_button->setEnabled(false);
      exec_bar->setVisible(false);
      execute_button->setEnabled(false);
      save_button->setEnabled(false);
      recovery_button->setEnabled(false);
      cancel_button->setEnabled(busy);
      evaluation_text->setText(u"选择目录任务后查看准备与准入。"_s);
      evaluation_banner->setProperty("tone", u"info"_s);
      preparation_text->clear();
      criteria_text->clear();
      history->clear();
      applyAppearance();
      return;
    }
    syncParameterStage(task->id);
    const auto readback_summary = preparation.readback.isEmpty()
                                        ? u"无读回"_s
                                        : jsonText(preparation.readback);
    preparation_text->setText(
        u"人工准备：%1\n设备条件：%2\n维护者批准：%3\n全部必需依赖：%4\n替代依赖组（至少一项，不要求全部）：%5\n当前读回：%6"_s
            .arg(strings(task->prepare[u"manual"_s]).join(u"；"_s),
                 strings(task->prepare[u"device"_s]).join(u"；"_s),
                 strings(task->prepare[u"approval"_s]).join(u"；"_s),
                 task->requires.join(u"；"_s),
                 task->requires_any.join(u" / "_s), readback_summary));
    if (task->id == u"config.save"_s) {
      preparation_text->setText(
          preparation_text->text() +
          u"\nsave 保存整份 RAM，须独立批准与全量快照；人工重启、全量读回仍待证。"_s);
    }
    QString state = u"未打开会话 · 准入与判据待载入会话后核验"_s;
    QString eval_tone = u"info"_s;
    bool permitted = false;
    if (session) {
      const auto evaluation = session->evaluate(current_task);
      state = ::guide::stateName(evaluation.state) + u"\n阻塞："_s +
              evaluation.blockers.join(u"；"_s) + u"\n待补："_s +
              evaluation.missing_evidence.join(u"；"_s) + u"\n下一步："_s +
              evaluation.next_steps.join(u"；"_s);
      permitted = evaluation.action_permitted;
      if (evaluation.state == ::guide::State::Pass) eval_tone = u"ok"_s;
      else if (evaluation.state == ::guide::State::Fail ||
               evaluation.state == ::guide::State::Unknown)
        eval_tone = u"danger"_s;
      else if (evaluation.state == ::guide::State::Blocked ||
               evaluation.state == ::guide::State::PendingEvidence)
        eval_tone = u"warning"_s;
      approval_badge->setText(
          session->context().approvals.isEmpty() ? u"批准未导入"_s : u"批准已载入"_s);
    } else {
      approval_badge->setText(u"未建会话"_s);
    }
    const auto trial = task->action[u"trial"_s].toString();
    const bool cliOnly = !trial.isEmpty() && !::guide::guiSupportsTrial(trial);
    if (cliOnly) {
      state +=
          u"\n此动作仅支持 CLI；GUI 可查看条件和记录，不创建执行 attempt。"_s;
      permitted = false;
      if (eval_tone == u"ok"_s || eval_tone == u"info"_s)
        eval_tone = u"warning"_s;
    }
    if (!swapPermitted()) {
      state +=
          u"\n换机阻塞：缺适用的同板卡修订电气实板验收证据；模拟不算验收。"_s;
      eval_tone = u"warning"_s;
    }
    evaluation_banner->setProperty("tone", eval_tone);
    evaluation_text->setText(state);
    applyAppearance();

    const bool source_matches =
        session && session->context().simulation == connection_simulation;
    const bool is_controlled = !task->action.isEmpty();
    const bool is_save = task->action[u"trial"_s].toString() == u"save"_s;
    inspect_button->setEnabled(!busy && connection_available && source_matches);
    // 受控任务仍可能需在执行后补充外测读数、判据与安全结束证明，不能隐藏记录控件。
    if (record_button->property("guidePrimary").toBool() != !is_controlled) {
      record_button->setProperty("guidePrimary", !is_controlled);
      record_button->style()->unpolish(record_button);
      record_button->style()->polish(record_button);
    }
    exec_bar->setVisible(is_controlled);
    action_confirmation->setVisible(is_controlled);
    execute_button->setVisible(is_controlled && !is_save);
    save_button->setVisible(is_controlled && is_save);
    execute_button->setEnabled(!busy && connection_available &&
                               source_matches && permitted && swapPermitted());
    save_button->setEnabled(execute_button->isEnabled());
    recovery_button->setEnabled(!busy && connection_available &&
                                source_matches && !prepared_task.isEmpty());
    cancel_button->setEnabled(busy);
    verify_save_button->setVisible(task->id == u"config.save"_s);
    verify_save_button->setEnabled(!busy && connection_available && session &&
                                   !session->context().simulation &&
                                   !connection_simulation);
    reboot_confirmed->setVisible(task->id == u"config.save"_s);
    reboot_confirmed->setEnabled(verify_save_button->isEnabled());

    QStringList lines;
    if (session)
      for (const auto& attempt : session->attempts()) {
        if (attempt.task_id != current_task) continue;
        lines.append(u"%1 · %2 · %3 · %4\n%5"_s.arg(
            attempt.id, attempt.measurement_id,
            attempt.started_utc.toString(Qt::ISODateWithMs),
            attempt.terminal ? u"终态"_s : u"开始（未终态）"_s,
            session->attemptDirectory(attempt.id)));
        lines.append(u"停止：%1 / unknown：%2\n%3\n产物：%4"_s
                         .arg(attempt.execution.stop_confirmed)
                         .arg(attempt.execution.output_unknown)
                         .arg(attempt.execution.messages.join(u"；"_s),
                              attempt.execution.artifacts.join(u"；"_s)));
        for (const auto& evidence : attempt.evidence)
          lines.append(u"  %1 · %2 · %3 · %4 %5\n  附件：%6"_s.arg(
              evidence.measurement_id, evidence.source, evidence.verdict,
              evidence.reading ? QString::number(*evidence.reading)
                               : u"无读数"_s,
              evidence.unit, evidence.attachments.join(u"；"_s)));
      }
    history->setPlainText(lines.join(u"\n"_s));
  }

  void select(int index) {
    animation.stop();
    current = index;
    scene_group->setExclusive(true);
    if (auto* btn = scene_group->button(index)) {
      btn->setChecked(true);
    }
    const auto& scene = guide.scenes[current];
    display_face = scene.face;
    detail->setOverview(false);
    const auto& board = guide.faces[scene.face];
    region->setText(scene.region);
    const auto binding = u"红：%1　%2\n黑：%3　%4"_s.arg(
        scene.red.label, scene.red.description, scene.black.label,
        scene.black.description);
    probe_details->setText(binding);
    instructions->setText(scene.instructions);
    detail->setAccessibleDescription(binding + u"\n"_s + scene.instructions);
    updateBoardScene();
    reset();
  }

  void reset() {
    animation.stop();
    animation.setCurrentTime(0);
    render(0);
    updateToggle();
  }

  void play() {
    started = true;
    if (!animations_enabled || !AnimationsEnabled(*detail) || current < 0) {
      finish();
    } else if (animation.state() == QAbstractAnimation::Paused) {
      animation.resume();
    } else {
      animation.start();
    }
  }

  void finish() {
    started = true;
    animation.stop();
    animation.setCurrentTime(guide.duration_ms);
    render(1);
    updateToggle();
  }

  void updateToggle() {
    const auto state = animation.state();
    toggle->setText(state == QAbstractAnimation::Running  ? u"暂停动画"_s
                    : state == QAbstractAnimation::Paused ? u"继续播放"_s
                    : animation.currentTime() == guide.duration_ms
                        ? u"重播指引"_s
                        : u"播放指引"_s);
  }

  void render(double progress) {
    const double zoom = guide.zoom.progress(progress);
    detail->setFrame({(0.92 - zoom * 0.6) *
                          Interval{0, guide.highlight_end}.progress(progress),
                      zoom, guide.black.progress(progress),
                      guide.red.progress(progress)});
    if (current < 0) {
      phase->setText(u"区域定位 / 人工测点核对"_s);
      status->setText(
          u"无可靠 contact：不绘制精确探头；不得据此判实板通过。"_s);
      return;
    }
    const auto& scene = guide.scenes[current];
    if (progress < guide.locate_end) {
      phase->setText(u"1 / 3　框选区域"_s);
      status->setText(u"定位%1。"_s.arg(scene.region));
    } else if (progress < guide.black.start) {
      phase->setText(u"2 / 3　放大区域"_s);
      status->setText(u"聚焦%1。"_s.arg(scene.region));
    } else {
      phase->setText(u"3 / 3　定位触点"_s);
      status->setText(progress == 1 ? u"触点已定位，可点击画中画对照整板。"_s
                                    : u"标出黑色参考端与红色测量端。"_s);
    }
  }

  HardwareGuidePage* owner;
  std::unique_ptr<::guide::Session> session;
  QString directory;
  QString active_attempt;
  QString active_save_verification;
  QString prepared_task;
  QString requested_task;
  QJsonObject requested_context;
  ::guide::Preparation preparation;
  bool connection_available = false;
  bool connection_simulation = false;
  bool busy = false;
  bool animations_enabled = true;
  QString diagnosis;
  std::optional<Scene> candidate;
  size_t display_face = 0;
  QComboBox* scope;
  QLineEdit* search;
  QLabel* entry_notice;
  QFrame* unknown_banner;
  QLabel* unknown_label;
  QComboBox* measurements;
  QDialog* context_dialog;
  QDialog* evidence_dialog;
  QPushButton* session_dialog_button;
  QPushButton* load_approval_button;
  QPlainTextEdit* context_editor;
  QLabel* session_status;
  QCheckBox* manual_confirmation;
  QCheckBox* action_confirmation;
  QPushButton* inspect_button;
  QWidget* exec_bar;
  QPushButton* execute_button;
  QCheckBox* reboot_confirmed;
  QPushButton* verify_save_button;
  QPushButton* save_button;
  QPushButton* recovery_button;
  QPushButton* cancel_button;
  QPushButton* record_button;
  QPushButton* waves_button;
  QLabel* approval_badge;
  QLabel* preparation_text;
  QLabel* criteria_text;
  QFrame* evaluation_banner;
  QLabel* evaluation_text;
  QPlainTextEdit* history;
  QPlainTextEdit* options_editor;
  QList<QPushButton*> operation_buttons;
  QMap<QString, QLineEdit*> record_fields;
  QMap<QString, QLineEdit*> parameter_fields;
  QMap<QString, QLabel*> parameter_readbacks;
  QMap<QString, QString> param_drafts;
  QComboBox* verdict;
  QCheckBox* stop_confirmed;
  QCheckBox* out_of_limit;
  Guide guide;
  ::guide::Catalog catalog;
  QFrame* nav_panel;
  QFrame* stage_panel;
  QFrame* op_panel;
  QScrollArea* op_scroll;
  QStackedWidget* stage_stack;
  QTreeWidget* tasks;
  QLabel* task_title;
  QLabel* task_context;
  QString current_task;
  QComboBox* purpose;
  QBoxLayout* columns;
  QButtonGroup* scene_group;
  QPushButton* face_front;
  QPushButton* face_back;
  BoardView* detail;
  QLabel* region;
  QLabel* face;
  QLabel* phase;
  QLabel* status;
  QLabel* probe_details;
  QLabel* instructions;
  QPushButton* toggle;
  int current = 0;
  bool started = false;
  QVariantAnimation animation;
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
  layout->setContentsMargins(16, 10, 16, 10);
  layout->setSpacing(8);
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
  if (!ui_) {
    return false;
  }
  ui_->finish();
  return true;
}

namespace {
bool PageError(QString* error, const QString& message) {
  if (error) *error = message;
  return false;
}
}  // namespace
void HardwareGuidePage::setAnimationsEnabled(bool enabled) {
  if (!ui_) return;
  ui_->animations_enabled = enabled;
  findChild<QCheckBox*>(u"guideReducedMotion"_s)->setChecked(!enabled);
  if (!enabled) ui_->finish();
}
void HardwareGuidePage::setAppearance(const AppearanceTheme& theme) {
  if (!ui_) return;
  ui_->appearance = theme;
  ui_->applyAppearance();
}
bool HardwareGuidePage::createSession(const QString& directory,
                                      const guide::Context& context,
                                      QString* error) {
  if (!ui_ || ui_->busy) return PageError(error, u"页面无效或任务执行中。"_s);
  if (ui_->session && ui_->session->outputUnknown())
    return PageError(error,
                     u"输出状态未知：须保留当前会话并明确恢复后再替换。"_s);
  auto session = std::make_unique<guide::Session>(ui_->catalog);
  if (!session->create(directory, context, error)) return false;
  ui_->session = std::move(session);
  ui_->directory = directory;
  ui_->clearPreparation();
  ui_->clearDrafts();
  ui_->context_editor->setPlainText(Ui::jsonText(guide::contextJson(context)));
  ui_->session_status->setText(
      directory + (context.simulation ? u" · simulation（不构成实板通过）"_s
                                      : u" · 实板证据会话"_s));
  ui_->reloadTasks();
  return true;
}
bool HardwareGuidePage::openSession(const QString& directory, QString* error) {
  if (!ui_ || ui_->busy) return PageError(error, u"页面无效或任务执行中。"_s);
  if (ui_->session && ui_->session->outputUnknown())
    return PageError(error,
                     u"输出状态未知：须保留当前会话并明确恢复后再替换。"_s);
  auto session = std::make_unique<guide::Session>(ui_->catalog);
  if (!session->load(directory, error)) return false;
  ui_->session = std::move(session);
  ui_->directory = directory;
  ui_->clearPreparation();
  ui_->clearDrafts();
  ui_->context_editor->setPlainText(
      Ui::jsonText(guide::contextJson(ui_->session->context())));
  ui_->session_status->setText(directory + u" · 已恢复历史；不会自动续跑。"_s);
  ui_->reloadTasks();
  return true;
}
bool HardwareGuidePage::updateSessionContext(const guide::Context& context,
                                             QString* error) {
  if (!ui_ || !ui_->session || ui_->busy)
    return PageError(error, u"须打开会话且任务已收尾。"_s);
  if (context.approvals != ui_->session->context().approvals)
    return PageError(error, u"批准只能从维护者 JSON 文件载入。"_s);
  if (context.parameters != ui_->session->context().parameters)
    return PageError(error, u"参数须经当前连接只读核对；编辑工况不写 RAM。"_s);
  if (!ui_->session->updateContext(context, error)) return false;
  ui_->clearPreparation();
  ui_->context_editor->setPlainText(Ui::jsonText(guide::contextJson(context)));
  ui_->chooseMeasurement();
  return true;
}
bool HardwareGuidePage::loadApprovalFile(const QString& path, QString* error) {
  if (!ui_ || !ui_->session || ui_->busy)
    return PageError(error, u"须打开会话且任务已收尾。"_s);
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly))
    return PageError(error, file.errorString());
  QJsonParseError parse_error;
  const auto doc = QJsonDocument::fromJson(file.readAll(), &parse_error);
  if (!doc.isObject() || !doc.object()[u"approvals"_s].isObject())
    return PageError(error, u"批准文件须含 approvals 对象。"_s);
  auto context = ui_->session->context();
  context.approvals = doc.object()[u"approvals"_s].toObject();
  try {
    context = guide::parseContext(guide::contextJson(context));
  } catch (const std::exception& failure) {
    return PageError(error, QString::fromUtf8(failure.what()));
  }
  if (!ui_->session->updateContext(context, error)) return false;
  ui_->clearPreparation();
  ui_->context_editor->setPlainText(Ui::jsonText(guide::contextJson(context)));
  ui_->chooseMeasurement();
  return true;
}
bool HardwareGuidePage::selectTask(const QString& id) {
  if (!ui_ || ui_->busy || !ui_->catalog.task(id)) return false;
  for (int i = 0; i < ui_->tasks->topLevelItemCount(); ++i) {
    auto* item = ui_->tasks->topLevelItem(i);
    if (item->data(0, Qt::UserRole).toString() != id) continue;
    ui_->tasks->setCurrentItem(item);
    ui_->chooseTask(id);
    return true;
  }
  // 公开选择不隐式重置测试目的；目录范围按任务切换，搜索不妨碍稳定 ID 操作。
  const QSignalBlocker scope_blocker(ui_->scope), search_blocker(ui_->search);
  ui_->scope->setCurrentIndex(
      ui_->scope->findData(ui_->catalog.task(id)->scope));
  ui_->search->clear();
  ui_->reloadTasks();
  for (int i = 0; i < ui_->tasks->topLevelItemCount(); ++i) {
    auto* item = ui_->tasks->topLevelItem(i);
    if (item->data(0, Qt::UserRole).toString() == id) {
      ui_->tasks->setCurrentItem(item);
      ui_->chooseTask(id);
      return true;
    }
  }
  return false;
}
bool HardwareGuidePage::selectMeasurement(const QString& id) {
  if (!ui_ || ui_->busy) return false;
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
  return ui_ ? ui_->measurements->currentData().toString() : QString{};
}
const guide::Catalog& HardwareGuidePage::catalog() const {
  return ui_->catalog;
}
const guide::Session* HardwareGuidePage::session() const {
  return ui_ ? ui_->session.get() : nullptr;
}
bool HardwareGuidePage::recordMeasurement(guide::EvidenceRecord record,
                                          QString* error) {
  if (!ui_ || !ui_->session || ui_->busy)
    return PageError(error, u"须打开会话且执行已收尾。"_s);
  const auto* task = ui_->catalog.task(selectedTask());
  if (!task || selectedMeasurement().isEmpty())
    return PageError(error, u"须选择目录测项。"_s);
  if ((!record.task_id.isEmpty() && record.task_id != task->id) ||
      (!record.measurement_id.isEmpty() &&
       record.measurement_id != selectedMeasurement()))
    return PageError(error, u"记录身份与当前选择不符。"_s);
  record.task_id = task->id;
  record.measurement_id = selectedMeasurement();
  record.utc =
      record.utc.isValid() ? record.utc : QDateTime::currentDateTimeUtc();
  record.context = ui_->session->context();
  if (record.source.isEmpty())
    record.source =
        record.context.simulation ? u"simulation"_s : u"manual-hardware"_s;
  if (record.verdict.isEmpty()) record.verdict = u"pending"_s;
  if (!QStringList{u"pass"_s, u"fail"_s, u"pending"_s}.contains(
          record.verdict) ||
      (record.reading && !std::isfinite(*record.reading)) ||
      (record.actual_interval_s && (!std::isfinite(*record.actual_interval_s) ||
                                    *record.actual_interval_s <= 0)) ||
      (record.dropped_samples && *record.dropped_samples < 0))
    return PageError(error, u"记录数值或结论无效；未开始 attempt。"_s);
  for (const auto& m : task->measurements)
    if (m.id == record.measurement_id) {
      record.approval_key =
          task->criteria[m.criterion].toObject()[u"approval_key"_s].toString();
      const auto approval =
          record.context.approvals.value(record.approval_key).toObject();
      record.approval_source = approval[u"source"_s].toString();
      record.approval_version = approval[u"version"_s].toString();
    }
  bool new_attempt = false;
  if (record.attempt_id.isEmpty()) {
    if (task->kind == u"controlled"_s)
      return PageError(error,
                       u"受控测项须先准备并执行，记录关联原 attempt。"_s);
    if (ui_->session->outputUnknown())
      return PageError(error,
                       u"输出状态未知：独立断电并新连接核对后人工恢复。"_s);
    record.attempt_id =
        ui_->session->startAttempt(task->id, record.measurement_id, error);
    if (record.attempt_id.isEmpty()) return false;
    new_attempt = true;
  }
  if (!ui_->session->appendEvidence(record, error)) return false;
  if (new_attempt) {
    guide::ExecutionRecord terminal;
    terminal.success = true;
    terminal.stop_confirmed = record.stop_confirmed;
    terminal.messages = {
        u"人工记录；判据由会话独立核验，不发送上电/PWM/运动命令。"_s};
    if (!ui_->session->finishAttempt(record.attempt_id, terminal, error))
      return false;
  }
  ui_->session_status->setText(u"已追加："_s + record.attempt_id +
                               u"；历史未覆盖。"_s);
  ui_->refreshWorkflow();
  return true;
}
bool HardwareGuidePage::requestPreparation(bool manually_confirmed,
                                           QString* error) {
  if (!ui_ || !ui_->session || ui_->busy || !ui_->connection_available)
    return PageError(error,
                     u"须打开会话、独占连接可用，并等待当前任务收尾。"_s);
  if (!manually_confirmed)
    return PageError(error, u"须确认本次所有人工准备；不生成批准。"_s);
  if (ui_->session->context().simulation != ui_->connection_simulation)
    return PageError(error, u"模拟与实板会话/连接来源不符。"_s);
  const auto* task = ui_->catalog.task(selectedTask());
  if (!task) return PageError(error, u"须选择目录任务。"_s);
  ui_->clearPreparation();
  ui_->manual_confirmation->setChecked(true);
  // 只读核对可用于 unknown 恢复；此处不放行动作。
  ui_->requested_task = task->id;
  ui_->requested_context = guide::contextJson(ui_->session->context());
  emit preparationRequested(*task, ui_->session->context());
  return true;
}
void HardwareGuidePage::applyPreparation(
    const QString& task_id, const guide::Preparation& preparation) {
  if (!ui_ || !ui_->session || task_id != selectedTask() ||
      task_id != ui_->requested_task ||
      ui_->requested_context != guide::contextJson(ui_->session->context()))
    return;
  ui_->clearPreparation();
  if (!preparation.success ||
      preparation.context.simulation != ui_->session->context().simulation) {
    ui_->showError(preparation.message.isEmpty() ? u"只读核对失败。"_s
                                                 : preparation.message);
    ui_->refreshWorkflow();
    return;
  }
  // inspectTask 只更新设备身份/固件/参数；人工工况与批准不能被设备回答替换。
  auto context = ui_->session->context();
  context.uid = preparation.context.uid;
  context.firmware = preparation.context.firmware;
  context.parameters = preparation.context.parameters;
  QString error;
  const bool recovering = ui_->session->outputUnknown();
  if (!recovering &&
      guide::contextJson(context) !=
          guide::contextJson(ui_->session->context()) &&
      !ui_->session->updateContext(context, &error)) {
    ui_->showError(error);
    return;
  }
  ui_->preparation = preparation;
  ui_->prepared_task = task_id;
  ui_->session->setReadback(preparation.readback);
  ui_->session->confirmPreparation(
      task_id, Ui::strings(ui_->catalog.task(task_id)->prepare[u"manual"_s]),
      preparation.device_conditions);
  ui_->manual_confirmation->setChecked(true);
  ui_->context_editor->setPlainText(Ui::jsonText(guide::contextJson(context)));
  ui_->session_status->setText(preparation.message);
  ui_->chooseMeasurement();
}
bool HardwareGuidePage::requestExecution(const QJsonObject& options,
                                         bool confirmed, QString* error) {
  if (!ui_ || !ui_->session || ui_->busy || !ui_->connection_available ||
      !confirmed)
    return PageError(error, u"须本次确认且独占连接可用。"_s);
  const auto* task = ui_->catalog.task(selectedTask());
  if (task && !task->action.isEmpty() &&
      !guide::guiSupportsTrial(task->action[u"trial"_s].toString()))
    return PageError(error,
                     u"此动作仅支持 CLI；尚未创建执行记录或发送命令。"_s);
  if (!task || task->action.isEmpty() || ui_->prepared_task != task->id ||
      !ui_->swapPermitted())
    return PageError(error, u"须本次只读准备、目录动作与适用实板验收前提。"_s);
  const auto context = ui_->session->context();
  if (context.simulation != ui_->connection_simulation ||
      !ui_->session->evaluate(task->id).action_permitted)
    return PageError(error, u"会话来源或任务准入不满足。"_s);
  const auto trial = task->action[u"trial"_s].toString();
  if (trial == u"parameters"_s || trial == u"recover"_s) {
    if (!options[u"values"_s].isObject())
      return PageError(error,
                       u"RAM 写入须显式 values 对象；其他候选只走 CLI。"_s);
    const auto values = options[u"values"_s].toObject();
    for (auto it = values.cbegin(); it != values.cend(); ++it) {
      if (!ui_->parameter_fields.contains(it.key()) ||
          (task->id == u"config.bench-params"_s &&
           !ui_->parameter_fields[it.key()]->isEnabled()) ||
          (task->id == u"config.position-params"_s &&
           !ui_->parameter_fields[it.key()]->isEnabled()) ||
          !it.value().isDouble() || !std::isfinite(it.value().toDouble()))
        return PageError(
            error, u"不在本任务 RAM 白名单或值无效；请使用 CLI 后重新读回。"_s);
    }
  } else if (options.contains(u"values"_s))
    return PageError(error, u"本任务不是 RAM 编辑；不能附加参数写入。"_s);
  guide::ExecutionRequest request;
  try {
    request = guide::makeExecutionRequest(*task, context, {}, options,
                                          guide::ExecutionOrigin::Gui,
                                          selectedMeasurement());
  } catch (const std::exception& failure) {
    return PageError(error, QString::fromUtf8(failure.what()));
  }
  if (!context.simulation && guide::executionNeedsApproval(request)) {
    const auto boundary_error =
        guide::executionApprovalError(request, context.parameters);
    if (!boundary_error.isEmpty())
      return PageError(error, u"执行批准："_s + boundary_error);
  }
  const auto attempt =
      ui_->session->startAttempt(task->id, selectedMeasurement(), error);
  if (attempt.isEmpty()) return false;
  request.directory = ui_->session->attemptDirectory(attempt) + u"/run"_s;
  request.confirmed = true;
  ui_->active_attempt = attempt;
  ui_->record_fields[u"attempt"_s]->setText(attempt);
  ui_->clearPreparation();
  setBusy(true);
  emit executionRequested(request, attempt);
  return true;
}
bool HardwareGuidePage::completeExecution(const QString& attempt_id,
                                          const guide::ExecutionResult& result,
                                          QString* error) {
  if (!ui_ || !ui_->session || attempt_id != ui_->active_attempt)
    return PageError(error, u"执行结果不属于当前会话 attempt。"_s);
  const auto* task = ui_->catalog.task(selectedTask());
  const bool attached =
      guide::attachExecution(*ui_->session, *task, attempt_id, result, error);
  if (!attached) {
    for (const auto& attempt : ui_->session->attempts()) {
      if (attempt.id != attempt_id || attempt.terminal) continue;
      guide::ExecutionRecord unknown;
      unknown.output_unknown = true;
      unknown.messages = {
          u"执行终态/证据关联失败，保留原产物并锁止；新连接只读核对后人工恢复。"_s};
      QString finish_error;
      ui_->session->finishAttempt(attempt_id, unknown, &finish_error);
      if (error && !finish_error.isEmpty()) *error += finish_error;
      break;
    }
  }
  ui_->session_status->setText(
      result.output_unknown
          ? u"输出状态未知：独立断电，新连接只读核对后人工恢复；禁止自动续跑。"_s
          : result.message);
  setBusy(false);
  ui_->refreshWorkflow();
  return attached;
}
bool HardwareGuidePage::requestSaveVerification(const QString& attempt_id,
                                                bool confirm_reboot,
                                                QString* error) {
  if (!ui_ || !ui_->session || ui_->busy || !ui_->connection_available ||
      ui_->connection_simulation || ui_->session->context().simulation)
    return PageError(error,
                     u"须打开实板会话、独占新连接可用，并等待当前任务收尾。"_s);
  const auto request = guide::makeSaveVerificationRequest(
      *ui_->session, attempt_id, confirm_reboot, error);
  if (!request) return false;
  ui_->active_save_verification = request->attempt_id;
  emit saveVerificationRequested(*request);
  return true;
}
bool HardwareGuidePage::completeSaveVerification(
    const guide::SaveVerificationResult& result, QString* error) {
  if (!ui_ || !ui_->session ||
      result.request.attempt_id != ui_->active_save_verification)
    return PageError(error, u"保存读回结果与当前请求不匹配。"_s);
  const bool attached =
      guide::attachSaveVerification(*ui_->session, result, error);
  ui_->active_save_verification.clear();
  ui_->reboot_confirmed->setChecked(false);
  ui_->session_status->setText(result.message);
  setBusy(false);
  ui_->refreshWorkflow();
  return attached;
}
bool HardwareGuidePage::acknowledgeRecovery(QString* error) {
  if (!ui_ || !ui_->session || ui_->busy || !ui_->connection_available ||
      ui_->prepared_task.isEmpty())
    return PageError(error, u"须新连接只读核对后人工继续。"_s);
  if (!ui_->session->acknowledgeRecovery(error)) return false;
  ui_->clearPreparation();
  ui_->refreshWorkflow();
  emit recoveryAcknowledged();
  return true;
}
void HardwareGuidePage::setConnection(bool available, bool simulation) {
  if (!ui_) return;
  if (simulation != ui_->connection_simulation || (!available && !ui_->busy))
    ui_->clearPreparation();
  ui_->connection_available = available;
  ui_->connection_simulation = simulation;
  ui_->refreshWorkflow();
}
void HardwareGuidePage::setBusy(bool busy) {
  if (!ui_) return;
  ui_->busy = busy;
  for (auto* button : ui_->operation_buttons) button->setEnabled(!busy);
  ui_->context_editor->setReadOnly(busy);
  ui_->options_editor->setReadOnly(busy);
  for (auto* field : ui_->record_fields) field->setReadOnly(busy);
  for (auto* field : ui_->parameter_fields) field->setReadOnly(busy);
  ui_->manual_confirmation->setEnabled(!busy);
  ui_->action_confirmation->setEnabled(!busy);
  ui_->verdict->setEnabled(!busy);
  ui_->stop_confirmed->setEnabled(!busy);
  ui_->out_of_limit->setEnabled(!busy);
  ui_->reboot_confirmed->setEnabled(!busy);
  ui_->tasks->setEnabled(!busy);
  ui_->measurements->setEnabled(!busy);
  ui_->purpose->setEnabled(!busy);
  ui_->scope->setEnabled(!busy);
  ui_->search->setEnabled(!busy);
  ui_->refreshWorkflow();
}
void HardwareGuidePage::updateProgress(const QJsonObject& progress) {
  if (ui_) ui_->session_status->setText(Ui::jsonText(progress));
}
void HardwareGuidePage::navigateReason(const QString& reason) {
  if (!ui_ || ui_->busy) return;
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
      {u"trip_current"_s, u"config.bench-params"_s}};
  ui_->diagnosis = u"\n固件 reason："_s + reason;
  ui_->purpose->setCurrentIndex(ui_->purpose->findData(u"diagnose"_s));
  if (tasks.contains(reason))
    selectTask(tasks[reason]);
  else {
    ui_->clearPreparation();
    ui_->refreshWorkflow();
  }
  ui_->updateEntryNotice();
}

void HardwareGuidePage::showEvent(QShowEvent* event) {
  QScrollArea::showEvent(event);
  if (ui_ && !ui_->started) {
    ui_->play();
  }
}

void HardwareGuidePage::hideEvent(QHideEvent* event) {
  if (ui_ && ui_->animation.state() == QAbstractAnimation::Running) {
    ui_->animation.pause();
  }
  QScrollArea::hideEvent(event);
}

void HardwareGuidePage::resizeEvent(QResizeEvent* event) {
  QScrollArea::resizeEvent(event);
  if (ui_) {
    const bool narrow = width() < 860;
    ui_->columns->setDirection(narrow ? QBoxLayout::TopToBottom
                                      : QBoxLayout::LeftToRight);
    ui_->nav_panel->setMaximumHeight(narrow ? 240 : QWIDGETSIZE_MAX);
    ui_->op_scroll->setVerticalScrollBarPolicy(
        narrow ? Qt::ScrollBarAlwaysOff : Qt::ScrollBarAsNeeded);
  }
}
