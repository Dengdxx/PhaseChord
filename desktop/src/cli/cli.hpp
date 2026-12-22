/** @file cli.hpp
 *  @brief 命令行参数、串口会话及数据工具接口。
 */

#pragma once

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QSerialPort>
#include <QStringList>
#include <atomic>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>

#include "communication/audio_stream_wire.h"
#include "communication/stream_wire.h"
#include "device/can_transport.hpp"

namespace device {
class GuiProxyClient;
}

namespace bench {
class CanLink;
// 固件回复、CSV 行与 result.json 共用同一 JSON 行结构。
using Row = QJsonObject;
using Rows = QList<Row>;
using Predicate = std::function<bool(const Row&)>;
using StreamCallback = std::function<void(const StreamSample&)>;
using AudioFeedbackCallback = std::function<void(const AudioFeedback&)>;
// 传给 number()/Arguments::numeric() 表示该侧不设界限。
constexpr double infinity = std::numeric_limits<double>::infinity();

// 用法错误：runCli 捕获后打印 Usage: 前缀并返回退出码 2，与运行失败（1）区分。
struct UsageError : std::runtime_error {
  using std::runtime_error::runtime_error;
};
// 抛出带 message 的 std::runtime_error，将错误交给上层处理。
[[noreturn]] void fail(const QString& message);
// 将文本及换行输出到 stdout；Windows 控制台走宽字符接口，其他情况下以 UTF-8 输出并刷新。
void print(const QString& message);
// 以缩进格式将 JSON 对象输出到 stdout；一个对象可占多行。
void printJson(const Row& value);
/** 将 status 中非零的轴、板层和标定故障码解码为中文，未知码保留数值。 */
QStringList faultDescriptions(const Row& status);
// 取有限数值并校验闭区间 [low, high]；缺失、类型不符、NaN/Inf 或越界时以 name 为提示 fail()。
double number(const QJsonValue& v, const QString& name, double low = -infinity, double high = infinity);
// 读取 row[key] 的数值；缺失或非法时以 key 为提示 fail()。
double value(const Row& row, const QString& key);
// 读取布尔或数值标志，非零数值视为真。字段缺失或类型无效时抛异常。
bool flag(const Row& row, const QString& key);
// 9 位有效数字、小数点固定为 .（不受区域设置影响），用于把数值拼进固件 ASCII 命令。
QString decimal(double n);
/** 比较固件 RAM 的 float32 数值，而不是使用硬件容差。
 *  actual/expected 须来自数值读回或已发送的十进制请求；非有限值或 float32
 * 溢出返回 false。
 */
bool sameRamValue(double actual, double expected);
// 读取顶层为 JSON 对象的文件。打开失败、解析失败或顶层类型不符时抛异常，消息包含路径。
Row loadJson(const QString& path);
// 将对象写入 JSON 文件；默认以 QSaveFile 原子替换，exclusive 为真时仅允许新建。
// 写入失败时抛异常；独占写入失败会尝试删除不完整文件。
void writeJson(const QString& path, const Row& object, bool exclusive = false);
// 逐行读取带表头的 UTF-8 CSV；label 保留原字符串。
// 其他列按 JSON、数值和布尔值约定解释。
// 文件无法读取、格式无效或行宽与表头不符时抛异常。
// requiredColumns 中任一列未在表头恰好出现一次时抛异常。
Rows loadCsv(const QString& path, const QStringList& requiredColumns = {});
// 原子写出 CSV，列取各行键的并集；rows 为空时不写，无法创建或提交文件时抛异常。
void writeCsv(const QString& path, const Rows& rows);
// 计算一次录波的时长、电流误差和占空比指标。rows 按采样顺序提供 32 位 tick、
// 以 A 为单位的 iq、iq_ref、id，以及三相占空比 da、db、dc。hz 为板上 tick 频率，
// 相邻样点的间隔须小于一次回绕周期。可选字段须每行都有数值或布尔值才参与统计。
// 无样点、时基非正或所用数值无效时抛异常。
Row traceMetrics(const Rows& rows, double hz);
// 对照同阶段的两次运行；base/candidate 可为结果目录或 result.json，阶段只支持 P3/P4/trial。
// 按 label 输出共有数值指标的差值、试验条件及缺失项。阶段不匹配或没有共有数值指标时抛异常。
Row compareRuns(const QString& base, const QString& candidate, const QString& label);
// 对整份 CSV 求指定相（0/1/2）的原始 ADC 均值，单位为 count；无样点或有无效样点时抛异常。
double meanRaw(const QString& file, int phase);
// 判断一相 ADC 样本是否新鲜、未饱和且在可选的 adc_range 内；phase 为 0/1/2。
// raw_valid 和 current_valid 缺省时不检查；current 为真才检查 current_valid。
// 采样无效返回 false；必需的数值或标志无法解析时可抛异常。
bool adcValid(const Row& row, int phase, bool current = false);
// 检查 CLI 信号处理器置位的中断标志；收到 SIGINT/SIGTERM 后抛出消息为 Interrupted 的异常。
void checkInterrupted();

/** 在 GUI 与独占设备连接的 worker 之间传递急停请求和写出结果。 */
class EmergencyStopRequest {
 public:
  /** 请求 worker 写出急停并等待结果；须从设备所属线程之外调用。
   *  发送失败或一秒内未处理时返回 false；true 仅表示已写出，不确认关桥。
   */
  bool request();
  /** 异步发起急停请求而不阻塞当前线程；由 pollResult() 查询写出状态。 */
  void beginRequest();
  /** 仅当请求仍处于等待态时记录写出结果；用于工作线程急停收尾回传。 */
  void complete(bool sent);
  /** 返回最近一次急停请求的非阻塞结果；仍在等待 worker 处理时返回
   * std::nullopt。 */
  std::optional<bool> pollResult() const;
  /** 返回当前是否尚未发起外部急停请求（Idle 态）。 */
  bool isIdle() const { return state_.load() == State::Idle; }

 private:
  friend class Console;
  enum class State { Idle, Requested, Sent, Failed };
  std::atomic<State> state_{State::Idle};
};

// 控制台通信抽象。可打开 921600 8N1 串口或标准 ISO-TP CAN 通道；
// 测试子类重写 open/exchange 注入模拟板卡。
class Console {
 public:
  /** 可选关联跨线程急停请求；通信与实际急停写出均在设备所属线程执行。 */
  explicit Console(std::shared_ptr<EmergencyStopRequest> emergencyStop = {});
  virtual ~Console();
  // 打开指定串口并尝试清空缓冲；打开失败时抛异常，消息含端口名与系统错误。
  virtual void open(const QString& name);
  // 打开指定 CAN FD 适配器节点（默认 1/5 Mbit/s）；失败时抛异常。
  virtual void openCan(const device::CanEndpoint& endpoint);
  // 注入已打开的 CAN 传输后端（供自动化环回测试复用）。
  void openCanTransport(std::shared_ptr<device::CanTransport> transport,
                        int node, const device::CanEndpoint& endpoint = {});
  // 连接到运行中的 GUI 代理，复用其当前持有的真实串口或 CAN
  // 连接；失败时抛异常。
  virtual void openGuiProxy(const QString& serverName = {});
  // 返回通过 GUI 代理连接到的目标描述；未走 GUI 代理时返回空字符串。
  virtual QString guiTargetDisplay() const;
  virtual bool isCan() const;
  // 当控制台自身运行在 CAN 通道上时，返回共用底层 CanMux
  // 的实时控制链路；否则返回空指针。
  virtual std::unique_ptr<CanLink> borrowCanLink(int node);
  // 在已打开的串口或 CAN 管理通道上发送一条无换行的 ASCII 命令并返回一个 JSON
  // 对象。 发送与接收共用 timeoutMs（毫秒），同一链路上的请求须串行。
  // 传输或格式错误时抛异常，固件拒绝时返回原始回复。
  virtual Row exchange(const QString& command, int timeoutMs = 500);
  // 尽力写出 estop（串口发 \nestop\n，CAN 发 0x200+node 急停帧）。
  // 返回 true 仅表示命令已写出，关桥状态须另行确认。
  virtual bool emergencyStop();
  // 注册或清空串口精简流（$ 帧）回调。仅影响串口路径，不影响 CAN/代理。
  virtual void setStreamCallback(StreamCallback callback);
  // 消费串口缓冲区中的完整推流帧并在未立即收到数据时最多等待 waitMs 毫秒。
  // 非串口连接或测试桩默认路径按 waitMs 短暂休眠；绝不丢弃未成行字节。
  virtual void pumpStream(int waitMs);
  /** 直接写入一行无需即时回执的串口旁路帧（! 音频数据帧）。 */
  virtual bool writeRawFrame(const QByteArray& frame);
  /** 批量写入多行串口旁路帧（! 音频数据帧）；真实串口合并单次写入并等待落线，
   *  测试桩默认逐帧转发。 */
  virtual bool writeRawFrames(const QList<QByteArray>& frames);
  /** 注册或清空固件 @ 音频水位反馈回调。 */
  virtual void setAudioFeedbackCallback(AudioFeedbackCallback callback);
  /** 注册或清空跨线程急停请求句柄；须在设备线程启动 I/O 前或空闲时调用。 */
  void setEmergencyStopRequest(std::shared_ptr<EmergencyStopRequest> request) {
    emergencyStopRequest_ = std::move(request);
  }
  /** 注册或清空协作取消标志；置位后阻塞中的 exchange 会在轮询间隔内抛异常退出。
   */
  void setCancelFlag(std::shared_ptr<std::atomic_bool> cancel) {
    cancelFlag_ = std::move(cancel);
  }
  /** 消费并等待最多 waitMs 毫秒以接收 @ 音频水位帧。 */
  virtual void pumpAudioFeedback(int waitMs);

 private:
  void checkEmergencyStop();
  void checkCancelled() const;

  std::shared_ptr<EmergencyStopRequest> emergencyStopRequest_;
  std::shared_ptr<std::atomic_bool> cancelFlag_;
  QSerialPort port_;
  std::shared_ptr<device::CanMux> canMux_;
  device::CanEndpoint canEndpoint_;
  std::unique_ptr<device::GuiProxyClient> guiProxy_;
  StreamCallback streamCallback_;
  AudioFeedbackCallback audioFeedbackCallback_;
};

// 已解析的命令连接目标：串口、CAN 节点或 GUI IPC 代理。
struct DeviceTarget {
  enum class Kind { None, Serial, Can, GuiProxy };
  Kind kind = Kind::None;
  QString port;
  device::CanEndpoint can;
  QString guiProxy;

  bool isSet() const { return kind != Kind::None; }
  QString displayName() const {
    if (kind == Kind::Serial) return port;
    if (kind == Kind::Can) return can.displayName();
    if (kind == Kind::GuiProxy) {
      return guiProxy.isEmpty() ? QStringLiteral("GUI")
                                : QStringLiteral("GUI (%1)").arg(guiProxy);
    }
    return QString();
  }
};

// 一个已解析的子命令：command/action、位置参数与 --选项（值只保留字符串）。
struct Arguments {
  QString command, action;
  QStringList positional;
  QMap<QString, QString> options;
  bool has(const QString& key) const {
    return options.contains(key);
  }
  QString get(const QString& key, const QString& fallback = {}) const {
    return options.value(key, fallback);
  }
  // 取必填选项；未提供或值为空都按缺参抛出 UsageError（退出码 2）。
  QString require(const QString& key) const;
  // 读取必填选项并解析为闭区间 [low, high] 内的有限 double。缺失、空值或非法数值抛出 UsageError。
  double numeric(const QString& key, double low, double high) const;
};

// 解析命令行中的 --port / --can-interface / --can-channel / --can-node（默认
// 1）/ --can-mode（fd|classic，默认 fd）或 --via-gui。allowDualCan 为假时
// 目标参数互斥；参数不成对或越界时抛出 UsageError。
DeviceTarget resolveDeviceTarget(const Arguments& args,
                                 bool allowDualCan = false);
// 要求命令行明确指定至少一个连接目标（直连或 --via-gui），否则抛出 UsageError。
DeviceTarget requireDeviceTarget(const Arguments& args,
                                 bool allowDualCan = false);
// 校验目标并打开对应串口或 CAN 控制台，返回已解析目标。
DeviceTarget openDevice(const Arguments& args, Console& console,
                        bool allowDualCan = false);

// 使用真实串口或 CAN 控制台的 CLI 入口。
int runCli(QStringList args);
// 解析并执行子命令。args 从子命令名开始，console 由调用方持有。
// 会安装 SIGINT 和 SIGTERM 处理器。返回进程退出码，0 为成功，1 为运行失败，2 为用法错误。
int runCli(QStringList args, Console& console);
// 在已打开的 QIODevice 上发送一条 ASCII 命令并读取一行 JSON 对象。
// command 不含换行，发送和接收共用 timeoutMs（毫秒）。回复按换行分帧并限长。
// 不要在同一设备上交错请求；$ 帧不算应答。有 streamCallback
// 时传递解码后的推流样本。// checkInterrupt
// 在发送及等待读取期间同步调用，可抛异常打断交换。
// 传输失败、超时、超长或回复类型不符时抛异常。
Row exchangeLine(QIODevice& port, const QString& command, int timeoutMs,
                 const StreamCallback& streamCallback = {},
                 const std::function<void()>& checkInterrupt = {});
// 离线拟合折算至电机轴的惯量（kg·m²）和两向有效摩擦（N·m）；输出不写入板卡。
// args 提供录波 CSV 和实测 Kt（N·m/峰值 dq A），所有 CSV 须使用同一 tick 频率；labels 为空时选正反定位录波。
// 各方向至少需要两个有效窗口，组内加速度变化须达到阈值。参数、记录或拟合无效时抛异常。
Row identifyMechanics(const Arguments& args, QStringList labels);
// 离线汇总 trial cal 或 P5 结果的质量指标、失败原因和多轮重复性。
// results 为结果目录或其中的 result.json，同目录须有 status.csv；
// 编码器和齿槽标定成功时还须有 tables.csv。
// 标定失败属于正常输入；文件缺失或损坏、没有标定记录时抛异常。
Row calibrationQuality(const QStringList& results);
// 执行 config 子命令：backup 新建备份，diff 离线比较；restore/swap 默认只预览。
// --apply 只写 RAM，要求固件允许在空闲时重配；restore 须匹配板卡 UID，swap 须先写新备份。
// 失败时抛异常；应用或读回未确认时先重新备份核对，再决定是否 save。
int runConfig(const Arguments& args, Console& port);
/** 从已独占的串口读回完整 RAM 配置，返回与 CLI 备份兼容的 JSON。
 *  expected_uid 须为目标板卡 UID；UID 不匹配、传输或记录校验失败时抛异常。
 */
Row readConfigurationSnapshot(Console& port, const QString& expected_uid,
                              const QString& assembly);
/** 从已连接的控制台通过 cfg snapshot/read 读回完整配置与补偿表，不校验 UID。 */
Row readConfigurationTables(Console& port);
/** 从配置字段清单构造本地演练的初始 RAM 数值，无需连接设备。 */
Row simulatedRamParameters(bool calibrated);
// 执行 run/trial/capture/identify-load；实机 P2–P6、trial 和 identify-load 需要
// --power，非 trial 须从关桥的 IDLE 开始。
// 实机运行须指定新输出目录。参数或创建目录失败时抛异常；运行阶段异常会记录为 fail，
// 若本轮可能已使能输出则先尝试急停。保存失败可继续向外抛异常。
int runExperiment(const Arguments& args, Console& port);
// 查询动作就绪情况，附上中文 hint；未知 reason 原样保留。
// 在已打开的控制台上调用。要求 ok 为真、ready 为布尔值、reason 非空，
// 且可选的 action 与请求一致。传输或回复校验失败时抛异常。
Row ready(Console& console, const QString& action);
// P0–P6 的标题与需人工记录的证据项：首个字符串是标题，其余作为 pending 检查写入结果。
const QMap<QString, QStringList>& stageDescriptions();
}  // namespace bench
