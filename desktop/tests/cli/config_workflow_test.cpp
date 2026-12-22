/** @file config_workflow_test.cpp
 *  @brief 用固件配置编解码测试备份、离线 diff、预览、写入和换机，以及上传中止、回读损坏与跨板恢复拒绝。
 */

#include <QCoreApplication>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <cmath>
#include <cstring>

#include "cli/cli.hpp"
#include "cli/config_schema_generated.hpp"
#include "config/config_transfer.hpp"

using namespace bench;
namespace {
void require(bool ok, const char* message) {
  if (!ok) {
    fail(message);
  }
}
// 模拟固件端：复用真实 config_transfer 解码命令，回答 info 与读写/apply，并可注入块拒绝或回读损坏。
class Firmware : public Console {
 public:
  phasechord::AxisConfig config;
  phasechord::ConfigTransfer transfer;
  QStringList calls;
  bool rejectChunk = false, corruptReadback = false, canMode = false;
  const QString uid = "0123456789abcdef01234567";
  void open(const QString&) override { canMode = false; }
  void openCan(const device::CanEndpoint&) override { canMode = true; }
  bool isCan() const override { return canMode; }
  Row exchange(const QString& cmd, int) override {
    calls << cmd;
    if (cmd == "info") {
      return {{"ok", true}, {"board_uid", uid}};
    }
    if (rejectChunk && cmd.startsWith("cfg write 48 ")) {
      return {{"ok", false}, {"error", "rejected chunk"}};
    }
    char reply[256];
    require(transfer.Handle(
                cmd.toLatin1().constData(), reply, sizeof(reply), config, [] { return true; },
                [] { return true; }),
            "unexpected firmware command");
    auto r = QJsonValue::fromJson(reply).toObject();
    if (corruptReadback && cmd == "cfg read 0" && calls.contains("cfg apply")) {
      r["data"] = "00" + r["data"].toString().mid(2);
    }
    return r;
  }
};
bool rejects(const std::function<void()>& f) {
  try {
    f();
    return false;
  } catch (const std::runtime_error&) {
    return true;
  }
}

void testSchemaParity(const QString& v2HexPath) {
  using fw = phasechord::AxisConfig;
  namespace fw_schema = phasechord::config_schema;
  namespace cli_schema = bench::config_schema;

  require(cli_schema::kVersion == phasechord::kConfigVersion,
          "schema version mismatch");
  require(cli_schema::kFieldCount == int(fw_schema::kFieldCount),
          "schema field count mismatch");
  require(cli_schema::kTableSize == int(fw::kTableSize),
          "schema table size mismatch");
  require(cli_schema::kHeaderBytes == int(fw_schema::kHeaderBytes),
          "schema header size mismatch");
  for (std::uint32_t v = 0; v <= phasechord::kConfigVersion + 1; ++v) {
    require(cli_schema::VersionFieldCount(v) ==
                int(fw_schema::VersionFieldCount(v)),
            "schema version prefix mismatch");
  }

  const fw defaults_cfg{};
  for (int i = 0; i < cli_schema::kFieldCount; ++i) {
    const auto& field = cli_schema::kFields[i];
    require(field.key && field.key[0] != '\0', "schema key empty");
    require(field.unit && field.unit[0] != '\0', "schema unit empty");
    require(std::strcmp(field.group, "board") == 0 ||
                std::strcmp(field.group, "motor") == 0 ||
                std::strcmp(field.group, "assembly") == 0,
            "schema group invalid");
    require(field.minimum <= field.maximum, "schema range invalid");
    require(
        field.since_version >= 1 && field.since_version <= cli_schema::kVersion,
        "schema since_version invalid");
    float fw_default = 0.0f;
    require(phasechord::ConfigGet(defaults_cfg, field.key, fw_default),
            "firmware ConfigGet missing schema key");
    require(fw_default == static_cast<float>(field.default_value),
            "schema default value mismatch");
  }

  if (!v2HexPath.isEmpty()) {
    QFile fixture(v2HexPath);
    require(fixture.open(QIODevice::ReadOnly), "open config-v2.hex");
    const QByteArray raw = QByteArray::fromHex(fixture.readAll());
    require(raw.size() == 1044, "unexpected config-v2.hex size");
    fw decoded{};
    require(phasechord::ConfigDecodeRecord(
                reinterpret_cast<const std::uint8_t*>(raw.constData()),
                static_cast<std::size_t>(raw.size()), decoded),
            "firmware decode config-v2.hex failed");
    require(decoded.pole_pairs == 7 && decoded.can_node_id == 23 &&
                decoded.encoder_correction[255] == -4386 &&
                decoded.cogging[0] == -27000 &&
                decoded.outer_loop_mode == fw::kOuterLoopCascade &&
                decoded.velocity_integral_limit_nm == 0.0f &&
                decoded.can_fd == 1 && decoded.position_filter_hz == 0.0f &&
                decoded.trajectory_decel_turns_s2 == 0.0f &&
                decoded.viscous_nm_s_per_turn == 0.0f,
            "config-v2.hex decoded fields mismatch");
  }
}
void test(const QString& exe) {
  Firmware board;
  // 选取编码器修正末项与齿槽首项，便于检查 256 项表按原索引写入；电流增益取负值以覆盖符号编码。
  board.config.can_node_id = 23;
  board.config.pole_pairs = 7;
  board.config.phase_resistance_ohm = .62f;
  board.config.position_kp = .9f;
  board.config.encoder_correction[255] = -17;
  board.config.cogging[0] = -27000;
  board.config.current_gain_a_per_count[0] = -.008f;
  QTemporaryDir tmp;
  require(tmp.isValid(), "temp dir");
  auto path = tmp.filePath("motor.json");
  Arguments a{"config", "backup", {path}, {{"port", "test"}, {"motor", "M1"}}};
  runConfig(a, board);
  const auto snap = loadJson(path);
  auto params = snap["parameters"].toObject();
  int count = 0;
  for (auto v : params) {
    count += v.toObject().size();
  }
  require(snap["config_version"] == 8 && count == 73 && snap["motor"] == "M1" &&
              snap["tables"]["cogging"][0] == -27000 &&
              params.value("board")["can_fd"] == 1 &&
              params.value("assembly")["outer_loop_mode"] == 1 &&
              params.value("assembly")["velocity_integral_limit_nm"] == 0 &&
              params.value("assembly")["position_filter_hz"] == 0 &&
              params.value("assembly")["trajectory_decel_turns_s2"] == 0 &&
              params.value("assembly")["viscous_nm_s_per_turn"] == 0,
          "v8 backup preserves defaults and metadata");
  // 替换值同时改动电机、板级、编码器表和齿槽表，后续断言据此区分哪些字段允许被写入。
  auto replacement = snap;
  auto motor = params["motor"].toObject();
  motor["pole_pairs"] = 11;
  motor["current_limit_a"] = 2;
  motor["phase_inductance_h"] = .002;
  motor["torque_constant_nm_per_a"] = .2;
  params["motor"] = motor;
  auto brd = params["board"].toObject();
  brd["can_node_id"] = 25;
  brd["can_fd"] = 0;
  params["board"] = brd;
  auto assembly = params["assembly"].toObject();
  assembly["outer_loop_mode"] = 0;
  assembly["cascade_position_kp"] = 2;
  assembly["velocity_kp"] = .04;
  assembly["velocity_ki"] = .1;
  assembly["velocity_integral_limit_nm"] = .25;
  assembly["position_filter_hz"] = 15;
  assembly["trajectory_decel_turns_s2"] = 24;
  params["assembly"] = assembly;
  replacement["parameters"] = params;
  auto tables = snap["tables"].toObject();
  auto enc = tables["encoder_correction"].toArray();
  enc[255] = 120;
  tables["encoder_correction"] = enc;
  auto cog = tables["cogging"].toArray();
  cog[0] = -11000;
  tables["cogging"] = cog;
  replacement["tables"] = tables;
  auto candidate = tmp.filePath("candidate.json");
  writeJson(candidate, replacement);
  a.action = "diff";
  a.positional = {path, candidate};
  board.calls.clear();
  // diff 只读两份快照，不打开串口；再以真实可执行程序的 --cli 路径核对终端 JSON。
  require(runConfig(a, board) == 0 && board.calls.isEmpty(), "offline diff opened board");
  QProcess cli;
  cli.start(exe, {"--cli", "config", "diff", path, candidate});
  require(cli.waitForFinished(5000) && cli.exitCode() == 0, "diff command failed");
  const auto diff = QJsonValue::fromJson(cli.readAllStandardOutput()).toObject();
  require(diff["parameters"]["motor"]["pole_pairs"] == QJsonArray{7, 11} &&
              diff["tables"]["cogging"] == QJsonArray{Row{{"index", 0}, {"old", -27000}, {"new", -11000}}},
          "offline diff values");
  a.action = "restore";
  a.positional = {candidate};
  runConfig(a, board);
  // 预览只显示差异，未指定 apply 时不得写入。
  require(!board.calls.contains("cfg apply"), "preview performed write");
  a.options["apply"] = "";
  board.rejectChunk = true;
  // 任一分块被拒后必须中止事务并保留原参数，不能执行 apply。
  require(rejects([&] { runConfig(a, board); }) && board.calls.contains("cfg abort") &&
              !board.calls.contains("cfg apply") && board.config.pole_pairs == 7,
          "rejected chunk modified board");
  board.rejectChunk = false;
  runConfig(a, board);
  // 电流增益表未在快照中改动，写入后应保持原值；其余字段按快照更新。
  require(
      board.config.pole_pairs == 11 && board.config.can_node_id == 25 &&
          board.config.can_fd == 0 &&
          board.config.encoder_correction[255] == 120 &&
          board.config.cogging[0] == -11000 &&
          std::abs(board.config.current_gain_a_per_count[0] + .008) < 1e-8 &&
          board.config.outer_loop_mode == 0 &&
          board.config.cascade_position_kp == 2 &&
          std::abs(board.config.velocity_kp - .04f) < 1e-7f &&
          std::abs(board.config.velocity_ki - .1f) < 1e-7f &&
          std::abs(board.config.velocity_integral_limit_nm - .25f) < 1e-7f &&
          std::abs(board.config.position_filter_hz - 15.0f) < 1e-6f &&
          std::abs(board.config.trajectory_decel_turns_s2 - 24.0f) < 1e-6f &&
          std::abs(board.config.position_kp - .9f) < 1e-7f,
      "firmware codec round trip");
  // 清掉上一轮命令，只在本轮 cfg apply 成功后破坏回读，保留正常的写入前快照。
  board.calls.clear();
  board.corruptReadback = true;
  QString readbackError;
  try {
    runConfig(a, board);
  } catch (const std::runtime_error& error) {
    readbackError = QString::fromUtf8(error.what());
  }
  require(board.calls.count("cfg apply") == 1 && readbackError.contains("RAM readback mismatch"),
          "expected verification failure after applying a corrupt readback");
  board.corruptReadback = false;
  replacement["board_uid"] = QString(24, 'a');
  writeJson(candidate, replacement);
  board.calls.clear();
  // 快照的 board_uid 与当前板不符时，在写入前拒绝。
  require(rejects([&] { runConfig(a, board); }) && !board.calls.contains("cfg apply"),
          "cross-board restore accepted");
  a.action = "swap";
  a.positional.clear();
  a.options["pole-pairs"] = "11";
  // 换电机必须提供 backup 路径，先保存旧配置再写默认参数。
  require(rejects([&] { runConfig(a, board); }), "swap needs prior backup");
  a.options["backup"] = tmp.filePath("old.json");
  runConfig(a, board);
  // 换电机保留板级身份（CAN
  // 节点与模式）；电机参数与装配表回到默认值，旧配置写入 backup。
  require(board.config.pole_pairs == 11 &&
              board.config.phase_resistance_ohm == 0 &&
              board.config.cogging[0] == 0 &&
              board.config.encoder_correction[255] == 0 &&
              board.config.can_node_id == 25 && board.config.can_fd == 0,
          "same-pole swap retained motor state");
  const auto saved = loadJson(a.get("backup"));
  require(saved["tables"]["encoder_correction"][255] == 120, "backup lost prior assembly");
  // backup 文件已存在时不得覆盖，避免丢失上一次装配前的配置。
  require(rejects([&] { runConfig(a, board); }), "overwrote backup");
  a.options.remove("pole-pairs");
  a.options["backup"] = tmp.filePath("old2.json");
  a.options["motor-from"] = candidate;
  brd["can_node_id"] = 44;
  brd["can_fd"] = 1;
  params["board"] = brd;
  replacement["parameters"] = params;
  writeJson(candidate, replacement);
  runConfig(a, board);
  // --motor-from 只取电机字段；对方板级配置、电流限值和装配表都不得进入本板。
  require(board.config.can_node_id == 25 && board.config.can_fd == 0 &&
              board.config.pole_pairs == 11 &&
              std::abs(board.config.phase_resistance_ohm - .62) < 1e-6 &&
              board.config.current_limit_a == 0 &&
              std::abs(board.config.phase_inductance_h - .002) < 1e-8 &&
              std::abs(board.config.torque_constant_nm_per_a - .2) < 1e-6 &&
              board.config.cogging[0] == 0 && !board.calls.contains("save"),
          "foreign motor import included board, limits or assembly");

  // CAN 恢复预览允许显示 can_node_id 差异；--apply 若修改 can_node_id
  // 须在上传前拒绝，节点不变时正常写入并核对。
  replacement["board_uid"] = board.uid;
  writeJson(candidate, replacement);
  Arguments canRestore{"config",
                       "restore",
                       {candidate},
                       {{"can-interface", "virtual"},
                        {"can-channel", "can0"},
                        {"can-node", "25"}}};
  board.calls.clear();
  require(
      runConfig(canRestore, board) == 0 && !board.calls.contains("cfg apply"),
      "CAN restore preview with differing node failed");

  canRestore.options["apply"] = "";
  board.calls.clear();
  require(rejects([&] { runConfig(canRestore, board); }) &&
              !board.calls.contains("cfg begin") &&
              !board.calls.contains("cfg apply") &&
              board.config.can_node_id == 25,
          "CAN restore --apply accepted can_node_id change");

  brd["can_node_id"] = 25;
  brd["can_fd"] = 1;
  params["board"] = brd;
  replacement["parameters"] = params;
  writeJson(candidate, replacement);
  board.calls.clear();
  require(rejects([&] { runConfig(canRestore, board); }) &&
              !board.calls.contains("cfg begin") &&
              !board.calls.contains("cfg apply") && board.config.can_fd == 0,
          "CAN restore --apply accepted can_fd change");

  brd["can_fd"] = 0;
  params["board"] = brd;
  motor["pole_pairs"] = 9;
  params["motor"] = motor;
  replacement["parameters"] = params;
  writeJson(candidate, replacement);
  board.calls.clear();
  require(runConfig(canRestore, board) == 0 &&
              board.calls.contains("cfg apply") &&
              board.config.pole_pairs == 9 && board.config.can_node_id == 25 &&
              board.config.can_fd == 0,
          "CAN restore --apply with matching node and mode failed");

  // V2–V6 文件经 V7 设备的完整上传使用新布局，同时保留已有参数。
  auto v2 = snap;
  auto legacyParams = v2["parameters"].toObject();
  auto legacyBoard = legacyParams["board"].toObject();
  legacyBoard.remove("can_fd");
  legacyParams["board"] = legacyBoard;
  auto legacyAssembly = legacyParams["assembly"].toObject();
  auto makeLegacyEnc = [](int idx, int val) {
    QJsonArray arr;
    for (int i = 0; i < 256; ++i) arr.append(i == idx ? val : 0);
    return arr;
  };
  for (const auto* key :
       {"outer_loop_mode", "cascade_position_kp", "velocity_kp", "velocity_ki",
        "velocity_integral_limit_nm", "position_filter_hz",
        "trajectory_decel_turns_s2", "viscous_nm_s_per_turn"}) {
    legacyAssembly.remove(key);
  }
  legacyParams["assembly"] = legacyAssembly;
  v2["parameters"] = legacyParams;
  auto v2Tables = v2["tables"].toObject();
  v2Tables["encoder_correction"] = makeLegacyEnc(255, -17);
  v2["tables"] = v2Tables;
  v2["config_version"] = 2;
  const auto oldPath = tmp.filePath("legacy.json");
  writeJson(oldPath, v2);
  Arguments upgrade{
      "config", "restore", {oldPath}, {{"port", "test"}, {"apply", ""}}};
  require(runConfig(upgrade, board) == 0 && board.config.outer_loop_mode == 1 &&
              board.config.velocity_kp == 0 && board.config.velocity_ki == 0 &&
              board.config.velocity_integral_limit_nm == 0 &&
              board.config.position_filter_hz == 0 &&
              board.config.trajectory_decel_turns_s2 == 0 &&
              board.config.viscous_nm_s_per_turn == 0 &&
              board.config.cascade_position_kp == 0 &&
              board.config.can_fd == 1 &&
              board.config.encoder_correction[255] == -4386 &&
              std::abs(board.config.position_kp - .9f) < 1e-7f,
          "v2 upload defaults to cascade, rescales encoder table and preserves "
          "legacy data");

  auto v3 = snap;
  auto v3Params = v3["parameters"].toObject();
  auto v3Board = v3Params["board"].toObject();
  v3Board.remove("can_fd");
  v3Params["board"] = v3Board;
  auto v3Assembly = v3Params["assembly"].toObject();
  v3Assembly["outer_loop_mode"] = 0;
  v3Assembly["cascade_position_kp"] = 3;
  v3Assembly["velocity_kp"] = .05;
  v3Assembly["velocity_ki"] = .12;
  v3Assembly.remove("velocity_integral_limit_nm");
  v3Assembly.remove("position_filter_hz");
  v3Assembly.remove("trajectory_decel_turns_s2");
  v3Assembly.remove("viscous_nm_s_per_turn");
  v3Params["assembly"] = v3Assembly;
  v3["parameters"] = v3Params;
  v3["tables"] = v2Tables;
  v3["config_version"] = 3;
  const auto v3Path = tmp.filePath("legacy-v3.json");
  writeJson(v3Path, v3);
  Arguments upgradeV3{
      "config", "restore", {v3Path}, {{"port", "test"}, {"apply", ""}}};
  require(
      runConfig(upgradeV3, board) == 0 && board.config.outer_loop_mode == 0 &&
          board.config.cascade_position_kp == 3 &&
          std::abs(board.config.velocity_kp - .05f) < 1e-7f &&
          std::abs(board.config.velocity_ki - .12f) < 1e-7f &&
          board.config.velocity_integral_limit_nm == 0 &&
          board.config.can_fd == 1 && board.config.position_filter_hz == 0 &&
          board.config.trajectory_decel_turns_s2 == 0 &&
          board.config.viscous_nm_s_per_turn == 0,
      "v3 upload preserves existing cascade fields and zeroes new limits");

  board.config.can_fd = 0;
  board.config.position_filter_hz = 12.0f;
  board.config.trajectory_decel_turns_s2 = 24.0f;
  auto v4 = snap;
  auto v4Params = v4["parameters"].toObject();
  auto v4Board = v4Params["board"].toObject();
  v4Board.remove("can_fd");
  v4Params["board"] = v4Board;
  auto v4Assembly = v4Params["assembly"].toObject();
  v4Assembly["velocity_integral_limit_nm"] = .35;
  v4Assembly.remove("position_filter_hz");
  v4Assembly.remove("trajectory_decel_turns_s2");
  v4Assembly.remove("viscous_nm_s_per_turn");
  v4Params["assembly"] = v4Assembly;
  v4["parameters"] = v4Params;
  v4["tables"] = v2Tables;
  v4["config_version"] = 4;
  const auto v4Path = tmp.filePath("legacy-v4.json");
  writeJson(v4Path, v4);
  Arguments upgradeV4{
      "config", "restore", {v4Path}, {{"port", "test"}, {"apply", ""}}};
  require(
      runConfig(upgradeV4, board) == 0 &&
          std::abs(board.config.velocity_integral_limit_nm - .35f) < 1e-7f &&
          board.config.can_fd == 1 && board.config.position_filter_hz == 0 &&
          board.config.trajectory_decel_turns_s2 == 0 &&
          board.config.viscous_nm_s_per_turn == 0,
      "v4 upload preserves v4 fields and zeroes newer fields");

  board.config.position_filter_hz = 12.0f;
  board.config.trajectory_decel_turns_s2 = 24.0f;
  auto v5 = snap;
  auto v5Params = v5["parameters"].toObject();
  auto v5Board = v5Params["board"].toObject();
  v5Board["can_fd"] = 0;
  v5Params["board"] = v5Board;
  auto v5Assembly = v5Params["assembly"].toObject();
  v5Assembly.remove("position_filter_hz");
  v5Assembly.remove("trajectory_decel_turns_s2");
  v5Assembly.remove("viscous_nm_s_per_turn");
  v5Params["assembly"] = v5Assembly;
  v5["parameters"] = v5Params;
  v5["tables"] = v2Tables;
  v5["config_version"] = 5;
  const auto v5Path = tmp.filePath("legacy-v5.json");
  writeJson(v5Path, v5);
  Arguments upgradeV5{
      "config", "restore", {v5Path}, {{"port", "test"}, {"apply", ""}}};
  require(runConfig(upgradeV5, board) == 0 && board.config.can_fd == 0 &&
              board.config.position_filter_hz == 0 &&
              board.config.trajectory_decel_turns_s2 == 0 &&
              board.config.viscous_nm_s_per_turn == 0,
          "v5 upload preserves can_fd and zeroes filter and decel");

  board.config.trajectory_decel_turns_s2 = 24.0f;
  auto v6 = snap;
  auto v6Params = v6["parameters"].toObject();
  auto v6Board = v6Params["board"].toObject();
  v6Board["can_fd"] = 0;
  v6Params["board"] = v6Board;
  auto v6Assembly = v6Params["assembly"].toObject();
  v6Assembly["position_filter_hz"] = 12;
  v6Assembly.remove("trajectory_decel_turns_s2");
  v6Assembly.remove("viscous_nm_s_per_turn");
  v6Params["assembly"] = v6Assembly;
  v6["parameters"] = v6Params;
  v6["tables"] = v2Tables;
  v6["config_version"] = 6;
  const auto v6Path = tmp.filePath("legacy-v6.json");
  writeJson(v6Path, v6);
  Arguments upgradeV6{
      "config", "restore", {v6Path}, {{"port", "test"}, {"apply", ""}}};
  require(runConfig(upgradeV6, board) == 0 && board.config.can_fd == 0 &&
              std::abs(board.config.position_filter_hz - 12.0f) < 1e-6f &&
              board.config.trajectory_decel_turns_s2 == 0 &&
              board.config.viscous_nm_s_per_turn == 0,
          "v6 upload preserves can_fd/position_filter_hz and zeroes decel");

  board.config.viscous_nm_s_per_turn = 0.005f;
  auto v7 = snap;
  auto v7Params = v7["parameters"].toObject();
  auto v7Board = v7Params["board"].toObject();
  v7Board["can_fd"] = 0;
  v7Params["board"] = v7Board;
  auto v7Assembly = v7Params["assembly"].toObject();
  v7Assembly["position_filter_hz"] = 12;
  v7Assembly["trajectory_decel_turns_s2"] = 24;
  v7Assembly.remove("viscous_nm_s_per_turn");
  v7Params["assembly"] = v7Assembly;
  v7["parameters"] = v7Params;
  v7["tables"] = v2Tables;
  v7["config_version"] = 7;
  const auto v7Path = tmp.filePath("legacy-v7.json");
  writeJson(v7Path, v7);
  Arguments upgradeV7{
      "config", "restore", {v7Path}, {{"port", "test"}, {"apply", ""}}};
  require(
      runConfig(upgradeV7, board) == 0 && board.config.can_fd == 0 &&
          std::abs(board.config.position_filter_hz - 12.0f) < 1e-6f &&
          std::abs(board.config.trajectory_decel_turns_s2 - 24.0f) < 1e-6f &&
          board.config.viscous_nm_s_per_turn == 0 &&
          board.config.encoder_correction[255] == -4386,
      "v7 upload rescales encoder table and zeroes viscous damping");
  for (bool latestFirst : {false, true}) {
    cli.start(exe, {"--cli", "config", "diff", latestFirst ? path : oldPath,
                    latestFirst ? oldPath : path});
    require(cli.waitForFinished(5000) && cli.exitCode() == 0,
            "cross-version diff command failed");
    const auto changes = QJsonValue::fromJson(cli.readAllStandardOutput());
    const auto mode =
        changes["parameters"]["assembly"]["outer_loop_mode"].toArray();
    require(mode.size() == 2 && mode[latestFirst ? 0 : 1] == 1 &&
                mode[latestFirst ? 1 : 0].isNull(),
            "cross-version diff lost the added cascade field");
  }
}
}  // namespace
int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  try {
    testSchemaParity(argc > 2 ? app.arguments().at(2) : QString());
    test(app.arguments().at(1));
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
  }
}
