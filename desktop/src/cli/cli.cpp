/** @file cli.cpp
 *  @brief 工作台命令行入口与串口收发。
 */

#include "cli.hpp"

#include <QCommandLineParser>
#include <QFile>
#include <QRegularExpression>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <csignal>
#include <utility>

#include "cli/cli_commands.hpp"
#include "communication/serial_line.hpp"
#include "device/can_isotp.hpp"
#include "device/gui_proxy.hpp"
#include "experiment.hpp"

namespace bench {
// 信号处理器只能置位；std::signal 上下文里不能做 I/O 或加锁。
static volatile std::sig_atomic_t interrupted;
static void interrupt(int) { interrupted = 1; }
void checkInterrupted() {
  if (interrupted) {
    fail("Interrupted");
  }
}

bool EmergencyStopRequest::request() {
  beginRequest();
  QElapsedTimer timer;
  timer.start();
  while (state_.load() == State::Requested && timer.elapsed() < 1000) {
    QThread::msleep(1);
  }
  return state_.load() == State::Sent;
}

void EmergencyStopRequest::beginRequest() { state_.store(State::Requested); }

void EmergencyStopRequest::complete(bool sent) {
  State expected = State::Requested;
  state_.compare_exchange_strong(expected, sent ? State::Sent : State::Failed);
}

std::optional<bool> EmergencyStopRequest::pollResult() const {
  const State current = state_.load();
  if (current == State::Requested) return std::nullopt;
  return current == State::Sent;
}

void Console::checkCancelled() const {
  if (cancelFlag_ && cancelFlag_->load()) {
    fail("操作已取消。");
  }
}

void Console::checkEmergencyStop() {
  if (!emergencyStopRequest_) return;
  auto& state = emergencyStopRequest_->state_;
  if (state.load() == EmergencyStopRequest::State::Idle) return;
  if (state.load() == EmergencyStopRequest::State::Requested) {
    bool sent = false;
    try {
      sent = emergencyStop();
    } catch (...) {
      state.store(EmergencyStopRequest::State::Failed);
      throw;
    }
    state.store(sent ? EmergencyStopRequest::State::Sent
                     : EmergencyStopRequest::State::Failed);
  }
  // 急停已打断普通应答流，禁止后续动作或用残留应答确认关桥。
  fail("任务已请求急停。");
}

bool sameRamValue(double actual, double expected) {
  return std::isfinite(actual) && std::isfinite(expected) &&
         std::isfinite(float(actual)) && std::isfinite(float(expected)) &&
         float(actual) == float(expected);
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
Console::Console(std::shared_ptr<EmergencyStopRequest> emergencyStop)
    : emergencyStopRequest_(std::move(emergencyStop)) {}

Console::~Console() = default;

bool Console::isCan() const {
  return canMux_ != nullptr || (guiProxy_ && guiProxy_->isCan());
}

void Console::open(const QString& name) {
  guiProxy_.reset();
  canMux_.reset();
  canEndpoint_ = {};
  if (port_.isOpen()) {
    port_.close();
  }
  // 与固件 USART1 的配置一致；数据位、校验和停止位沿用 QSerialPort 的 8N1
  // 默认值。
  port_.setPortName(name);
  port_.setBaudRate(921600);
  if (!port_.open(QIODevice::ReadWrite)) {
    fail(name + ": " + port_.errorString());
  }
  port_.clear();
}
void Console::openCan(const device::CanEndpoint& endpoint) {
  if (!endpoint.valid()) {
    fail("Invalid CAN endpoint configuration");
  }
  QString error;
  auto transport = device::openCanTransport(endpoint, &error);
  if (!transport) {
    fail(error);
  }
  openCanTransport(std::move(transport), endpoint.node, endpoint);
}
void Console::openCanTransport(std::shared_ptr<device::CanTransport> transport,
                               int node, const device::CanEndpoint& endpoint) {
  if (node < 1 || node > 127) {
    fail("CAN node ID must be 1..127");
  }
  if (!transport || !transport->isOpen()) {
    fail("CAN transport is not open");
  }
  if (port_.isOpen()) {
    port_.close();
  }
  guiProxy_.reset();
  canEndpoint_ = endpoint;
  canEndpoint_.node = node;
  canMux_ = std::make_shared<device::CanMux>(std::move(transport), node, true);
}
void Console::openGuiProxy(const QString& serverName) {
  guiProxy_.reset();
  canMux_.reset();
  canEndpoint_ = {};
  if (port_.isOpen()) {
    port_.close();
  }
  auto client = std::make_unique<device::GuiProxyClient>();
  client->connectToGui(serverName);
  guiProxy_ = std::move(client);
}
QString Console::guiTargetDisplay() const {
  return guiProxy_ ? guiProxy_->targetDisplay() : QString();
}
std::unique_ptr<CanLink> Console::borrowCanLink(int node) {
  if (!canMux_) {
    return {};
  }
  if (node != canEndpoint_.node) {
    fail("Firmware can_node_id (" + QString::number(node) +
         ") does not match --can-node (" + QString::number(canEndpoint_.node) +
         ")");
  }
  return std::make_unique<CanLink>(canMux_, node);
}
Row Console::exchange(const QString& command, int timeoutMs) {
  const bool cleanup = command == "cfg abort";
  checkEmergencyStop();
  if (!cleanup) {
    checkCancelled();
  }
  if (guiProxy_) {
    return guiProxy_->exchange(command, timeoutMs, [this, cleanup] {
      checkEmergencyStop();
      if (!cleanup) {
        checkCancelled();
      }
      checkInterrupted();
    });
  }
  if (canMux_) {
    return device::exchangeCanIsoTp(*canMux_, canEndpoint_.node, command,
                                    timeoutMs, [this, cleanup] {
                                      checkEmergencyStop();
                                      if (!cleanup) {
                                        checkCancelled();
                                        checkInterrupted();
                                      }
                                    });
  }
  return exchangeLine(port_, command, timeoutMs, streamCallback_,
                      [this, cleanup] {
                        checkEmergencyStop();
                        if (!cleanup) {
                          checkCancelled();
                        }
                      });
}

// 调用前须 canReadLine() 为真：最多取走一行，未成行的字节留在设备缓冲里。
static std::optional<phasechord::SerialLine> takeLine(
    QIODevice& port, phasechord::SerialLineParser& lines) {
  char byte = 0;
  while (port.getChar(&byte)) {
    if (const auto line = lines.push(byte)) return line;
    if (byte == '\n') break;
  }
  return std::nullopt;
}

static void decodeStreamLine(std::string_view line,
                             const StreamCallback& callback) {
  StreamSample sample{};
  if (callback && StreamWire_Decode(line.data(), line.size(), &sample)) {
    callback(sample);
  }
}

static bool DrainReadyStreamLines(
    QIODevice& port, const StreamCallback& callback,
    const AudioFeedbackCallback& audioCallback = {}) {
  bool consumed = false;
  phasechord::SerialLineParser lines;
  while (port.canReadLine()) {
    const auto line = takeLine(port, lines);
    consumed = true;
    if (!line) continue;
    if (line->kind == phasechord::SerialLineKind::kStream) {
      decodeStreamLine(line->text, callback);
    } else if (audioCallback &&
               line->kind == phasechord::SerialLineKind::kAudioFeedback) {
      AudioFeedback fb{};
      if (AudioFeedback_Decode(line->text.data(), line->text.size(), &fb)) {
        audioCallback(fb);
      }
    }
  }
  return consumed;
}

void Console::setStreamCallback(StreamCallback callback) {
  streamCallback_ = std::move(callback);
}

void Console::setAudioFeedbackCallback(AudioFeedbackCallback callback) {
  audioFeedbackCallback_ = std::move(callback);
}

bool Console::writeRawFrame(const QByteArray& frame) {
  if (guiProxy_ || canMux_ || !port_.isOpen() || frame.isEmpty()) {
    return false;
  }
  if (port_.write(frame) != frame.size()) {
    return false;
  }
  if (port_.bytesToWrite() > 0) {
    port_.waitForBytesWritten(20);
  }
  return true;
}

bool Console::writeRawFrames(const QList<QByteArray>& frames) {
  if (frames.isEmpty()) {
    return true;
  }
  if (guiProxy_ || canMux_) {
    return false;
  }
  if (!port_.isOpen()) {
    // 兼容重写 writeRawFrame 的测试桩；未打开的真实串口转发时返回 false。
    for (const auto& frame : frames) {
      if (!writeRawFrame(frame)) {
        return false;
      }
    }
    return true;
  }
  qsizetype total = 0;
  for (const auto& frame : frames) {
    if (frame.isEmpty()) {
      return false;
    }
    total += frame.size();
  }
  QByteArray combined;
  combined.reserve(total);
  for (const auto& frame : frames) {
    combined.append(frame);
  }
  if (port_.write(combined) != combined.size()) {
    return false;
  }
  // 合并多帧只发起一次写事务并统一等待落线，避免逐帧同步等待吞噬线速余量。
  QElapsedTimer waitClock;
  waitClock.start();
  const int budgetMs = std::max(20, static_cast<int>(total / 30) + 20);
  while (port_.bytesToWrite() > 0) {
    const int remainMs = budgetMs - static_cast<int>(waitClock.elapsed());
    if (remainMs <= 0) {
      return false;
    }
    if (!port_.waitForBytesWritten(remainMs) && port_.bytesToWrite() > 0) {
      return false;
    }
  }
  return true;
}

void Console::pumpStream(int waitMs) {
  if (guiProxy_ || canMux_ || !port_.isOpen()) {
    if (waitMs > 0) {
      QThread::msleep(static_cast<unsigned long>(waitMs));
    }
    return;
  }
  if (!DrainReadyStreamLines(port_, streamCallback_, audioFeedbackCallback_) &&
      waitMs > 0) {
    if (port_.waitForReadyRead(waitMs)) {
      DrainReadyStreamLines(port_, streamCallback_, audioFeedbackCallback_);
    }
  }
}

void Console::pumpAudioFeedback(int waitMs) { pumpStream(waitMs); }

Row exchangeLine(QIODevice& port, const QString& command, int timeoutMs,
                 const StreamCallback& streamCallback,
                 const std::function<void()>& checkInterrupt) {
  // 中断后仍须尝试清理板上配置暂存。
  const bool cleanup = command == "cfg abort";
  if (checkInterrupt) checkInterrupt();
  if (!cleanup) {
    checkInterrupted();
  }
  const auto packet = command.toLatin1() + '\n';
  QElapsedTimer timer;
  timer.start();
  auto remaining = [&] {
    return std::max(0, timeoutMs - int(timer.elapsed()));
  };
  if (port.write(packet) != packet.size()) {
    fail(command + ": write failed");
  }
  // 发送队列与接收共用同一计时起点，避免在两段各等一个超时周期。
  while (port.bytesToWrite() && remaining() > 0) {
    if (checkInterrupt) checkInterrupt();
    if (!port.waitForBytesWritten(std::min(50, remaining())) &&
        (!port.isOpen() || remaining() == 0)) {
      fail(command + ": " + port.errorString());
    }
  }
  phasechord::SerialLineParser lines;
  while (remaining() > 0) {
    if (checkInterrupt) checkInterrupt();
    if (!cleanup) {
      checkInterrupted();
    }
    if (port.canReadLine()) {
      const auto line = takeLine(port, lines);
      if (!line) continue;
      if (line->kind == phasechord::SerialLineKind::kOverflow) {
        fail(command + ": response too long");
      }
      if (line->kind == phasechord::SerialLineKind::kStream) {
        decodeStreamLine(line->text, streamCallback);
        continue;
      }
      if (line->kind == phasechord::SerialLineKind::kAudioFeedback) continue;
      const auto reply = QJsonValue::fromJson(QByteArray(
          line->text.data(), static_cast<qsizetype>(line->text.size())));
      if (!reply.isObject()) {
        fail(command + ": invalid JSON reply");
      }
      return reply.toObject();
    }
    // 已超过回复行的长度上限，后续收到换行也无法组成有效回复。
    if (port.bytesAvailable() >
        qint64(phasechord::SerialLineParser::kCapacity)) {
      fail(command + ": response too long");
    }
    if (!port.waitForReadyRead(std::min(50, remaining())) && !port.isOpen()) {
      fail(command + ": " + port.errorString());
    }
  }
  fail(command + ": timed out waiting for response");
}
bool Console::emergencyStop() {
  if (guiProxy_) {
    return guiProxy_->emergencyStop();
  }
  if (canMux_) {
    return device::sendCanEmergencyStop(*canMux_, canEndpoint_.node);
  }
  // 前导换行用于结束残留的半行，让 estop 独立成行。写队列未排空时最多等 100
  // ms。
  return port_.isOpen() && port_.write("\nestop\n") == 7 &&
         (!port_.bytesToWrite() || port_.waitForBytesWritten(100)) &&
         !port_.bytesToWrite();
}
DeviceTarget resolveDeviceTarget(const Arguments& args, bool allowDualCan) {
  const bool hasPort = args.has("port");
  const bool hasIf = args.has("can-interface");
  const bool hasCh = args.has("can-channel");
  const bool hasNode = args.has("can-node");
  const bool hasMode = args.has("can-mode");
  const bool hasViaGui = args.has("via-gui");
  if (hasIf != hasCh) {
    throw UsageError("Specify both --can-interface and --can-channel");
  }
  if ((hasNode || hasMode) && !hasIf) {
    throw UsageError(
        "--can-node and --can-mode require --can-interface and --can-channel");
  }
  int node = 1;
  if (hasNode) {
    const double raw = args.numeric("can-node", 1, 127);
    if (std::floor(raw) != raw) {
      throw UsageError("Invalid --can-node");
    }
    node = int(raw);
  }
  bool fd = true;
  if (hasMode) {
    const QString mode = args.require("can-mode").trimmed().toLower();
    if (mode == "fd") {
      fd = true;
    } else if (mode == "classic") {
      fd = false;
    } else {
      throw UsageError("Invalid --can-mode (expected fd or classic)");
    }
  }
  if (hasViaGui && (hasPort || hasIf)) {
    throw UsageError(
        "--via-gui cannot be combined with --port or "
        "--can-interface/--can-channel");
  }
  if (!allowDualCan && hasPort && hasIf) {
    throw UsageError(
        "Specify either --port or --can-interface/--can-channel, not both");
  }
  DeviceTarget target;
  if (hasViaGui) {
    target.kind = DeviceTarget::Kind::GuiProxy;
  } else if (hasPort) {
    target.kind = DeviceTarget::Kind::Serial;
    target.port = args.require("port");
    if (allowDualCan && hasIf) {
      target.can = {args.require("can-interface"),
                    args.require("can-channel"),
                    node,
                    fd ? device::kDefaultCanArbitrationBitrate
                       : device::kDefaultCanClassicBitrate,
                    fd ? device::kDefaultCanDataBitrate : 0,
                    fd};
    }
  } else if (hasIf) {
    target.kind = DeviceTarget::Kind::Can;
    target.can = {args.require("can-interface"),
                  args.require("can-channel"),
                  node,
                  fd ? device::kDefaultCanArbitrationBitrate
                     : device::kDefaultCanClassicBitrate,
                  fd ? device::kDefaultCanDataBitrate : 0,
                  fd};
  }
  return target;
}
DeviceTarget requireDeviceTarget(const Arguments& args, bool allowDualCan) {
  auto target = resolveDeviceTarget(args, allowDualCan);
  if (!target.isSet()) {
    throw UsageError(
        "--port, --can-interface/--can-channel, or --via-gui is required");
  }
  return target;
}
DeviceTarget openDevice(const Arguments& args, Console& console,
                        bool allowDualCan) {
  auto target = requireDeviceTarget(args, allowDualCan);
  if (target.kind == DeviceTarget::Kind::GuiProxy) {
    console.openGuiProxy(target.guiProxy);
    target.guiProxy = console.guiTargetDisplay();
  } else if (target.kind == DeviceTarget::Kind::Can) {
    console.openCan(target.can);
  } else {
    console.open(target.port);
  }
  return target;
}
QStringList faultDescriptions(const Row& status) {
  // 故障码是固件枚举值，数组下标即码；未知码保留数字并标记“未知”。
  static const QMap<QString, QStringList> faultNames{
      {"fault",
       {"无", "板层故障", "采样失效", "编码器失效", "过流", "超速", "命令超时",
        "控制错误", "标定失败", "急停", "跟随误差"}},
      {"board_fault", {"无", "ADC", "SPI", "编码器", "超期", "硬件 break"}},
      {"cal_failure",
       {"无", "设置无效", "已取消", "超时", "样本无效", "过流", "意外移动",
        "响应不足"}}};
  QStringList descriptions;
  for (const auto* key : {"fault", "board_fault", "cal_failure"}) {
    if (status.value(key).toInt()) {
      const int code = status[key].toInt();
      descriptions << QString("%1=%2 (%3)")
                          .arg(key)
                          .arg(code)
                          .arg(faultNames[key].value(code, "未知"));
    }
  }
  return descriptions;
}

Row ready(Console& console, const QString& action) {
  auto r = console.exchange("ready " + action);
  const auto reason = r["reason"].toString();
  // 固件 v3 不回显 action；兼容携带该字段的回复，但不能接受其他动作的结果。
  if (!r["ok"].toBool() || !r["ready"].isBool() || reason.isEmpty() ||
      (r.contains("action") && r["action"] != action)) {
    fail("Invalid firmware readiness reply for " + action);
  }
  static const Row hints = loadJson(":/ready-hints.zh.json");
  r["hint"] = hints.value(reason).toString(reason);
  return r;
}

// 子命令表的一行：operands 为空格分隔的位置参数名，values/flags 为 --选项名。
// 选项说明集中在其后的 descriptions，缺项时帮助文本只显示选项名。
struct Command {
  QString name, description, operands, values, flags;
};

static const QList<Command> commands = [] {
  QList<Command> table{
      {"list", "List the P0-P6 bench stages", {}, {}, {}},
      {"ports", "List serial ports without opening them", {}, {}, {}},
      {"can-channels",
       "List Qt CAN backends and channels without opening them",
       {},
       "can-interface",
       {}},
      {"doctor",
       "Read device and action readiness",
       {},
       "port can-interface can-channel can-node can-mode for",
       "json via-gui"},
      {"command", "Send one manual ASCII command", "LINE",
       "port can-interface can-channel can-node can-mode", "via-gui"},
      {"analyze", "Calculate trace metrics", "CSV", "tick-hz", {}},
      {"identify-mechanics",
       "Fit motor-axis inertia and directional friction from P4 recordings",
       "CSV...",
       "kt tick-hz window-ms min-speed min-accel-spread label",
       {}},
      {"cal-quality",
       "Summarize calibration quality, failure cause and repeatability",
       "RESULT...",
       {},
       {}},
      {"identify-motor",
       "Run live deadtime or current-loop electromechanical identification",
       {},
       "port can-interface can-channel can-node can-mode out vel-bw-hz",
       "via-gui power apply no-loop-init deadtime"},
      {"identify-load",
       "Fit inertia, viscous and directional friction with the load attached",
       {},
       "port amplitude-turns low-hz high-hz out",
       "dry-run power apply"},
      {"compare",
       "Compare matched actions",
       "BASELINE CANDIDATE",
       "action-label",
       {}},
      {"gain",
       "Calculate A/count from two captures",
       {},
       "zero known phase amps",
       {}},
      {"capture",
       "Record passive status samples",
       {},
       "port can-interface can-channel can-node can-mode seconds out",
       "via-gui"},
      {"run", "Run a bench stage", "STAGE",
       "port profile out can-interface can-channel can-node can-mode",
       "dry-run power"},
      {"trial cal", "Run one calibration", "KIND",
       "port can-interface can-channel can-node can-mode timeout-s out",
       "dry-run power"},
      {"trial iq-step",
       "Run a signed current step",
       {},
       "port can-interface can-channel can-node can-mode amps hold-s "
       "max-iq-error-a max-id-a trace-decimation timeout-s out",
       "dry-run power"},
      {"config backup", "Read the board configuration into a new file", "FILE",
       "port can-interface can-channel can-node can-mode motor assembly",
       "via-gui"},
      {"config diff",
       "Compare two saved configurations",
       "BEFORE AFTER",
       {},
       {}},
      {"config restore", "Preview or apply a backup", "FILE",
       "port can-interface can-channel can-node can-mode", "apply via-gui"},
      {"config swap",
       "Prepare a motor change",
       {},
       "port can-interface can-channel can-node can-mode motor assembly "
       "previous-motor previous-assembly pole-pairs motor-from backup",
       "apply via-gui"},
      {"audio-stream",
       "Stream a WAV or decoded audio file through motor windings", "FILE",
       "port volts sample-hz axis codec min-hz max-seconds",
       "dry-run power no-rl-eq"},
      {"export-scope",
       "Export in-memory spin scope telemetry from the running GUI to CSV",
       "FILE",
       {},
       "via-gui"}};
  const QString common =
      "port can-interface can-channel can-node can-mode profile out uid "
      "assembly firmware max-duration-s ";
  const QList<QPair<QString, QString>> trials{
      {"identify", ""},
      {"zero-noise", "noise-s max-zero-noise-a"},
      {"handturn", "handturn-s min-handturn-turns max-position-jump-turns"},
      {"pwm", "pwm-duration-ms duty-a duty-b duty-c"},
      {"fault", "fault injection-duration-ms"},
      {"saturation",
       "step-a saturation-a saturation-s hold-s stop-timeout-s "
       "trace-decimation max-recovery-error-a"},
      {"controlled-stop", "step-a hold-s stop-timeout-s trace-decimation"},
      {"position-hold", "hold-s stop-timeout-s max-position-error-turns"},
      {"position-move",
       "move-turns hold-s stop-timeout-s max-position-error-turns "
       "move-trace-decimation"},
      {"velocity",
       "speed-turns-s hold-s stop-timeout-s max-velocity-error-turns-s"},
      {"mode-switch", "hold-s stop-timeout-s max-switch-iq-a"},
      {"torque-ff",
       "torque-ff-nm torque-ff-hold-s torque-ff-max-travel-turns hold-s "
       "stop-timeout-s"},
      {"cal-cancel", ""},
      {"compensation",
       "key comparison-speed-turns-s comparison-s stop-timeout-s"},
      {"can-load", "step-a can-load-s can-load-hz stop-timeout-s"},
      {"can-watchdog", "step-a stop-timeout-s"},
      {"rate-step", "pwm-hz step-a hold-s stop-timeout-s trace-decimation"},
      {"parameters", "values"},
      {"save", ""},
      {"recover", "values"}};
  for (const auto& trial : trials) {
    table.append({"trial " + trial.first,
                  "Run one bounded " + trial.first + " task",
                  {},
                  common + trial.second,
                  "dry-run power"});
  }
  return table;
}();
// 不指定 group 时列出全部命令；trial/config 只列自己的子命令。
static int help(const QString& group = {}) {
  print("Usage: phasechord --cli " +
        (group.isEmpty() ? QString() : group + " ") + "COMMAND [options]");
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
    // 信号处理器只置位，在后续命令交换中检查标志。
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
        std::find_if(commands.begin(), commands.end(),
                     [&](const Command& c) { return c.name == name; });
    if (cmd == commands.end()) {
      throw UsageError(("Unknown command: " + name).toStdString());
    }
    QCommandLineParser parser;
    parser.setApplicationDescription(cmd->description);
    parser.addHelpOption();
    // 选项说明按选项名共享；values 与 flags 只决定该命令接受哪些选项。
    static const QMap<QString, QString> descriptions{
        {"port", "Serial port, e.g. COM5"},
        {"for", "Limit diagnosis to one action"},
        {"kt", "Measured torque constant in N.m per peak dq amp"},
        {"window-ms", "Minimum integration window in ms (default 20)"},
        {"min-speed", "Minimum speed magnitude in turns/s (default 0.05)"},
        {"min-accel-spread",
         "Minimum within-direction acceleration spread in rad/s² (default "
         "0.5)"},
        {"label",
         "Capture label to include (repeatable; default position_forward and "
         "position_reverse)"},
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
        {"can-interface", "CAN backend, e.g. pcan"},
        {"can-channel", "CAN adapter channel, e.g. PCAN_USBBUS1"},
        {"can-node", "CAN node ID (1 to 127, default 1)"},
        {"can-mode", "CAN frame mode: fd (1M/5M BRS, default) or classic (1M)"},
        {"via-gui",
         "Reuse the active serial or CAN connection held by the running GUI"},
        {"dry-run", "Show the procedure without opening any transport"},
        {"power", "Allow powered operation"},
        {"timeout-s", "Calibration or controlled-stop timeout in seconds"},
        {"hold-s", "Step hold duration (0.2 to 5 s)"},
        {"max-iq-error-a",
         "Zero-current and steady-state tracking tolerance, A"},
        {"max-id-a", "Maximum recorded absolute Id, A"},
        {"trace-decimation", "Sample every N cycles (default 16)"},
        {"motor", "Motor label"},
        {"assembly", "Assembly label"},
        {"firmware", "Firmware build identity captured during preflight"},
        {"previous-motor", "Previous motor label"},
        {"previous-assembly", "Previous assembly label"},
        {"motor-from", "Take pole pairs, R, L and Kt from this backup"},
        {"pole-pairs", "Motor pole pairs (1 to 256)"},
        {"backup", "New backup of the previous configuration"},
        {"amplitude-turns",
         "Reciprocating amplitude around the start position in motor turns"},
        {"low-hz", "First excitation frequency (0.2 to 5 Hz, default 1)"},
        {"high-hz",
         "Second excitation frequency (0.2 to 5 Hz, default 2, at least 1.5 "
         "times --low-hz)"},
        {"apply", "Apply to RAM and verify by readback"},
        {"volts", "Peak audio injection phase voltage, V (default 0.25)"},
        {"sample-hz", "Target stream sample rate Hz or 'pwm' (default 16000)"},
        {"axis", "Injection axis: q (default) or d (zero torque)"},
        {"codec", "Wire codec: adpcm (default), pcm8, or pcm16"},
        {"min-hz",
         "High-pass and ripple-budget floor frequency Hz (default 180)"},
        {"max-seconds", "Bounded playback ceiling in seconds (default 600)"},
        {"no-rl-eq", "Disable motor RL impedance inverse pre-emphasis"}};
    const auto value_options = cmd->values.split(' ', Qt::SkipEmptyParts);
    for (const auto& key : value_options) {
      parser.addOption({key, descriptions.value(key), key});
    }
    for (const auto& key : cmd->flags.split(' ', Qt::SkipEmptyParts)) {
      parser.addOption(QCommandLineOption(key, descriptions.value(key)));
    }
    auto operands = cmd->operands.split(' ', Qt::SkipEmptyParts);
    for (const auto& arg : operands) {
      parser.addPositionalArgument(arg, arg);
    }
    // QCommandLineParser 需要 argv[0]；占位的程序名随后在帮助文本里改写成 --cli
    // 用法。
    args.prepend("phasechord --cli " + name);
    if (!parser.parse(args)) {
      throw UsageError(parser.errorText().toStdString());
    }
    if (parser.isSet("help") || parser.isSet("help-all")) {
      auto usage = parser.helpText();
      usage.replace(QRegularExpression("^Usage: [^\\s]+"),
                    "Usage: phasechord --cli " + name);
      print(usage.trimmed());
      return 0;
    }
    a.positional = parser.positionalArguments();
    // 以 ... 结尾的命令接受一个或多个位置参数，其余命令的数量必须精确匹配。
    if (cmd->operands.endsWith("...")
            ? a.positional.isEmpty()
            : a.positional.size() != operands.size()) {
      throw UsageError(
          ("Expected " + name + " " + cmd->operands).toStdString());
    }
    for (const auto& key : parser.optionNames()) {
      a.options.insert(
          key, value_options.contains(key) ? parser.value(key) : QString());
    }
    if (a.command == "config") {
      return runConfig(a, console);
    }
    if (a.command == "run" || a.command == "trial" || a.command == "capture" ||
        a.command == "identify-load") {
      return runExperiment(a, console);
    }
    if (name == "identify-mechanics") {
      return cli_detail::runIdentifyMechanics(a, parser.values("label"));
    }
    if (name == "cal-quality") {
      printJson(calibrationQuality(a.positional));
      return 0;
    }
    if (name == "identify-motor") {
      return cli_detail::runIdentifyMotor(a, console);
    }
    if (name == "list") {
      return cli_detail::runListStages();
    }
    if (name == "ports") {
      return cli_detail::runListPorts();
    }
    if (name == "can-channels") {
      return cli_detail::runListCanChannels(a);
    }
    if (name == "analyze") {
      return cli_detail::runAnalyze(a);
    }
    if (name == "compare") {
      return cli_detail::runCompare(a);
    }
    if (name == "gain") {
      return cli_detail::runGain(a);
    }
    if (name == "command") {
      return cli_detail::runSingleCommand(a, console);
    }
    if (name == "audio-stream") {
      return cli_detail::runAudioStream(a, console);
    }
    if (name == "export-scope") {
      return cli_detail::runExportScope(a);
    }
    return cli_detail::runDoctor(a, console);
  } catch (const UsageError& e) {
    std::fprintf(stderr, "Usage: %s\n", e.what());
    return 2;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "CLI: %s\n", e.what());
    return 1;
  }
}
}  // namespace bench
