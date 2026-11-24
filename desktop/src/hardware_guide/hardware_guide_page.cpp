/** @file hardware_guide_page.cpp
 *  @brief 核对工程板图与原理图焊盘映射，绘制总览和探头定位动画。
 */

#include "hardware_guide_page.hpp"

#include <QBoxLayout>
#include <QButtonGroup>
#include <QFile>
#include <QHideEvent>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QResizeEvent>
#include <QShowEvent>
#include <QStyle>
#include <QVariantAnimation>
#include <algorithm>
#include <array>
#include <utility>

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
  const std::array order{
      guide.highlight_end, guide.locate_end, guide.zoom.start, guide.zoom.end,
      guide.black.start,   guide.black.end,  guide.red.start,  guide.red.end};
  if (guide.duration_ms <= 0 || guide.padding < 1 || order.front() <= 0 ||
      order.back() > 1 || !std::is_sorted(order.begin(), order.end()) ||
      guide.zoom.start == guide.zoom.end ||
      guide.black.start == guide.black.end ||
      guide.red.start == guide.red.end) {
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
    painter.setBrush(QColor("#fffcf7"));
    painter.drawRoundedRect(callout, 6, 6);
    painter.setPen(QColor("#252b2d"));
    painter.drawText(QPointF(x + 10, y + 5 + fm.ascent()), role);
    painter.drawText(QPointF(x + 10, y + 5 + fm.ascent() + fm.lineSpacing()),
                     label);
  }
  painter.restore();
}

class BoardView : public QWidget {
 public:
  explicit BoardView(double padding) : padding_(padding) {
    setProperty("guideCanvas", true);
    setAttribute(Qt::WA_StyledBackground);
  }

  // 板图和场景均来自页面持有的只读 Guide，在使用期间不会替换。
  void setScene(const Face& face, const Scene* scene) {
    image_ = face.image;
    scene_ = scene;
    update();
  }

  void setFrame(Frame frame) {
    frame_ = frame;
    update();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    if (image_.isNull() || size().isEmpty()) {
      return;
    }
    const QRectF board(QPointF{}, image_.size());
    const auto map = BoardTransform(
        size(), board, scene_ ? scene_->roi : QRectF(), padding_, frame_.zoom);
    QPainter painter(this);
    painter.setRenderHints(QPainter::Antialiasing |
                           QPainter::SmoothPixmapTransform);
    painter.drawImage(map.mapRect(board), image_);
    if (!scene_) {
      return;
    }

    painter.setOpacity(frame_.outline);
    painter.setPen(QPen(QColor("#83e9f0"), 2));
    painter.setBrush(QColor(128, 228, 237, 28));
    painter.drawRoundedRect(map.mapRect(scene_->roi), 4, 4);
    painter.setOpacity(1);
    DrawProbe(painter, size(), map.map(scene_->black.point),
              scene_->black.label, frame_.black, false);
    DrawProbe(painter, size(), map.map(scene_->red.point), scene_->red.label,
              frame_.red, true);
  }

 private:
  const double padding_;
  QImage image_;
  const Scene* scene_ = nullptr;
  Frame frame_;
};

QLabel* Line(const QString& text, const QString& role = {}) {
  auto* label = new QLabel(text);
  label->setObjectName(role);
  label->setTextFormat(Qt::PlainText);
  return label;
}

QFrame* Card() {
  auto* frame = new QFrame;
  frame->setObjectName(u"card"_s);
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
}  // namespace

struct HardwareGuidePage::Ui {
  explicit Ui(HardwareGuidePage* page) : animation(page) {}

  void setup(QVBoxLayout* layout) {
    columns = new QBoxLayout(QBoxLayout::LeftToRight);
    columns->setSpacing(14);
    layout->addLayout(columns, 1);

    auto* focus = new QVBoxLayout;
    focus->setSpacing(10);
    columns->addLayout(focus, 1);
    auto* choices = new QHBoxLayout;
    choices->setSpacing(8);
    focus->addLayout(choices);
    auto* group = new QButtonGroup(layout->parentWidget());
    for (int i = 0; i < guide.scenes.size(); ++i) {
      const auto& scene = guide.scenes[i];
      auto* choice = new QPushButton(scene.title);
      choice->setObjectName(u"guideTest-"_s + scene.id);
      choice->setProperty("guideTest", true);
      choice->setCheckable(true);
      choice->setToolTip(
          u"%1 · %2"_s.arg(guide.faces[scene.face].label, scene.region));
      group->addButton(choice, i);
      choices->addWidget(choice, 1);
    }
    group->button(0)->setChecked(true);

    auto* card = Card();
    auto* card_layout = new QVBoxLayout(card);
    card_layout->setContentsMargins(12, 10, 12, 10);
    card_layout->setSpacing(8);
    auto* header = new QHBoxLayout;
    region = Line({}, u"heading"_s);
    face = Line({}, u"guideActiveFace"_s);
    header->addWidget(region);
    header->addStretch();
    header->addWidget(face);
    card_layout->addLayout(header);
    detail = new BoardView(guide.padding);
    detail->setObjectName(u"guideDetail"_s);
    detail->setMinimumHeight(310);
    detail->setAccessibleName(u"板卡局部与探头位置"_s);
    card_layout->addWidget(detail, 1);

    auto* controls = new QHBoxLayout;
    phase = Line({}, u"guidePhase"_s);
    auto* replay = new QPushButton(u"从头播放"_s);
    replay->setObjectName(u"guideReplay"_s);
    toggle = new QPushButton(u"播放指引"_s);
    toggle->setObjectName(u"primary"_s);
    controls->addWidget(phase);
    controls->addStretch();
    controls->addWidget(replay);
    controls->addWidget(toggle);
    card_layout->addLayout(controls);
    focus->addWidget(card, 1);
    status = Line({}, u"guideStatus"_s);
    status->setWordWrap(true);
    focus->addWidget(status);
    probe_details = Line({}, u"guideProbeDetails"_s);
    probe_details->setWordWrap(true);
    focus->addWidget(probe_details);
    instructions = Line({}, u"guideInstructions"_s);
    instructions->setWordWrap(true);
    focus->addWidget(instructions);

    auto* side = new QWidget;
    side->setObjectName(u"guideOverview"_s);
    side->setFixedWidth(224);
    auto* overview = new QVBoxLayout(side);
    overview->setContentsMargins(0, 0, 0, 0);
    overview->setSpacing(9);
    overview->addWidget(Line(u"板卡总览"_s, u"heading"_s));
    for (size_t i = 0; i < guide.faces.size(); ++i) {
      auto* panel = Card();
      auto* panel_layout = new QVBoxLayout(panel);
      panel_layout->setContentsMargins(8, 6, 8, 8);
      panel_layout->setSpacing(5);
      auto* row = new QHBoxLayout;
      row->addWidget(Line(guide.faces[i].label, u"fieldValue"_s));
      row->addStretch();
      active[i] = Line(u"当前测面"_s, u"muted"_s);
      row->addWidget(active[i]);
      panel_layout->addLayout(row);
      boards[i] = new BoardView(guide.padding);
      boards[i]->setObjectName(u"guideOverview-"_s + kFaceKeys[i]);
      boards[i]->setAccessibleName(guide.faces[i].label + u"整板"_s);
      boards[i]->setFixedHeight(196);
      panel_layout->addWidget(boards[i]);
      overview->addWidget(panel);
    }
    overview->addWidget(Line(u"蓝框标出当前测试区域。"_s, u"muted"_s));
    columns->addWidget(side, 0, Qt::AlignTop | Qt::AlignHCenter);

    animation.setObjectName(u"guideAnimation"_s);
    animation.setStartValue(0.0);
    animation.setEndValue(1.0);
    animation.setDuration(guide.duration_ms);
    QObject::connect(
        &animation, &QVariantAnimation::valueChanged, &animation,
        [this](const QVariant& value) { render(value.toDouble()); });
    QObject::connect(&animation, &QVariantAnimation::stateChanged, &animation,
                     [this] { updateToggle(); });
    QObject::connect(group, &QButtonGroup::idClicked, &animation,
                     [this](int index) {
                       select(index);
                       play();
                     });
    QObject::connect(replay, &QPushButton::clicked, &animation, [this] {
      reset();
      play();
    });
    QObject::connect(toggle, &QPushButton::clicked, &animation, [this] {
      if (animation.state() == QAbstractAnimation::Running) {
        animation.pause();
      } else {
        play();
      }
    });
    select(0);
  }

  void select(int index) {
    animation.stop();
    current = index;
    const auto& scene = guide.scenes[current];
    const auto& board = guide.faces[scene.face];
    region->setText(scene.region);
    face->setText(board.label);
    detail->setScene(board, &scene);
    const auto binding = u"红：%1　%2\n黑：%3　%4"_s.arg(
        scene.red.label, scene.red.description, scene.black.label,
        scene.black.description);
    probe_details->setText(binding);
    instructions->setText(scene.instructions);
    detail->setAccessibleDescription(binding + u"\n"_s + scene.instructions);
    for (size_t i = 0; i < boards.size(); ++i) {
      boards[i]->setScene(guide.faces[i], i == scene.face ? &scene : nullptr);
      active[i]->setVisible(i == scene.face);
    }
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
    if (!AnimationsEnabled(*detail)) {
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
    const auto& scene = guide.scenes[current];
    if (progress < guide.locate_end) {
      phase->setText(u"1 / 3　框选区域"_s);
      status->setText(u"定位%1。"_s.arg(scene.region));
    } else if (progress < guide.black.start) {
      phase->setText(u"2 / 3　放大区域"_s);
      status->setText(u"聚焦%1。"_s.arg(scene.region));
    } else {
      phase->setText(u"3 / 3　定位触点"_s);
      status->setText(progress == 1 ? u"触点已定位，可对照整板位置。"_s
                                    : u"依次标出黑色参考端与红色测量端。"_s);
    }
  }

  Guide guide;
  QBoxLayout* columns;
  BoardView* detail;
  std::array<BoardView*, 2> boards;
  std::array<QLabel*, 2> active;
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
};

HardwareGuidePage::HardwareGuidePage(QWidget* parent) : QScrollArea(parent) {
  setFrameShape(QFrame::NoFrame);
  setWidgetResizable(true);
  setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  viewport()->setObjectName(u"scrollViewport"_s);
  auto* content = new QWidget;
  content->setObjectName(u"scrollContent"_s);
  auto* layout = new QVBoxLayout(content);
  layout->setContentsMargins(24, 12, 24, 14);
  layout->setSpacing(10);
  layout->addWidget(Line(u"硬件测试引导"_s, u"title"_s));
  auto ui = std::make_unique<Ui>(this);
  const auto error = LoadGuide(ui->guide);
  if (error.isEmpty()) {
    auto* note = Line(ui->guide.notice, u"guideNotice"_s);
    note->setWordWrap(true);
    layout->addWidget(note);
    ui->setup(layout);
    ui_ = std::move(ui);
  } else {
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
    ui_->columns->setDirection(width() < 680 ? QBoxLayout::TopToBottom
                                             : QBoxLayout::LeftToRight);
  }
}
