/** @file experiment.hpp
 *  @brief 台架试验与 CAN 请求的接口。
 */

#pragma once
#include <QCanBusDevice>
#include <memory>

#include "cli.hpp"
#include "device/can_transport.hpp"
#include "device/trace_support.hpp"

namespace bench {
// 严格单项已完成输出但缺少采样证据；调用方须安全收尾并保留 pending
// 原始结果，不当硬件失败。
struct PendingEvidence : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// P6 的经典 CAN 链路，位率为 500 kbit/s。
class CanLink {
 public:
  // 创建并连接 Qt CAN 设备；pcan 是 peakcan 的别名。设备无法创建或连接时抛异常。
  static std::unique_ptr<CanLink> open(const QString& backend, const QString& channel, int node);
  // 接管未连接的非空设备并连接。node 须与板端一致（1..127）；越界或连接失败时抛异常。
  CanLink(std::unique_ptr<QCanBusDevice> device, int node);
  // 复用已连接且分流的 CAN 通道。mux 非空且 node 在 1..127。
  CanLink(std::shared_ptr<device::CanMux> mux, int node);
  CanLink(const CanLink&) = delete;
  CanLink& operator=(const CanLink&) = delete;
  ~CanLink();
  // 发送固件支持的 opcode 及其参数，n 的单位由 opcode 决定。
  // 写入或等待写出失败时抛异常。成功返回仅表示主机已提交命令。
  void send(int opcode, float n = 0);
  // 发送一条命令并等待同一节点、同 opcode 的反馈；timeout 以秒计，从发送前开始计时。
  // 同一链路上的请求须串行。反馈没有请求序号，调用方须自行判定轴状态。
  // CAN_STATUS 的周期上报也会匹配查询；返回的是状态快照，无法确认本次查询已执行。
  // 返回固件的 state、fault、opcode、accepted 和 iq（A）。
  // 发送失败、反馈超时、本节点反馈长度错误、命令被拒或 Iq 非有限时抛异常。
  Row exchange(int opcode, float n = 0, double timeout = .2);

 private:
  std::shared_ptr<device::CanMux> mux_;
  int node_ = 0;
};

// 一次台架运行（P0–P6、trial 或 capture）的状态与记录；port 归调用方所有。
// settings 取 profile 中与 stage 同名的小写键；powered 表示本轮可能已使能输出，供 abort() 判断。
// nextPing 是以本地起点计的下次 UART 心跳时刻，负值表示停发；watchdog、canTimeout 均以秒计。
struct Experiment {
  QString stage;
  Row profile, settings, info, metrics, parameters, actions, statusActions;
  Rows checks, events, statusRows, traceRows, tableRows, canRows;
  Console& port;
  std::unique_ptr<CanLink> can;
  // 可选外部 CAN 交换包装器，用于单项执行的写前记录和绝对时限；空值沿用 can
  // 链路。
  std::function<Row(int, float, double)> canExchange;
  // 可选：返回传输包装器在 set 成功返回前已核对的读回值。未设置时由 set 读取。
  std::function<double(const QString&)> verifiedSetReadback;
  // 单调时钟，给事件和状态行打相对时间。
  QElapsedTimer clock;
  bool powered = false;
  double nextPing = -1, watchdog = .5, canTimeout = 0;

  // 选取阶段配置并启动本地计时。port 的生命周期须覆盖本次运行。
  Experiment(QString stage, Row profile, Console& port);
  // 返回从本次运行创建起经过的秒数。
  double seconds() const {
    return clock.nsecsElapsed() / 1e9;
  }
  // 读取本阶段配置项；fallback 为 NaN 表示必填，超出闭区间 [min,max] 直接报错。
  double setting(QString key, double fallback = std::numeric_limits<double>::quiet_NaN(), double min = 0,
                 double max = infinity) const;
  // 同步发送命令；心跳到期时先补发，并记录非高频查询的请求和回复。
  // 传输错误总是抛异常；仅在 allowRejected 为假时对 ok=false 抛异常。
  Row call(QString command, bool allowRejected = false);
  // 轮询一次 status，并把带 label 的副本追加到 statusRows。
  Row status(QString label);
  // 读取板卡当前参数值。传输失败、固件拒绝或回复缺少有效数值时抛异常。
  double config(QString key);
  // 写入并读回一个 RAM 参数；调用前须空闲且无待应用校准或校零。
  // 拒绝、通信失败或读回失配时抛异常；RAM 可能已改变，不自动回滚或
  // save，前值与读回保留在 events。
  void set(QString key, double n);
  // 记录板端参数快照；回复未带 value 则记 null（例如旧固件不认识该键）；通信失败仍抛异常。
  void recordParameters(const QStringList& keys);
  // 发送一条 UART 心跳；拒绝或传输失败时抛异常。成功后更新下次发送时刻，由 call() 在命令间补发。
  void ping();
  // 打印并追加一条带时间的事件。
  void note(QString message);
  // 记录自动验收项；失败计入最终结果，由调用方决定是否立即中止。
  void check(QString name, bool passed, QJsonValue detail = {});
  // 标出需要人工补充的证据。若没有失败项，最终结果为 pending。
  void pending(QString name, QString why);
  // 发出可能使能输出的命令，发送前标记由 abort() 负责异常收尾。
  // 传输失败或固件拒绝时抛异常。
  void power(QString command);
  // 本轮可能已使能输出时停止 UART 心跳，并尽力经 CAN（已连接时）和 UART 发送急停。
  // 不等待固件确认，也不恢复临时配置；调用方仍须确认桥已关断。
  void abort();
  // 轮询到 done 成立；timeout 以秒计，约束轮询窗口而非单条串口请求。
  // 超时、通信失败或谓词不成立且检测到 fault（allowFault 为假时）会抛异常。
  Row wait(QString label, Predicate done, double timeout, bool allowFault = false);
  // 采集状态样本；duration 和 gap 分别为采样窗口与轮询休眠上限，单位为秒，gap
  // 须非负。 至少读一个样本。healthy 为真时要求轴未进入 fault
  // 且样本新鲜，每点还须通过可选的 bounds。 成功记录 status_actions
  // 的完整窗口及行范围；不证明输出边沿或高频峰值。
  // 通信失败、状态无效或不满足检查时抛异常，已记录的状态仍保留。
  Rows capture(QString label, double duration, double gap = .1, bool healthy = true, Predicate bounds = {});
  // 确认轴处于 IDLE 且 PWM 关闭、未 armed，再关闭心跳；timeout 单位为秒，确认失败时抛异常。
  Row idle(QString label, double timeout = 1);
  // 请求受控停机，停发心跳并等待关桥的 IDLE；timeout 单位为秒，拒绝或未确认停机时抛异常。
  void stop(double timeout);
  // 从反馈有效的 IDLE 进入指定闭环模式并启动 UART 心跳；启动被拒或未确认 PWM 启用时抛异常。
  void start(QString mode);
  // 根据 info 判断无录波、旧版板上缓存或串口实时录波。
  device::TraceMode traceMode() const { return device::traceMode(info); }
  bool streamsTrace() const { return traceMode() == device::TraceMode::Stream; }
  // 等待下一条运动或输出命令触发录波。流式固件协商采样分频，无录波时不发送命令。
  void armTrace(const QString& label, int decimation);
  // 结束流式采集或读取旧固件的 64 点缓存，再记录指标和动作信息。
  // 支持录波时须先触发采集，info 须包含 tick_hz。超时或无法计算指标时抛异常。
  // 无录波时记录待补外部示波证据并返回空样本。
  Rows trace(QString label, Row action = {});
  // 在已创建的 path 中写出记录；error 非空或有失败项时返回 1，pass/pending 返回 0。
  // 文件写入失败时抛异常，各文件分别提交，目录可能只留下部分记录。
  int save(QString path, QString error);

 private:
  QString streamLabel_;
  int streamDecimation_ = 0;
  int requestedDecimation_ = 0;
};
// 判断状态是否为 IDLE、PWM 关闭且未 armed。若状态为 IDLE 但所需标志无效，可抛异常。
bool isIdle(const Row& r);
// 执行 P0–P6 指定阶段。调用方须先校验 stage、准备传输和台架，并负责异常后的中止。
void runStage(Experiment& b);
// 执行 settings.action 指定的受限叶动作；P0–P6
// 批次不会在此入口自动续跑。调用方须准备传输和台架，并负责异常后的中止。
// 未就绪时抛出含固件原因与操作提示的异常。
void runTrial(Experiment& b);
// 由一次电流阶跃录波计算 10% 至 90%
// 上升时间、进入容差带的时间（秒）和超调（A）。 无样本时各指标返回 null。否则
// rows 须按采样顺序提供 tick 和 Iq（A），hz 须为正， target
// 为非零带符号目标，tolerance 为绝对容差（A）。
// 以录波首点为时间零点。首点已达到 10% 或未捕获完整上升沿时，上升时间为 null。
// 末尾连续处于容差带内的样点不足 3 个时，稳定时间为
// null。所用字段无效时抛异常。
Row stepResponse(const Rows& rows, double target, double tolerance, double hz);
}  // namespace bench
