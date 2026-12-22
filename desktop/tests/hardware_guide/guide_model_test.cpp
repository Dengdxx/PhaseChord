/** @file guide_model_test.cpp
 *  @brief 验证共用任务目录、工程映射引用约束与配置快照比较工具。
 */
#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cstdio>
#include <cstdlib>

#include "hardware_guide/guide_catalog.hpp"
#include "hardware_guide/guide_saved_configuration.hpp"

namespace {
void Require(bool value, const char* message) {
  if (!value) {
    std::fprintf(stderr, "%s\n", message);
    std::exit(1);
  }
}

QJsonObject Resource(const QString& name) {
  QFile file(":/guide-data/" + name);
  Require(file.open(QIODevice::ReadOnly), "resource exists");
  return QJsonDocument::fromJson(file.readAll()).object();
}

void CatalogRejectsUnknownBinding() {
  auto tasks = Resource("tasks.json");
  auto list = tasks["tasks"].toArray();
  auto task = list[0].toObject();
  task["binding_keys"] = QJsonArray{"unknown-auto-assembly"};
  list[0] = task;
  tasks["tasks"] = list;
  guide::Catalog catalog;
  Require(
      !catalog.load(Resource("guide.json"), Resource("components.json"), tasks),
      "unknown context binding must be rejected");
  Require(catalog.tasks().isEmpty() && !catalog.errors().isEmpty(),
          "bad catalog has structured errors, no partial data");
}

void CatalogBuiltIn() {
  guide::Catalog catalog;
  const bool loaded = catalog.loadBuiltIn();
  for (const auto& error : catalog.errors()) {
    std::fprintf(stderr, "%s %s: %s\n", qPrintable(error.code),
                 qPrintable(error.path), qPrintable(error.message));
  }
  Require(loaded, "built-in catalog must load from static QtCore library");
  Require(catalog.scenes().size() == 7,
          "four unchanged scenes and three candidates");
  const auto* scene = catalog.scene("power-dcbus");
  Require(scene && !scene->precise && !scene->red.contact &&
              !scene->black.contact && !scene->limitation.isEmpty(),
          "candidate must never fabricate a precise contact");
  Require(catalog.scene("logic-power")->precise &&
              !catalog.scene("logic-power")->hardware_verified,
          "legacy contacts remain engineering-only");
  Require(
      catalog.task("power.first-dcbus")->measurements.size() == 13,
      "power completion includes five rails, current, six Vgs and safe end");
  Require(
      !catalog.task("config.save")->requires.contains("position.small-move"),
      "current-only save must not require position");
  Require(catalog.task("cal.rl-reference")->action.isEmpty() &&
              catalog.task("cal.rl-reference")->measurements[0].related_tasks ==
                  QStringList{"cal.r"} &&
              catalog.task("cal.rl-reference")->measurements[1].related_tasks ==
                  QStringList{"cal.l"},
          "external R/L card must navigate two separate leaves, never execute "
          "one action for both");
  Require(catalog.task("fault.shutdown-delay")->measurements.size() == 4 &&
              catalog.task("fault.shutdown-delay")->action.isEmpty(),
          "four external fault traces independently reference leaves");
  Require(catalog.task("motion.velocity")->measurements.size() == 3 &&
              catalog.task("motion.velocity")->action.isEmpty(),
          "positive/negative velocity and mode-switch are independent external "
          "measurements");
  Require(catalog.task("algorithm.current-bandwidth")
              ->parameter_keys.contains("current_bandwidth_hz"),
          "algorithm binds real firmware parameter keys");
  for (const auto& id :
       {"board.unpowered", "power.first-dcbus", "link.identify",
        "power.sequence", "clock.hse", "driver.inputs-idle", "sense.adc-window",
        "encoder.spi-timing", "sense.gain", "pwm.complementary",
        "pwm.sample-timing", "fault.shutdown-delay", "protect.comparator",
        "protect.hardfault", "flash.power-fail"})
    Require(catalog.task(id)->conclusions.contains("board-acceptance"),
            "board admission retains electrical and protection acceptance");
  for (const auto& id :
       {"cal.rl-reference", "cal.encoder", "current.step-probe", "torque.kt",
        "motion.limits", "comp.cogging"})
    Require(!catalog.task(id)->conclusions.contains("board-acceptance"),
            "motor performance evidence does not gate board admission");
}

void CatalogRejectsMissingLeaf() {
  auto tasks = Resource("tasks.json");
  auto list = tasks["tasks"].toArray();
  auto task = list[0].toObject();
  auto measurements = task["measurements"].toArray();
  auto m = measurements[0].toObject();
  m["related_tasks"] = QJsonArray{"nonexistent.leaf"};
  measurements[0] = m;
  task["measurements"] = measurements;
  list[0] = task;
  tasks["tasks"] = list;
  guide::Catalog catalog;
  Require(
      !catalog.load(Resource("guide.json"), Resource("components.json"), tasks),
      "external measurement must reference an existing leaf task");
}

void CatalogRejectsCorruption() {
  const auto guide = Resource("guide.json");
  const auto components = Resource("components.json");
  const auto tasks = Resource("tasks.json");
  auto reject = [](const QJsonObject& g, const QJsonObject& c,
                   const QJsonObject& t, const char* message) {
    guide::Catalog catalog;
    Require(!catalog.load(g, c, t) && !catalog.errors().isEmpty() &&
                catalog.tasks().isEmpty(),
            message);
  };
  auto duplicate = tasks;
  auto list = duplicate["tasks"].toArray();
  list.append(list[0]);
  duplicate["tasks"] = list;
  reject(guide, components, duplicate, "duplicate task ID rejected");
  auto cycle = tasks;
  list = cycle["tasks"].toArray();
  auto task = list[0].toObject();
  task["requires"] = QJsonArray{task["id"]};
  list[0] = task;
  cycle["tasks"] = list;
  reject(guide, components, cycle, "dependency cycle rejected");
  auto pcb = tasks;
  auto identity = pcb["pcb"].toObject();
  identity["pcb_uuid"] = "different-pcb";
  pcb["pcb"] = identity;
  reject(guide, components, pcb, "PCB identity mismatch rejected");
  auto candidate = tasks;
  auto scenes = candidate["scenes"].toArray();
  auto scene = scenes[0].toObject();
  scene["reference"] = "GND";
  scenes[0] = scene;
  candidate["scenes"] = scenes;
  reject(guide, components, candidate, "GND and PGND never silently merged");
  auto wrongNet = components;
  auto map = wrongNet["components"].toObject();
  auto component = map["C1"].toObject();
  auto pads = component["pads"].toObject();
  auto pad = pads["e2"].toObject();
  pad["schematic_net"] = "invented-schematic-net";
  pads["e2"] = pad;
  component["pads"] = pads;
  map["C1"] = component;
  wrongNet["components"] = map;
  reject(guide, wrongNet, tasks,
         "PCB and schematic dual-net mismatch rejected");
}

void CatalogAlgorithmExcitation() {
  guide::Catalog catalog;
  Require(catalog.loadBuiltIn(), "algorithm excitation catalog");
  const auto* deadtime = catalog.task("algorithm.deadtime");
  Require(deadtime->bench["id"] == "travel" &&
              deadtime->bench["setup"].toString().contains("解除锁轴") &&
              deadtime->requires.contains("position.small-move"),
          "moving deadtime comparison requires shaft release, safe travel and "
          "position prerequisites");
  Require(
      catalog.task("encoder.handturn")->action["max_duration_s"].toDouble() >
          15,
      "handturn total budget must include communication outside capture");
  for (const auto& id :
       {"algorithm.inductance-feedforward", "algorithm.back-emf-feedforward",
        "algorithm.mechanics", "algorithm.torque-feedforward"}) {
    const auto* task = catalog.task(id);
    Require(task && task->action["trial"] == "position-move" &&
                task->action["defaults"].toObject()["move_trace_decimation"] ==
                    400 &&
                task->prepare["device"].toArray().contains(
                    "trajectory-configured") &&
                task->parameter_keys.contains("trajectory_velocity_turns_s") &&
                task->parameter_keys.contains("trajectory_accel_turns_s2"),
            "dynamic research needs a nonzero trajectory and recorded motion");
  }
  for (const auto& id : {"cal.r", "cal.l", "cal.commutation",
                         "cal.encoder-basic", "current.step", "config.save"})
    Require(!catalog.task(id)->binding_keys.contains("mechanical"),
            "bench preparation switches must not invalidate foundational "
            "calibration");
}

void SavedConfigurationChecks() {
  QJsonObject board{{"pwm_hz", 20000}, {"overrun_limit", 5}};
  QJsonObject motor{{"pole_pairs", 7}};
  QJsonObject assembly;
  for (int i = 0; i < 66; ++i) {
    assembly.insert(QString("k%1").arg(i), double(i));
  }
  assembly.insert("outer_loop_mode", 1);
  assembly.insert("cascade_position_kp", 8.0);
  assembly.insert("velocity_kp", 0.05);
  assembly.insert("velocity_ki", 0.5);
  assembly.insert("velocity_integral_limit_nm", 0.3);
  while (assembly.size() > 66) {
    assembly.remove(assembly.keys().first());
  }
  // 重新精确插入 69 个键（2 + 1 + 66 = 69）。
  assembly = {};
  assembly.insert("outer_loop_mode", 1);
  assembly.insert("cascade_position_kp", 8.0);
  assembly.insert("velocity_kp", 0.05);
  assembly.insert("velocity_ki", 0.5);
  assembly.insert("velocity_integral_limit_nm", 0.3);
  for (int i = 0; i < 61; ++i)
    assembly.insert(QString("k%1").arg(i), double(i));

  QJsonArray enc, cog;
  for (int i = 0; i < 256; ++i) {
    enc.append(i % 10);
    cog.append(i - 128);
  }
  QJsonObject snap{
      {"config_version", 4},
      {"board_uid", "00112233445566778899aabb"},
      {"parameters",
       QJsonObject{{"board", board}, {"motor", motor}, {"assembly", assembly}}},
      {"tables", QJsonObject{{"encoder_correction", enc}, {"cogging", cog}}}};
  Require(guide::completeConfigurationSnapshot(snap),
          "complete v4 configuration snapshot accepted");
  Require(guide::configurationParameters(snap).size() == 69,
          "flattened v4 parameters count matches");
  Require(guide::configurationDifferences(snap, snap).isEmpty(),
          "identical snapshots produce zero differences");
  auto modified = snap;
  auto tables = modified["tables"].toObject();
  enc[10] = 99;
  tables["encoder_correction"] = enc;
  modified["tables"] = tables;
  Require(guide::configurationDifferences(snap, modified) ==
              QStringList{"tables.encoder_correction[10]"},
          "table node difference reported accurately");

  auto v5 = snap;
  v5["config_version"] = 5;
  auto v5Params = v5["parameters"].toObject();
  auto v5Board = v5Params["board"].toObject();
  v5Board.insert("can_fd", 1);
  v5Params["board"] = v5Board;
  v5["parameters"] = v5Params;
  Require(guide::completeConfigurationSnapshot(v5),
          "complete v5 configuration snapshot accepted");
  Require(guide::configurationParameters(v5).size() == 70,
          "flattened v5 parameters count matches");
  v5Board.remove("can_fd");
  v5Params["board"] = v5Board;
  v5["parameters"] = v5Params;
  Require(!guide::completeConfigurationSnapshot(v5),
          "v5 snapshot missing can_fd rejected");

  // 验证 v5 仍按 int8 限制 encoder_correction，拒绝 128。
  v5Board.insert("can_fd", 1);
  v5Params["board"] = v5Board;
  v5["parameters"] = v5Params;
  auto v5Tables = v5["tables"].toObject();
  auto v5Enc = v5Tables["encoder_correction"].toArray();
  v5Enc[0] = 128;
  v5Tables["encoder_correction"] = v5Enc;
  v5["tables"] = v5Tables;
  Require(!guide::completeConfigurationSnapshot(v5),
          "v5 snapshot rejects int16 encoder_correction entry 128");

  // 验证 v8（73 标量）允许 int16 范围 ±32767，拒绝 32768。
  auto v8 = snap;
  v8["config_version"] = 8;
  auto v8Params = v8["parameters"].toObject();
  auto v8Board = v8Params["board"].toObject();
  v8Board.insert("can_fd", 1);
  v8Params["board"] = v8Board;
  auto v8Assembly = v8Params["assembly"].toObject();
  v8Assembly.insert("position_filter_hz", 0.0);
  v8Assembly.insert("trajectory_decel_turns_s2", 0.0);
  v8Assembly.insert("viscous_nm_s_per_turn", 0.0);
  v8Params["assembly"] = v8Assembly;
  v8["parameters"] = v8Params;
  auto v8Tables = v8["tables"].toObject();
  auto v8Enc = v8Tables["encoder_correction"].toArray();
  v8Enc[0] = 32767;
  v8Enc[1] = -32767;
  v8Tables["encoder_correction"] = v8Enc;
  v8["tables"] = v8Tables;
  Require(guide::completeConfigurationSnapshot(v8),
          "complete v8 snapshot with int16 encoder_correction accepted");
  Require(guide::configurationParameters(v8).size() == 73,
          "flattened v8 parameters count matches");
  v8Enc[0] = 32768;
  v8Tables["encoder_correction"] = v8Enc;
  v8["tables"] = v8Tables;
  Require(!guide::completeConfigurationSnapshot(v8),
          "v8 snapshot rejects out-of-range encoder_correction entry 32768");
}
}  // namespace

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  CatalogBuiltIn();
  CatalogAlgorithmExcitation();
  CatalogRejectsUnknownBinding();
  CatalogRejectsMissingLeaf();
  CatalogRejectsCorruption();
  SavedConfigurationChecks();
  std::puts("guide_model: catalog and saved configuration checks passed");
  return 0;
}
