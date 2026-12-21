/** @file cli.cpp
 *  @brief 工作台命令行入口与串口收发。
 */

#include "cli.hpp"

#include <QCommandLineParser>
#include <QFile>
#include <QRegularExpression>
#include <QSerialPortInfo>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <csignal>
#include <utility>

#include "audio/audio_processor.hpp"
#include "commissioning/parameter_identification.hpp"
#include "device/can_isotp.hpp"
#include "experiment.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
// clang-format off
#include <windows.h>
#include <timeapi.h>
// clang-format on
#endif

namespace bench {
#ifdef _WIN32
// 在 CLI 音频流播放期间将 Windows 定时等待粒度收紧到 1 ms，退出作用域自动恢复。
struct HighResTimerGuard {
  HighResTimerGuard() : active(timeBeginPeriod(1U) == TIMERR_NOERROR) {}
  ~HighResTimerGuard() {
    if (active) {
      timeEndPeriod(1U);
    }
  }
  HighResTimerGuard(const HighResTimerGuard&) = delete;
  HighResTimerGuard& operator=(const HighResTimerGuard&) = delete;
  bool active = false;
};
#endif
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

std::optional<bool> EmergencyStopRequest::pollResult() const {
  const State current = state_.load();
  if (current == State::Requested) return std::nullopt;
  return current == State::Sent;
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
  checkEmergencyStop();
  if (guiProxy_) {
    return guiProxy_->exchange(command, timeoutMs, [this] {
      checkEmergencyStop();
      checkInterrupted();
    });
  }
  if (canMux_) {
    const bool cleanup = command == "cfg abort";
    return device::exchangeCanIsoTp(*canMux_, canEndpoint_.node, command,
                                    timeoutMs, [this, cleanup] {
                                      checkEmergencyStop();
                                      if (!cleanup) {
                                        checkInterrupted();
                                      }
                                    });
  }
  return exchangeLine(port_, command, timeoutMs, streamCallback_,
                      [this] { checkEmergencyStop(); });
}

static bool DrainReadyStreamLines(
    QIODevice& port, const StreamCallback& callback,
    const AudioFeedbackCallback& audioCallback = {}) {
  bool consumed = false;
  while (port.canReadLine()) {
    const auto line = port.readLine(4097);
    consumed = true;
    if (callback && line.startsWith(STREAM_FRAME_PREFIX)) {
      StreamSample sample{};
      if (StreamWire_Decode(line.constData(), static_cast<size_t>(line.size()),
                            &sample)) {
        callback(sample);
      }
    } else if (audioCallback && line.startsWith(AUDIO_FEEDBACK_PREFIX)) {
      AudioFeedback fb{};
      const auto trimmed = line.trimmed();
      if (AudioFeedback_Decode(trimmed.constData(),
                               static_cast<size_t>(trimmed.size()), &fb)) {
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
  while (remaining() > 0) {
    if (checkInterrupt) checkInterrupt();
    if (!cleanup) {
      checkInterrupted();
    }
    if (port.canReadLine()) {
      // 限长读取仍须得到换行，才算完整的一条回复。
      const auto line = port.readLine(4097);
      if (!line.endsWith('\n')) {
        fail(command + ": response too long");
      }
      if (line.startsWith(STREAM_FRAME_PREFIX) ||
          line.startsWith(AUDIO_FEEDBACK_PREFIX)) {
        if (streamCallback && line.startsWith(STREAM_FRAME_PREFIX)) {
          StreamSample sample{};
          if (StreamWire_Decode(line.constData(),
                                static_cast<size_t>(line.size()), &sample)) {
            streamCallback(sample);
          }
        }
        continue;
      }
      const auto reply = QJsonValue::fromJson(line);
      if (!reply.isObject()) {
        fail(command + ": invalid JSON reply");
      }
      return reply.toObject();
    }
    // 已超过回复行的长度上限，后续收到换行也无法组成有效回复。
    if (port.bytesAvailable() > 4096) {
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
      {"identify-motor",
       "Run live deadtime or current-loop electromechanical identification",
       {},
       "port can-interface can-channel can-node can-mode out vel-bw-hz",
       "via-gui power apply no-loop-init deadtime"},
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
       "dry-run power no-rl-eq"}};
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
    // identify-mechanics 接受任意多个 CSV，其余命令的位置参数数量必须精确匹配。
    if (name == "identify-mechanics" ? a.positional.isEmpty()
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
    if (a.command == "run" || a.command == "trial" || a.command == "capture") {
      return runExperiment(a, console);
    }
    if (name == "identify-mechanics") {
      try {
        printJson(identifyMechanics(a, parser.values("label")));
      } catch (const std::runtime_error& error) {
        // 此子命令把无法读取数据或完成拟合也归为用法错误（退出码 2）。
        throw UsageError(error.what());
      }
    } else if (name == "identify-motor") {
      if (!a.has("power")) {
        throw UsageError("identify-motor requires --power confirmation");
      }
      openDevice(a, console);
      const auto info = console.exchange("info");
      if (!info.value("ok").toBool()) {
        fail("无法读取板卡 info");
      }
      const double tickHz = info.value("tick_hz").toDouble(170000000.0);
      const std::atomic_bool cancel{false};
      QJsonObject out;
      if (a.has("deadtime")) {
        const auto res = commissioning::runDeadtimeIdentification(
            console, {}, cancel, a.has("apply"));
        out = res.toJson();
        out["applied"] = res.ok && a.has("apply");
        if (!a.get("out").isEmpty()) writeJson(a.get("out"), out);
        printJson(out);
        return res.ok ? 0 : 1;
      }
      const double velBwHz =
          a.has("vel-bw-hz") ? a.numeric("vel-bw-hz", 3.0, 80.0) : 0.0;
      const auto res = commissioning::runElectromechanicalIdentification(
          console, {}, tickHz, !a.has("no-loop-init"), cancel, a.has("apply"),
          {}, velBwHz);
      out = res.toJson();
      out["applied"] = res.ok && a.has("apply");
      if (!a.get("out").isEmpty()) writeJson(a.get("out"), out);
      printJson(out);
      return res.ok ? 0 : 1;
    } else if (name == "list") {
      // 只列标题；各阶段的证据项由 run <stage> --dry-run 输出。
      const auto& stages = stageDescriptions();
      for (auto it = stages.begin(); it != stages.end(); ++it) {
        print(it.key() + "  " + it.value().first());
      }
    } else if (name == "ports") {
      const auto ports = QSerialPortInfo::availablePorts();
      for (const auto& p : ports) {
        print(p.portName() + "\t" + p.description());
      }
      // 未列出端口时提示也走 stdout，退出码仍为
      // 0；提示覆盖最常见的连线与驱动原因。
      if (ports.isEmpty()) {
        print("系统未列出串口。请检查 USB 数据线、驱动及设备供电。");
      }
    } else if (name == "can-channels") {
      const QStringList backends = a.has("can-interface")
                                       ? QStringList{a.require("can-interface")}
                                       : device::availableCanBackends();
      bool anyChannel = false;
      for (const auto& backend : backends) {
        QString error;
        const auto channels = device::availableCanChannels(backend, &error);
        for (const auto& ch : channels) {
          anyChannel = true;
          print(ch.backend + "\t" + ch.channel +
                (ch.description.isEmpty() ? QString() : "\t" + ch.description));
        }
        if (channels.isEmpty() && !error.isEmpty()) {
          print(backend + "\t(unavailable: " + error + ")");
        } else if (channels.isEmpty()) {
          print(backend + "\t(no channels)");
        }
      }
      if (!anyChannel) {
        print(
            "未检测到 CAN 通道。请检查 CAN 适配器、驱动或指定 "
            "--can-interface。");
      }
    } else if (name == "analyze") {
      // 按 label 分组计算，默认使用 G431 的 170 MHz。其他时基须通过 --tick-hz
      // 指定。
      const auto hz =
          a.has("tick-hz") ? a.numeric("tick-hz", 1, infinity) : 170000000;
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
      printJson(compareRuns(a.positional[0], a.positional[1],
                            a.require("action-label")));
    } else if (name == "gain") {
      QString phase = a.require("phase");
      int i = QString("abc").indexOf(phase);
      if (phase.size() != 1 || i < 0) {
        throw UsageError("Expected --phase a, b or c");
      }
      double amps = a.numeric("amps", -infinity, infinity);
      double zero = meanRaw(a.require("zero"), i),
             known = meanRaw(a.require("known"), i);
      if (amps == 0 || known == zero) {
        fail("Expected nonzero reference current and distinct ADC means");
      }
      // 两次采集的均值差给出有符号 A/count；command
      // 字段可直接粘贴回固件或串口会话。
      printJson({{"phase", phase},
                 {"zero_counts", zero},
                 {"known_counts", known},
                 {"gain_a_per_count", amps / (known - zero)},
                 {"command",
                  "set gain_" + phase + " " + decimal(amps / (known - zero))}});
    } else if (name == "command") {
      const auto line = a.positional.first();
      const bool invalid_char = std::any_of(
          line.cbegin(), line.cend(),
          [](QChar ch) { return ch.unicode() < u' ' || ch.unicode() > u'~'; });
      if (line.trimmed().isEmpty() || invalid_char) {
        fail("Expected a single printable ASCII command");
      }
      // 这些命令需由限时试验处理人工确认与停机；保留只读的 cal status。
      const auto words = line.simplified().split(' ');
      if (words != QStringList{"cal", "status"} &&
          words != QStringList{"audio", "status"} &&
          QStringList{"start", "iq", "move", "velocity", "torque_ff", "pwm",
                      "cal", "inject", "tone", "audio", "impedance"}
              .contains(words.first().toLower())) {
        fail("Use a bounded run or trial for powered operations");
      }
      openDevice(a, console);
      auto reply = console.exchange(line);
      printJson(reply);
      // 固件拒绝时以退出码 1 结束，回复本身照常打印供排查。
      return reply.value("ok") == false;
    } else if (name == "audio-stream") {
      const QString file = a.positional.first();
      const double volts =
          a.has("volts") ? a.numeric("volts", 0.001, 50.0) : 0.25;
      const bool followPwm =
          a.has("sample-hz") &&
          a.get("sample-hz").compare("pwm", Qt::CaseInsensitive) == 0;
      int sampleHz = 16000;
      if (a.has("sample-hz") && !followPwm) {
        sampleHz =
            static_cast<int>(std::llround(a.numeric("sample-hz", 4000, 40000)));
      }
      const QString axisName = a.get("axis", "q").toLower();
      if (axisName != "q" && axisName != "d") {
        throw UsageError("Expected --axis q or d");
      }
      const QString codecName = a.get("codec", "adpcm").toLower();
      if (codecName != "adpcm" && codecName != "pcm8" && codecName != "pcm16") {
        throw UsageError("Expected --codec adpcm, pcm8, or pcm16");
      }
      const AudioCodec codec =
          codecName == "pcm16" ? AUDIO_CODEC_PCM16
                               : (codecName == "pcm8" ? AUDIO_CODEC_PCM8
                                                      : AUDIO_CODEC_IMA_ADPCM);
      const double minHz =
          a.has("min-hz") ? a.numeric("min-hz", 100.0, 10000.0) : 180.0;
      const double maxSeconds =
          a.has("max-seconds") ? a.numeric("max-seconds", 0.1, 3600.0) : 600.0;
      const bool rlEq = !a.has("no-rl-eq");

      const auto decoded = phasechord::audio::LoadAudioFile(file);
      if (!decoded.ok) {
        fail(decoded.error);
      }

      const auto target = resolveDeviceTarget(a);
      double pwmHz = 20000.0;
      double resistance = 2.55;
      double inductance = 0.00086;
      double currentBandwidthHz = 0.0;
      const bool live = !a.has("dry-run") && target.isSet();
      if (live) {
        if (!a.has("power")) {
          throw UsageError("Live audio streaming requires --power");
        }
        openDevice(a, console);
        if (console.isCan()) {
          fail(
              "Real-time PCM audio streaming is only supported over USB "
              "serial; use --port");
        }
        const auto info = console.exchange("info");
        if (value(info, "fw") < 5) {
          fail("Firmware protocol v5+ is required for audio streaming");
        }
        if (info.contains("audio") && info["audio"].isBool() &&
            !info["audio"].toBool()) {
          fail(
              "Firmware was built with PHASECHORD_AUDIO=OFF "
              "(info.audio=false)");
        }
        const auto status = console.exchange("status");
        if (status["pwm_hz"].toDouble() > 0.0) {
          pwmHz = status["pwm_hz"].toDouble();
        }
        if (followPwm) {
          sampleHz = static_cast<int>(std::llround(pwmHz));
        }
        if (sampleHz < 4000 ||
            sampleHz > static_cast<int>(std::llround(pwmHz))) {
          fail(QString("Sample rate %1 Hz exceeds valid 4000..%2 Hz range")
                   .arg(sampleHz)
                   .arg(static_cast<int>(std::llround(pwmHz))));
        }
        const int maxSamples =
            codec == AUDIO_CODEC_PCM16
                ? AUDIO_PCM16_MAX_SAMPLES
                : (codec == AUDIO_CODEC_PCM8 ? AUDIO_PCM8_MAX_SAMPLES
                                             : AUDIO_ADPCM_MAX_SAMPLES);
        const double wireBitsPerSec =
            (static_cast<double>(sampleHz) / static_cast<double>(maxSamples)) *
            static_cast<double>(AUDIO_FRAME_LINE_SIZE) * 10.0;
        if (wireBitsPerSec > 921600.0 * 0.85) {
          fail(
              "Sample rate and codec exceed 921600 baud UART bandwidth budget");
        }
        const auto rd = ready(console, "audio");
        if (!rd["ready"].toBool()) {
          fail("Device not ready for audio: " + rd["reason"].toString());
        }
        const auto rReply = console.exchange("get phase_resistance_ohm");
        const auto lReply = console.exchange("get phase_inductance_h");
        const auto bwReply = console.exchange("get current_bandwidth_hz");
        if (rReply["ok"].toBool()) resistance = rReply["value"].toDouble();
        if (lReply["ok"].toBool()) inductance = lReply["value"].toDouble();
        if (bwReply["ok"].toBool()) {
          currentBandwidthHz = bwReply["value"].toDouble();
        }
      } else if (followPwm) {
        sampleHz = 20000;
      }

      phasechord::audio::AudioDspOptions dsp;
      dsp.targetSampleHz = sampleHz;
      dsp.pwmHz = pwmHz;
      dsp.highPassHz = minHz;
      dsp.rlPreEmphasis = rlEq;
      dsp.phaseResistanceOhm = resistance;
      dsp.phaseInductanceH = inductance;
      dsp.currentBandwidthHz = currentBandwidthHz;
      const auto processed =
          phasechord::audio::ProcessAudio(decoded.buffer, dsp);
      phasechord::audio::AudioStreamPacketizer packetizer(
          processed.pcm16, processed.sampleRateHz, codec);
      if (packetizer.empty()) {
        fail("Audio contains no playable samples");
      }
      if (!live) {
        printJson({{"dry_run", true},
                   {"file", file},
                   {"sample_hz", processed.sampleRateHz},
                   {"codec", codecName},
                   {"axis", axisName},
                   {"volts", volts},
                   {"min_hz", minHz},
                   {"rl_eq", rlEq},
                   {"duration_s", packetizer.durationS()},
                   {"frames", static_cast<qint64>(packetizer.totalFrames())},
                   {"peak_norm", processed.peakNorm},
                   {"rms_norm", processed.rmsNorm}});
        return 0;
      }

      AudioFeedback latestFb{};
      bool haveFb = false;
      int ringCapacity = 512;
      std::size_t ackedFrame = 0;
      std::size_t ackedSamples = 0;
      std::size_t nextFrame = 0;
      QElapsedTimer wall;
      qint64 lastFbMs = 0;
      console.setAudioFeedbackCallback([&](const AudioFeedback& fb) {
        latestFb = fb;
        haveFb = true;
        if (fb.capacity_samples > 0U) {
          ringCapacity = static_cast<int>(fb.capacity_samples);
        }
        lastFbMs = wall.elapsed();
        while (ackedFrame < nextFrame) {
          const auto seq = packetizer.frameAt(ackedFrame).seq;
          if (seq == fb.last_seq) {
            ++ackedFrame;
            ackedSamples = packetizer.sampleOffsetAtFrame(ackedFrame);
            break;
          }
          const std::uint16_t delta =
              static_cast<std::uint16_t>(fb.last_seq - seq);
          if (delta == 0U || delta > 1024U) break;
          ++ackedFrame;
          ackedSamples = packetizer.sampleOffsetAtFrame(ackedFrame);
        }
      });

      const auto startCmd = QString("audio start %1 %2 %3 %4")
                                .arg(processed.sampleRateHz)
                                .arg(decimal(volts), axisName, decimal(minHz));
      const auto started = console.exchange(startCmd);
      if (!started["ok"].toBool()) {
        console.setAudioFeedbackCallback({});
        fail("Firmware rejected audio start: " + started["error"].toString());
      }
      const int startedCapacity =
          started["audio"].toObject()["capacity"].toInt(0);
      if (startedCapacity > 0) {
        ringCapacity = startedCapacity;
      }

      wall.start();
      const qint64 maxMs =
          static_cast<qint64>(std::llround(maxSeconds * 1000.0));
      const int maxSamplesPerFrame =
          codec == AUDIO_CODEC_PCM16
              ? AUDIO_PCM16_MAX_SAMPLES
              : (codec == AUDIO_CODEC_PCM8 ? AUDIO_PCM8_MAX_SAMPLES
                                           : AUDIO_ADPCM_MAX_SAMPLES);
      const double framesPerSec = static_cast<double>(processed.sampleRateHz) /
                                  static_cast<double>(maxSamplesPerFrame);
      // 40 kHz PCM8 与 20 kHz PCM16 同为 645 fps，须按帧率与采样率缩短等待。
      const int feedbackWaitMs =
          (framesPerSec >= 400.0 || processed.sampleRateHz >= 30000) ? 1 : 2;
      bool interrupted = false;
      QString stallReason;
      try {
#ifdef _WIN32
        HighResTimerGuard timerGuard;
#endif
        while (wall.elapsed() < maxMs) {
          checkInterrupted();
          console.pumpAudioFeedback(0);
          if (haveFb && (latestFb.flags & AUDIO_FB_FLAG_ACTIVE) == 0U) {
            if (nextFrame >= packetizer.totalFrames()) {
              break;
            }
            stallReason = "Firmware stopped audio playback early";
            break;
          }
          if (wall.elapsed() - lastFbMs >= 500) {
            stallReason =
                "Timed out waiting for audio feedback (@) from firmware";
            break;
          }
          const auto sentSamples = packetizer.sampleOffsetAtFrame(nextFrame);
          const double inFlight =
              sentSamples > ackedSamples
                  ? static_cast<double>(sentSamples - ackedSamples)
                  : 0.0;
          double consumed = 0.0;
          if (haveFb && latestFb.state == AUDIO_STREAM_PLAYING) {
            consumed = static_cast<double>(
                           std::max<qint64>(0, wall.elapsed() - lastFbMs)) *
                       processed.sampleRateHz / 1000.0;
          }
          double estFill =
              std::max(0.0, (haveFb ? latestFb.buffered_samples : 0.0) +
                                inFlight - consumed);
          const double targetFill =
              std::clamp(std::floor(static_cast<double>(ringCapacity) * 0.75),
                         256.0, std::max(256.0, ringCapacity - 128.0));
          QList<QByteArray> batch;
          std::size_t pendingFrame = nextFrame;
          while (batch.size() < 8 && pendingFrame < packetizer.totalFrames() &&
                 estFill + packetizer.frameAt(pendingFrame).count <=
                     targetFill) {
            batch.append(packetizer.encodedLineAt(pendingFrame));
            estFill += packetizer.frameAt(pendingFrame).count;
            ++pendingFrame;
          }
          const int sentThisPass = static_cast<int>(batch.size());
          if (sentThisPass > 0) {
            if (!console.writeRawFrames(batch)) {
              fail("Failed while writing audio frame batch to serial port");
            }
            nextFrame = pendingFrame;
          }
          if (nextFrame >= packetizer.totalFrames() &&
              (!haveFb || latestFb.buffered_samples <= 8U ||
               (latestFb.flags & AUDIO_FB_FLAG_ACTIVE) == 0U)) {
            break;
          }
          const bool bufferFull =
              nextFrame < packetizer.totalFrames() &&
              estFill + packetizer.frameAt(nextFrame).count > targetFill;
          console.pumpAudioFeedback(
              (sentThisPass == 0 || bufferFull) ? feedbackWaitMs : 0);
        }
      } catch (const std::runtime_error&) {
        interrupted = true;
      }

      console.setAudioFeedbackCallback({});
      if (interrupted) {
        (void)console.emergencyStop();
        fail("Audio stream interrupted; emergencyStop sent");
      }
      if (!stallReason.isEmpty()) {
        QString details;
        try {
          (void)console.exchange("audio stop");
          const auto st = console.exchange("status");
          details = QString(" (state=%1, fault=%2)")
                        .arg(st["state"].toString())
                        .arg(st["fault"].toInt());
        } catch (const std::runtime_error&) {
        }
        fail(stallReason + details);
      }
      (void)console.exchange("audio stop");
      const auto finalStatus = console.exchange("audio status");
      printJson(
          {{"ok", true},
           {"file", file},
           {"frames_sent", static_cast<qint64>(nextFrame)},
           {"frames_total", static_cast<qint64>(packetizer.totalFrames())},
           {"elapsed_s", wall.elapsed() / 1000.0},
           {"rx_packets", finalStatus["rx_packets"]},
           {"underruns", finalStatus["underruns"]},
           {"drops", finalStatus["drops"]},
           {"thermal_scale", finalStatus["thermal_scale"]}});
      return 0;
    } else {
      // doctor：先读 info/status；固件协议 v3 起才支持逐动作 ready
      // 查询，旧固件只报告基本状态。
      QStringList actions{"current",     "position", "r",      "l",
                          "commutation", "encoder",  "cogging"};
      if (a.has("for")) {
        QStringList allowed = actions;
        allowed.append("encoder_refine");
        allowed.append("impedance");
        allowed.append("audio");
        if (!allowed.contains(a.get("for"))) {
          throw UsageError("Unknown readiness action");
        }
        actions = {a.get("for")};
      }
      const auto target = openDevice(a, console);
      const auto info = console.exchange("info"),
                 status = console.exchange("status");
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
        printJson({{"info", info},
                   {"status", status},
                   {"actions", checks},
                   {"readiness_supported", supported}});
      } else {
        print(target.displayName() + " · 固件协议 " +
              decimal(value(info, "fw")) + " · " +
              info.value("board_uid").toString("UID 未提供"));
        const auto pwm = status.contains("pwm")
                             ? (flag(status, "pwm") ? "已启用" : "关闭")
                             : "未报告";
        print("轴状态 " + status["state"].toString() + " · PWM " + pwm +
              " · 编码器" +
              (status["encoder_valid"].toVariant().toBool() ? "有效"
                                                            : "无有效读数"));
        for (const auto& reason : faultDescriptions(status)) print(reason);
        if (!supported) {
          print("固件不支持按动作查询");
        }
        for (const auto& action : actions) {
          if (checks.contains(action)) {
            const auto r = checks[action].toObject();
            print(action.leftJustified(14) +
                  (r["ready"].toBool() ? QString("就绪")
                                       : "未就绪 [" + r["reason"].toString() +
                                             "] " + r["hint"].toString()));
          }
        }
      }
      // 指定 --for 时，未就绪或协议版本不支持动作查询都返回 1。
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
