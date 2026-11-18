#include <QCoreApplication>
#include <QProcess>
#include <QTemporaryDir>
#include <cmath>

#include "app/config_transfer.hpp"
#include "cli/cli.hpp"

using namespace bench;
namespace {
void require(bool ok, const char* message) {
  if (!ok) {
    fail(message);
  }
}
class Firmware : public Console {
 public:
  phasechord::AxisConfig config;
  phasechord::ConfigTransfer transfer;
  QStringList calls;
  bool rejectChunk = false, corrupt = false;
  const QString uid = "0123456789abcdef01234567";
  void open(const QString&) override {}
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
    if (corrupt && cmd == "cfg read 0") {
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
void test(const QString& exe) {
  Firmware board;
  board.config.can_node_id = 23;
  board.config.pole_pairs = 7;
  board.config.phase_resistance_ohm = .62f;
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
  require(count == 64 && snap["motor"] == "M1" && snap["tables"]["cogging"][0] == -27000, "backup metadata");
  auto replacement = snap;
  auto motor = params["motor"].toObject();
  motor["pole_pairs"] = 11;
  motor["current_limit_a"] = 2;
  motor["phase_inductance_h"] = .002;
  motor["torque_constant_nm_per_a"] = .2;
  params["motor"] = motor;
  auto brd = params["board"].toObject();
  brd["can_node_id"] = 25;
  params["board"] = brd;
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
  require(!board.calls.contains("cfg apply"), "preview performed write");
  a.options["apply"] = "";
  board.rejectChunk = true;
  require(rejects([&] { runConfig(a, board); }) && board.calls.contains("cfg abort") &&
              !board.calls.contains("cfg apply") && board.config.pole_pairs == 7,
          "rejected chunk modified board");
  board.rejectChunk = false;
  runConfig(a, board);
  require(board.config.pole_pairs == 11 && board.config.can_node_id == 25 &&
              board.config.encoder_correction[255] == 120 && board.config.cogging[0] == -11000 &&
              std::abs(board.config.current_gain_a_per_count[0] + .008) < 1e-8,
          "firmware codec round trip");
  board.corrupt = true;
  require(rejects([&] { runConfig(a, board); }), "corrupt record accepted");
  board.corrupt = false;
  replacement["board_uid"] = QString(24, 'a');
  writeJson(candidate, replacement);
  board.calls.clear();
  require(rejects([&] { runConfig(a, board); }) && !board.calls.contains("cfg apply"),
          "cross-board restore accepted");
  a.action = "swap";
  a.positional.clear();
  a.options["pole-pairs"] = "11";
  require(rejects([&] { runConfig(a, board); }), "swap needs prior backup");
  a.options["backup"] = tmp.filePath("old.json");
  runConfig(a, board);
  require(board.config.pole_pairs == 11 && board.config.phase_resistance_ohm == 0 &&
              board.config.cogging[0] == 0 && board.config.encoder_correction[255] == 0 &&
              board.config.can_node_id == 25,
          "same-pole swap retained motor state");
  const auto saved = loadJson(a.get("backup"));
  require(saved["tables"]["encoder_correction"][255] == 120, "backup lost prior assembly");
  require(rejects([&] { runConfig(a, board); }), "overwrote backup");
  a.options.remove("pole-pairs");
  a.options["backup"] = tmp.filePath("old2.json");
  a.options["motor-from"] = candidate;
  brd["can_node_id"] = 44;
  params["board"] = brd;
  replacement["parameters"] = params;
  writeJson(candidate, replacement);
  runConfig(a, board);
  require(board.config.can_node_id == 25 && board.config.pole_pairs == 11 &&
              std::abs(board.config.phase_resistance_ohm - .62) < 1e-6 && board.config.current_limit_a == 0 &&
              std::abs(board.config.phase_inductance_h - .002) < 1e-8 &&
              std::abs(board.config.torque_constant_nm_per_a - .2) < 1e-6 &&
              board.config.cogging[0] == 0 && !board.calls.contains("save"),
          "foreign motor import included board, limits or assembly");
}
}  // namespace
int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  try {
    test(app.arguments().at(1));
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
  }
}
