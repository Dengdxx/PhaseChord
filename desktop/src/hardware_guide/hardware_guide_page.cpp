/** @file hardware_guide_page.cpp
 *  @brief 共用任务目录的准备、测量记录和单项请求，保留工程板图定位动画。
 */

#include "hardware_guide_page.hpp"

#include <QBoxLayout>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHideEvent>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QResizeEvent>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStyle>
#include <QTabWidget>
#include <QTableWidget>
#include <QTreeWidget>
#include <QVariantAnimation>
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <utility>

#include "guide_catalog.hpp"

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
    if (!scene_->precise) return;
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
  explicit Ui(HardwareGuidePage* page) : owner(page), animation(page) {}

  void setup(QVBoxLayout* layout) {
    auto* entry = new QHBoxLayout;
    entry->addWidget(Line(u"测试目的"_s, u"fieldLabel"_s));
    purpose = new QComboBox;
    purpose->setObjectName(u"guidePurpose"_s);
    purpose->setAccessibleName(u"测试目的"_s);
    purpose->addItem(u"首次上板"_s, u"bringup"_s);
    purpose->addItem(u"测量指定信号"_s, u"signal"_s);
    purpose->addItem(u"排查异常"_s, u"diagnose"_s);
    purpose->addItem(u"继续上次测试"_s, u"resume"_s);
    purpose->addItem(u"已验收板卡换机"_s, u"swap"_s);
    entry->addWidget(purpose, 1);
    scope = new QComboBox;
    scope->setObjectName(u"guideScope"_s);
    scope->addItem(u"基础调试"_s, u"bringup"_s);
    scope->addItem(u"板型验收"_s, u"acceptance"_s);
    scope->addItem(u"算法调试"_s, u"algorithm"_s);
    scope->addItem(u"全部任务"_s, QString{});
    entry->addWidget(scope);
    search = new QLineEdit;
    search->setObjectName(u"guideSignalSearch"_s);
    search->setPlaceholderText(u"信号 / 元件 / 任务 ID"_s);
    entry->addWidget(search, 1);
    layout->addLayout(entry);
    entry_notice = Line({}, u"guideEntryNotice"_s);
    entry_notice->setWordWrap(true);
    layout->addWidget(entry_notice);

    columns = new QBoxLayout(QBoxLayout::LeftToRight);
    columns->setSpacing(14);
    layout->addLayout(columns, 1);

    tasks = new QTreeWidget;
    tasks->setObjectName(u"guideTasks"_s);
    tasks->setHeaderHidden(true);
    tasks->setFixedWidth(225);
    tasks->setMinimumHeight(280);
    tasks->setAccessibleName(u"测量任务目录"_s);
    columns->addWidget(tasks, 0, Qt::AlignTop);

    auto* focus = new QVBoxLayout;
    focus->setSpacing(10);
    columns->addLayout(focus, 1);
    task_title = Line({}, u"guideTaskTitle"_s);
    task_title->setWordWrap(true);
    task_context = Line({}, u"guideTaskContext"_s);
    task_context->setWordWrap(true);
    focus->addWidget(task_title);
    focus->addWidget(task_context);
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
    auto* final_frame = new QPushButton(u"最终落点"_s);
    final_frame->setObjectName(u"guideFinalFrame"_s);
    controls->addWidget(final_frame);
    auto* reduced_motion = new QCheckBox(u"关闭动画"_s);
    reduced_motion->setObjectName(u"guideReducedMotion"_s);
    controls->addWidget(reduced_motion);
    QObject::connect(final_frame, &QPushButton::clicked, &animation,
                     [this] { finish(); });
    QObject::connect(reduced_motion, &QCheckBox::toggled, &animation,
                     [this](bool disabled) {
                       animations_enabled = !disabled;
                       if (disabled) finish();
                     });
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
    QObject::connect(tasks, &QTreeWidget::currentItemChanged, &animation,
                     [this](QTreeWidgetItem* item) {
                       if (item)
                         chooseTask(item->data(0, Qt::UserRole).toString());
                     });
    QObject::connect(purpose, &QComboBox::currentIndexChanged, &animation,
                     [this] { reloadTasks(); });
    QObject::connect(scope, &QComboBox::currentIndexChanged, &animation,
                     [this] { reloadTasks(); });
    QObject::connect(search, &QLineEdit::textChanged, &animation,
                     [this] { reloadTasks(); });
    setupWorkflow(layout);
    reloadTasks();
    // 首次显示保留旧 logic-power 动画和八触点的投影回归。
    select(0);
    started = false;
  }

  void reloadTasks() {
    const auto previous = current_task;
    const QSignalBlocker blocker(tasks);
    tasks->clear();
    const auto entry = purpose->currentData().toString();
    const auto selected_scope = scope->currentData().toString();
    const auto query = search->text().trimmed();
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
        if (const auto* scene = catalog.scene(m.scene)) {
          searchable += u" "_s + scene->title + u" "_s + scene->red.component +
                        u" "_s + scene->red.schematic_net + u" "_s +
                        scene->black.schematic_net;
        }
      }
      if (!query.isEmpty() && !searchable.contains(query, Qt::CaseInsensitive))
        continue;
      auto* item = new QTreeWidgetItem(tasks, {task.title});
      item->setData(0, Qt::UserRole, task.id);
      item->setToolTip(
          0, task.id + u"\n"_s + task.bench.value(u"setup"_s).toString());
      if (task.id == previous) tasks->setCurrentItem(item);
    }
    if (!tasks->currentItem() && tasks->topLevelItemCount())
      tasks->setCurrentItem(tasks->topLevelItem(0));
    updateEntryNotice();
    if (tasks->currentItem()) {
      chooseTask(tasks->currentItem()->data(0, Qt::UserRole).toString());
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

  void setupWorkflow(QVBoxLayout* layout) {
    auto* tabs = new QTabWidget;
    tabs->setObjectName(u"guideWorkflow"_s);
    layout->addWidget(tabs);
    auto* context_page = new QWidget;
    auto* context_layout = new QVBoxLayout(context_page);
    session_status =
        Line(u"尚未创建/打开会话；未知 UID 时填写人工 board_id。"_s,
             u"guideSessionStatus"_s);
    session_status->setWordWrap(true);
    context_layout->addWidget(session_status);
    context_editor = new QPlainTextEdit;
    context_editor->setObjectName(u"guideContext"_s);
    context_editor->setPlainText(
        jsonText(::guide::contextJson(::guide::Context{})));
    context_editor->setMinimumHeight(180);
    context_layout->addWidget(Line(
        u"人工上下文 JSON：board_id / pcb_revision / firmware / assembly / supply / mechanical / 仪器配置。批准另载入，参数由设备读回。"_s));
    context_layout->addWidget(context_editor);
    auto* context_buttons = new QHBoxLayout;
    auto addButton = [&](QHBoxLayout* row, const QString& text,
                         const QString& name, auto callback) {
      auto* button = new QPushButton(text);
      button->setObjectName(name);
      row->addWidget(button);
      operation_buttons.append(button);
      QObject::connect(button, &QPushButton::clicked, &animation, callback);
      return button;
    };
    const auto editContext = [this]() {
      const auto doc =
          QJsonDocument::fromJson(context_editor->toPlainText().toUtf8());
      if (!doc.isObject()) throw std::runtime_error("上下文必须是 JSON 对象");
      auto value = ::guide::parseContext(doc.object());
      // 普通编辑器不是批准入口，也不是设备 RAM 写入口。
      value.approvals = session ? session->context().approvals : QJsonObject{};
      value.parameters =
          session ? session->context().parameters : QJsonObject{};
      return value;
    };
    addButton(
        context_buttons, u"创建会话"_s, u"guideCreate"_s, [this, editContext] {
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
    addButton(context_buttons, u"打开 / 继续"_s, u"guideOpen"_s, [this] {
      const auto dir = QFileDialog::getExistingDirectory(
          owner, u"选择 session.json 所在目录"_s);
      QString error;
      if (!dir.isEmpty() && !owner->openSession(dir, &error)) showError(error);
    });
    addButton(context_buttons, u"更新人工工况"_s, u"guideUpdateContext"_s,
              [this, editContext] {
                try {
                  QString error;
                  if (!owner->updateSessionContext(editContext(), &error))
                    showError(error);
                } catch (const std::exception& error) {
                  showError(QString::fromUtf8(error.what()));
                }
              });
    addButton(context_buttons, u"载入维护者批准 JSON"_s, u"guideLoadApproval"_s,
              [this] {
                const auto file = QFileDialog::getOpenFileName(
                    owner, u"批准配置（空示例不放行）"_s, {},
                    u"JSON (*.json)"_s);
                QString error;
                if (!file.isEmpty() && !owner->loadApprovalFile(file, &error))
                  showError(error);
              });
    context_layout->addLayout(context_buttons);
    tabs->addTab(context_page, u"会话 / 身份 / 工况"_s);
    auto* preparation_page = new QWidget;
    auto* preparation_layout = new QVBoxLayout(preparation_page);
    measurements = new QComboBox;
    measurements->setObjectName(u"guideMeasurements"_s);
    preparation_layout->addWidget(measurements);
    QObject::connect(measurements, &QComboBox::currentIndexChanged, &animation,
                     [this] { chooseMeasurement(); });
    preparation_text = Line({}, u"guidePreparation"_s);
    preparation_text->setWordWrap(true);
    preparation_layout->addWidget(preparation_text);
    manual_confirmation =
        new QCheckBox(u"仅确认本次列出的人工准备（不生成设备读回或批准）"_s);
    manual_confirmation->setObjectName(u"guideManualConfirmation"_s);
    preparation_layout->addWidget(manual_confirmation);
    auto* preparation_buttons = new QHBoxLayout;
    inspect_button = addButton(
        preparation_buttons, u"只读核对本任务"_s, u"guideInspect"_s, [this] {
          QString error;
          if (!owner->requestPreparation(manual_confirmation->isChecked(),
                                         &error))
            showError(error);
        });
    recovery_button = addButton(preparation_buttons, u"新连接核对后人工恢复"_s,
                                u"guideRecover"_s, [this] {
                                  QString error;
                                  if (!owner->acknowledgeRecovery(&error))
                                    showError(error);
                                });
    preparation_layout->addLayout(preparation_buttons);
    options_editor = new QPlainTextEdit;
    options_editor->setObjectName(u"guideActionOptions"_s);
    options_editor->setMaximumHeight(85);
    preparation_layout->addWidget(Line(
        u"单项选项（原 trial 下划线键）；白名单外候选参数只走 CLI，再只读核对。"_s));
    preparation_layout->addWidget(options_editor);
    auto* parameter_tabs = new QTabWidget;
    const QStringList bench_keys{u"bus_voltage_v"_s,
                                 u"current_limit_a"_s,
                                 u"trip_current_a"_s,
                                 u"pole_pairs"_s,
                                 u"calibration_voltage_v"_s,
                                 u"calibration_current_a"_s,
                                 u"calibration_resistance_target_a"_s,
                                 u"calibration_resistance_max_beta_ratio"_s,
                                 u"calibration_settle_s"_s,
                                 u"calibration_speed_turns_s"_s};
    const QStringList position_keys{
        u"torque_constant_nm_per_a"_s, u"torque_limit_nm"_s,
        u"velocity_limit_turns_s"_s, u"position_kp"_s};
    for (const auto& keys : {bench_keys, position_keys}) {
      auto* panel = new QWidget;
      auto* form = new QFormLayout(panel);
      for (const auto& key : keys) {
        auto* field = new QLineEdit;
        field->setObjectName(u"guideRam-"_s + key);
        field->setPlaceholderText(u"留空不写；逐键 RAM set/get 比对"_s);
        parameter_fields.insert(key, field);
        form->addRow(key, field);
      }
      parameter_tabs->addTab(panel, keys == bench_keys ? u"台架 / 校准 10 键"_s
                                                       : u"位置准备 4 键"_s);
    }
    preparation_layout->addWidget(parameter_tabs);
    action_confirmation =
        new QCheckBox(u"仅批准本次单项；限时执行，停机不明独立断电"_s);
    action_confirmation->setObjectName(u"guideActionConfirmation"_s);
    preparation_layout->addWidget(action_confirmation);
    auto* action_buttons = new QHBoxLayout;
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
          if (it.value()->text().trimmed().isEmpty()) continue;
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
    execute_button = addButton(action_buttons, u"执行本次单项"_s,
                               u"guideExecute"_s, execute);
    save_button = addButton(action_buttons, u"独立保存整份 RAM"_s,
                            u"guideSave"_s, execute);
    cancel_button =
        addButton(action_buttons, u"取消 / 安全收尾"_s, u"guideCancel"_s,
                  [this] { emit owner->cancelRequested(); });
    preparation_layout->addLayout(action_buttons);
    evaluation_text = Line({}, u"guideEvaluation"_s);
    evaluation_text->setWordWrap(true);
    preparation_layout->addWidget(evaluation_text);
    tabs->addTab(preparation_page, u"准备 / 测项 / 单项动作"_s);
    auto* record_page = new QWidget;
    auto* record_layout = new QVBoxLayout(record_page);
    criteria_text = Line({}, u"guideCriteria"_s);
    criteria_text->setWordWrap(true);
    record_layout->addWidget(criteria_text);
    auto* form = new QFormLayout;
    const QList<QPair<QString, QString>> fields{
        {u"reading"_s, u"手工读数（空值保留待补）"_s},
        {u"unit"_s, u"单位"_s},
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
    for (const auto& field : fields) {
      auto* input = new QLineEdit;
      input->setObjectName(u"guideRecord-"_s + field.first);
      record_fields.insert(field.first, input);
      form->addRow(field.second, input);
    }
    record_layout->addLayout(form);
    verdict = new QComboBox;
    verdict->setObjectName(u"guideVerdict"_s);
    verdict->addItem(u"待补证据"_s, u"pending"_s);
    verdict->addItem(u"人工判据通过（仍由会话核验）"_s, u"pass"_s);
    verdict->addItem(u"失败 / 已观测越限"_s, u"fail"_s);
    record_layout->addWidget(verdict);
    out_of_limit = new QCheckBox(u"已实际观测越限（不因缺阈值掩盖失败）"_s);
    stop_confirmed = new QCheckBox(
        u"附安全结束证据：人工断电 / 设备关桥；仅勾选不代替附件"_s);
    stop_confirmed->setObjectName(u"guideStopConfirmed"_s);
    record_layout->addWidget(out_of_limit);
    record_layout->addWidget(stop_confirmed);
    auto* record_buttons = new QHBoxLayout;
    addButton(
        record_buttons, u"追加本测项 / 重测记录"_s, u"guideRecord"_s, [this] {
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
          record.events = record_fields[u"events"_s]->text().split(
              u';', Qt::SkipEmptyParts);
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
    addButton(
        record_buttons, u"打开基线 / 候选录波"_s, u"guideWaves"_s, [this] {
          const auto baseline =
              QFileDialog::getExistingDirectory(owner, u"基线 trial 目录"_s);
          if (baseline.isEmpty()) return;
          const auto candidate = QFileDialog::getExistingDirectory(
              owner, u"候选 trial 目录（可取消）"_s);
          emit owner->waveRequested(baseline, candidate);
        });
    record_layout->addLayout(record_buttons);
    reboot_confirmed =
        new QCheckBox(u"已人工重启，现核对保存前后的完整配置（不自动重启）"_s);
    reboot_confirmed->setObjectName(u"guideRebootConfirmed"_s);
    record_layout->addWidget(reboot_confirmed);
    auto* verify_buttons = new QHBoxLayout;
    verify_save_button = addButton(
        verify_buttons, u"重启后全量读回并核对"_s, u"guideVerifySave"_s,
        [this] {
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
    record_layout->addLayout(verify_buttons);
    record_layout->addWidget(Line(
        u"mechanics / analyze / compare 由 CLI 生成分析文件；附件及原 attempt ID 在此关联，不复制绘图或自动应用候选。"_s));
    tabs->addTab(record_page, u"判据 / 人工记录 / 附件"_s);
    history = new QPlainTextEdit;
    history->setReadOnly(true);
    history->setObjectName(u"guideHistory"_s);
    tabs->addTab(history, u"历史 / 执行产物"_s);
  }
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
  void chooseTask(const QString& id) {
    const auto* task = catalog.task(id);
    if (!task) return;
    if (current_task != id) {
      clearPreparation();
      active_attempt.clear();
    }
    current_task = id;
    task_title->setText(task->title + u" · "_s + task->id);
    task_context->setText(u"台架：%1\n仪器：%2\n参考：%3\n限制：%4"_s.arg(
        task->bench[u"setup"_s].toString(),
        strings(task->bench[u"instruments"_s]).join(u"；"_s),
        task->bench[u"reference"_s].toString(),
        task->bench[u"limitations"_s].toString()));
    const QSignalBlocker blocker(measurements);
    measurements->clear();
    for (const auto& m : task->measurements)
      measurements->addItem(m.id + u" · "_s + m.description, m.id);
    options_editor->setPlainText(
        jsonText(task->action[u"defaults"_s].toObject()));
    for (auto it = parameter_fields.begin(); it != parameter_fields.end();
         ++it) {
      it.value()->clear();
      const bool position = it.key() == u"torque_constant_nm_per_a"_s ||
                            it.key() == u"torque_limit_nm"_s ||
                            it.key() == u"velocity_limit_turns_s"_s ||
                            it.key() == u"position_kp"_s;
      it.value()->setEnabled(position ? id == u"config.position-params"_s
                                      : id == u"config.bench-params"_s);
    }
    record_fields[u"attempt"_s]->clear();
    chooseMeasurement();
    refreshWorkflow();
  }
  void chooseMeasurement() {
    const auto* task = catalog.task(current_task);
    if (!task) return;
    const auto id = measurements->currentData().toString();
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
      const auto* scene = catalog.scene(m.scene);
      if (scene) {
        const auto face_index = scene->face == u"back"_s ? 1u : 0u;
        candidate = Scene{scene->id,  scene->title,      scene->title,
                          face_index, scene->roi,        {},
                          {},         scene->limitation, false};
        detail->setScene(guide.faces[face_index], &*candidate);
        region->setText(scene->title);
        face->setText(guide.faces[face_index].label);
        probe_details->setText(
            u"红：%1.%2 / %3\n黑：%4.%5 / %6\n无可靠 contact：只作元件/区域定位，待实物核对。"_s
                .arg(scene->red.component, scene->red.pin,
                     scene->red.schematic_net, scene->black.component,
                     scene->black.pin, scene->black.schematic_net));
        instructions->setText(scene->instruments.join(u"；"_s) + u"\n"_s +
                              scene->limitation);
        for (size_t i = 0; i < boards.size(); ++i) {
          boards[i]->setScene(guide.faces[i],
                              i == face_index ? &*candidate : nullptr);
          active[i]->setVisible(i == face_index);
          boards[i]->setFrame({1, 0, 0, 0});
        }
      } else {
        detail->setScene(guide.faces[0], nullptr);
        region->setText(u"人工测项：无可靠测点映射"_s);
        face->setText(guide.faces[0].label);
        probe_details->setText(
            u"缺少定位证据；六路 Vgs 红端网络/接触点未齐全，不补造匿名网映射或假尖端。"_s);
        instructions->setText(
            m.description +
            u"\n高侧/浮动参考只用差分或隔离探头，禁用普通接地示波器探头。"_s);
        for (size_t i = 0; i < boards.size(); ++i) {
          boards[i]->setScene(guide.faces[i], nullptr);
          active[i]->hide();
        }
      }
      detail->setAccessibleDescription(probe_details->text() + u"\n"_s +
                                       instructions->text());
      finish();
      refreshWorkflow();
      return;
    }
  }
  bool swapPermitted() const {
    return purpose->currentData().toString() != u"swap"_s ||
           (session &&
            session->conclusion(u"board-acceptance"_s).hardware_pass);
  }
  void refreshWorkflow() {
    const auto* task = catalog.task(current_task);
    if (!task) {
      inspect_button->setEnabled(false);
      execute_button->setEnabled(false);
      save_button->setEnabled(false);
      recovery_button->setEnabled(false);
      cancel_button->setEnabled(busy);
      evaluation_text->setText(u"选择目录任务后查看准备与准入。"_s);
      preparation_text->clear();
      criteria_text->clear();
      history->clear();
      return;
    }
    preparation_text->setText(
        u"人工准备（逐项本次确认）：%1\n设备条件（只读）：%2\n维护者批准（不可勾选制造）：%3\n动作：%4\n证据：%5\n失败处理：%6\n当前读回：%7"_s
            .arg(strings(task->prepare[u"manual"_s]).join(u"；"_s),
                 strings(task->prepare[u"device"_s]).join(u"；"_s),
                 strings(task->prepare[u"approval"_s]).join(u"；"_s),
                 jsonText(task->action), jsonText(task->evidence),
                 jsonText(task->on_failure), jsonText(preparation.readback)) +
        u"\n全部必需依赖：%1\n替代依赖组（至少一项，不要求全部）：%2"_s.arg(
            task->requires.join(u"；"_s), task->requires_any.join(u" / "_s)));
    if (task->id == u"config.save"_s) {
      preparation_text->setText(
          preparation_text->text() +
          u"\nsave 保存整份 RAM，须独立批准与全量快照；ok 不等于跨重启验证。人工重启、全量读回及机械参考仍待证，不自动重启。"_s);
    }
    QString state = u"未打开会话"_s;
    bool permitted = false;
    if (session) {
      const auto evaluation = session->evaluate(current_task);
      state = ::guide::stateName(evaluation.state) + u"\n阻塞："_s +
              evaluation.blockers.join(u"；"_s) + u"\n待补："_s +
              evaluation.missing_evidence.join(u"；"_s) + u"\n下一步："_s +
              evaluation.next_steps.join(u"；"_s);
      permitted = evaluation.action_permitted;
    }
    const auto trial = task->action[u"trial"_s].toString();
    const bool cliOnly = !trial.isEmpty() && !::guide::guiSupportsTrial(trial);
    if (cliOnly) {
      state +=
          u"\n此动作仅支持 CLI；GUI 可查看条件和记录，不创建执行 attempt。"_s;
      permitted = false;
    }
    if (!swapPermitted())
      state +=
          u"\n换机阻塞：缺适用的同板卡修订电气实板验收证据；模拟不算验收。"_s;
    evaluation_text->setText(state);
    const bool source_matches =
        session && session->context().simulation == connection_simulation;
    inspect_button->setEnabled(!busy && connection_available && source_matches);
    execute_button->setVisible(task->action[u"trial"_s].toString() !=
                               u"save"_s);
    save_button->setVisible(task->action[u"trial"_s].toString() == u"save"_s);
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
      status->setText(progress == 1 ? u"触点已定位，可对照整板位置。"_s
                                    : u"依次标出黑色参考端与红色测量端。"_s);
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
  QComboBox* scope;
  QLineEdit* search;
  QLabel* entry_notice;
  QComboBox* measurements;
  QPlainTextEdit* context_editor;
  QLabel* session_status;
  QCheckBox* manual_confirmation;
  QCheckBox* action_confirmation;
  QPushButton* inspect_button;
  QPushButton* execute_button;
  QCheckBox* reboot_confirmed;
  QPushButton* verify_save_button;
  QPushButton* save_button;
  QPushButton* recovery_button;
  QPushButton* cancel_button;
  QLabel* preparation_text;
  QLabel* criteria_text;
  QLabel* evaluation_text;
  QPlainTextEdit* history;
  QPlainTextEdit* options_editor;
  QList<QPushButton*> operation_buttons;
  QMap<QString, QLineEdit*> record_fields;
  QMap<QString, QLineEdit*> parameter_fields;
  QComboBox* verdict;
  QCheckBox* stop_confirmed;
  QCheckBox* out_of_limit;
  Guide guide;
  ::guide::Catalog catalog;
  QTreeWidget* tasks;
  QLabel* task_title;
  QLabel* task_context;
  QString current_task;
  QComboBox* purpose;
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
  auto error = LoadGuide(ui->guide);
  if (error.isEmpty() && !ui->catalog.loadBuiltIn()) {
    error = ui->catalog.errors().first().message;
  }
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
  const auto attempt =
      ui_->session->startAttempt(task->id, selectedMeasurement(), error);
  if (attempt.isEmpty()) return false;
  guide::ExecutionRequest request;
  try {
    request = guide::makeExecutionRequest(
        *task, context, ui_->session->attemptDirectory(attempt) + u"/run"_s,
        options, guide::ExecutionOrigin::Gui, selectedMeasurement());
  } catch (const std::exception& failure) {
    guide::ExecutionRecord terminal;
    terminal.cancelled = true;
    terminal.stop_confirmed = true;
    terminal.boundary = ui_->preparation.readback;
    terminal.messages = {u"构造请求失败，尚未调用执行器："_s +
                         QString::fromUtf8(failure.what())};
    QString finish_error;
    ui_->session->finishAttempt(attempt, terminal, &finish_error);
    ui_->clearPreparation();
    ui_->refreshWorkflow();
    return PageError(error, QString::fromUtf8(failure.what()) + finish_error);
  }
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
    ui_->columns->setDirection(width() < 680 ? QBoxLayout::TopToBottom
                                             : QBoxLayout::LeftToRight);
  }
}
