#include "cli.hpp"

#include <QCommandLineParser>
#include <QFile>
#include <QRegularExpression>
#include <QSerialPortInfo>
#include <algorithm>
#include <cmath>
#include <csignal>

namespace bench {
static volatile std::sig_atomic_t interrupted;
static void interrupt(int) {
  interrupted = 1;
}
void checkInterrupted() {
  if (interrupted) {
    fail("Interrupted");
  }
}

QString Arguments::require(const QString& key) const {
  if (get(key).isEmpty()) {
    throw UsageError(("--" + key + " is required").toStdString());
  }
  return get(key);
}
double Arguments::numeric(const QString& key, double low, double high) const {
  bool ok = false;
  double n = require(key).toDouble(&ok);
  if (!ok || !std::isfinite(n) || n < low || n > high) {
    throw UsageError(("Invalid --" + key).toStdString());
  }
  return n;
}
void Console::open(const QString& name) {
  port_.setPortName(name);
  port_.setBaudRate(115200);
  if (!port_.open(QIODevice::ReadWrite)) {
    fail(name + ": " + port_.errorString());
  }
  port_.clear();
}
Row Console::exchange(const QString& command, int timeoutMs) {
  return exchangeLine(port_, command, timeoutMs);
}
Row exchangeLine(QIODevice& port, const QString& command, int timeoutMs) {
  // A cancelled upload must still be able to discard its staging buffer.
  if (command != "cfg abort") {
    checkInterrupted();
  }
  const auto packet = command.toLatin1() + '\n';
  QElapsedTimer timer;
  timer.start();
  auto remaining = [&] { return std::max(0, timeoutMs - int(timer.elapsed())); };
  if (port.write(packet) != packet.size()) {
    fail(command + ": write failed");
  }
  while (port.bytesToWrite() && remaining() > 0) {
    if (!port.waitForBytesWritten(remaining())) {
      fail(command + ": " + port.errorString());
    }
  }
  while (remaining() > 0) {
    if (command != "cfg abort") {
      checkInterrupted();
    }
    if (port.canReadLine()) {
      const auto line = port.readLine(4097);
      if (!line.endsWith('\n')) {
        fail(command + ": response too long");
      }
      const auto reply = QJsonValue::fromJson(line);
      if (!reply.isObject()) {
        fail(command + ": invalid JSON reply");
      }
      return reply.toObject();
    }
    if (port.bytesAvailable() > 4096) {
      fail(command + ": response too long");
    }
    if (!port.waitForReadyRead(remaining())) {
      break;
    }
  }
  fail(command + ": timed out waiting for response");
}
bool Console::emergencyStop() {
  return port_.isOpen() && port_.write("\nestop\n") == 7 &&
         (!port_.bytesToWrite() || port_.waitForBytesWritten(100)) && !port_.bytesToWrite();
}
Row ready(Console& console, const QString& action) {
  auto r = console.exchange("ready " + action);
  const auto reason = r["reason"].toString();
  if (!r["ok"].toBool() || !r["ready"].isBool() || reason.isEmpty() ||
      (r.contains("action") && r["action"] != action)) {
    fail("Invalid firmware readiness reply for " + action);
  }
  static const Row hints = loadJson(":/ready-hints.zh.json");
  r["hint"] = hints.value(reason).toString(reason);
  return r;
}

struct Command {
  QString name, description, operands, values, flags;
};

static const QList<Command> commands{
    {"list", "List the P0-P6 bench stages", {}, {}, {}},
    {"ports", "List serial ports without opening them", {}, {}, {}},
    {"doctor", "Read device and action readiness", {}, "port for", "json"},
    {"command", "Send one manual UART command", "LINE", "port", {}},
    {"analyze", "Calculate trace metrics", "CSV", "tick-hz", {}},
    {"identify-mechanics", "Fit motor-axis inertia and directional friction from P4 recordings",
     "CSV...", "kt tick-hz window-ms min-speed min-accel-spread label", {}},
    {"compare", "Compare matched actions", "BASELINE CANDIDATE", "action-label", {}},
    {"gain", "Calculate A/count from two captures", {}, "zero known phase amps", {}},
    {"capture", "Record passive status samples", {}, "port seconds out", {}},
    {"run", "Run a bench stage", "STAGE", "port profile out can-interface can-channel", "dry-run power"},
    {"trial cal", "Run one calibration", "KIND", "port timeout-s out", "dry-run power"},
    {"trial iq-step",
     "Run a signed current step",
     {},
     "port amps hold-s max-iq-error-a max-id-a trace-decimation timeout-s out",
     "dry-run power"},
    {"config backup", "Read the board configuration into a new file", "FILE", "port motor assembly", {}},
    {"config diff", "Compare two saved configurations", "BEFORE AFTER", {}, {}},
    {"config restore", "Preview or apply a backup", "FILE", "port", "apply"},
    {"config swap",
     "Prepare a motor change",
     {},
     "port motor assembly previous-motor previous-assembly pole-pairs motor-from backup",
     "apply"}};
static int help(const QString& group = {}) {
  print("Usage: phasechord --cli " + (group.isEmpty() ? QString() : group + " ") + "COMMAND [options]");
  for (const auto& cmd : commands) {
    if (group.isEmpty() || cmd.name.startsWith(group + " ")) {
      print("  " + cmd.name.leftJustified(17) + cmd.description);
    }
  }
  return 0;
}

int runCli(QStringList args) {
  Console console;
  return runCli(std::move(args), console);
}
int runCli(QStringList args, Console& console) {
  try {
    interrupted = 0;
    std::signal(SIGINT, interrupt);
    std::signal(SIGTERM, interrupt);
    if (args.isEmpty() || args.first() == "--help" || args.first() == "-h") {
      return help();
    }
    Arguments a;
    a.command = args.takeFirst();
    QString name = a.command;
    if (name == "trial" || name == "config") {
      if (args.isEmpty() || args.first() == "--help" || args.first() == "-h") {
        return help(name);
      }
      a.action = args.takeFirst();
      name += " " + a.action;
    }
    const auto cmd =
        std::find_if(commands.begin(), commands.end(), [&](const Command& c) { return c.name == name; });
    if (cmd == commands.end()) {
      throw UsageError(("Unknown command: " + name).toStdString());
    }
    QCommandLineParser parser;
    parser.setApplicationDescription(cmd->description);
    parser.addHelpOption();
    static const QMap<QString, QString> descriptions{
        {"port", "Serial port, e.g. COM5"},
        {"for", "Limit diagnosis to one action"},
        {"kt", "Measured torque constant in N.m per peak dq amp"},
        {"window-ms", "Minimum integration window in ms (default 20)"},
        {"min-speed", "Minimum speed magnitude in turns/s (default 0.05)"},
        {"min-accel-spread", "Minimum within-direction acceleration spread in rad/s² (default 0.5)"},
        {"label", "Capture label to include (repeatable; default position_forward and position_reverse)"},
        {"json", "Write the full firmware report as JSON"},
        {"tick-hz", "Trace timer frequency in Hz (default 170000000)"},
        {"action-label", "Matching action in both results"},
        {"zero", "Capture with zero phase current"},
        {"known", "Capture at the measured reference current"},
        {"phase", "Measured phase: a, b or c"},
        {"amps", "Signed phase or step current in amperes"},
        {"seconds", "Passive capture duration (0, 600] s"},
        {"out", "New directory for the run artifacts"},
        {"profile", "JSON bench profile"},
        {"can-interface", "Optional P6 CAN backend, e.g. pcan"},
        {"can-channel", "CAN adapter channel, e.g. PCAN_USBBUS1"},
        {"dry-run", "Show the procedure without opening either transport"},
        {"power", "Allow powered operation"},
        {"timeout-s", "Calibration or controlled-stop timeout in seconds"},
        {"hold-s", "Step hold duration (0.2 to 5 s)"},
        {"max-iq-error-a", "Zero-current and steady-state tracking tolerance, A"},
        {"max-id-a", "Maximum recorded absolute Id, A"},
        {"trace-decimation", "Sample every N cycles (default 16)"},
        {"motor", "Motor label"},
        {"assembly", "Assembly label"},
        {"previous-motor", "Previous motor label"},
        {"previous-assembly", "Previous assembly label"},
        {"motor-from", "Take pole pairs, R, L and Kt from this backup"},
        {"pole-pairs", "Motor pole pairs (1 to 256)"},
        {"backup", "New backup of the previous configuration"},
        {"apply", "Apply to RAM and verify by readback"}};
    for (const auto& key : cmd->values.split(' ', Qt::SkipEmptyParts)) {
      parser.addOption({key, descriptions.value(key), key});
    }
    for (const auto& key : cmd->flags.split(' ', Qt::SkipEmptyParts)) {
      parser.addOption(QCommandLineOption(key, descriptions.value(key)));
    }
    auto operands = cmd->operands.split(' ', Qt::SkipEmptyParts);
    for (const auto& arg : operands) {
      parser.addPositionalArgument(arg, arg);
    }
    args.prepend("phasechord --cli " + name);
    if (!parser.parse(args)) {
      throw UsageError(parser.errorText().toStdString());
    }
    if (parser.isSet("help") || parser.isSet("help-all")) {
      auto usage = parser.helpText();
      usage.replace(QRegularExpression("^Usage: [^\\s]+"), "Usage: phasechord --cli " + name);
      print(usage.trimmed());
      return 0;
    }
    a.positional = parser.positionalArguments();
    if (name == "identify-mechanics" ? a.positional.isEmpty() : a.positional.size() != operands.size()) {
      throw UsageError(("Expected " + name + " " + cmd->operands).toStdString());
    }
    for (const auto& key : parser.optionNames()) {
      a.options.insert(key, parser.value(key));
    }
    if (a.command == "config") {
      return runConfig(a, console);
    }
    if (a.command == "run" || a.command == "trial" || a.command == "capture") {
      return runExperiment(a, console);
    }
    if (name == "identify-mechanics") {
      try {
        printJson(identifyMechanics(a, parser.values("label")));
      } catch (const std::runtime_error& error) {
        throw UsageError(error.what());
      }
    } else if (name == "list") {
      const auto& stages = stageDescriptions();
      for (auto it = stages.begin(); it != stages.end(); ++it) {
        print(it.key() + "  " + it.value().first());
      }
    } else if (name == "ports") {
      const auto ports = QSerialPortInfo::availablePorts();
      for (const auto& p : ports) {
        print(p.portName() + "\t" + p.description());
      }
      if (ports.isEmpty()) {
        print("系统未列出串口。请检查 USB 数据线、驱动及设备供电。");
      }
    } else if (name == "analyze") {
      const auto hz = a.has("tick-hz") ? a.numeric("tick-hz", 1, infinity) : 170000000;
      QMap<QString, Rows> groups;
      for (const auto& r : loadCsv(a.positional.first())) {
        if (!r.contains("label")) {
          fail("CSV requires a label column");
        }
        groups[r["label"].toString()].append(r);
      }
      Row summary;
      for (auto it = groups.begin(); it != groups.end(); ++it) {
        summary[it.key()] = traceMetrics(it.value(), hz);
      }
      printJson(summary);
    } else if (name == "compare") {
      printJson(compareRuns(a.positional[0], a.positional[1], a.require("action-label")));
    } else if (name == "gain") {
      QString phase = a.require("phase");
      int i = QString("abc").indexOf(phase);
      if (phase.size() != 1 || i < 0) {
        throw UsageError("Expected --phase a, b or c");
      }
      double amps = a.numeric("amps", -infinity, infinity);
      double zero = meanRaw(a.require("zero"), i), known = meanRaw(a.require("known"), i);
      if (amps == 0 || known == zero) {
        fail("Expected nonzero reference current and distinct ADC means");
      }
      printJson({{"phase", phase},
                 {"zero_counts", zero},
                 {"known_counts", known},
                 {"gain_a_per_count", amps / (known - zero)},
                 {"command", "gain " + phase + " " + decimal(amps / (known - zero))}});
    } else if (name == "command") {
      const auto line = a.positional.first();
      const auto words = line.simplified().split(' ');
      if (line.trimmed().isEmpty() || line.contains(QRegularExpression("[\\x00-\\x1f\\x7f-\\uffff]")) ||
          (words != QStringList{"cal", "status"} &&
           QStringList{"start", "iq", "move", "velocity", "torque_ff", "pwm", "cal", "inject"}.contains(
               words.first().toLower()))) {
        fail("Expected a single ASCII command; use a bounded run or trial for powered operations");
      }
      console.open(a.require("port"));
      auto reply = console.exchange(line);
      printJson(reply);
      return reply.value("ok") == false;
    } else {
      QStringList actions{"current", "position", "r", "l", "commutation", "encoder", "cogging"};
      if (a.has("for")) {
        if (!actions.contains(a.get("for"))) {
          throw UsageError("Unknown readiness action");
        }
        actions = {a.get("for")};
      }
      console.open(a.require("port"));
      const auto info = console.exchange("info"), status = console.exchange("status");
      if (!info["ok"].toBool() || !status["state"].isString()) {
        fail("Invalid info/status reply");
      }
      bool supported = value(info, "fw") >= 3;
      Row checks;
      if (supported) {
        for (const auto& action : actions) {
          checks[action] = ready(console, action);
        }
      }
      if (a.has("json")) {
        printJson(
            {{"info", info}, {"status", status}, {"actions", checks}, {"readiness_supported", supported}});
      } else {
        print(a.get("port") + " · 固件协议 " + decimal(value(info, "fw")) + " · " +
              info.value("board_uid").toString("UID 未提供"));
        const auto pwm = status.contains("pwm") ? (flag(status, "pwm") ? "已启用" : "关闭") : "未报告";
        print("轴状态 " + status["state"].toString() + " · PWM " + pwm +
              " · 编码器" + (status["encoder_valid"].toVariant().toBool() ? "有效" : "无有效读数"));
        const QMap<QString, QStringList> faultNames{
            {"fault",
             {"无", "板层故障", "采样失效", "编码器失效", "过流", "超速", "命令超时", "控制错误", "标定失败",
              "急停", "跟随误差"}},
            {"board_fault", {"无", "ADC", "SPI", "编码器", "超期", "硬件 break"}},
            {"cal_failure",
             {"无", "设置无效", "已取消", "超时", "样本无效", "过流", "意外移动", "响应不足"}}};
        for (const auto* key : {"fault", "board_fault", "cal_failure"}) {
          if (status.value(key).toInt()) {
            const int code = status[key].toInt();
            print(QString("%1=%2 (%3)").arg(key).arg(code).arg(faultNames[key].value(code, "未知")));
          }
        }
        if (!supported) {
          print("固件不支持按动作查询");
        }
        for (const auto& action : actions) {
          if (checks.contains(action)) {
            const auto r = checks[action].toObject();
            print(action.leftJustified(14) +
                  (r["ready"].toBool() ? QString("就绪")
                                       : "未就绪 [" + r["reason"].toString() + "] " + r["hint"].toString()));
          }
        }
      }
      return a.has("for") && !checks[a.get("for")].toObject()["ready"].toBool();
    }
    return 0;
  } catch (const UsageError& e) {
    std::fprintf(stderr, "Usage: %s\n", e.what());
    return 2;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "CLI: %s\n", e.what());
    return 1;
  }
}
}  // namespace bench
