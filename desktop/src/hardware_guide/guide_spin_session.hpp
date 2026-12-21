/** @file guide_spin_session.hpp
 *  @brief 电机试转的控制会话、实时遥测与停机态 RAM 参数读写接口。
 */

#pragma once

#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <atomic>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>

#include "hardware_guide/guide_ref_curve.hpp"

namespace bench {
class Console;
}

namespace guide {

/** 电机试转的控制层级。 */
enum class SpinMode { OpenLoop, Current, Outer };

/** 位置外环模式的指令形式。 */
enum class SpinOuterCmd { Position, Velocity };

/** 外环标签页下互斥的子控制模式（位移/速度外环 vs 单轴阻抗）。 */
enum class SpinOuterLoop { Position, Impedance };

/** 试转期间的目标激励方式。 */
enum class SpinExcitation { Constant, Step, Sine, Triangle, Chirp };

/** 判断激励方式是否属于 1 kHz 外环参考曲线（正弦 / 三角 / 扫频）。 */
inline bool isCurveExcitation(SpinExcitation excitation) {
  return excitation == SpinExcitation::Sine ||
         excitation == SpinExcitation::Triangle ||
         excitation == SpinExcitation::Chirp;
}

/** 将外环参考曲线激励枚举映射到 RefCurveKind；恒定/往复返回空。 */
inline std::optional<RefCurveKind> curveKindFromExcitation(
    SpinExcitation excitation) {
  switch (excitation) {
    case SpinExcitation::Sine:
      return RefCurveKind::Sine;
    case SpinExcitation::Triangle:
      return RefCurveKind::Triangle;
    case SpinExcitation::Chirp:
      return RefCurveKind::Chirp;
    default:
      return std::nullopt;
  }
}

/** 试转时长约束方式。 */
enum class SpinDurationMode { Timed, Continuous };

/** 试转控制状态机的对外阶段。 */
enum class SpinPhase { Idle, Running, Stopping, Fault, Uncertain };

/** 单轴阻抗目标（SI 单位，弧度制与牛米制）。 */
struct SpinImpedanceTarget {
  double qRefRad = 0.5;
  double omegaRefRadS = 0.0;
  double kpNmPerRad = 0.25;
  double kdNmSPerRad = 0.006;
  double tauFfNm = 0.0;
  int renewHz = 50;
};

/** 阻抗指令回执与三项反馈有效位。 */
struct SpinImpedanceFeedback {
  bool hasReply = false;
  bool accepted = true;
  bool qValid = true;
  bool omegaValid = true;
  bool iqValid = true;
  double commandTorqueNm = 0.0;
  int watchdogRemainMs = 500;
  QString lastError;
};

/** 阻抗目标预检结果。 */
struct ImpedanceValidation {
  bool ok = false;
  QString code;
  QString field;
  QString message;
  QString wireText;
  double predictedTorqueNm = 0.0;
  double predictedIqA = 0.0;
  bool torqueClamped = false;
};

/** 下发给试转控制器的目标与有效 RAM 参数快照。 */
struct SpinTarget {
  SpinMode mode = SpinMode::Current;
  SpinOuterLoop outerLoop = SpinOuterLoop::Position;
  SpinOuterCmd outerCmd = SpinOuterCmd::Position;
  SpinExcitation excitation = SpinExcitation::Constant;
  double stepPeriodSec = 2.0;
  SpinDurationMode durationMode = SpinDurationMode::Timed;
  double durationSec = 5.0;
  double iqTargetA = 0.5;
  double olVoltageV = 1.5;
  double olSpeedRps = 6.0;
  int olDir = 1;
  bool olUseElecHz = false;
  double olElecHz = 42.0;
  double velSpeedRps = 6.0;
  int velDir = 1;
  double posMoveTurns = 1.0;
  SpinRefCurveConfig refCurve;
  SpinImpedanceTarget impedance;
  int streamRateHz = 200;
  QJsonObject parameters;
};

/** 发布给波形与 KPI 栏的实测/仿真快照（串口支持推流时按配置频率 1–500 Hz
 * 发布，默认 200 Hz，其余路径按 200 ms 抽样）。 */
struct SpinTelemetry {
  double timeSec = 0.0;
  double elapsedSec = 0.0;
  double iqA = 0.0;
  double iqRefA = 0.0;
  double idA = 0.0;
  double vqV = 0.0;
  double torqueNm = 0.0;
  double speedRps = 0.0;
  double speedRefRps = std::numeric_limits<double>::quiet_NaN();
  double posTurns = 0.0;
  double posGoalTurns = 0.0;
  double posRefTurns = std::numeric_limits<double>::quiet_NaN();
  double busVoltageV = 12.0;
  bool encoderValid = true;
  bool pwmEnabled = false;
  bool currentLimited = false;
  bool voltageLimited = false;
  int heartbeatCount = 0;
  int lastHeartbeatAgoMs = 0;
  int sampleRateHz = 0;
  bool uartStream = false;
  QString axisState = QStringLiteral("idle");
  int fault = 0;
  int boardFault = 0;
  bool isImpedance = false;
  SpinImpedanceFeedback impedance;
};

/** 返回电机试转界面读取/管理的 RAM 参数键清单（含 20 个可写调参键及 3
 * 个只读保护键）。 */
const QStringList& spinManagedParameterKeys();

/** 校验串联外环的位移或速度目标。调用方须确认当前使用串联，未提供的参数留待实机预检。 */
QString cascadeMotionBlocker(SpinOuterCmd command, double targetVelocity,
                             const QJsonObject& knownParameters);

/** 按板端限值（SI 单位：rad, rad/s, N·m/rad, N·m·s/rad, N·m）预检单轴阻抗指令。
 *  调用方须传入目标与当前已知参数；任一字段非有限或超限时 ok=false 并填写
 * field/code/message。 */
ImpedanceValidation validateImpedanceTarget(const SpinImpedanceTarget& cmd,
                                            const QJsonObject& parameters,
                                            double posRad = 0.0,
                                            double velRadS = 0.0);

/** 协调电机试转的实机线程会话与离线仿真引擎。
 *
 *  线程约定：全部公开方法须在创建该对象的 Qt
 * 线程调用；实机模式下通过调用方提供的 ConsoleFactory 在工作线程独占打开串口或
 * CAN，运行或停机阶段拒绝任何 RAM 写入。
 */
class SpinController final : public QObject {
  Q_OBJECT

 public:
  using ConsoleFactory = std::function<std::unique_ptr<bench::Console>()>;

  explicit SpinController(QObject* parent = nullptr);
  ~SpinController() override;

  SpinPhase phase() const;
  bool isBusy() const;
  bool simulated() const;
  bool calibratedSimulation() const;

  /** 切换模拟与实机路径；运行中调用会被忽略。 */
  void setSimulatedMode(bool simulated, bool calibrated);
  /** 设置模拟设备的参数基线，供离线仿真步进使用。 */
  void setSimulatedParameters(const QJsonObject& parameters);
  /** 更新目标设定与激励配置；仅影响目标指令，不修改控制器 RAM 参数。 */
  void updateTarget(const SpinTarget& target);
  /** 调整串口精简遥测推流频率（1–500 Hz）；串口推流运行中调用会异步发送 stream
   * on <Hz> 在线生效，不干扰运动目标或参考曲线。 */
  void setStreamRateHz(int hz);
  /** 位置外环运行期手动追加一次相对位移；非运行或非位置位移模式时无动作。 */
  void sendRelativeMove(double turns);
  /** 停机空闲且关桥态下设置机械参考（reference）；指定 UID 时先核对身份。 */
  void setPositionReference(const ConsoleFactory& factory, double turns = 0.0,
                            const QString& expectedUid = {});
  /** 离线阻抗仿真期间施加短时外力扰动（约 0.4 s），便于观察柔顺回中。 */
  void triggerSimulationDisturbance(double torqueNm = 0.08);

  /** 按当前模式检查前置并启动试转；busy 或已失步时拒绝启动并报告原因。 */
  void startSpin(const SpinTarget& target, const ConsoleFactory& factory = {});
  /** 取消尚未发送的启动，或请求固件停止并确认关桥；停机时仍保留固件故障。 */
  void stopSpin();
  /** 立即请求紧急停机（串口 estop 或 CAN
   * 急停帧）并锁存故障状态；未处于运行线程时可通过 factory 发送独立急停。 */
  void emergencyStop(const ConsoleFactory& factory = {});
  /** 异步请求紧急停机并回调真实写出结果（sent 为 true
   * 仅表示命令已写出，不代表关桥确认）。 模拟模式回调 true；运行线程未在 1500
   * ms 内确认写出或发送失败时回调 false。 */
  void requestEmergencyStopAsync(
      std::function<void(bool sent, const QString& error)> done,
      const ConsoleFactory& factory = {});
  /** 同步请求当前工作线程写出急停并等待最多 1 s；无运行中线程或未确认写出时返回
   * false。 */
  bool requestEmergencyStopSync(QString* error = nullptr);
  /** 排除诱因后手动清障，确认空闲关桥才报告成功。指定 UID
   * 时先核对板卡并在清障后读回完整 RAM。 */
  void clearFault(const ConsoleFactory& factory = {},
                  const QString& expectedUid = {});
  /** 在命令超时转入 Uncertain 后，重新打开连接只读核对状态，确认 idle
   * 且关桥才解锁。 */
  void reprobe(const ConsoleFactory& factory = {});

  /** 停机态从设备读回指定 RAM 键；指定 expectedUid 时先核对设备身份。
   * 运行、工作线程占用或身份不符时拒绝并发出 operationFailed。 */
  void readParameters(const ConsoleFactory& factory,
                      const QStringList& keys = spinManagedParameterKeys(),
                      const QString& expectedUid = {});
  /** 停机态写入白名单 RAM 参数并执行逐键读回核对；指定 expectedUid
   * 时先核对身份。
   *  运行、越权键或身份不符时拒绝写入。写入不具原子性，失败时不回滚。
   *  已核实键通过 parametersLoaded 更新；调用方须重新读取未核实的键。 */
  void writeParameters(const ConsoleFactory& factory, const QJsonObject& values,
                       const QString& expectedUid = {});
  /** 停机空闲且关桥态下将当前 RAM 全部参数与补偿表保存到 Flash。
   *  须在创建对象的 Qt 线程且空闲无后台任务时调用；指定 expectedUid
   * 时先校验身份 并读取保存前快照。运行中、线程忙、非空闲关桥或写入失败时发出
   * operationFailed。 */
  void saveToFlash(const ConsoleFactory& factory,
                   const QString& expectedUid = {});

 signals:
  void activeChanged(bool active);
  void phaseChanged(guide::SpinPhase phase, const QString& detail);
  void telemetryUpdated(const guide::SpinTelemetry& sample);
  void telemetryBatchUpdated(const QList<guide::SpinTelemetry>& samples);
  void parametersLoaded(const QJsonObject& parameters);
  void parametersWritten(const QJsonObject& values, const QString& summary);
  /** 写入失败；uncertain 表示设备 RAM 可能已有未核对的修改。 */
  void parameterWriteFailed(const QString& message, bool uncertain);
  /** 参数操作确认连接目标换成了另一块板卡，调用方须作废旧设备快照。 */
  void parameterDeviceChanged();
  void flashSaved(const QString& message, const QJsonObject& saved);
  void operationFailed(const QString& message);
  /** 确认关桥且轴和板层故障均已清零。指定板卡 UID 时附带同一设备的最新 RAM。 */
  void faultCleared(const QString& message, const QJsonObject& ram);
  void positionReferenceSet(const QString& message);
  void eventLogged(const QString& title, const QString& detail);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace guide

Q_DECLARE_METATYPE(guide::SpinPhase)
Q_DECLARE_METATYPE(guide::SpinTelemetry)
