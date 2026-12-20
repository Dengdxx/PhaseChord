/** @file guide_catalog.cpp
 *  @brief 共用工程目录载入与结构化校验，保留 schema 2 定位素材。
 */
#include "hardware_guide/guide_catalog.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineF>
#include <QSet>
#include <cmath>
#include <functional>

static void InitializeGuideDataResources() {
  Q_INIT_RESOURCE(guide_data_resources);
}
namespace guide {
namespace {
QStringList Strings(const QJsonValue& value) {
  QStringList result;
  for (const auto& v : value.toArray()) result.append(v.toString());
  return result;
}
bool Identifier(const QString& value) {
  if (value.isEmpty()) return false;
  for (const auto c : value) {
    if (!(c.isLetterOrNumber() && c.unicode() < 128) && c != '-' && c != '_' &&
        c != '.')
      return false;
  }
  return value != "." && value != "..";
}
QRectF Rect(const QJsonObject& value) {
  return {value["x"].toDouble(), value["y"].toDouble(),
          value["width"].toDouble(), value["height"].toDouble()};
}
QPointF Point(const QJsonArray& value) {
  return {value[0].toDouble(), value[1].toDouble()};
}
struct BuiltInRawJson {
  QJsonObject guide;
  QJsonObject components;
  QJsonObject tasks;
  QString error_file;
  QString error_message;
};

const BuiltInRawJson& RawBuiltInJson() {
  static const BuiltInRawJson cache = [] {
    InitializeGuideDataResources();
    BuiltInRawJson raw;
    auto readObj = [&](const char* name, QJsonObject* target) {
      QFile file(QString(":/guide-data/") + name);
      QJsonParseError parse;
      const auto doc = file.open(QIODevice::ReadOnly)
                           ? QJsonDocument::fromJson(file.readAll(), &parse)
                           : QJsonDocument();
      if (!doc.isObject()) {
        if (raw.error_file.isEmpty()) {
          raw.error_file = name;
          raw.error_message =
              "资源不可读或不是 JSON 对象：" + parse.errorString();
        }
        return;
      }
      *target = doc.object();
    };
    readObj("guide.json", &raw.guide);
    readObj("components.json", &raw.components);
    readObj("tasks.json", &raw.tasks);
    return raw;
  }();
  return cache;
}
}  // namespace
bool Catalog::loadBuiltIn() {
  struct BuiltInCache {
    Catalog catalog;
    bool ok = false;
  };
  // 内置 qrc 资源在进程期只读，首次解析并校验后跨页面实例复用，避免重复读取 600
  // KB JSON。
  static const BuiltInCache cache = [] {
    BuiltInCache result;
    const auto& raw = RawBuiltInJson();
    if (!raw.error_file.isEmpty()) {
      result.catalog.errors_ = {{"json", raw.error_file, raw.error_message}};
      return result;
    }
    result.ok = result.catalog.load(raw.guide, raw.components, raw.tasks);
    return result;
  }();
  tasks_ = cache.catalog.tasks_;
  scenes_ = cache.catalog.scenes_;
  errors_ = cache.catalog.errors_;
  pcb_ = cache.catalog.pcb_;
  return cache.ok;
}
bool Catalog::load(const QJsonObject& guide, const QJsonObject& components,
                   const QJsonObject& document) {
  tasks_.clear();
  scenes_.clear();
  errors_.clear();
  pcb_ = {};
  auto error = [&](const QString& code, const QString& path,
                   const QString& message) {
    errors_.append({code, path, message});
  };
  if (guide["schema_version"].toInt() != 2 ||
      components["schema_version"].toInt() != 1 ||
      document["schema_version"].toInt() != 1)
    error("schema", "schema_version",
          "需要原 guide schema 2、components schema 1 与任务 schema 1。");
  pcb_ = document["pcb"].toObject();
  for (const auto& key :
       {"board", "pcb", "pcb_uuid", "schematic", "schematic_uuid"}) {
    if (pcb_[key].toString().isEmpty() || pcb_[key] != components[key])
      error("pcb", QString("pcb.") + key, "工程身份不匹配。");
  }
  const auto map = components["components"].toObject();
  const auto faces = guide["board"].toObject()["faces"].toObject();
  QSet<QString> scene_ids;
  auto addScene = [&](const QJsonObject& raw, bool legacy) {
    Scene scene;
    scene.id = raw["id"].toString();
    scene.title = raw["title"].toString();
    scene.face = raw["face"].toString();
    scene.roi = Rect(raw["roi"].toObject());
    scene.reference = raw["reference"].toString();
    scene.instruments = Strings(raw["instruments"]);
    scene.limitation = raw["limitation"].toString();
    const auto path = "scenes." + scene.id;
    if (!Identifier(scene.id) || scene_ids.contains(scene.id))
      error("duplicate-id", path, "场景 ID 无效或重复。");
    scene_ids.insert(scene.id);
    const auto face = faces[scene.face].toObject();
    const QRectF image(0, 0, face["width"].toDouble(),
                       face["height"].toDouble());
    if (scene.title.isEmpty() || !faces.contains(scene.face) ||
        scene.roi.isEmpty() || !image.contains(scene.roi))
      error("roi", path, "场景板面或区域无效。");
    const auto probes = raw["probes"].toObject();
    auto makeProbe = [&](const QString& color) {
      const auto value = probes[color].toObject();
      Probe p;
      p.component = value["component"].toString();
      p.pin = value["pin"].toString();
      p.pad_id = value["pad_id"].toString();
      p.pcb_net = value["net"].toString();
      p.schematic_net = value["schematic_net"].toString(p.pcb_net);
      const auto c = map[p.component].toObject();
      const auto pad = c["pads"].toObject()[p.pad_id].toObject();
      p.pcb_entity = c["pcb_entity"].toString();
      p.schematic_entity = c["schematic_entity"].toString();
      if (c.isEmpty() || c["face"].toString() != scene.face ||
          p.pcb_entity.isEmpty() || p.schematic_entity.isEmpty() ||
          pad.isEmpty() || p.pin.isEmpty() || pad["pin"].toString() != p.pin ||
          p.pcb_net.isEmpty() || pad["net"].toString() != p.pcb_net ||
          p.schematic_net.isEmpty() ||
          pad["schematic_net"].toString() != p.schematic_net ||
          (!legacy &&
           (value["pcb_entity"].toString() != p.pcb_entity ||
            value["schematic_entity"].toString() != p.schematic_entity)))
        error("probe-reference", path + "." + color,
              "实体、焊盘、引脚、板面或 PCB/原理图网络不匹配。");
      if (!scene.roi.contains(Rect(c["bounds_px"].toObject())))
        error("roi", path + "." + color, "元件边界不在场景区域。");
      const auto contact = pad["contact_image_px"].toArray();
      if (contact.size() == 2) {
        const auto pcb_contact = pad["contact_pcb_mil"].toArray();
        const auto projection =
            components["projection"].toObject()[scene.face].toArray();
        if (pcb_contact.size() != 2 || projection.size() != 6)
          error("projection", path, "接触点缺少工程投影。");
        else {
          const auto xy = Point(pcb_contact);
          const QPointF projected(
              projection[0].toDouble() * xy.x() +
                  projection[2].toDouble() * xy.y() + projection[4].toDouble(),
              projection[1].toDouble() * xy.x() +
                  projection[3].toDouble() * xy.y() + projection[5].toDouble());
          if (QLineF(projected, Point(contact)).length() > 0.02 ||
              !scene.roi.contains(Point(contact)))
            error("projection", path, "接触点投影或区域不匹配。");
          else
            p.contact = Point(contact);
        }
      }
      if (legacy && !p.contact)
        error("contact", path, "原场景须保留可靠工程接触点。");
      return p;
    };
    scene.red = makeProbe("red");
    scene.black = makeProbe("black");
    scene.precise =
        scene.red.contact.has_value() && scene.black.contact.has_value();
    if (scene.reference.isEmpty()) scene.reference = scene.black.schematic_net;
    if (scene.reference != scene.black.schematic_net)
      error("reference", path, "参考网络与黑端原理图网络不一致。");
    if (legacy) {
      scene.instruments = {"量程与共模须经人工核对；浮动参考仅差分/隔离探头"};
      scene.limitation = "原工程接触点未实物核对，无已验收 PCB 修订。";
    } else if (scene.limitation.isEmpty() || scene.instruments.isEmpty())
      error("instrument", path, "候选须说明限制及仪器要求。");
    if (scene.reference != "GND" && scene.reference != "PGND" &&
        !scene.instruments.join(' ').contains("差分"))
      error("instrument", path,
            "浮动参考必须说明差分/隔离，不能使用普通地夹。");
    if (!scene.precise && scene.limitation.isEmpty())
      error("contact", path, "无接触点只能区域定位，并须明确限制。");
    scenes_.append(scene);
  };
  if (!guide["tests"].isArray() || !document["scenes"].isArray())
    error("shape", "scenes", "场景必须为数组。");
  for (const auto& v : guide["tests"].toArray()) addScene(v.toObject(), true);
  for (const auto& v : document["scenes"].toArray())
    addScene(v.toObject(), false);
  QSet<QString> task_ids;
  const QStringList trials{"identify",      "zero-noise",    "handturn",
                           "pwm",           "fault",         "cal",
                           "iq-step",       "saturation",    "controlled-stop",
                           "position-hold", "position-move", "velocity",
                           "mode-switch",   "torque-ff",     "cal-cancel",
                           "compensation",  "can-load",      "can-watchdog",
                           "rate-step",     "parameters",    "save",
                           "recover"};
  if (!document["tasks"].isArray() || document["tasks"].toArray().isEmpty())
    error("shape", "tasks", "任务必须为非空数组。");
  for (const auto& value : document["tasks"].toArray()) {
    const auto raw = value.toObject();
    Task t;
    t.id = raw["id"].toString();
    t.title = raw["title"].toString();
    t.scope = raw["scope"].toString();
    t.kind = raw["kind"].toString();
    const auto path = "tasks." + t.id;
    if (!Identifier(t.id) || task_ids.contains(t.id))
      error("duplicate-id", path, "任务 ID 无效或重复。");
    task_ids.insert(t.id);
    if (t.title.isEmpty() ||
        !QStringList{"bringup", "acceptance", "algorithm"}.contains(t.scope) ||
        !QStringList{"passive", "controlled", "manual-hazard"}.contains(t.kind))
      error("task", path, "任务标题、范围或类型无效。");
    for (const auto& key : {"legacy", "requires", "measurements",
                            "binding_keys", "parameter_keys", "conclusions"})
      if (!raw[key].isArray())
        error("shape", path + "." + key, "字段必须为数组。");
    for (const auto& key :
         {"bench", "prepare", "action", "criteria", "evidence", "on_failure"})
      if (!raw[key].isObject())
        error("shape", path + "." + key, "字段必须为对象。");
    t.legacy = Strings(raw["legacy"]);
    t.
      requires
    = Strings(raw["requires"]);
    if (raw.contains("requires_any") && !raw["requires_any"].isArray())
      error("shape", path + ".requires_any", "替代前置必须为数组。");
    t.requires_any = Strings(raw["requires_any"]);
    t.binding_keys = Strings(raw["binding_keys"]);
    t.parameter_keys = Strings(raw["parameter_keys"]);
    t.conclusions = Strings(raw["conclusions"]);
    for (const auto& key : t.binding_keys) {
      if (!QStringList{"board_id", "uid", "pcb_revision", "firmware",
                       "assembly", "supply", "mechanical"}
               .contains(key))
        error("binding", path, "未知上下文绑定键：" + key);
    }
    for (const auto& key : t.parameter_keys) {
      if (!Identifier(key)) error("binding", path, "相关参数键无效。");
    }
    t.bench = raw["bench"].toObject();
    t.prepare = raw["prepare"].toObject();
    t.action = raw["action"].toObject();
    t.criteria = raw["criteria"].toObject();
    t.evidence = raw["evidence"].toObject();
    t.on_failure = raw["on_failure"].toObject();
    for (const auto& key : {"manual", "device", "approval"})
      if (!t.prepare[key].isArray())
        error("prepare", path, "人工、设备与批准准备必须分栏。");
    for (auto it = t.criteria.begin(); it != t.criteria.end(); ++it) {
      const auto criterion = it.value().toObject();
      if (!Identifier(it.key()) ||
          !QStringList{"auto", "manual", "file"}.contains(
              criterion["kind"].toString()) ||
          criterion["approval_key"].toString().isEmpty())
        error("criterion", path, "判据须有类型和批准来源键。");
      if (criterion.contains("sampling_source") &&
          !QStringList{"trace", "status"}.contains(
              criterion["sampling_source"].toString()))
        error("criterion", path, "采样来源只能为 trace 或 status。");
      if (criterion.contains("software_approval_key") &&
          (!criterion["external_measurement"].toBool() ||
           criterion["software_approval_key"].toString().isEmpty() ||
           criterion["software_approval_key"] == criterion["approval_key"]))
        error("criterion", path, "软件采样批准须引用独立于外测的非空来源键。");
    }
    if (t.evidence["comparison_pair"].toBool()) {
      if (!t.action.isEmpty() ||
          !t.evidence["comparison_parameter_keys"].isArray() ||
          t.evidence["comparison_parameter_keys"].toArray().isEmpty())
        error("comparison", path,
              "同工况比较仅记录证据，须声明研究参数，不允许自动动作。");
      for (const auto& key : Strings(t.evidence["comparison_parameter_keys"]))
        if (!Identifier(key)) error("comparison", path, "比较参数键无效。");
      if (t.evidence.contains("comparison_tasks") &&
          !t.evidence["comparison_tasks"].isArray())
        error("comparison", path, "比较刺激任务引用须为数组。");
    }
    QSet<QString> measurement_ids;
    for (const auto& mv : raw["measurements"].toArray()) {
      const auto m = mv.toObject();
      Measurement result{
          m["id"].toString(),          m["scene"].toString(),
          m["unit"].toString(),        m["criterion"].toString(),
          m["description"].toString(), m["localization_required"].toBool(),
          Strings(m["related_tasks"])};
      if (m.contains("related_tasks") && !m["related_tasks"].isArray())
        error("shape", path, "叶任务关联必须为数组。");
      if (!Identifier(result.id) || measurement_ids.contains(result.id))
        error("duplicate-id", path, "测项 ID 无效或重复。");
      measurement_ids.insert(result.id);
      if ((!result.scene.isEmpty() && !scene_ids.contains(result.scene)) ||
          !t.criteria.contains(result.criterion) ||
          result.description.isEmpty() || !m.contains("unit"))
        error("measurement-reference", path + "." + result.id,
              "场景、判据或测项说明无效。");
      t.measurements.append(result);
    }
    if (t.measurements.isEmpty())
      error("measurement", path, "任务须有独立测项。");
    if (!t.action.isEmpty() &&
        (!trials.contains(t.action.value("trial").toString()) ||
         !t.action.value("max_duration_s").isDouble() ||
         t.action.value("max_duration_s").toDouble() <= 0 ||
         !std::isfinite(t.action.value("max_duration_s").toDouble())))
      error("action", path, "动作须为受限 trial 且有正限时。");
    if (t.action.value("trial").toString() == "cal" &&
        !QStringList{"r", "l", "commutation", "encoder", "encoder_refine",
                     "cogging"}
             .contains(t.action.value("kind").toString()))
      error("action", path, "校准 kind 无效。");
    if (t.id == "power.first-dcbus" && !t.action.isEmpty())
      error("action", path, "供电任务必须全程人工操作。");
    tasks_.append(t);
  }
  QSet<QString> visiting, visited;
  std::function<void(const QString&)> visit = [&](const QString& id) {
    if (visiting.contains(id)) {
      error("dependency-cycle", "tasks." + id, "任务依赖存在环。");
      return;
    }
    if (visited.contains(id)) return;
    visiting.insert(id);
    const auto* t = task(id);
    if (t) {
      QStringList references = t->
                                 requires;
      references.append(t->requires_any);
      for (const auto& m : t->measurements) references.append(m.related_tasks);
      references.append(Strings(t->evidence["comparison_tasks"]));
      for (const auto& dependency : references) {
        if (!task_ids.contains(dependency))
          error("dependency-reference", "tasks." + id,
                "依赖或关联叶任务不存在：" + dependency);
        else
          visit(dependency);
      }
    }
    visiting.remove(id);
    visited.insert(id);
  };
  for (const auto& t : tasks_) visit(t.id);
  if (!errors_.isEmpty()) {
    tasks_.clear();
    scenes_.clear();
    pcb_ = {};
    return false;
  }
  return true;
}
const QList<Task>& Catalog::tasks() const { return tasks_; }
const QList<Scene>& Catalog::scenes() const { return scenes_; }
const Task* Catalog::task(const QString& id) const {
  for (const auto& t : tasks_)
    if (t.id == id) return &t;
  return nullptr;
}
const Scene* Catalog::scene(const QString& id) const {
  for (const auto& s : scenes_)
    if (s.id == id) return &s;
  return nullptr;
}
const QList<CatalogError>& Catalog::errors() const { return errors_; }
const QJsonObject& Catalog::pcb() const { return pcb_; }

const QJsonObject& builtInGuideJson() { return RawBuiltInJson().guide; }
const QJsonObject& builtInComponentsJson() {
  return RawBuiltInJson().components;
}
}  // namespace guide
