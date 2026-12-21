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

#include "communication/audio_stream_wire.h"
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
  // 打开指定 CAN FD 适配器与节点（默认 1/5 Mbit/s）；非 Can 来源返回 false。
  bool openCan(const device::CanEndpoint& endpoint);
  // 注入已打开的 CAN 传输后端（供异步环回测试使用）；非 Can 来源返回 false。
  bool openCanTransport(std::shared_ptr<device::CanTransport> transport,
                        int node, const device::CanEndpoint& endpoint = {});
  // 关闭端口并取消未完成的查询。可重复调用。
  void close();
  // 排队 info、status 和七项 ready 查询。仅在会话已连接且空闲时受理。
  void refresh();
  // 开关 CAN 100 ms 周期状态广播（telemetry on/off）。仅在 CAN
  // 来源已连接且空闲时受理。
  void setCanTelemetry(bool enabled);
  // 硬件来源取决于端口或总线是否打开；模拟来源始终视为已连接。
  bool connected() const;
  Source source() const { return source_; }
  /** 返回当前真实硬件连接目标名称；未连接或处于模拟模式时返回空字符串。 */
  QString targetDisplayName() const;
  /** 返回当前 CAN 节点号（1..127）；非 CAN 模式返回 0。 */
  int canNode() const {
    return source_ == Source::Can ? can_endpoint_.node : 0;
  }
  /** 仅在真实硬件已连接且空闲时发送一条原始 ASCII 命令。
   *  command 须为 1..127 字节无换行可打印 ASCII；timeoutMs 限幅到 [100,
   * 10000]。 受理时返回 true，并在完成后严格触发一次 rawCommandFinished 信号。
   */
  bool sendRawCommand(const QString& command, int timeoutMs = 750);
  /** 返回当前连接是否已确认支持音频注入。 */
  bool supportsTone() const;
  /** 返回当前连接是否支持实时音频流注入（CAN FD 暂未接入音频流）。 */
  bool supportsAudioStream() const;
  /** 返回当前是否处于高吞吐音频流推送态。 */
  bool audioStreamingActive() const { return audio_streaming_active_; }
  /** 启用或关闭实时音频流的 ! 数据帧直通与 @ 水位异步接收。 */
  void setAudioStreamingActive(bool active);
  /** 写入一帧编码好的 ! 音频流帧，不占用命令队列与 busy 状态。 */
  bool sendAudioFrame(const QByteArray& frame);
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
  // 一轮查询尚未结束，包括两次请求之间等待调度的间隙。
  bool busy() const { return busy_; }
  /** 当前是否正在执行 info/status/ready 查询。 */
  bool refreshing() const { return refreshing_; }

 signals:
  // 一条查询的应答；action 为请求动作名（ready 查询不带 ready 前缀）。
  void reply(const QString& action, const QJsonObject& object);
  // 一轮查询的开始/结束，界面据此禁用发起新请求的控件。
  void busyChanged(bool busy);
  // 打开串口或 CAN 失败，以及通信故障导致会话关闭时报告原因。
  void disconnected(const QString& message);
  // sendRawCommand() 完成后触发；ok 为真时携带固件返回的 JSON 对象，否则携带
  // error。
  void rawCommandFinished(bool ok, const QJsonObject& reply,
                          const QString& error);

  /** 完成同一连接的音频参数读取；未读到的参数不出现在对象中。 */
  void toneParametersRead(const QJsonObject& parameters);
  /** 音频命令完成。ok 表示收到有效应答，reply.ok 表示固件是否受理。 */
  void toneCommandFinished(bool ok, const QJsonObject& reply,
                           const QString& error);
  /** 收到固件 @ 音频水位反馈帧。 */
  void audioFeedbackReceived(const AudioFeedback& feedback);
  /** 串口音频发送队列从背压回落后触发，提示上层立即补帧。 */
  void audioTxReady();

 private:
  enum class Command { None, Raw, Tone };
  bool startCommand(Command kind, const QString& command, int timeoutMs);
  void finishCommand(bool ok, const QJsonObject& reply, const QString& error);
  QJsonObject simulatedToneCommand(const QString& command);
  bool simulatedToneActive() const;
  void stepSimulatedAudio();
  // 取 pending_ 队首发送；队列空时结束 busy 状态。
  void sendNext();
  // 按 '\n' 拆分并匹配当前请求。
  void receive(const QByteArray& bytes);
  // 终止当前会话：关闭串口并上报 disconnected。
  void fail(const QString& message);
  void closePort(const QString& message);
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
  struct SimulatedAudio {
    bool active = false;
    bool d_axis = false;
    double sample_hz = 16000;
    double volts = 0;
    double min_hz = 150;
    double buffered = 0;
    qint64 last_tick_ms = 0;
    std::uint16_t last_seq = 0;
    std::uint16_t rx_packets = 0;
    std::uint16_t underruns = 0;
    std::uint16_t drops = 0;
    bool started_playing = false;
    bool in_underrun = false;
    bool eof_received = false;
  } simulated_audio_{};
  QTimer simulated_audio_timer_;
  bool audio_streaming_active_ = false;
  bool audio_tx_backpressured_ = false;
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
  // 当前等待应答的单条请求。判断整轮查询是否结束用 busy()。
  QString awaiting_;
  // 尚未成行的接收数据。
  QByteArray buffer_;
  // close 时递增，用于作废已排入事件循环的延迟回调。
  quint64 generation_ = 0;
  // 一轮查询进行中。
  bool busy_ = false;
  bool refreshing_ = false;
  bool uart_stream_cleared_ = false;
  bool tone_supported_ = false;
  bool command_interrupted_ = false;
  bool checking_tone_identity_ = false;
  bool reading_tone_parameters_ = false;
  QJsonObject tone_parameters_;
  Command command_ = Command::None;
  int command_timeout_ms_ = 750;
};
