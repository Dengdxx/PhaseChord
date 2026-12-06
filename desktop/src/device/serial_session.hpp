/** @file serial_session.hpp
 *  @brief 工作台串口会话接口和信号。
 */

#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSerialPort>
#include <QStringList>
#include <QTimer>
#include <array>
#include <cstdint>
#include <memory>

#include "communication/isotp.h"
#include "device/can_transport.hpp"

// 与板卡收发的设备会话（支持串口与 CAN
// 管理通道），同一时刻只允许一个未完成请求。 在创建对象的线程调用，依赖该线程的
// Qt 事件循环推进收发和超时。 通信超时或传输错误会结束本轮并发出
// disconnected，真实连接须重新打开。
class SerialSession : public QObject {
  Q_OBJECT

 public:
  // Serial/Can 走硬件链路；Calibrated 用内置应答模拟就绪态板卡。
  enum class Source { Serial, Can, Calibrated };

  explicit SerialSession(QObject* parent = nullptr);
  ~SerialSession() override;
  // 关闭现有连接后切换来源；模拟来源不需要 open，connected() 直接为 true。
  void select(Source source);
  // 用设备名 port 以 921600
  // 8N1、无流控打开串口，替换已有连接并清空收发缓冲区。 非 Serial
  // 来源直接返回 false；尝试打开端口失败时还会发出 disconnected。
  bool open(const QString& port);
  // 打开指定 CAN 适配器与节点（默认 500 kbit/s）；非 Can 来源返回 false。
  bool openCan(const device::CanEndpoint& endpoint);
  // 注入已打开的 CAN 传输后端（供异步环回测试使用）；非 Can 来源返回 false。
  bool openCanTransport(std::shared_ptr<device::CanTransport> transport,
                        int node, const device::CanEndpoint& endpoint = {});
  // 关闭端口并取消未完成的查询或录波下载。可重复调用，取消下载时发出 traceDownloadFailed。
  void close();
  // 排队 info、status 和七项 ready 查询。仅在会话已连接且空闲时受理。
  void refresh();
  // 开关 CAN 100 ms 周期状态广播（telemetry on/off）。仅在 CAN
  // 来源已连接且空闲时受理。
  void setCanTelemetry(bool enabled);
  // 从已连接且空闲的串口读取板上已完成的 64 点录波。
  // 先查询 info/status，再按采样顺序读取缓存。完整读回时发出 traceDownloaded；
  // 前提不满足、应答无效或传输中断时发出 traceDownloadFailed。
  void downloadTrace();
  // 开始实时示波。仅在支持流式录波的串口已连接且空闲时受理。
  // 板卡确认后发出 liveTraceStarted，随后逐条上报有效样本。
  void startLiveTrace();
  // 停止示波。若有查询在途，则在该应答后优先发停止命令。
  void stopLiveTrace();
  bool supportsLiveTrace() const { return live_trace_supported_; }
  bool supportsCachedTrace() const { return cached_trace_supported_; }
  bool liveTraceActive() const { return live_trace_active_; }
  // 硬件来源取决于端口或总线是否打开；模拟来源始终视为已连接。
  bool connected() const;
  Source source() const { return source_; }
  /** 返回当前真实硬件连接目标名称；未连接或处于模拟模式时返回空字符串。 */
  QString targetDisplayName() const;
  /** 返回当前 CAN 节点号（1..127）；非 CAN 模式返回 0。 */
  int canNode() const {
    return source_ == Source::Can ? can_endpoint_.node : 0;
  }
  /** 仅在真实硬件已连接且空闲（非实时示波中）时发送一条原始 ASCII 命令。
   *  command 须为 1..127 字节无换行可打印 ASCII；timeoutMs 限幅到 [100,
   * 10000]。 受理时返回 true，并在完成后严格触发一次 rawCommandFinished 信号。
   */
  bool sendRawCommand(const QString& command, int timeoutMs = 750);
  /** 返回当前连接是否已确认支持音频注入。 */
  bool supportsTone() const;
  /** 空闲时读取 status 和 ready tone。
   *  includeParameters 为真时先读取 info 以重新确认板卡 UID 和音频能力，
   *  并在查询完成后一次报告音频参数。includeIdentity 只增加 info。
   *  仅在已连接时受理。
   */
  bool refreshToneStatus(bool includeParameters = false,
                         bool includeIdentity = false);
  /** 发送工作台音频命令。仅接受单音、内置序列或停止，链路不支持或占用时返回
   * false。 受理后由 toneCommandFinished 区分链路失败与固件回执。
   */
  bool sendToneCommand(const QString& command);
  /** 尽力向已连接的板卡发出急停指令，或在演练中锁存急停；不受 busy() 限制。 */
  bool sendEmergencyStop();
  /** 读取本来源的演练快照；串口与 CAN 来源返回空对象。快照不可用于实板恢复。 */
  QJsonObject simulatedSnapshot() const;
  /** 读取当前演练设备保存的完整配置；尚未保存或来源为实板时返回空对象。 */
  QJsonObject simulatedSavedSnapshot() const;
  /** 从演练 Flash 恢复标量和两张表并核对读回；没有本来源快照时返回 false。 */
  bool rebootSimulatedConfiguration();
  /** 从当前演练 RAM 查询一条 info、status 或动作就绪回执；串口与 CAN
   * 来源返回空对象。
   */
  QJsonObject simulatedReply(const QString& action) const;
  /** 同步模拟试转的急停锁存，使各页读取同一故障状态。仅对模拟来源生效。 */
  void setSimulatedEmergencyStop(bool latched);
  /** 在模拟执行器成功并确认关桥后应用本项结果；硬件连接不会受到影响。 */
  void applySimulatedAction(const QString& task, const QJsonObject& options);
  /** 在停机态更新演练 RAM 参数（修改 pole_pairs
   * 会清除换相标定有效位）；硬件连接无动作。 */
  void applySimulatedParameters(const QJsonObject& values);
  /** 设置演练机械参考是否已建立（如串口 impedance
   * 就绪检查）；非模拟来源无动作。 */
  void setSimulatedPositionReferenceValid(bool valid);
  // 一轮查询或录波下载尚未结束，包括两次请求之间等待调度的间隙。
  bool busy() const { return busy_; }
  /** 当前是否正在执行 info/status/ready 查询。 */
  bool refreshing() const { return refreshing_; }

 signals:
  // 一条查询的应答；action 为请求动作名（ready 查询不带 ready 前缀）。
  void reply(const QString& action, const QJsonObject& object);
  // 一轮查询或录波的开始/结束，界面据此禁用发起新请求的控件。
  void busyChanged(bool busy);
  // 打开串口或 CAN 失败，以及通信故障导致会话关闭时报告原因。
  void disconnected(const QString& message);
  // 录波下载完成。tick_hz 为板上 TIM2 计数频率（Hz），rows 按采样顺序排列，sample 从 0 开始。
  void traceDownloaded(double tick_hz, const QJsonArray& rows);
  // 本次录波未完成；message 为原因，界面直接显示。
  void traceDownloadFailed(const QString& message);
  // tick_hz 为板端计时频率，decimation 为实际采样分频，include_adc 表示样本含原始码。
  void liveTraceStarted(double tick_hz, unsigned decimation, bool include_adc);
  // 串口校验成功的一点实时录波。cycle 可用于发现中间缺失的帧。
  void liveTraceSample(const QJsonObject& row);
  // 主动停止时 reason 为空；未开始或通信中断时提供界面提示。
  void liveTraceEnded(const QString& reason);
  // sendRawCommand() 完成后触发；ok 为真时携带固件返回的 JSON 对象，否则携带
  // error。
  void rawCommandFinished(bool ok, const QJsonObject& reply,
                          const QString& error);

  /** 完成同一连接的音频参数读取；未读到的参数不出现在对象中。 */
  void toneParametersRead(const QJsonObject& parameters);
  /** 音频命令完成。ok 表示收到有效应答，reply.ok 表示固件是否受理。 */
  void toneCommandFinished(bool ok, const QJsonObject& reply,
                           const QString& error);

 private:
  enum class Command { None, Raw, Tone };
  bool startCommand(Command kind, const QString& command, int timeoutMs);
  void finishCommand(bool ok, const QJsonObject& reply, const QString& error);
  QJsonObject simulatedToneCommand(const QString& command);
  bool simulatedToneActive() const;
  // 取 pending_ 队首发送；队列空时结束 busy 状态，录波则发出完成信号。
  void sendNext();
  // 按 '\n' 拆分并匹配当前请求。录波下载也接收 ok=false 的拒绝应答。
  void receive(const QByteArray& bytes);
  // 终止当前会话：取消录波、关闭串口并上报 disconnected。
  void fail(const QString& message);
  void closePort(const QString& message);
  void stopTraceOnClose();
  void liveTraceReply(const QString& action, const QJsonObject& object);
  // 处理录波应答。请求被拒或必需字段无效时丢弃整轮记录。
  void traceReply(const QString& action, const QJsonObject& object);
  // 作废进行中的录波并上报原因；未在录波时无动作。
  void abortTrace(const QString& message);
  // CAN ISO-TP 异步收发推进与错误处理。
  void pumpCanTx();
  void receiveCanFrames();
  // 模拟来源的应答内容，字段名按固件 info/status/ready 应答构造。
  QJsonObject fixture(const QString& action) const;

  Source source_ = Source::Serial;
  QHash<Source, QJsonObject> simulated_parameters_;
  QJsonObject simulated_tables_;
  QJsonObject simulated_flash_;
  bool simulated_estop_ = false;
  bool simulated_reference_valid_ = true;
  struct SimulatedTone {
    double hz = 0;
    double volts = 0;
    qint64 ends_at = 0;
  };
  std::array<SimulatedTone, 4> simulated_tones_{};
  QSerialPort port_;
  std::shared_ptr<device::CanTransport> can_transport_;
  device::CanEndpoint can_endpoint_;
  bool can_owned_ = false;
  IsoTp can_isotp_{};
  std::array<std::uint8_t, ISOTP_MAX_LENGTH + 1> can_rx_buffer_{};
  QByteArray can_tx_payload_;
  QElapsedTimer can_clock_;
  QTimer can_pump_;
  QTimer timeout_;
  // 尚未发送的请求队列。
  QStringList pending_;
  // 当前等待应答的单条请求。判断整轮查询或录波是否结束用 busy()。
  QString awaiting_;
  // 尚未成行的接收数据。
  QByteArray buffer_;
  // close 时递增，用于作废已排入事件循环的延迟回调。
  quint64 generation_ = 0;
  // 一轮查询或录波进行中。
  bool busy_ = false;
  bool refreshing_ = false;
  bool downloading_trace_ = false;
  bool cached_trace_supported_ = false;
  bool live_trace_supported_ = false;
  bool live_adc_supported_ = false;
  bool live_trace_active_ = false;
  bool uart_stream_cleared_ = false;
  bool tone_supported_ = false;
  bool tone_interrupted_ = false;
  bool checking_tone_identity_ = false;
  bool reading_tone_parameters_ = false;
  QJsonObject tone_parameters_;
  Command command_ = Command::None;
  int command_timeout_ms_ = 750;
  // 来自 info 的 TIM2 计时频率。
  double trace_tick_hz_ = 0;
  QJsonArray trace_rows_;
};
