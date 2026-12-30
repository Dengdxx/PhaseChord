/** @file hardware_guide_view_model.cpp
 *  @brief 实现设备调试子工作区的导航路由、静态测点校验与板图定位状态组装。
 */

#include "hardware_guide/hardware_guide_view_model.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QResource>
#include <algorithm>
#include <array>
#include <utility>

#include "appearance/appearance.hpp"
#include "hardware_guide/guide_measurement_labels.hpp"
#include "hardware_guide/packed_pcb_image.hpp"

using namespace Qt::StringLiterals;

namespace {

const QString kResourceRoot = u":/hardware-guide/"_s;
const std::array<QString, 2> kFaceKeys{u"front"_s, u"back"_s};

struct FaceInfo {
  QString label;
  QString asset;
  QSize size;
};

struct ProbeInfo {
  QPointF point;
  QString label;
  QString description;
};

struct SceneInfo {
  QString id;
  QString title;
  QString region;
  size_t face = 0;
  QRectF roi;
  ProbeInfo black;
  ProbeInfo red;
  QString instructions;
  bool precise = true;
};

struct GuideData {
  QString notice;
  std::array<FaceInfo, 2> faces;
  QList<SceneInfo> scenes;
  QMap<QString, QRectF> local_views;
  double padding = 1.0;
};

ProbeInfo ReadProbe(const QJsonObject& object, const QJsonObject& map,
                    const QString& face) {
  const QString reference = object.value(u"component"_s).toString();
  const QJsonObject component =
      map.value(u"components"_s).toObject().value(reference).toObject();
  const QJsonObject pad = component.value(u"pads"_s)
                              .toObject()
                              .value(object.value(u"pad_id"_s).toString())
                              .toObject();
  const QString pin = object.value(u"pin"_s).toString();
  const QString net = object.value(u"net"_s).toString();
  const QJsonArray point = pad.value(u"contact_image_px"_s).toArray();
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

QString LoadGuide(GuideData& guide) {
  struct CachedGuide {
    GuideData guide;
    QString error;
  };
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
    for (auto it = viewports.constBegin(); it != viewports.constEnd(); ++it) {
      const auto box = it.value().toArray();
      if (box.size() == 4) {
        result.guide.local_views.insert(
            it.key(), QRectF(box[0].toDouble(), box[1].toDouble(),
                             box[2].toDouble(), box[3].toDouble()));
      }
    }
    const QString map_name = board.value(u"component_map"_s).toString();
    const auto& map = guide::builtInComponentsJson();
    if (result.guide.notice.isEmpty() || map_name != u"components.json"_s ||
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
      if (face.label.isEmpty() || face.size.isEmpty() ||
          image_size.size() != 2 ||
          image_size[0].toInt() != face.size.width() ||
          image_size[1].toInt() != face.size.height() ||
          QResource(face.asset).uncompressedSize() <= kPackedPcbHeaderSize) {
        result.error = u"%1 板图缺失或尺寸与测点配置不符。"_s.arg(kFaceKeys[i]);
        return result;
      }
    }

    result.guide.padding = json.value(u"animation"_s)
                               .toObject()
                               .value(u"focus_padding"_s)
                               .toDouble();
    if (result.guide.padding < 1.0) {
      result.error = u"板图局部留白无效。"_s;
      return result;
    }

    const auto scenes = json.value(u"tests"_s).toArray();
    for (const auto value : scenes) {
      const auto config = value.toObject();
      const QString face = config.value(u"face"_s).toString();
      const auto it = std::find(kFaceKeys.begin(), kFaceKeys.end(), face);
      if (it == kFaceKeys.end()) {
        result.error = u"测试项目引用了未知板面：%1。"_s.arg(face);
        return result;
      }
      const auto roi = config.value(u"roi"_s).toObject();
      const auto probes = config.value(u"probes"_s).toObject();
      SceneInfo scene{
          config.value(u"id"_s).toString(),
          config.value(u"title"_s).toString(),
          config.value(u"region_name"_s).toString(),
          static_cast<size_t>(it - kFaceKeys.begin()),
          {roi.value(u"x"_s).toDouble(-1), roi.value(u"y"_s).toDouble(-1),
           roi.value(u"width"_s).toDouble(), roi.value(u"height"_s).toDouble()},
          ReadProbe(probes.value(u"black"_s).toObject(), map, face),
          ReadProbe(probes.value(u"red"_s).toObject(), map, face),
          config.value(u"instructions"_s).toString()};
      const QRectF board_rect(0, 0, image_size[0].toInt(),
                              image_size[1].toInt());
      if (scene.id.isEmpty() || scene.title.isEmpty() ||
          scene.region.isEmpty() || scene.roi.isEmpty() ||
          !board_rect.contains(scene.roi) ||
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

QStringList StringsFromJsonArray(const QJsonValue& value) {
  QStringList result;
  for (const auto& item : value.toArray()) result.append(item.toString());
  return result;
}

}  // namespace

struct HardwareGuideViewModel::Impl {
  GuideData guide;
  int current_scene_index = -1;
  std::optional<SceneInfo> candidate_scene;
};

HardwareGuideViewModel::HardwareGuideViewModel(QObject* parent)
    : QObject(parent),
      d_(std::make_unique<Impl>()),
      calibration_(this),
      spin_(this) {
  load_error_ = LoadGuide(d_->guide);
  if (load_error_.isEmpty() && !catalog_.loadBuiltIn()) {
    load_error_ = catalog_.errors().first().message;
  }
  library_ = std::make_unique<GuideLibraryViewModel>(catalog_, this);

  board_notice_ = u"%1 / %2 工程板图 · 尚未实板核对"_s.arg(
      catalog_.pcb()[u"board"_s].toString(),
      catalog_.pcb()[u"pcb"_s].toString());
  padding_ = d_->guide.padding;

  connect(&calibration_, &GuideCalibrationViewModel::cancelRequested, this,
          &HardwareGuideViewModel::cancelRequested);
  connect(&spin_, &GuideSpinViewModel::statusDetailsRequested, this,
          &HardwareGuideViewModel::statusDetailsRequested);
  connect(
      library_.get(), &GuideLibraryViewModel::taskRequested, this,
      [this](const QString& id, const QString& m) { routeTask(id, m, false); });
  connect(library_.get(), &GuideLibraryViewModel::statusRequested, this,
          &HardwareGuideViewModel::statusDetailsRequested);

  setAppearance(AppearanceTheme{});
  refreshCalibration();
  spin_.setConnectionState(false, false, false, false);
}

HardwareGuideViewModel::~HardwareGuideViewModel() = default;

QString HardwareGuideViewModel::selectedMeasurement() const {
  if (selected_measurement_index_ >= 0 &&
      selected_measurement_index_ < measurement_ids_.size()) {
    return measurement_ids_.at(selected_measurement_index_);
  }
  return {};
}

void HardwareGuideViewModel::showSection(int index) {
  if (index < 0 || index > 2) return;
  if (active_section_ == index && !detail_visible_) return;
  active_section_ = index;
  detail_visible_ = false;
  return_to_status_ = false;
  return_task_.clear();
  return_measurement_.clear();
  status_notice_.clear();
  status_notice_tooltip_.clear();
  emit stateChanged();
  if (index == 1) emit spinSectionEntered();
  if (index == 0 && !calibration_.hasFreshSnapshot()) {
    emit calibration_.readRequested();
  }
}

void HardwareGuideViewModel::goBack() {
  if (busy_ || spin_busy_) return;
  const bool reopen_status = return_to_status_;
  const QString old_task = return_task_;
  const QString old_measurement = return_measurement_;
  showSection(active_section_);
  if (reopen_status) {
    if (!old_task.isEmpty()) openDetail(old_task, old_measurement);
    emit statusDetailsRequested();
  }
}

void HardwareGuideViewModel::selectMeasurementIndex(int index) {
  if (busy_ || spin_busy_) return;
  if (index < 0 || index >= measurement_ids_.size()) return;
  if (selected_measurement_index_ == index) return;
  selected_measurement_index_ = index;
  chooseMeasurement();
}

void HardwareGuideViewModel::setReferenceToggleChecked(bool checked) {
  if (reference_toggle_checked_ == checked) return;
  reference_toggle_checked_ = checked;
  chooseMeasurement();
}

void HardwareGuideViewModel::setDisplayFace(int face_index) {
  if (face_index < 0 || face_index > 1) return;
  const size_t next = static_cast<size_t>(face_index);
  if (display_face_ == next) return;
  display_face_ = next;
  updateBoardScene();
}

void HardwareGuideViewModel::setOverview(bool ov) {
  if (overview_ == ov) return;
  overview_ = ov;
  emit stateChanged();
}

void HardwareGuideViewModel::toggleOverview() { setOverview(!overview_); }

bool HardwareGuideViewModel::showFinalFrame() const {
  if (!detail_visible_ || !active_scene_present_) return true;
  const FaceInfo& face = d_->guide.faces[display_face_];
  const QByteArray packed = QResource(face.asset).uncompressedData();
  return !DecodePackedPcbImage(packed, face.size).isNull();
}

void HardwareGuideViewModel::setAppearance(const AppearanceTheme& theme) {
  minimap_border_color_ = theme.panelMuted(QColor(u"#c9c6b9"_s));
  spin_.setAppearance(theme);
  calibration_.setAppearance(theme);
  emit appearanceChanged();
}

bool HardwareGuideViewModel::selectTask(const QString& id) {
  return openDetail(id, {});
}

bool HardwareGuideViewModel::selectMeasurement(const QString& id) {
  if (busy_ || spin_busy_) return false;
  const int index = measurement_ids_.indexOf(id);
  if (index < 0) return false;
  selected_measurement_index_ = index;
  chooseMeasurement();
  return true;
}

void HardwareGuideViewModel::setConnection(bool available, bool simulation) {
  setDeviceState(available, simulation, busy_, output_unknown_, busy_, {});
}

void HardwareGuideViewModel::setDeviceState(bool available, bool simulation,
                                            bool busy, bool unknown,
                                            bool spin_external_busy,
                                            const QString& link_label,
                                            bool status_or_local_write,
                                            bool spin_external_unknown) {
  if ((connection_available_ && !available && !busy) ||
      simulation != connection_simulation_) {
    calibration_.setSnapshot({});
    calibration_.showMessage({});
  }
  connection_available_ = available;
  connection_simulation_ = simulation;
  output_unknown_ = unknown;
  quiet_operation_ = status_or_local_write;
  busy_ = busy;
  refreshCalibration();
  spin_.setConnectionState(available || spin_busy_, simulation,
                           spin_external_busy, spin_external_unknown,
                           link_label, status_or_local_write);
  emit stateChanged();
}

void HardwareGuideViewModel::setSpinBusy(bool active) {
  if (spin_busy_ == active) return;
  spin_busy_ = active;
  refreshCalibration();
  emit stateChanged();
}

void HardwareGuideViewModel::updateProgress(const QJsonObject& progress) {
  const QString state = progress.value(u"state"_s).toString();
  if (state == u"calibration"_s && progress[u"cal_progress"_s].isDouble()) {
    calibration_.setProgress(progress[u"cal_progress"_s].toDouble());
  } else if (!state.isEmpty()) {
    notify(u"当前动作状态："_s + state);
  }
  status_notice_tooltip_ = QString::fromUtf8(
      QJsonDocument(progress).toJson(QJsonDocument::Indented));
  emit stateChanged();
}

void HardwareGuideViewModel::setDeviceReadback(const QJsonObject& info,
                                               const QJsonObject& status,
                                               const QJsonObject& readiness) {
  device_readback_ = {
      {u"info"_s, info}, {u"status"_s, status}, {u"readiness"_s, readiness}};
  spin_.setDeviceReadback(info, status, readiness);
  refreshCalibration();
}

bool HardwareGuideViewModel::openTaskFromStatus(const QString& task_id,
                                                const QString& measurement_id) {
  return routeTask(task_id, measurement_id, true);
}

QString HardwareGuideViewModel::taskForReason(const QString& reason) {
  static const QMap<QString, QString> kTasks{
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
  return kTasks.value(reason);
}

void HardwareGuideViewModel::navigateReason(const QString& reason) {
  if (busy_ || spin_busy_) return;
  if (reason == u"current_limit"_s || reason == u"trip_current"_s ||
      reason == u"pole_pairs"_s) {
    showSection(1);
    spin_.setBenchTab(true);
    notify(u"设备返回原因："_s + reason);
    return;
  }
  if (reason == u"calibration_voltage"_s ||
      reason == u"calibration_voltage_headroom"_s ||
      reason == u"calibration_current"_s || reason == u"calibration_settle"_s ||
      reason == u"calibration_speed"_s) {
    showSection(0);
    calibration_.selectLimit(
        reason == u"calibration_settle"_s    ? u"calibration_settle_s"_s
        : reason == u"calibration_speed"_s   ? u"calibration_speed_turns_s"_s
        : reason == u"calibration_current"_s ? u"calibration_current_a"_s
                                             : u"calibration_voltage_v"_s);
    notify(u"设备返回原因："_s + reason);
    return;
  }
  const QString task = taskForReason(reason);
  if (!task.isEmpty()) {
    routeTask(task, {}, false);
  } else {
    showSection(2);
  }
  notify(u"设备返回原因："_s + reason);
}

bool HardwareGuideViewModel::selectNode(const QString& id,
                                        const QString& measurement) {
  const auto* task = catalog_.task(id);
  if (!task || busy_ || spin_busy_) return false;
  if (!measurement.isEmpty() &&
      std::none_of(task->measurements.cbegin(), task->measurements.cend(),
                   [&](const auto& m) { return m.id == measurement; })) {
    return false;
  }
  if (id != current_task_) chooseTask(id);
  if (!measurement.isEmpty()) {
    const int idx = measurement_ids_.indexOf(measurement);
    if (idx >= 0) selected_measurement_index_ = idx;
  }
  chooseMeasurement();
  return true;
}

bool HardwareGuideViewModel::openDetail(const QString& id,
                                        const QString& measurement) {
  if (!selectNode(id, measurement)) return false;
  active_section_ = 2;
  detail_visible_ = true;
  emit stateChanged();
  return true;
}

bool HardwareGuideViewModel::routeTask(const QString& id,
                                       const QString& measurement,
                                       bool from_status) {
  if (busy_ || spin_busy_) return false;
  if (calibration_.selectTask(id)) {
    showSection(0);
    return true;
  }
  if (id == u"config.save"_s) {
    showSection(0);
    calibration_.selectTailStep(GuideCalibrationViewModel::SaveStep);
    return true;
  }
  if (id == u"config.bench-params"_s) {
    showSection(0);
    calibration_.selectLimit(u"calibration_voltage_v"_s);
    return true;
  }
  if (id == u"current.step"_s) {
    showSection(1);
    spin_.selectMode(guide::SpinMode::Current);
    return true;
  }
  if (id == u"config.position-params"_s || id == u"position.hold"_s ||
      id == u"position.small-move"_s) {
    showSection(1);
    spin_.selectMode(guide::SpinMode::Outer);
    return true;
  }
  const bool was_detail = detail_visible_;
  const QString old_task = was_detail ? current_task_ : QString{};
  const QString old_measure = was_detail ? selectedMeasurement() : QString{};
  if (!openDetail(id, measurement)) return false;
  return_to_status_ = from_status;
  return_task_ = from_status ? old_task : QString{};
  return_measurement_ = from_status ? old_measure : QString{};
  return true;
}

void HardwareGuideViewModel::chooseTask(const QString& id) {
  const auto* task = catalog_.task(id);
  if (!task) return;
  current_task_ = id;
  const QString setup_text = task->bench[u"setup"_s].toString();
  task_context_ =
      setup_text.isEmpty() ? QString{} : u"台架　%1"_s.arg(setup_text);

  const QString prev_m = selectedMeasurement();
  measurement_ids_.clear();
  measurement_options_.clear();
  for (const auto& m : task->measurements) {
    const auto* meta =
        id == u"power.first-dcbus"_s ? guide::FindPowerMeta(m.id) : nullptr;
    const QString text = meta ? QString::fromUtf16(meta->label)
                              : m.id + u" · "_s + m.description;
    measurement_ids_.append(m.id);
    measurement_options_.append(text);
  }
  const int prev_idx = measurement_ids_.indexOf(prev_m);
  selected_measurement_index_ =
      prev_idx >= 0 ? prev_idx : (measurement_ids_.isEmpty() ? -1 : 0);
  reference_toggle_checked_ = false;
  chooseMeasurement();
}

void HardwareGuideViewModel::chooseMeasurement() {
  const auto* task = catalog_.task(current_task_);
  if (!task) return;
  const QString id = selectedMeasurement();
  for (const auto& m : task->measurements) {
    if (m.id != id) continue;
    const bool reference_task =
        task->id == u"fw.flash"_s || task->id == u"sense.static"_s;
    reference_toggle_visible_ = reference_task;
    QString scene_id = m.scene;
    if (reference_task && reference_toggle_checked_) {
      scene_id =
          task->id == u"fw.flash"_s ? u"aux-power"_s : u"current-sense"_s;
    }
    const auto* meta =
        task->id == u"power.first-dcbus"_s ? guide::FindPowerMeta(id) : nullptr;
    task_title_ = meta ? QString::fromUtf16(meta->label)
                  : task->measurements.size() == 1 ? task->title
                  : m.id.startsWith(u"channel-"_s)
                      ? u"通道 %1"_s.arg(m.id.sliced(8))
                      : m.description.section(u'：', 0, 0).section(u'；', 0, 0);
    QString parent_title =
        task->measurements.size() == 1 ? task->id : task->title;
    if (meta) {
      parent_title = meta->in_vgs_group ? u"首次供电 / 六路 Vgs 静态关断"_s
                     : m.unit == u"V"_s ? u"首次供电 / 电源轨"_s
                                        : u"首次供电"_s;
    }
    region_title_ = parent_title;
    region_tooltip_ = task->id;
    measurement_description_ = m.description;
    d_->current_scene_index = -1;
    d_->candidate_scene.reset();

    const auto* scene = catalog_.scene(scene_id);
    method_heading_ = scene && !reference_task ? u"测点定位"_s : u"本项检查"_s;
    if (scene) {
      bool found_static = false;
      for (int i = 0; i < d_->guide.scenes.size(); ++i) {
        if (d_->guide.scenes[i].id == scene_id) {
          d_->current_scene_index = i;
          const auto& s = d_->guide.scenes[i];
          display_face_ = s.face;
          overview_ = false;
          probe_details_ = u"红：%1　%2\n黑：%3　%4"_s.arg(
              s.red.label, s.red.description, s.black.label,
              s.black.description);
          instructions_ = s.instructions;
          board_a11y_desc_ = probe_details_ + u"\n"_s + instructions_;
          found_static = true;
          break;
        }
      }
      if (!found_static) {
        display_face_ = scene->face == u"back"_s ? 1u : 0u;
        d_->candidate_scene = SceneInfo{scene->id,
                                        scene->title,
                                        scene->red.component,
                                        display_face_,
                                        scene->roi,
                                        {},
                                        {},
                                        scene->limitation,
                                        false};
        overview_ = false;
        probe_details_ =
            u"红：%1.%2 / %3\n黑：%4.%5 / %6\n无可靠 contact，仅作元件区域定位。"_s
                .arg(scene->red.component, scene->red.pin,
                     scene->red.schematic_net, scene->black.component,
                     scene->black.pin, scene->black.schematic_net);
        instructions_ = scene->limitation;
        board_a11y_desc_ = probe_details_ + u"\n"_s + instructions_;
      }
    } else {
      overview_ = true;
      probe_details_ = m.localization_required
                           ? u"无可靠工程触点，映射未齐全。"_s
                           : QString{};
      instructions_ = m.description;
      board_a11y_desc_ = probe_details_ + u"\n"_s + instructions_;
    }

    QStringList ref_lines;
    const QString limits = task->bench[u"limitations"_s].toString();
    if (!limits.isEmpty()) ref_lines << u"台架限制："_s + limits;
    const QStringList instruments =
        StringsFromJsonArray(task->bench[u"instruments"_s]);
    if (!instruments.isEmpty()) {
      ref_lines << u"测量仪器："_s + instruments.join(u"；"_s);
    }
    const QString bench_ref = task->bench[u"reference"_s].toString();
    if (!bench_ref.isEmpty()) ref_lines << u"参考资料："_s + bench_ref;
    const QStringList manual_prep =
        StringsFromJsonArray(task->prepare[u"manual"_s]);
    if (!manual_prep.isEmpty()) {
      ref_lines << u"人工准备："_s + manual_prep.join(u"；"_s);
    }
    const QStringList dev_prep =
        StringsFromJsonArray(task->prepare[u"device"_s]);
    if (!dev_prep.isEmpty()) {
      ref_lines << u"设备条件："_s + dev_prep.join(u"；"_s);
    }
    if (!task->parameter_keys.isEmpty()) {
      ref_lines << u"相关参数键："_s + task->parameter_keys.join(u", "_s);
    }
    reference_info_ = ref_lines.join(u"\n"_s);

    updateBoardScene();
    return;
  }
}

void HardwareGuideViewModel::updateBoardScene() {
  const SceneInfo* active_scene =
      d_->current_scene_index >= 0
          ? &d_->guide.scenes[d_->current_scene_index]
          : (d_->candidate_scene ? &*d_->candidate_scene : nullptr);
  const size_t target_face = active_scene ? active_scene->face : 0u;
  const FaceInfo& face = d_->guide.faces[display_face_];

  active_scene_present_ = active_scene != nullptr;
  wrong_face_ = active_scene && display_face_ != target_face;
  precise_ = active_scene && active_scene->precise;
  face_asset_ = face.asset;
  face_size_ = face.size;
  roi_ = active_scene ? active_scene->roi : QRectF{};
  local_view_ =
      active_scene ? d_->guide.local_views.value(active_scene->id) : QRectF{};
  if (active_scene && active_scene->precise) {
    red_point_ = active_scene->red.point;
    red_label_ = active_scene->red.label;
    black_point_ = active_scene->black.point;
    black_label_ = active_scene->black.label;
  } else {
    red_point_ = {};
    red_label_.clear();
    black_point_ = {};
    black_label_.clear();
  }

  active_face_label_ = u"整板位置 · %1"_s.arg(face.label);
  if (!active_scene) {
    board_tag_ = u"%1 · 不可板图定位（无可靠映射）"_s.arg(face.label);
  } else if (wrong_face_) {
    board_tag_ = u"当前显示%1；本测点位于%2"_s.arg(
        face.label, d_->guide.faces[target_face].label);
  } else if (active_scene->precise) {
    const QString red_ref = active_scene->red.label.section(u'.', 0, 0);
    const QString blk_ref = active_scene->black.label.section(u'.', 0, 0);
    board_tag_ = u"工程触点 · "_s +
                 (red_ref == blk_ref ? red_ref : red_ref + u" / "_s + blk_ref);
  } else {
    board_tag_ = u"候选区域 · "_s + active_scene->region;
  }
  emit stateChanged();
}

void HardwareGuideViewModel::refreshCalibration() {
  calibration_.setState(device_readback_, connection_available_,
                        busy_ || spin_busy_, output_unknown_, quiet_operation_);
}

void HardwareGuideViewModel::notify(const QString& message) {
  status_notice_ = message;
  if (!detail_visible_ && active_section_ == 0) {
    calibration_.showMessage(message);
  } else if (!detail_visible_ && active_section_ == 1) {
    spin_.showMessage(message);
  }
  emit stateChanged();
}
