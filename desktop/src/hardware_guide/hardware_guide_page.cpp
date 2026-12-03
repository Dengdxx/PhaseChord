/** @file hardware_guide_page.cpp
 *  @brief 共用任务目录的准备、测量记录和单项请求，复用工程板图静态定位。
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
#include <QImage>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStyle>
#include <QToolButton>
#include <QTreeWidget>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <stdexcept>
#include <utility>

#include "appearance/appearance.hpp"
#include "guide_calibration_panel.hpp"
#include "guide_catalog.hpp"
#include "guide_daily_panel.hpp"
#include "guide_execution_limits.hpp"
#include "guide_firmware_identity.hpp"
#include "guide_library_panel.hpp"
#include "guide_measurement_labels.hpp"
#include "guide_page_stack.hpp"
#include "guide_spin_panel.hpp"
#include "shell/proportional_ui.hpp"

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
  const auto viewports = board.value(u"local_view_px"_s).toObject();
  for (auto it = viewports.begin(); it != viewports.end(); ++it) {
    const auto box = it.value().toArray();
    if (box.size() == 4)
      guide.local_views.insert(it.key(), QRectF(box[0].toDouble(), box[1].toDouble(),
                                                box[2].toDouble(), box[3].toDouble()));
  }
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

  guide.padding = json.value(u"animation"_s)
                      .toObject()
                      .value(u"focus_padding"_s)
                      .toDouble();
  if (guide.padding < 1) return u"板图局部留白无效。"_s;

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
  const QPointF end = point + QPointF(point.x() < view.width() / 2.0 ? 104 : -104,
                                      red ? -64 : 64) * scale;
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
      painter.drawImage(map.mapRect(board), image_);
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

  void addToolbar(QHBoxLayout* row) {
    row->addWidget(tag_, 1);
    row->addWidget(zoom_out_);
    row->addWidget(zoom_in_);
  }

  // 板图和场景均来自页面持有的只读 Guide，在使用期间不会替换。
  void setScene(const Face& face, const Scene* scene, bool wrong_face = false,
                const QString& tag_text = {}) {
    image_ = face.image;
    scene_ = scene;
    wrong_face_ = wrong_face;
    tag_->setText(tag_text);
    tag_->setVisible(!tag_text.isEmpty());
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
    minimap_->setBorderColor(theme.panelMuted(QColor("#c9c6b9")));
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    if (image_.isNull() || size().isEmpty()) {
      return;
    }
    const QRectF board(QPointF{}, image_.size());
    const bool local = !overview_ && scene_ && !wrong_face_;
    const QRectF view = local ? guide_.local_views.value(scene_->id) : board;
    const auto map = view.isEmpty() ? BoardTransform(size(), scene_->roi, guide_.padding)
                                     : BoardTransform(size(), view);
    QPainter painter(this);
    painter.setRenderHints(QPainter::Antialiasing |
                           QPainter::SmoothPixmapTransform);
    painter.drawImage(map.mapRect(board), image_);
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
  void syncMinimap() {
    const bool located = scene_ && !wrong_face_;
    minimap_->setVisible(located && !overview_);
    minimap_->setViewState(
        image_, located ? std::optional<QRectF>(scene_->roi) : std::nullopt,
        located && scene_->precise);
    zoom_in_->setVisible(located && overview_);
    zoom_out_->setVisible(located && !overview_);
    setFixedHeight(overview_ ? 276 : 246);
  }

  const Guide& guide_;
  QImage image_;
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
        p.drawEllipse(QPointF(5, 6), 2, 2);
        p.drawEllipse(QPointF(19, 18), 2, 2);
        path.moveTo(7, 6);
        path.lineTo(15, 6);
        path.cubicTo(21, 6, 21, 14, 15, 14);
        path.lineTo(9, 14);
        path.cubicTo(6, 14, 6, 18, 9, 18);
        path.lineTo(17, 18);
        break;
      case 1:
        path.moveTo(12, 4);
        path.arcTo(4, 4, 16, 16, 90, -250);
        path.moveTo(9, 2);
        path.lineTo(13, 4);
        path.lineTo(10, 7);
        p.drawEllipse(QPointF(12, 12), 2.5, 2.5);
        break;
      case 2:
        path.moveTo(2, 12);
        path.lineTo(7, 12);
        path.lineTo(10, 4);
        path.lineTo(14, 20);
        path.lineTo(17, 12);
        path.lineTo(22, 12);
        break;
      case 4:
        p.drawLine(QPointF(3, 7), QPointF(10, 7));
        p.drawEllipse(QPointF(13, 7), 2.5, 2.5);
        p.drawLine(QPointF(16, 7), QPointF(21, 7));
        p.drawLine(QPointF(3, 17), QPointF(6, 17));
        p.drawEllipse(QPointF(9, 17), 2.5, 2.5);
        p.drawLine(QPointF(12, 17), QPointF(21, 17));
        break;
      default:
        path.moveTo(3, 11);
        path.cubicTo(4, -1, 23, 1, 21, 14);
        path.cubicTo(20, 22, 11, 23, 6, 18);
        path.moveTo(3, 6);
        path.lineTo(3, 11);
        path.lineTo(8, 11);
        path.moveTo(12, 7);
        path.lineTo(12, 12);
        path.lineTo(15, 14);
    }
    p.drawPath(path);
    p.end();
    icon.addPixmap(pixmap, QIcon::Normal, checked ? QIcon::On : QIcon::Off);
  }
  return icon;
}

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
    {u"calibration_speed_turns_s", u"换相扫描转速", u"rev/s"},
}};

constexpr std::array<ParamSpec, 4> kPositionParams{{
    {u"torque_constant_nm_per_a", u"力矩常数", u"N·m/A"},
    {u"torque_limit_nm", u"力矩上限", u"N·m"},
    {u"velocity_limit_turns_s", u"速度上限", u"rev/s"},
    {u"position_kp", u"位置比例增益", u"N·m/rev"},
}};

using guide::FindPowerMeta;
}  // namespace

struct HardwareGuidePage::Ui {
  enum class Section { Daily, Spin, Diagnose, History, Calibration };
  Section section = Section::Daily;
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
    const QStringList names{u"当前任务"_s, u"电机试转"_s, u"故障排查"_s,
                            u"本次记录"_s, u"标定校准"_s};
    for (auto tab : {Section::Daily, Section::Calibration, Section::Spin,
                     Section::Diagnose, Section::History}) {
      const int i = static_cast<int>(tab);
      if (tab == Section::History) top_row->addStretch();
      auto* button = new QPushButton(names[i]);
      button->setProperty("workspaceNav", true);
      button->setCheckable(true);
      button->setIconSize(QSize(16, 16));
      button->setIcon(SectionIcon(i, appearance));
      tabs->addButton(button, i);
      top_row->addWidget(button);
    }
    layout->addWidget(nav);

    purpose = new QComboBox;
    purpose->setObjectName(u"guidePurpose"_s);
    purpose->addItem(u"本板与当前装配"_s, u"bringup"_s);
    purpose->addItem(u"已验收板卡换机"_s, u"swap"_s);
    session_status = Line({}, u"guideSessionStatus"_s);
    session_status->setWordWrap(true);
    session_status->hide();
    layout->addWidget(session_status);

    unknown_banner = Card(u"guideBanner"_s);
    unknown_banner->setProperty("tone", u"danger"_s);
    auto* unknown_layout = new QHBoxLayout(unknown_banner);
    unknown_label =
        Line(u"输出状态未知。独立断电后，使用新连接核对并人工恢复。"_s);
    unknown_label->setWordWrap(true);
    unknown_layout->addWidget(unknown_label, 1);
    auto* recover = new QPushButton(u"进入恢复核对"_s);
    unknown_layout->addWidget(recover);
    QObject::connect(recover, &QPushButton::clicked, owner,
                     [this] { openDetail(u"link.identify"_s, {}); });
    unknown_banner->hide();
    layout->addWidget(unknown_banner);

    workspace = new WorkspaceStack;
    workspace->setObjectName(u"guideWorkspace"_s);
    daily = new GuideDailyPanel(catalog);
    workspace->addWidget(daily);
    spin = new GuideSpinPanel;
    spin->setObjectName(u"guideSpinPanel"_s);
    workspace->addWidget(spin);
    auto* browser = new GuideLibraryPanel(catalog);
    workspace->addWidget(browser);
    QObject::connect(
        browser, &GuideLibraryPanel::taskRequested, owner,
        [this](const QString& id, const QString& m) { openDetail(id, m); });
    QObject::connect(browser, &GuideLibraryPanel::statusRequested, owner,
                     &HardwareGuidePage::statusDetailsRequested);
    auto* history_page = new QWidget;
    auto* history_layout = new QVBoxLayout(history_page);
    history_layout->setContentsMargins(0, 0, 0, 0);
    historyEmpty = Line(u"打开会话后可查看本次记录。"_s);
    history_layout->addWidget(historyEmpty);
    historyList = new QTreeWidget;
    historyList->setObjectName(u"guideSessionHistory"_s);
    historyList->setHeaderLabels({u"时间"_s, u"任务 / 测项"_s, u"记录"_s});
    historyList->setRootIsDecorated(false);
    historyList->setWordWrap(true);
    history_layout->addWidget(historyList, 1);
    auto* history_open = new QPushButton(u"打开对应测项"_s);
    auto* history_actions = new QHBoxLayout;
    auto* manage_history = new QPushButton(u"会话 / 工况…"_s);
    QObject::connect(manage_history, &QPushButton::clicked, owner, &HardwareGuidePage::openSessionSettings);
    history_actions->addWidget(manage_history);
    history_actions->addStretch();
    history_actions->addWidget(history_open);
    history_layout->addLayout(history_actions);
    auto inspectHistory = [this] {
      const auto* item = historyList->currentItem();
      if (item)
        openDetail(item->data(0, Qt::UserRole).toString(),
                   item->data(0, Qt::UserRole + 1).toString());
    };
    QObject::connect(history_open, &QPushButton::clicked, owner,
                     inspectHistory);
    QObject::connect(historyList, &QTreeWidget::itemActivated, owner,
                     inspectHistory);
    workspace->addWidget(history_page);
    calibration = new GuideCalibrationPanel;
    workspace->addWidget(calibration);
    detailPage = new QWidget;
    auto* detail_layout = new QVBoxLayout(detailPage);
    detail_layout->setContentsMargins(0, 4, 0, 0);
    detail_layout->setSpacing(16);
    auto* back = new QPushButton(u"← 返回"_s);
    back->setObjectName(u"guideBack"_s);
    auto* detail_heading = new QHBoxLayout;
    detail_heading->setSpacing(20);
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
    detail_layout->addLayout(detail_heading);
    QObject::connect(back, &QPushButton::clicked, owner, [this] { goBack(); });
    columns = new QBoxLayout(QBoxLayout::LeftToRight);
    columns->setSpacing(12);
    detail_layout->addLayout(columns, 1);
    workspace->addWidget(detailPage);
    inset = new QVBoxLayout;
    inset->setContentsMargins(16, 8, 16, 8);
    inset->addWidget(workspace);
    layout->addLayout(inset, 1);

    // ==================== 中栏：主舞台栈（PCB / RAM 参数 / 保存核对，56） ====================
    stage_panel = Card();
    stage_panel->setObjectName(u"card"_s);
    stage_panel->setMinimumWidth(340);
    auto* stage_layout = new QVBoxLayout(stage_panel);
    stage_layout->setContentsMargins(17, 15, 17, 15);
    stage_layout->setSpacing(11);

    method_heading = Line(u"本项检查"_s, u"heading"_s);
    stage_layout->addWidget(method_heading);
    face = Line({}, u"guideActiveFace"_s);

    face_controls = new QWidget;
    auto* face_row = new QHBoxLayout(face_controls);
    face_row->setContentsMargins(0, 0, 0, 0);
    face_row->setSpacing(4);
    face_row->addWidget(Line(u"参考图板面"_s));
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
    face_row->addStretch();

    measurement_label = Line(u"测项"_s);
    stage_layout->addWidget(measurement_label);
    auto* measure_row = new QHBoxLayout;
    measure_row->setSpacing(6);
    measurements = new QComboBox;
    measurements->setObjectName(u"guideMeasurements"_s);
    measurements->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    measurements->setMinimumContentsLength(10);
    measure_row->addWidget(measurements, 1);

    reference_toggle = new QToolButton;
    reference_toggle->setObjectName(u"guideReferenceToggle"_s);
    reference_toggle->setText(u"查看参考板图"_s);
    reference_toggle->setCheckable(true);
    measure_row->addWidget(reference_toggle);
    stage_layout->addLayout(measure_row);

    stage_stack = new QStackedWidget;
    stage_stack->setObjectName(u"guideStageStack"_s);
    stage_layout->addWidget(stage_stack, 1);

    // ----- 舞台 0：工程 PCB 视图与触点定位 -----
    auto* pcb_page = new QWidget;
    auto* pcb_layout = new QVBoxLayout(pcb_page);
    pcb_layout->setContentsMargins(0, 0, 0, 0);
    pcb_layout->setSpacing(12);

    detail = new BoardView(guide);
    detail->setObjectName(u"guideDetail"_s);
    detail->setFixedHeight(246);
    detail->setAccessibleName(u"板卡局部与探头位置"_s);
    task_context = Line({}, u"guideTaskContext"_s);
    task_context->setWordWrap(true);
    pcb_layout->addWidget(task_context);
    measurement_description = Line({}, u"guideMeasurementDescription"_s);
    measurement_description->setWordWrap(true);
    pcb_layout->addWidget(measurement_description);
    board_area = Card(u"guideBoardBox"_s);
    auto* board_layout = new QVBoxLayout(board_area);
    board_layout->setContentsMargins(0, 0, 0, 0);
    auto* board_tools = new QHBoxLayout;
    board_tools->setContentsMargins(8, 8, 8, 8);
    detail->addToolbar(board_tools);
    board_layout->addLayout(board_tools);
    board_layout->setSpacing(0);
    auto* board_row = new QHBoxLayout;
    board_row->setSpacing(0);
    board_layout->addLayout(board_row, 1);
    board_row->addWidget(detail, 69);
    board_row->addWidget(detail->minimap(), 31);
    face->setParent(detail->minimap());
    face->setAttribute(Qt::WA_TransparentForMouseEvents);
    face->move(8, 4);
    auto* board_notice = Line(
        u"%1 / %2 工程板图 · 尚未实板核对"_s.arg(
            catalog.pcb()["board"].toString(), catalog.pcb()["pcb"].toString()),
        u"guideNotice"_s);
    board_notice->setWordWrap(true);
    board_layout->addWidget(board_notice);
    pcb_layout->addWidget(board_area);

    probe_details = Line({}, u"guideProbeDetails"_s);
    probe_details->setWordWrap(true);
    instructions = Line({}, u"guideInstructions"_s);
    instructions->setWordWrap(true);
    pcb_layout->addWidget(probe_details);
    pcb_layout->addWidget(instructions);
    pcb_layout->addStretch(1);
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

    columns->addWidget(stage_panel, 135);

    // ==================== 右栏：四门控与紧凑操作面板（26） ====================
    op_panel = Card();
    op_panel->setObjectName(u"card"_s);
    op_panel->setMinimumWidth(250);
    auto* op_layout = new QVBoxLayout(op_panel);
    op_layout->setContentsMargins(17, 15, 17, 15);
    op_layout->setSpacing(8);

    // 门控 1：人工准备声明（默认不勾选）
    auto* prep_row = new QHBoxLayout;
    operation_title = Line(u"操作与准入"_s, u"heading"_s);
    prep_row->addWidget(operation_title);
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
    approval_trigger = new QPushButton(u"载入批准…"_s);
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
    reading_input->setAccessibleName(u"测量读数"_s);
    record_fields.insert(u"reading"_s, reading_input);
    auto* unit_input = new QLineEdit;
    unit_input->setObjectName(u"guideRecord-unit"_s);
    unit_input->setFixedWidth(56);
    unit_input->setPlaceholderText(u"单位"_s);
    record_fields.insert(u"unit"_s, unit_input);
    reading_row->addWidget(reading_input, 1);
    reading_row->addWidget(unit_input);
    unit_input->setReadOnly(true);
    reading_hint = Line({}, u"guideReadingRange"_s);
    reading_hint->setWordWrap(true);
    reading_label = Line({}, u"guideReadingLabel"_s);
    op_layout->addWidget(reading_label);
    op_layout->addLayout(reading_row);
    op_layout->addWidget(reading_hint);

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
    detail_button = new QPushButton(u"附件与详细字段…"_s);
    detail_button->setObjectName(u"guideEvidenceDetails"_s);
    waves_button = new QPushButton(u"打开录波"_s);
    waves_button->setObjectName(u"guideWaves"_s);
    operation_buttons.append(waves_button);
    secondary_row->addWidget(detail_button, 1);
    secondary_row->addWidget(waves_button);
    op_layout->addLayout(secondary_row);

    history_toggle = new QToolButton;
    history_toggle->setObjectName(u"guideReadingHistoryToggle"_s);
    history_toggle->setCheckable(true);
    op_layout->addWidget(history_toggle, 0, Qt::AlignLeft);
    history = new QPlainTextEdit;
    history->setReadOnly(true);
    history->setObjectName(u"guideHistory"_s);
    history->setMinimumHeight(88);
    history->setPlaceholderText(u"按次追加的历史记录（只读）"_s);
    op_layout->addWidget(history, 1);
    quick_spacer = new QWidget;
    op_layout->addWidget(quick_spacer, 1);
    QObject::connect(history_toggle, &QToolButton::toggled, owner, [this] {
      history->setVisible(!quickReading() || history_toggle->isChecked());
    });

    columns->addWidget(op_panel, 100);

    setupDialogs(approval_trigger, detail_button);
    connectControls(face_group);
    connectWorkspace();
    chooseTask(u"power.first-dcbus"_s);
    measurements->setCurrentIndex(measurements->findData(u"vcc"_s));
    showSection(Section::Daily);
  }

  bool selectNode(const QString& id, const QString& measurement) {
    const auto* task = catalog.task(id);
    if (!task || busy) return false;
    if (!measurement.isEmpty() &&
        std::none_of(task->measurements.cbegin(), task->measurements.cend(),
                     [&](const auto& m) { return m.id == measurement; }))
      return false;
    if (id != current_task) chooseTask(id);
    if (!measurement.isEmpty())
      measurements->setCurrentIndex(measurements->findData(measurement));
    return true;
  }

  bool openDetail(const QString& id, const QString& measurement) {
    if (!selectNode(id, measurement)) return false;
    workspace->setCurrentWidget(detailPage);
    refreshWorkflow();
    return true;
  }

  void goBack() {
    if (busy) return;
    const bool reopenStatus = returnToStatus;
    const QString oldTask = returnTask;
    const QString oldMeasurement = returnMeasurement;
    showSection(section);
    if (reopenStatus) {
      if (!oldTask.isEmpty()) openDetail(oldTask, oldMeasurement);
      emit owner->statusDetailsRequested();
    }
  }

  void refreshHistory() {
    historyList->clear();
    historyEmpty->setText(!session ? u"打开会话后可查看本次记录。"_s
                                   : u"本次会话还没有任务记录。"_s);
    historyEmpty->setVisible(!session || session->attempts().isEmpty());
    if (!session) return;
    for (auto it = session->attempts().crbegin();
         it != session->attempts().crend(); ++it) {
      const auto& attempt = *it;
      const auto* task = catalog.task(attempt.task_id);
      auto append = [&](const QString& m, const QDateTime& when,
                        const QString& result) {
        const auto title = task ? task->title : attempt.task_id;
        auto* row = new QTreeWidgetItem(
            historyList, {when.toLocalTime().toString(u"MM-dd hh:mm:ss"_s),
                          title + u" · "_s + m, result});
        row->setData(0, Qt::UserRole, attempt.task_id);
        row->setData(0, Qt::UserRole + 1, m);
        row->setToolTip(2, result);
      };
      if (attempt.evidence.isEmpty()) {
        append(attempt.measurement_id, attempt.started_utc,
               attempt.terminal ? attempt.execution.messages.join(u"；"_s)
                                : u"尚无终态"_s);
      } else
        for (auto ev = attempt.evidence.crbegin();
             ev != attempt.evidence.crend(); ++ev) {
          const auto value =
              ev->reading ? QString::number(*ev->reading) + u" "_s + ev->unit
                          : QString{};
          append(ev->measurement_id, ev->utc,
                 QStringList{value, ev->source, ev->verdict, ev->note}
                     .join(u"  "_s)
                     .trimmed());
        }
    }
    historyList->resizeColumnToContents(0);
    historyList->resizeColumnToContents(1);
  }

  void refreshDaily() {
    QJsonObject snapshot = deviceReadback;
    if (!prepared_task.isEmpty()) {
      for (auto it = preparation.readback.begin();
           it != preparation.readback.end(); ++it)
        snapshot.insert(it.key(), it.value());
    }
    // 单项准备保留参数快照，动作就绪以随后诊断的当前读回为准。
    if (!deviceReadback.value(u"readiness"_s).toObject().isEmpty())
      snapshot.insert(u"readiness"_s, deviceReadback.value(u"readiness"_s));
    daily->setState(session.get(), connection_available, connection_simulation,
                    busy || spin_busy, session && session->outputUnknown(),
                    prepared_task, snapshot);
    if (spin) {
      spin->setConnectionState(connection_available || spin_busy,
                               connection_simulation, busy,
                               session && session->outputUnknown());
    }
    if (workspace->currentWidget() == calibration) {
      QString blocker;
      if (session && !prepared_task.isEmpty()) {
        const auto evaluation = session->evaluate(prepared_task);
        if (!evaluation.action_permitted)
          blocker = evaluation.blockers.join(u"；"_s);
      }
      calibration->setState(
          deviceReadback, connection_available, busy || spin_busy,
          session && session->outputUnknown(), prepared_task, blocker,
          !lastSaveAttempt().isEmpty(), busy && !active_attempt.isEmpty());
    }
  }

  QString lastSaveAttempt() const {
    if (session)
      for (auto it = session->attempts().crbegin();
           it != session->attempts().crend(); ++it)
        if (it->task_id == u"config.save"_s)
          return it->terminal && it->execution.success ? it->id : QString{};
    return {};
  }

  void refreshSection() {
    if (auto* browser =
            qobject_cast<GuideLibraryPanel*>(workspace->currentWidget()))
      browser->setSession(session.get());
    else if (section == Section::History &&
             workspace->currentWidget() != detailPage)
      refreshHistory();
    else if (section == Section::Spin &&
             workspace->currentWidget() != detailPage)
      emit owner->spinSectionEntered();
  }

  void showSection(Section next) {
    section = next;
    returnToStatus = false;
    returnTask.clear();
    returnMeasurement.clear();
    workspace->setCurrentIndex(static_cast<int>(next));
    tabs->button(static_cast<int>(next))->setChecked(true);
    refreshSection();
    refreshWorkflow();
    if (next == Section::Calibration) emit calibration->readRequested();
  }

  void connectWorkspace() {
    QObject::connect(calibration, &GuideCalibrationPanel::detailRequested,
                     owner,
                     [this](const QString& task) { openDetail(task, {}); });
    QObject::connect(calibration, &GuideCalibrationPanel::cancelRequested,
                     owner, &HardwareGuidePage::cancelRequested);
    QObject::connect(
        calibration, &GuideCalibrationPanel::actionRequested, owner,
        [this](const QString& id) {
          if (busy || spin_busy || !connection_available ||
              (session && session->outputUnknown()))
            return;
          if (connection_simulation && !session) {
            emit owner->calibrationDemoRequested(id);
            return;
          }
          if (!session) {
            owner->openSessionSettings();
            calibration->showMessage(u"请打开本次台架会话后再执行。"_s);
            return;
          }
          if (!selectNode(id, {})) return;
          QString error;
          if (prepared_task == id) {
            QJsonObject options;
            const auto* task = catalog.task(id);
            if (task->action["trial"] == "cal")
              options["timeout_s"] = task->action["max_duration_s"];
            if (id == "sense.zero") {
              bool ok = false;
              const auto approval = session->context()
                                        .approvals.value("sense.zero.result")
                                        .toObject();
              const double limit = QInputDialog::getDouble(
                  owner, u"三相电流校零"_s,
                  u"本次允许的零电流标准差上限（A）"_s,
                  approval["maximum"].toDouble(), 0.0, 1000.0, 6, &ok);
              if (!ok) return;
              if (limit <= 0) {
                calibration->showMessage(u"请填写台架适用的正值噪声上限。"_s);
                return;
              }
              options["max_zero_noise_a"] = limit;
            }
            if (!owner->requestExecution(options, true, &error))
              calibration->showMessage(error);
          } else if (!owner->requestPreparation(true, &error))
            calibration->showMessage(error);
        });
    QObject::connect(
        calibration, &GuideCalibrationPanel::verifyRequested, owner, [this] {
          if (busy || spin_busy || !connection_available ||
              (session && session->outputUnknown()))
            return;
          if (QMessageBox::question(
                  owner, u"重启读回核对"_s,
                  connection_simulation
                      ? u"模拟重启并核对保存的全部参数和两张表？"_s
                      : u"确认已人工重启并重新连接同一设备？"_s,
                  QMessageBox::Yes | QMessageBox::Cancel,
                  QMessageBox::Cancel) != QMessageBox::Yes)
            return;
          if (connection_simulation) {
            emit owner->calibrationDemoRequested("verify");
            return;
          }
          QString error;
          if (!owner->requestSaveVerification(lastSaveAttempt(), true, &error))
            calibration->showMessage(error);
        });
    QObject::connect(tabs, &QButtonGroup::idClicked, owner, [this](int index) {
      showSection(static_cast<Section>(index));
    });
    QObject::connect(daily, &GuideDailyPanel::sessionRequested, owner,
                     &HardwareGuidePage::openSessionSettings);
    QObject::connect(
        daily, &GuideDailyPanel::taskRequested, owner,
        [this](const QString& id, const QString& m) { openDetail(id, m); });
    QObject::connect(
        daily, &GuideDailyPanel::prepareRequested, owner,
        [this](const QString& id, const QString& m, bool confirmed) {
          QString error;
          if (selectNode(id, m) &&
              !owner->requestPreparation(confirmed, &error))
            daily->showMessage(error);
        });
    QObject::connect(daily, &GuideDailyPanel::executeRequested, owner,
                     [this](const QString& id, const QString& m,
                            const QJsonObject& options, bool confirmed) {
                       QString error;
                       if (selectNode(id, m) &&
                           !owner->requestExecution(options, confirmed, &error))
                         daily->showMessage(error);
                     });
    QObject::connect(
        daily, &GuideDailyPanel::verifyRequested, owner,
        [this](const QString& attempt, bool reboot) {
          QString error;
          if (!owner->requestSaveVerification(attempt, reboot, &error))
            daily->showMessage(error);
        });
    QObject::connect(daily, &GuideDailyPanel::waveRequested, owner,
                     [this] { emit owner->waveRequested({}, {}); });
    QObject::connect(daily, &GuideDailyPanel::cancelRequested, owner,
                     &HardwareGuidePage::cancelRequested);
    QObject::connect(spin, &GuideSpinPanel::statusDetailsRequested, owner,
                     &HardwareGuidePage::statusDetailsRequested);
  }

  void displayContext(const guide::Context& context) {
    boardId->setText(context.board_id);
    pcbRevision->setText(context.pcb_revision);
    motorName->setText(context.assembly.value("motor").toString());
    sourceMode->setCurrentIndex(context.simulation ? 1 : 0);
    auto extra = guide::contextJson(context);
    for (const auto* key :
         {"board_id", "pcb_revision", "simulation", "parameters", "approvals"})
      extra.remove(key);
    auto assembly = context.assembly;
    assembly.remove("motor");
    extra.insert("assembly", assembly);
    context_editor->setPlainText(jsonText(extra));
    contextIdentity->setText(context.uid.isEmpty()
                                 ? u"未读到 UID，可用人工板卡标识建会话。"_s
                                 : u"板卡 UID　%1"_s.arg(context.uid));
    contextError->clear();
  }

  void setupDialogs(QPushButton* approval_trigger, QPushButton* detail_button) {
    // 拥有于 owner 的次级弹窗：保证测试 findChild 始终可访问所有合规字段。
    context_dialog = new QDialog(owner);
    context_dialog->setWindowTitle(u"会话身份、人工工况与维护者批准"_s);
    context_dialog->resize(620, 420);
    auto* ctx_layout = new QVBoxLayout(context_dialog);
    auto* modeRow = new QFormLayout;
    sourceMode = new QComboBox;
    sourceMode->addItems({u"实板测量"_s, u"模拟演练"_s});
    boardId = new QLineEdit;
    pcbRevision = new QLineEdit;
    motorName = new QLineEdit;
    boardId->setObjectName(u"guideBoardId"_s);
    boardId->setPlaceholderText(u"有 UID 时可留空"_s);
    contextIdentity = Line({}, u"muted"_s);
    ctx_layout->addWidget(contextIdentity);
    modeRow->addRow(u"数据来源"_s, sourceMode);
    modeRow->addRow(u"板卡标识"_s, boardId);
    modeRow->addRow(u"PCB 修订"_s, pcbRevision);
    modeRow->addRow(u"电机 / 装配"_s, motorName);
    modeRow->addRow(u"装配工况"_s, purpose);
    ctx_layout->addLayout(modeRow);
    auto* extra = new QToolButton;
    extra->setText(u"供电、机械与其他工况（JSON）"_s);
    extra->setCheckable(true);
    ctx_layout->addWidget(extra, 0, Qt::AlignLeft);
    context_editor = new QPlainTextEdit(context_dialog);
    context_editor->setObjectName(u"guideContext"_s);
    context_editor->hide();
    QObject::connect(extra, &QToolButton::toggled, context_editor,
                     &QWidget::setVisible);
    ctx_layout->addWidget(context_editor, 1);
    contextError = Line({}, u"muted"_s);
    contextError->setWordWrap(true);
    ctx_layout->addWidget(contextError);
    displayContext({});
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
    const auto editContext = [this](bool updating) {
      const auto doc =
          QJsonDocument::fromJson(context_editor->toPlainText().toUtf8());
      if (!doc.isObject()) throw std::runtime_error("上下文必须是 JSON 对象");
      auto object = doc.object();
      object["board_id"] = boardId->text().trimmed();
      object["pcb_revision"] = pcbRevision->text().trimmed();
      object["simulation"] = sourceMode->currentIndex() == 1;
      if (object.contains("assembly") && !object.value("assembly").isObject())
        throw std::runtime_error("assembly 须为 JSON 对象");
      auto assembly = object.value("assembly").toObject();
      if (!motorName->text().trimmed().isEmpty())
        assembly["motor"] = motorName->text().trimmed();
      object["assembly"] = assembly;
      object["approvals"] =
          updating && session ? session->context().approvals : QJsonObject{};
      object["parameters"] =
          updating && session ? session->context().parameters : QJsonObject{};
      return ::guide::parseContext(object);
    };
    addDlgBtn(
        ctx_btns, context_dialog, u"创建会话"_s, u"guideCreate"_s,
        [this, editContext] {
          try {
            const auto context = editContext(false);
            const auto dir =
                QFileDialog::getExistingDirectory(owner, u"选择新会话目录"_s);
            QString error;
            if (!dir.isEmpty()) {
              if (owner->createSession(dir, context, &error))
                context_dialog->accept();
              else
                showError(error);
            }
          } catch (const std::exception& error) {
            showError(QString::fromUtf8(error.what()));
          }
        });
    addDlgBtn(ctx_btns, context_dialog, u"打开 / 继续"_s, u"guideOpen"_s,
              [this] {
                const auto dir = QFileDialog::getExistingDirectory(
                    owner, u"选择 session.json 所在目录"_s);
                QString error;
                if (!dir.isEmpty()) {
                  if (owner->openSession(dir, &error))
                    context_dialog->accept();
                  else
                    showError(error);
                }
              });
    addDlgBtn(
        ctx_btns, context_dialog, u"更新人工工况"_s, u"guideUpdateContext"_s,
        [this, editContext] {
          try {
            QString error;
            if (owner->updateSessionContext(editContext(true), &error))
              context_dialog->accept();
            else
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
    auto* dialog_layout = new QVBoxLayout(evidence_dialog);
    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    auto* body = new QWidget;
    auto* ev_layout = new QVBoxLayout(body);
    scroll->setWidget(body);
    dialog_layout->addWidget(scroll);
    ev_layout->addWidget(face_controls);
    auto* conditions = new QToolButton;
    conditions->setText(u"显示判据、准入与依赖详情"_s);
    conditions->setCheckable(true);
    ev_layout->addWidget(conditions, 0, Qt::AlignLeft);
    dependency_detail = Line({}, u"guideDependencyDetails"_s);
    dependency_detail->setWordWrap(true);
    dependency_detail->hide();
    ev_layout->addWidget(dependency_detail);
    QObject::connect(conditions, &QToolButton::toggled, dependency_detail,
                     &QWidget::setVisible);
    criteria_text = Line({}, u"guideCriteria"_s);
    criteria_text->setWordWrap(true);
    criteria_text->hide();
    ev_layout->addWidget(criteria_text);
    QObject::connect(conditions, &QToolButton::toggled, criteria_text,
                     &QWidget::setVisible);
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
    out_of_limit = new QCheckBox(u"观察到异常（即使读数在范围内也判为失败）"_s,
                                 evidence_dialog);
    out_of_limit->setObjectName(u"guideObservedAnomaly"_s);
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
    dialog_layout->addWidget(close_ev, 0, Qt::AlignRight);

    QObject::connect(approval_trigger, &QPushButton::clicked, owner,
                     [this] { load_approval_button->click(); });
    QObject::connect(detail_button, &QPushButton::clicked, owner, [this] {
      evidence_dialog->show();
      evidence_dialog->raise();
    });
  }

  void connectControls(QButtonGroup* face_group) {
    QObject::connect(reference_toggle, &QToolButton::toggled, owner,
                     [this] { chooseMeasurement(); });
    QObject::connect(record_fields[u"reading"_s], &QLineEdit::textChanged,
                     owner, [this] { refreshReading(); });
    QObject::connect(face_group, &QButtonGroup::idClicked, owner,
                     [this](int face_idx) {
                       display_face = static_cast<size_t>(face_idx);
                       updateBoardScene();
                     });
    QObject::connect(purpose, &QComboBox::currentIndexChanged, owner, [this] {
      clearPreparation();
      refreshWorkflow();
    });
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
      record.verdict =
          quickReading() ? u"pending"_s : verdict->currentData().toString();
      record.instrument = record_fields[u"instrument"_s]->text();
      record.probe = record_fields[u"probe"_s]->text();
      record.point = record_fields[u"point"_s]->text();
      record.reference = record_fields[u"reference"_s]->text();
      record.unit = record_fields[u"unit"_s]->text();
      record.note = record_fields[u"note"_s]->text();
      if (!quickReading())
        record.attempt_id = record_fields[u"attempt"_s]->text();
      record.attachments = record_fields[u"attachments"_s]->text().split(
          u';', Qt::SkipEmptyParts);
      record.events =
          record_fields[u"events"_s]->text().split(u';', Qt::SkipEmptyParts);
      record.related_attempts = record_fields[u"related"_s]->text().split(
          u';', Qt::SkipEmptyParts);
      record.stop_confirmed = !quickReading() && stop_confirmed->isChecked();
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
      QString result;
      if (quickReading()) {
        if (!record.reading && !(record.observed_out_of_limit &&
                                 (!record.note.trimmed().isEmpty() ||
                                  !record.attachments.isEmpty()))) {
          showError(u"请填写读数，或补充无法测量的异常说明。"_s);
          return;
        }
        result = record.observed_out_of_limit ? u"人工观察到异常"_s
                                              : reading_hint->text();
        if (!record.note.isEmpty()) record.note += u" · "_s;
        record.note += result;
      }
      QString error;
      if (!owner->recordMeasurement(record, &error)) {
        showError(error);
        return;
      }
      if (quickReading()) {
        resetEvidenceFields();
        session_status->setText(
            u"已记录 %1 · %2"_s.arg(task_title->text(), result));
      }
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

  void resetEvidenceFields() {
    for (auto it = record_fields.cbegin(); it != record_fields.cend(); ++it)
      if (it.key() != u"unit"_s) it.value()->clear();
    verdict->setCurrentIndex(0);
    stop_confirmed->setChecked(false);
    out_of_limit->setChecked(false);
  }

  struct EvidenceDraft {
    QMap<QString, QString> fields;
    int verdict = 0;
    bool stopped = false;
    bool abnormal = false;
  };

  void selectDraft(const QString& key) {
    if (evidence_key == key) return;
    history_toggle->setChecked(false);
    if (!evidence_key.isEmpty()) {
      auto& previous = evidence_drafts[evidence_key];
      for (auto it = record_fields.cbegin(); it != record_fields.cend(); ++it)
        previous.fields[it.key()] = it.value()->text();
      previous.verdict = verdict->currentIndex();
      previous.stopped = stop_confirmed->isChecked();
      previous.abnormal = out_of_limit->isChecked();
    }
    evidence_key = key;
    resetEvidenceFields();
    const auto found = evidence_drafts.constFind(key);
    if (found != evidence_drafts.cend()) {
      for (auto it = found->fields.cbegin(); it != found->fields.cend(); ++it)
        record_fields[it.key()]->setText(it.value());
      verdict->setCurrentIndex(found->verdict);
      stop_confirmed->setChecked(found->stopped);
      out_of_limit->setChecked(found->abnormal);
    }
    const QSignalBlocker blocker(reference_toggle);
    reference_toggle->setChecked(false);
  }

  void clearEvidenceDrafts() {
    evidence_drafts.clear();
    evidence_key.clear();
    resetEvidenceFields();
  }

  void clearDrafts() {
    clearEvidenceDrafts();
    param_drafts.clear();
    for (auto* field : parameter_fields) {
      const QSignalBlocker blocker(field);
      field->clear();
    }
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
    const bool onDaily = workspace->currentWidget() == daily;
    const bool onCalibration = workspace->currentWidget() == calibration;
    session_status->setText(message);
    session_status->setVisible(!onDaily && !onCalibration &&
                               !message.isEmpty());
    if (onCalibration) calibration->showMessage(message);
    if (onDaily) daily->showMessage(message);
  }

  void showError(const QString& error) {
    notify(error);
    if (context_dialog->isVisible()) contextError->setText(error);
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
    task_context->setText(
        u"台架　%1"_s.arg(task->bench[u"setup"_s].toString()));
    {
      const QSignalBlocker blocker(measurements);
      const auto prev_m = measurements->currentData().toString();
      measurements->clear();
      for (const auto& m : task->measurements) {
        const auto* meta =
            id == u"power.first-dcbus"_s ? FindPowerMeta(m.id) : nullptr;
        const QString text = meta ? QString::fromUtf16(meta->label) : m.id + u" · "_s + m.description;
        measurements->addItem(text, m.id);
        measurements->setItemData(measurements->count() - 1, m.id, Qt::ToolTipRole);
      }
      const int idx = measurements->findData(prev_m);
      if (idx >= 0) measurements->setCurrentIndex(idx);
    }
    options_editor->setPlainText(
        jsonText(task->action[u"defaults"_s].toObject()));
    syncParameterStage(id);
    chooseMeasurement();
    refreshWorkflow();
  }

  void chooseMeasurement() {
    const auto* task = catalog.task(current_task);
    if (!task) return;
    const auto id = measurements->currentData().toString();
    for (const auto& m : task->measurements) {
      if (m.id != id) continue;
      selectDraft(current_task + u"/"_s + id);
      record_fields[u"unit"_s]->setText(m.unit);
      const auto criterion = task->criteria[m.criterion].toObject();
      const auto approval_key = criterion[u"approval_key"_s].toString();
      const auto approval =
          session ? session->context().approvals[approval_key].toObject()
                  : QJsonObject{};
      criteria_text->setText(
          u"测项：%1\n判据来源键：%2\n设计目标仅供展示，不生成容差。缺维护者批准/阈值/定位或分辨率，结果保持 pending。\n判据：%3\n批准配置：%4"_s
              .arg(m.description, approval_key, jsonText(criterion),
                   jsonText(approval)));
      const bool reference_task =
          task->id == u"fw.flash"_s || task->id == u"sense.static"_s;
      reference_toggle->setVisible(reference_task);
      QString scene_id = m.scene;
      if (reference_task && reference_toggle->isChecked())
        scene_id =
            task->id == u"fw.flash"_s ? u"aux-power"_s : u"current-sense"_s;
      const auto* meta =
          task->id == u"power.first-dcbus"_s ? FindPowerMeta(id) : nullptr;
      task_title->setText(
          meta                             ? QString::fromUtf16(meta->label)
          : task->measurements.size() == 1 ? task->title
          : m.id.startsWith(u"channel-"_s)
              ? u"通道 %1"_s.arg(m.id.sliced(8))
              : m.description.section(u'：', 0, 0).section(u'；', 0, 0));
      QString parent_title = task->measurements.size() == 1 ? task->id : task->title;
      if (meta) {
        parent_title = meta->in_vgs_group ? u"首次供电 / 六路 Vgs 静态关断"_s
                     : m.unit == u"V"_s ? u"首次供电 / 电源轨"_s : u"首次供电"_s;
      }
      region->setText(parent_title);
      region->setToolTip(task->id);
      measurement_label->setVisible(task->measurements.size() > 1);
      measurement_description->setText(m.description);
      measurements->setVisible(task->measurements.size() > 1);
      current = -1;
      candidate.reset();
      const auto* scene = catalog.scene(scene_id);
      board_area->setVisible(scene != nullptr);
      method_heading->setText(scene && !reference_task ? u"测点定位"_s
                                                       : u"本项检查"_s);
      measurement_description->setVisible(scene != nullptr);
      face_controls->setVisible(scene != nullptr);
      if (scene) {
        for (int i = 0; i < guide.scenes.size(); ++i) {
          if (guide.scenes[i].id == scene_id) {
            select(i);
            refreshWorkflow();
            return;
          }
        }
        display_face = scene->face == u"back"_s ? 1u : 0u;
        candidate = Scene{scene->id,    scene->title,      scene->red.component,
                          display_face, scene->roi,        {},
                          {},           scene->limitation, false};
        detail->setOverview(false);
        probe_details->setText(
            u"红：%1.%2 / %3\n黑：%4.%5 / %6\n无可靠 contact，仅作元件区域定位。"_s
                .arg(scene->red.component, scene->red.pin,
                     scene->red.schematic_net, scene->black.component,
                     scene->black.pin, scene->black.schematic_net));
        instructions->setText(scene->limitation);
      } else {
        detail->setOverview(true);
        probe_details->setText(m.localization_required
                                   ? u"无可靠工程触点，映射未齐全。"_s
                                   : QString{});
        instructions->setText(m.description);
      }
      updateBoardScene();
      detail->setAccessibleDescription(probe_details->text() + u"\n"_s +
                                       instructions->text());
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
    face->setText(u"整板位置 · %1"_s.arg(guide.faces[display_face].label));
    face->adjustSize();
    face->show();
    detail->minimap()->setAccessibleDescription(face->text());
    face_front->setChecked(display_face == 0);
    face_back->setChecked(display_face == 1);
    QString tag;
    if (!active_scene) {
      tag = u"%1 · 不可板图定位（无可靠映射）"_s.arg(guide.faces[display_face].label);
    } else if (wrong_face) {
      tag = u"当前显示%1；本测点位于%2"_s.arg(
          guide.faces[display_face].label, guide.faces[target_face].label);
    } else if (active_scene->precise) {
      const auto red = active_scene->red.label.section(u'.', 0, 0);
      const auto black = active_scene->black.label.section(u'.', 0, 0);
      tag = u"工程触点 · "_s + (red == black ? red : red + u" / "_s + black);
    } else {
      tag = u"候选区域 · "_s + active_scene->region;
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
    if (spin) spin->setAppearance(appearance);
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

  const ::guide::Measurement* selectedMeasure() const {
    const auto* task = catalog.task(current_task);
    const auto id = measurements->currentData().toString();
    if (task)
      for (const auto& m : task->measurements)
        if (m.id == id) return &m;
    return nullptr;
  }

  bool quickReading() const {
    const auto* m = selectedMeasure();
    return m && !m->unit.isEmpty() &&
           catalog.task(current_task)->action.isEmpty();
  }

  void refreshReading() {
    const auto* m = selectedMeasure();
    const bool numeric = m && !m->unit.isEmpty();
    const bool quick = quickReading();
    const bool writable = m && session && !busy && !session->outputUnknown();
    record_button->setEnabled(writable);
    record_button->setText(quick ? u"记录读数"_s : u"追加本测项记录"_s);
    reading_label->setVisible(numeric);
    reading_label->setText(numeric ? u"读数　%1"_s.arg(m->unit) : QString{});
    record_fields[u"reading"_s]->setVisible(numeric);
    record_fields[u"unit"_s]->hide();
    reading_hint->setVisible(numeric);
    verdict->setVisible(!quick);
    stop_confirmed->setVisible(!quick);
    if (!numeric) return;
    const auto criterion =
        catalog.task(current_task)->criteria[m->criterion].toObject();
    const auto key = criterion[u"approval_key"_s].toString();
    const auto approval =
        session ? session->context().approvals[key].toObject() : QJsonObject{};
    const auto raw = record_fields[u"reading"_s]->text().trimmed();
    bool ok = false;
    const double value = raw.toDouble(&ok);
    if (!raw.isEmpty() && (!ok || !std::isfinite(value))) {
      reading_hint->setText(u"读数须为有限数值。"_s);
      return;
    }
    const auto range = ::guide::compareReading(approval, value);
    if (range == ::guide::ReadingRange::Unapproved) {
      reading_hint->setText(session ? u"缺本测项批准范围，读数可记录，判定待补。"_s
                                   : u"打开会话后可核对批准范围并记录读数。"_s);
      return;
    }
    QStringList bounds;
    if (approval["minimum"].isDouble())
      bounds << u"≥ %1"_s.arg(approval["minimum"].toDouble());
    if (approval["maximum"].isDouble())
      bounds << u"≤ %1"_s.arg(approval["maximum"].toDouble());
    QString text = u"批准范围 %1 %2"_s.arg(bounds.join(u"，"_s), m->unit);
    if (!raw.isEmpty())
      text += range == ::guide::ReadingRange::Outside ? u" · 越限，记录为失败"_s
                                                      : u" · 读数在范围内"_s;
    reading_hint->setText(text);
  }

  void refreshWorkflow() {
    const auto* task = catalog.task(current_task);
    refreshReading();
    unknown_banner->setVisible(session && session->outputUnknown());
    refreshDaily();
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
    const bool quick = quickReading();
    QString quick_blocker;
    operation_title->setText(quick ? u"测量记录"_s : u"操作与准入"_s);
    manual_confirmation->setVisible(!quick);
    preparation_text->setVisible(!quick);
    inspect_button->setVisible(!quick);
    approval_trigger->setVisible(!quick);
    approval_badge->setVisible(!quick);
    recovery_button->setVisible(!quick && session && session->outputUnknown());
    cancel_button->setVisible(busy);
    waves_button->setVisible(!quick);
    detail_button->setText(quick ? u"补充异常或附件…"_s : u"附件与详细字段…"_s);
    history->setVisible(!quick || history_toggle->isChecked());
    quick_spacer->setVisible(quick);
    QString state = u"未打开会话 · 准入与判据待载入会话后核验"_s;
    QString eval_tone = u"info"_s;
    bool permitted = false;
    if (session) {
      const auto evaluation = session->evaluate(current_task);
      if (quick && task->kind == u"manual-hazard"_s &&
          !evaluation.blockers.isEmpty() && !session->outputUnknown())
        quick_blocker =
            u"带电条件待核对 · %1"_s.arg(evaluation.blockers.front());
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
    dependency_detail->setText(
        u"台架限制：%1\n仪器：%2\n参考：%3\n%4\n%5"_s.arg(
            task->bench["limitations"].toString(),
            strings(task->bench["instruments"]).join(u"；"_s),
            task->bench["reference"].toString(), preparation_text->text(),
            state));
    evaluation_banner->setVisible(!quick || !quick_blocker.isEmpty());
    evaluation_text->setText(quick ? quick_blocker : state);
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
        if (quick) {
          for (const auto& evidence : attempt.evidence) {
            if (evidence.measurement_id !=
                measurements->currentData().toString())
              continue;
            lines.prepend(u"%1 · %2 %3 · %4"_s.arg(
                evidence.utc.toLocalTime().toString(u"yyyy-MM-dd HH:mm:ss"_s),
                evidence.reading ? QString::number(*evidence.reading)
                                 : u"无读数"_s,
                evidence.unit,
                evidence.note.isEmpty() ? evidence.verdict : evidence.note));
          }
          continue;
        }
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
    history_toggle->setText(u"本测项记录（%1）"_s.arg(lines.size()));
    history_toggle->setVisible(quick && !lines.isEmpty());
    history->setPlainText(lines.join(u"\n"_s));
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

  WorkspaceStack* workspace = nullptr;
  QVBoxLayout* inset = nullptr;
  QButtonGroup* tabs = nullptr;
  GuideDailyPanel* daily = nullptr;
  GuideSpinPanel* spin = nullptr;
  GuideCalibrationPanel* calibration = nullptr;
  QWidget* detailPage = nullptr;
  QTreeWidget* historyList = nullptr;
  QLabel* historyEmpty = nullptr;
  QJsonObject deviceReadback;
  bool returnToStatus = false;
  QString returnTask;
  QString returnMeasurement;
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
  bool spin_busy = false;
  std::optional<Scene> candidate;
  size_t display_face = 0;
  QFrame* unknown_banner;
  QLabel* unknown_label;
  QComboBox* measurements;
  QDialog* context_dialog;
  QDialog* evidence_dialog;
  QPushButton* load_approval_button;
  QPlainTextEdit* context_editor;
  QComboBox* sourceMode;
  QLineEdit* boardId;
  QLineEdit* pcbRevision;
  QLineEdit* motorName;
  QLabel* contextIdentity;
  QLabel* contextError;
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
  QMap<QString, EvidenceDraft> evidence_drafts;
  QString evidence_key;
  QLabel* reading_label;
  QLabel* reading_hint;
  QLabel* method_heading;
  QLabel* measurement_label;
  QLabel* measurement_description;
  QLabel* operation_title;
  QLabel* dependency_detail;
  QPushButton* approval_trigger;
  QPushButton* detail_button;
  QToolButton* history_toggle;
  QWidget* quick_spacer;
  QMap<QString, QLineEdit*> parameter_fields;
  QMap<QString, QLabel*> parameter_readbacks;
  QMap<QString, QString> param_drafts;
  QComboBox* verdict;
  QCheckBox* stop_confirmed;
  QCheckBox* out_of_limit;
  Guide guide;
  ::guide::Catalog catalog;
  QFrame* stage_panel;
  QFrame* op_panel;
  QStackedWidget* stage_stack;
  QLabel* task_title;
  QLabel* task_context;
  QString current_task;
  QComboBox* purpose;
  QBoxLayout* columns;
  QWidget* board_area;
  QWidget* face_controls;
  QToolButton* reference_toggle;
  QPushButton* face_front;
  QPushButton* face_back;
  BoardView* detail;
  QLabel* region;
  QLabel* face;
  QLabel* probe_details;
  QLabel* instructions;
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

bool HardwareGuidePage::showFinalFrame() { return ui_ != nullptr; }

namespace {
bool PageError(QString* error, const QString& message) {
  if (error) *error = message;
  return false;
}
}  // namespace
void HardwareGuidePage::setAnimationsEnabled(bool) {}

void HardwareGuidePage::setAppearance(const AppearanceTheme& theme) {
  if (!ui_) return;
  ui_->appearance = theme;
  ui_->calibration->setAppearance(theme);
  for (auto* button : ui_->tabs->buttons())
    button->setIcon(SectionIcon(ui_->tabs->id(button), theme));
  ui_->applyAppearance();
}

void HardwareGuidePage::openSessionSettings() {
  if (!ui_ || ui_->busy) return;
  guide::Context context;
  if (ui_->session) {
    context = ui_->session->context();
  } else {
    const auto info = ui_->deviceReadback.value(u"info"_s).toObject();
    context.uid = info.value(u"board_uid"_s).toString();
    context.firmware = guide::firmwareIdentity(info);
    context.simulation = ui_->connection_simulation;
  }
  ui_->displayContext(context);
  ui_->context_dialog->open();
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
  ui_->displayContext(context);
  ui_->notify(
      directory + (context.simulation ? u" · simulation（不构成实板通过）"_s
                                      : u" · 实板证据会话"_s));
  ui_->refreshWorkflow();
  ui_->refreshSection();
  emit sessionChanged();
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
  ui_->displayContext(ui_->session->context());
  ui_->notify(directory + u" · 已恢复历史；不会自动续跑。"_s);
  ui_->refreshWorkflow();
  ui_->refreshSection();
  emit sessionChanged();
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
  const bool changed = guide::contextJson(context) !=
                       guide::contextJson(ui_->session->context());
  if (!ui_->session->updateContext(context, error)) return false;
  if (changed) ui_->clearEvidenceDrafts();
  ui_->clearPreparation();
  ui_->displayContext(context);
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
  ui_->displayContext(context);
  ui_->chooseMeasurement();
  return true;
}
bool HardwareGuidePage::selectTask(const QString& id) {
  return ui_ && ui_->openDetail(id, {});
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
  if (ui_->session->outputUnknown())
    return PageError(error,
                     u"输出状态未知：独立断电并新连接核对后人工恢复。"_s);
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
  ui_->notify(u"已追加："_s + record.attempt_id +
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
  if (!recovering && guide::contextJson(context) !=
                         guide::contextJson(ui_->session->context())) {
    if (!ui_->session->updateContext(context, &error)) {
      ui_->showError(error);
      return;
    }
    ui_->clearEvidenceDrafts();
  }
  ui_->preparation = preparation;
  ui_->prepared_task = task_id;
  ui_->session->setReadback(preparation.readback);
  ui_->session->confirmPreparation(
      task_id, Ui::strings(ui_->catalog.task(task_id)->prepare[u"manual"_s]),
      preparation.device_conditions);
  ui_->manual_confirmation->setChecked(true);
  ui_->displayContext(context);
  ui_->notify(preparation.message);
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
  ui_->active_attempt.clear();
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
  ui_->notify(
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
  ui_->notify(result.message);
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
  if ((ui_->connection_available && !available && !ui_->busy) ||
      simulation != ui_->connection_simulation) {
    ui_->calibration->setSnapshot({});
    ui_->calibration->showMessage({});
  }
  if (simulation != ui_->connection_simulation || (!available && !ui_->busy))
    ui_->clearPreparation();
  ui_->connection_available = available;
  ui_->connection_simulation = simulation;
  ui_->refreshWorkflow();
}
void HardwareGuidePage::invalidatePreparation() {
  if (!ui_) return;
  ui_->clearPreparation();
  ui_->refreshWorkflow();
}
void HardwareGuidePage::setBusy(bool busy) {
  if (!ui_) return;
  ui_->busy = busy;
  const bool navLocked = ui_->busy || ui_->spin_busy;
  for (auto* button : ui_->operation_buttons) button->setEnabled(!navLocked);
  ui_->context_editor->setReadOnly(navLocked);
  ui_->options_editor->setReadOnly(navLocked);
  for (auto* field : ui_->record_fields) field->setReadOnly(navLocked);
  ui_->record_fields[u"unit"_s]->setReadOnly(true);
  for (auto* field : ui_->parameter_fields) field->setReadOnly(navLocked);
  ui_->manual_confirmation->setEnabled(!navLocked);
  ui_->action_confirmation->setEnabled(!navLocked);
  ui_->verdict->setEnabled(!navLocked);
  ui_->stop_confirmed->setEnabled(!navLocked);
  ui_->out_of_limit->setEnabled(!navLocked);
  ui_->reboot_confirmed->setEnabled(!navLocked);
  for (auto* button : ui_->tabs->buttons()) button->setEnabled(!navLocked);
  ui_->measurements->setEnabled(!navLocked);
  ui_->purpose->setEnabled(!navLocked);
  ui_->refreshWorkflow();
}
void HardwareGuidePage::setSpinBusy(bool active) {
  if (!ui_) return;
  ui_->spin_busy = active;
  setBusy(ui_->busy);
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
  ui_->session_status->setToolTip(Ui::jsonText(progress));
}
void HardwareGuidePage::setDeviceReadback(const QJsonObject& info,
                                          const QJsonObject& status,
                                          const QJsonObject& readiness) {
  if (!ui_) return;
  ui_->deviceReadback = {
      {u"info"_s, info}, {u"status"_s, status}, {u"readiness"_s, readiness}};
  if (ui_->spin) ui_->spin->setDeviceReadback(info, status, readiness);
  ui_->refreshDaily();
}

bool HardwareGuidePage::openTaskFromStatus(const QString& task_id,
                                           const QString& measurement_id) {
  if (!ui_) return false;
  const bool wasDetail = ui_->workspace->currentWidget() == ui_->detailPage;
  const QString oldTask = wasDetail ? selectedTask() : QString{};
  const QString oldMeasure = wasDetail ? selectedMeasurement() : QString{};
  if (!ui_->openDetail(task_id, measurement_id)) return false;
  ui_->returnToStatus = true;
  ui_->returnTask = oldTask;
  ui_->returnMeasurement = oldMeasure;
  return true;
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
  if (!ui_ || ui_->busy) return;
  ui_->showSection(Ui::Section::Diagnose);
  const auto task = taskForReason(reason);
  if (!task.isEmpty()) {
    ui_->openDetail(task, {});
  } else {
    ui_->clearPreparation();
    ui_->refreshWorkflow();
  }
  ui_->notify(u"设备返回原因："_s + reason);
}

void HardwareGuidePage::resizeEvent(QResizeEvent* event) {
  QScrollArea::resizeEvent(event);
  if (ui_) {
    const auto scale = ProportionalUi::factorFor(this);
    const bool narrow = width() / scale < 860;
    ui_->inset->setContentsMargins(
        qRound((narrow ? 12 : 16) * scale), qRound(8 * scale),
        qRound((narrow ? 12 : 16) * scale), qRound(8 * scale));
    ui_->columns->setDirection(narrow ? QBoxLayout::TopToBottom
                                      : QBoxLayout::LeftToRight);
  }
}
