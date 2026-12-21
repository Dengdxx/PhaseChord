/** @file guide_spin_session.cpp
 *  @brief 实现电机试转的状态控制、协议编解码、离线仿真调度与停机态 RAM 校验。
 */

#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QMetaMethod>
#include <QThread>
#include <QTimer>
#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <exception>
#include <optional>
#include <utility>

#include "hardware_guide/guide_spin_session_impl.hpp"
#include "hardware_guide/task_execution.hpp"

using namespace Qt::StringLiterals;

namespace guide {
namespace spin_session_detail {

QJsonObject LoadReadyHints() {
  QFile file(u":/ready-hints.zh.json"_s);
  if (!file.open(QIODevice::ReadOnly)) return {};
  return QJsonDocument::fromJson(file.readAll()).object();
}

QString ReasonMessage(const QString& reason) {
  static const QJsonObject hints = LoadReadyHints();
  const auto hint = hints.value(reason).toString();
  return hint.isEmpty() ? reason : u"%1 · %2"_s.arg(reason, hint);
}

double ParamOr(const QJsonObject& params, const QString& key, double fallback) {
  const auto v = params.value(key);
  return v.isDouble() && std::isfinite(v.toDouble()) ? v.toDouble() : fallback;
}

double ComputeOpenLoopMaxVoltage(const QJsonObject& params) {
  const double vbus = std::max(0.0, ParamOr(params, u"bus_voltage_v"_s, 12.0));
  const double minDuty =
      std::clamp(ParamOr(params, u"min_duty"_s, 0.15), 0.0001, 0.49);
  return (1.0 - 2.0 * minDuty) * vbus / std::sqrt(3.0);
}

double ComputeOpenLoopElecHz(const SpinTarget& target, int signOverride) {
  const int dir = signOverride * (target.olDir >= 0 ? 1 : -1);
  if (target.olUseElecHz) {
    return std::clamp(dir * std::abs(target.olElecHz), -1000.0, 1000.0);
  }
  const int pp = std::max(1, static_cast<int>(std::lround(ParamOr(
                                 target.parameters, u"pole_pairs"_s, 7.0))));
  return std::clamp(dir * std::abs(target.olSpeedRps) * pp, -1000.0, 1000.0);
}

bool IsStoppedStatus(const bench::Row& row) {
  return row.value(u"ok"_s).toBool() &&
         (row.value(u"state"_s) == u"idle"_s ||
          row.value(u"state"_s) == u"fault"_s) &&
         !bench::flag(row, u"pwm"_s) && !bench::flag(row, u"armed"_s);
}

QString FormatCommandError(const QString& prefix, const bench::Row& reply) {
  const auto err = reply.value(u"error"_s).toString();
  return err.isEmpty() ? prefix : u"%1（%2）"_s.arg(prefix, ReasonMessage(err));
}

QString ModeActionName(const SpinTarget& target) {
  switch (target.mode) {
    case SpinMode::OpenLoop:
      return u"open_loop"_s;
    case SpinMode::Current:
      return u"current"_s;
    case SpinMode::Outer:
      return target.outerLoop == SpinOuterLoop::Impedance ? u"impedance"_s
                                                          : u"position"_s;
  }
  return u"current"_s;
}

QString FormatImpedanceCommand(const SpinImpedanceTarget& imp, int stepSign) {
  const double qRef = imp.qRefRad * stepSign;
  return u"impedance %1 %2 %3 %4 %5"_s.arg(
      bench::decimal(qRef), bench::decimal(imp.omegaRefRadS),
      bench::decimal(imp.kpNmPerRad), bench::decimal(imp.kdNmSPerRad),
      bench::decimal(imp.tauFfNm));
}

SpinImpedanceFeedback ParseImpedanceReply(const bench::Row& reply,
                                          int commandTimeoutMs,
                                          int elapsedSinceRenewMs, double kt,
                                          double fallbackIqRef) {
  SpinImpedanceFeedback fb;
  fb.hasReply = true;
  fb.accepted = reply.value(u"ok"_s).toBool();
  const auto valid = reply.value(u"valid"_s).toArray();
  if (valid.size() >= 3) {
    fb.qValid = valid.at(0).toInt() != 0 || valid.at(0).toBool();
    fb.omegaValid = valid.at(1).toInt() != 0 || valid.at(1).toBool();
    fb.iqValid = valid.at(2).toInt() != 0 || valid.at(2).toBool();
  }
  fb.watchdogRemainMs = std::max(0, commandTimeoutMs - elapsedSinceRenewMs);
  fb.commandTorqueNm = fallbackIqRef * kt;
  if (!fb.accepted) {
    const auto err = reply.value(u"error"_s).toString();
    fb.lastError = err.isEmpty() ? u"rejected"_s : ReasonMessage(err);
  }
  return fb;
}

QString FormatTargetCommand(const SpinTarget& target, int stepSign,
                            bool cascade, std::optional<double> explicitMove) {
  if (target.mode == SpinMode::OpenLoop) {
    const double maxV = ComputeOpenLoopMaxVoltage(target.parameters);
    const double v = std::clamp(std::abs(target.olVoltageV), 0.0, maxV);
    const double hz = ComputeOpenLoopElecHz(target, stepSign);
    return u"open_loop %1 %2"_s.arg(bench::decimal(v), bench::decimal(hz));
  }
  if (target.mode == SpinMode::Current) {
    const double lim =
        std::max(0.0, ParamOr(target.parameters, u"current_limit_a"_s, 1.0));
    const double iq = std::clamp(stepSign * target.iqTargetA, -lim, lim);
    return u"iq %1"_s.arg(bench::decimal(iq));
  }
  if (target.outerLoop == SpinOuterLoop::Impedance) {
    return FormatImpedanceCommand(target.impedance, stepSign);
  }
  if (const auto curveKind = curveKindFromExcitation(target.excitation)) {
    return formatRefCurveCommand(*curveKind,
                                 target.outerCmd == SpinOuterCmd::Velocity,
                                 target.durationSec, target.refCurve);
  }
  if (target.outerCmd == SpinOuterCmd::Velocity) {
    const double vLim = std::max(
        0.0, ParamOr(target.parameters, u"velocity_limit_turns_s"_s, 0.5));
    const int dir = stepSign * (target.velDir >= 0 ? 1 : -1);
    const double requested = dir * std::abs(target.velSpeedRps);
    const double v = cascade ? static_cast<float>(requested)
                             : std::clamp(requested, -vLim, vLim);
    return u"velocity %1"_s.arg(bench::decimal(v));
  }
  const double delta = explicitMove ? *explicitMove
                                    : (stepSign > 0 ? target.posMoveTurns
                                                    : -target.posMoveTurns);
  return u"move %1"_s.arg(bench::decimal(std::clamp(delta, -1000.0, 1000.0)));
}

void PopulateOuterReferences(SpinTelemetry& t, bool encoderValid,
                             bool hasMotion, bool referenceValid,
                             double refVelRps, double posErrTurns,
                             bool directCascadeVelocity, int stepSign,
                             const SpinTarget& target) {
  const double kt = std::max(
      0.0, ParamOr(target.parameters, u"torque_constant_nm_per_a"_s, 0.1));
  t.torqueNm = std::abs(t.iqA) * kt;
  t.busVoltageV = ParamOr(target.parameters, u"bus_voltage_v"_s, 12.0);
  if (target.mode == SpinMode::OpenLoop) {
    const int pp = std::max(1, static_cast<int>(std::lround(ParamOr(
                                   target.parameters, u"pole_pairs"_s, 7.0))));
    t.speedRefRps = ComputeOpenLoopElecHz(target, stepSign) / pp;
  } else if (target.mode == SpinMode::Outer &&
             target.outerLoop == SpinOuterLoop::Position && hasMotion &&
             encoderValid) {
    t.speedRefRps = refVelRps;
    // 固件在常规位置/串联模式下即使未调用 reference 0，也会按 1 kHz 更新
    // following_position_error_turns（实测减规划），可据此准确还原
    // posRefTurns。
    if (!directCascadeVelocity &&
        (referenceValid || t.axisState == u"position"_s) &&
        std::isfinite(posErrTurns)) {
      t.posRefTurns = t.posTurns - posErrTurns;
      t.posGoalTurns = t.posRefTurns;
    }
  }
}

SpinTelemetry TelemetryFromStatus(const bench::Row& status,
                                  const bench::Row& motion, double timeSec,
                                  double elapsedSec, int heartbeatCount,
                                  int lastHbAgoMs, int stepSign,
                                  const SpinTarget& target) {
  SpinTelemetry t;
  t.timeSec = timeSec;
  t.elapsedSec = elapsedSec;
  t.axisState = status.value(u"state"_s).toString(u"idle"_s);
  t.fault = status.value(u"fault"_s).toInt();
  t.boardFault = status.value(u"board_fault"_s).toInt();
  t.pwmEnabled = bench::flag(status, u"pwm"_s);
  t.encoderValid = status.value(u"encoder_valid"_s).toBool() ||
                   status.value(u"encoder_valid"_s).toInt() != 0;
  t.iqA = status.value(u"iq"_s).toDouble();
  t.iqRefA = status.value(u"iq_ref"_s).toDouble();
  t.idA = status.value(u"id"_s).toDouble();
  t.vqV = status.value(u"vq"_s).toDouble();
  t.currentLimited = status.value(u"current_limited"_s).toBool() ||
                     status.value(u"current_limited"_s).toInt() != 0;
  t.voltageLimited = status.value(u"voltage_limited"_s).toBool() ||
                     status.value(u"voltage_limited"_s).toInt() != 0;
  t.heartbeatCount = heartbeatCount;
  t.lastHeartbeatAgoMs = lastHbAgoMs;

  if (t.encoderValid) {
    t.speedRps = status.value(u"velocity"_s).toDouble();
    t.posTurns = status.value(u"position_whole"_s).toDouble() +
                 status.value(u"position_turn"_s).toDouble();
  }
  const bool directVelocity = target.outerCmd == SpinOuterCmd::Velocity &&
                              status.value(u"outer_loop_mode"_s).toInt() == 1;
  const bool refValid = motion.value(u"reference_valid"_s).toInt() != 0 ||
                        motion.value(u"reference_valid"_s).toBool();
  PopulateOuterReferences(
      t, t.encoderValid, !motion.isEmpty(), refValid,
      motion.value(u"reference_velocity_turns_s"_s).toDouble(),
      motion.value(u"position_error_turns"_s).toDouble(), directVelocity,
      stepSign, target);
  return t;
}

SpinTelemetry TelemetryFromStream(const StreamSample& sample, double timeSec,
                                  double elapsedSec, int heartbeatCount,
                                  int lastHbAgoMs, int stepSign,
                                  const SpinTarget& target, int rateHz) {
  SpinTelemetry t;
  t.sampleRateHz = rateHz;
  t.uartStream = true;
  t.timeSec = timeSec;
  t.elapsedSec = elapsedSec;
  t.axisState = QString::fromLatin1(StreamWire_StateName(sample.state));
  t.fault = sample.fault;
  t.boardFault = sample.board_fault;
  t.pwmEnabled = (sample.flags & STREAM_FLAG_PWM) != 0;
  t.encoderValid = (sample.flags & STREAM_FLAG_ENCODER_VALID) != 0;
  t.iqA = sample.iq;
  t.iqRefA = sample.iq_ref;
  t.idA = sample.id;
  t.vqV = sample.vq;
  t.currentLimited = (sample.flags & STREAM_FLAG_CURRENT_LIMITED) != 0;
  t.voltageLimited = (sample.flags & STREAM_FLAG_VOLTAGE_LIMITED) != 0;
  t.heartbeatCount = heartbeatCount;
  t.lastHeartbeatAgoMs = lastHbAgoMs;

  if (t.encoderValid) {
    t.speedRps = sample.velocity;
    t.posTurns = static_cast<double>(sample.position_whole) +
                 static_cast<double>(sample.position_turn);
  }
  const bool directVelocity = target.outerCmd == SpinOuterCmd::Velocity &&
                              (sample.flags & STREAM_FLAG_OUTER_CASCADE) != 0;
  const bool refValid = (sample.flags & STREAM_FLAG_REFERENCE_VALID) != 0;
  PopulateOuterReferences(t, t.encoderValid, true, refValid,
                          sample.reference_velocity, sample.position_error,
                          directVelocity, stepSign, target);
  return t;
}

bool TryEmergencyStop(bench::Console* console) {
  if (!console) return false;
  try {
    return console->emergencyStop();
  } catch (...) {
    return false;
  }
}

bool ConfirmStopped(bench::Console& console, int deadlineMs,
                    const std::function<void(const bench::Row&)>& onStatus,
                    const std::atomic_bool* emergencyRequested) {
  QElapsedTimer timer;
  timer.start();
  while (timer.elapsed() < deadlineMs) {
    if (emergencyRequested && emergencyRequested->load()) return false;
    const int timeout = std::min(
        kRunCommandTimeoutMs, std::max(20, int(deadlineMs - timer.elapsed())));
    const auto status = console.exchange(u"status"_s, timeout);
    // 串口急停只写命令，下一次查询可能先收到不含状态的急停回执。
    if (status.value(u"state"_s).isString()) {
      if (onStatus) onStatus(status);
      if (IsStoppedStatus(status)) return true;
    }
    QThread::msleep(20);
  }
  return false;
}

bool ConfirmAfterRejectedStop(
    bench::Console& console,
    const std::function<void(const bench::Row&)>& onStatus) {
  // 轴已锁存故障时会拒绝普通停机。先核对关桥，避免遮掩首次故障。
  try {
    const auto status = console.exchange(u"status"_s, kRunCommandTimeoutMs);
    if (IsStoppedStatus(status)) {
      onStatus(status);
      return true;
    }
  } catch (const std::exception&) {
  }
  TryEmergencyStop(&console);
  try {
    return ConfirmStopped(console, kStopConfirmDeadlineMs, onStatus);
  } catch (const std::exception&) {
    return false;
  }
}

}  // namespace spin_session_detail

using namespace spin_session_detail;

QString cascadeMotionBlocker(SpinOuterCmd command, double targetVelocity,
                             const QJsonObject& knownParameters) {
  const auto hard = knownParameters.value(u"velocity_limit_turns_s"_s);
  if (command == SpinOuterCmd::Velocity) {
    if (hard.isDouble() && !(std::abs(static_cast<float>(targetVelocity)) <
                             static_cast<float>(hard.toDouble()))) {
      return u"velocity_target"_s;
    }
    return {};
  }
  const auto gain = knownParameters.value(u"cascade_position_kp"_s);
  if (gain.isDouble() && gain.toDouble() <= 0.0)
    return u"cascade_position_kp"_s;
  const auto cap = knownParameters.value(u"trajectory_velocity_turns_s"_s);
  if (cap.isDouble()) {
    const auto speed = static_cast<float>(cap.toDouble());
    if (!(speed > 0.0f) ||
        (hard.isDouble() && !(speed < static_cast<float>(hard.toDouble())))) {
      return u"trajectory_velocity_turns_s"_s;
    }
  }
  return {};
}

ImpedanceValidation validateImpedanceTarget(const SpinImpedanceTarget& cmd,
                                            const QJsonObject& parameters,
                                            double posRad, double velRadS) {
  ImpedanceValidation res;
  struct FieldEntry {
    double val;
    const char* field;
    const char16_t* label;
  };
  const std::array<FieldEntry, 5> fields{{
      {cmd.qRefRad, "q_ref", u"q_ref"},
      {cmd.omegaRefRadS, "omega_ref", u"ω_ref"},
      {cmd.kpNmPerRad, "kp", u"Kp"},
      {cmd.kdNmSPerRad, "kd", u"Kd"},
      {cmd.tauFfNm, "tau_ff", u"τ_ff"},
  }};
  for (const auto& entry : fields) {
    if (!std::isfinite(entry.val)) {
      res.code = u"impedance_parameter"_s;
      res.field = QString::fromLatin1(entry.field);
      res.message = u"%1 必须为有限数"_s.arg(QString::fromUtf16(entry.label));
      res.wireText = res.message;
      return res;
    }
  }
  if (cmd.kpNmPerRad < 0.0) {
    res.code = u"impedance_parameter"_s;
    res.field = u"kp"_s;
    res.message = u"Kp 须为非负数"_s;
    res.wireText = res.message;
    return res;
  }
  if (cmd.kdNmSPerRad < 0.0) {
    res.code = u"impedance_parameter"_s;
    res.field = u"kd"_s;
    res.message = u"Kd 须为非负数"_s;
    res.wireText = res.message;
    return res;
  }

  res.wireText = FormatImpedanceCommand(cmd, 1);

  const double velLimTurns =
      ParamOr(parameters, u"velocity_limit_turns_s"_s, 0.0);
  const double velLimRad = velLimTurns * kTwoPi;
  if (velLimTurns > 0.0 && std::abs(cmd.omegaRefRadS) > velLimRad) {
    res.code = u"velocity_limit"_s;
    res.field = u"omega_ref"_s;
    res.message = u"|ω_ref| %1 > 速度上限 %2 rad/s"_s
                      .arg(std::abs(cmd.omegaRefRadS), 0, 'f', 2)
                      .arg(velLimRad, 0, 'f', 2);
    return res;
  }

  const double torqueLimit = ParamOr(parameters, u"torque_limit_nm"_s, 0.0);
  if (torqueLimit > 0.0 && std::abs(cmd.tauFfNm) > torqueLimit) {
    res.code = u"torque_limit"_s;
    res.field = u"tau_ff"_s;
    res.message =
        u"|τ_ff| %1 > 力矩上限 %2 N·m"_s.arg(std::abs(cmd.tauFfNm), 0, 'f', 4)
            .arg(torqueLimit, 0, 'f', 3);
    return res;
  }

  const double kt =
      std::max(0.01, ParamOr(parameters, u"torque_constant_nm_per_a"_s, 0.12));
  const double iLim =
      std::max(0.2, ParamOr(parameters, u"current_limit_a"_s, 2.0));
  const double safePos = std::isfinite(posRad) ? posRad : 0.0;
  const double safeVel = std::isfinite(velRadS) ? velRadS : 0.0;
  const double rawTorque = -cmd.kpNmPerRad * (safePos - cmd.qRefRad) +
                           cmd.kdNmSPerRad * (cmd.omegaRefRadS - safeVel) +
                           cmd.tauFfNm;
  const double clampedTorque =
      torqueLimit > 0.0 ? std::clamp(rawTorque, -torqueLimit, torqueLimit)
                        : rawTorque;
  const double cmdIq = std::clamp(clampedTorque / kt, -iLim, iLim);
  res.ok = true;
  res.predictedTorqueNm = clampedTorque;
  res.predictedIqA = cmdIq;
  res.torqueClamped = std::abs(rawTorque) > std::abs(clampedTorque) + 1e-6 ||
                      std::abs(clampedTorque / kt) > iLim + 1e-6;
  return res;
}

const QStringList& spinManagedParameterKeys() {
  static const QStringList keys{
      u"bus_voltage_v"_s,
      u"current_limit_a"_s,
      u"trip_current_a"_s,
      u"pole_pairs"_s,
      u"min_duty"_s,
      u"current_bandwidth_hz"_s,
      u"iq_slew_a_s"_s,
      u"deadtime_comp_v"_s,
      u"deadtime_blend_a"_s,
      u"resistance_feedforward_enabled"_s,
      u"inductance_feedforward_enabled"_s,
      u"back_emf_feedforward_enabled"_s,
      u"position_kp"_s,
      u"position_ki"_s,
      u"position_kd"_s,
      u"outer_loop_mode"_s,
      u"cascade_position_kp"_s,
      u"velocity_kp"_s,
      u"velocity_ki"_s,
      u"velocity_integral_limit_nm"_s,
      u"trajectory_velocity_turns_s"_s,
      u"trajectory_accel_turns_s2"_s,
      u"position_integral_limit_nm"_s,
      u"torque_limit_nm"_s,
      u"velocity_limit_turns_s"_s,
      u"torque_constant_nm_per_a"_s,
      u"stop_ramp_a_s"_s,
      u"command_timeout_ms"_s,
  };
  return keys;
}

SpinController::Impl::Impl(SpinController* owner)
    : q(owner),
      simulator(owner, mutex,
                SpinSimulator::Callbacks{
                    [this] { return simulated; },
                    [this] { return phase; },
                    [this] { return snapshotTarget(); },
                    [this] {
                      std::lock_guard<std::mutex> lock(mutex);
                      return simParameters;
                    },
                    [this](const SpinTelemetry& tel) {
                      publishTelemetryOnMainThread(tel);
                    },
                    [this](SpinPhase next, const QString& detail) {
                      setPhase(next, detail);
                    },
                    [this](const QString& tag, const QString& msg) {
                      emit q->eventLogged(tag, msg);
                    },
                    [this](bool next) { setActive(next); },
                }) {
  qRegisterMetaType<guide::SpinPhase>();
  qRegisterMetaType<guide::SpinTelemetry>();
  qRegisterMetaType<QList<guide::SpinTelemetry>>();
}

SpinController::Impl::~Impl() { shutdownWorker(); }

void SpinController::Impl::shutdownWorker() {
  shutdownRequested.store(true);
  stopRequested.store(true);
  estopRequested.store(true);
  QThread* thread = nullptr;
  std::shared_ptr<bench::EmergencyStopRequest> estop;
  std::shared_ptr<std::atomic_bool> cancel;
  {
    std::lock_guard<std::mutex> lock(mutex);
    thread = worker;
    estop = activeEstop;
    cancel = activeCancel;
  }
  if (estop) {
    estop->beginRequest();
  }
  if (cancel) {
    cancel->store(true);
  }
  if (thread) {
    // 协作退出后同步回收线程，禁止调用 terminate() 跳过安全停机与对象析构。
    thread->wait();
    std::lock_guard<std::mutex> lock(mutex);
    if (worker == thread) {
      worker = nullptr;
      activeEstop.reset();
      activeCancel.reset();
    }
  }
  simulator.stopTimer();
}

std::shared_ptr<bench::EmergencyStopRequest>
SpinController::Impl::currentEstop() const {
  std::lock_guard<std::mutex> lock(mutex);
  return activeEstop;
}

std::shared_ptr<std::atomic_bool> SpinController::Impl::currentCancel() const {
  std::lock_guard<std::mutex> lock(mutex);
  return activeCancel;
}

void SpinController::Impl::attachShortTaskControls(
    bench::Console& console,
    const std::shared_ptr<bench::EmergencyStopRequest>& estop,
    const std::shared_ptr<std::atomic_bool>& cancel) {
  if (estop) {
    console.setEmergencyStopRequest(estop);
  }
  if (cancel) {
    console.setCancelFlag(cancel);
  }
}

void SpinController::Impl::setPhase(SpinPhase next, const QString& detail) {
  phase = next;
  emit q->phaseChanged(next, detail);
}

void SpinController::Impl::enqueueTelemetry(SpinTelemetry tel) {
  bool shouldInvoke = false;
  {
    std::lock_guard<std::mutex> lock(mutex);
    telemetryQueue.append(std::move(tel));
    if (!telemetryDrainQueued) {
      telemetryDrainQueued = true;
      shouldInvoke = true;
    }
  }
  if (shouldInvoke) {
    // 将同一排空周期内抵达的高频样本合并为一次主线程队列事件。
    QMetaObject::invokeMethod(
        q, [this] { drainTelemetryQueue(); }, Qt::QueuedConnection);
  }
}

void SpinController::Impl::drainTelemetryQueue() {
  QList<SpinTelemetry> batch;
  {
    std::lock_guard<std::mutex> lock(mutex);
    telemetryDrainQueued = false;
    if (telemetryQueue.isEmpty()) return;
    batch.swap(telemetryQueue);
  }
  if (q->isSignalConnected(
          QMetaMethod::fromSignal(&SpinController::telemetryBatchUpdated))) {
    emit q->telemetryBatchUpdated(batch);
  }
  if (q->isSignalConnected(
          QMetaMethod::fromSignal(&SpinController::telemetryUpdated))) {
    for (const auto& sample : std::as_const(batch)) {
      emit q->telemetryUpdated(sample);
    }
  }
}

void SpinController::Impl::publishTelemetryOnMainThread(
    const SpinTelemetry& tel) {
  if (q->isSignalConnected(
          QMetaMethod::fromSignal(&SpinController::telemetryBatchUpdated))) {
    emit q->telemetryBatchUpdated({tel});
  }
  if (q->isSignalConnected(
          QMetaMethod::fromSignal(&SpinController::telemetryUpdated))) {
    emit q->telemetryUpdated(tel);
  }
}

void SpinController::Impl::setActive(bool next) {
  if (activeEmitted == next) return;
  activeEmitted = next;
  emit q->activeChanged(next);
}

SpinTarget SpinController::Impl::snapshotTarget() const {
  std::lock_guard<std::mutex> lock(mutex);
  return target;
}

bool SpinController::Impl::startWorker(
    std::function<void(std::shared_ptr<bench::EmergencyStopRequest>,
                       std::shared_ptr<std::atomic_bool>)>
        body) {
  if (worker != nullptr) {
    emit q->operationFailed(u"上一项控制操作尚未结束，请稍候。"_s);
    return false;
  }
  shutdownRequested.store(false);
  stopRequested.store(false);
  estopRequested.store(false);
  auto estop = std::make_shared<bench::EmergencyStopRequest>();
  auto cancel = std::make_shared<std::atomic_bool>(false);
  {
    std::lock_guard<std::mutex> lock(mutex);
    activeEstop = estop;
    activeCancel = cancel;
  }
  setActive(true);
  auto* thread = QThread::create(
      [fn = std::move(body), estop, cancel] { fn(estop, cancel); });
  thread->setParent(q);
  worker = thread;
  QObject::connect(thread, &QThread::finished, q, [this, thread] {
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (worker == thread) {
        worker = nullptr;
        activeEstop.reset();
        activeCancel.reset();
      }
    }
    thread->deleteLater();
    setActive(false);
  });
  thread->start();
  return true;
}

void SpinController::Impl::verifyParameterDevice(bench::Console& console,
                                                 const QString& expectedUid) {
  if (expectedUid.isEmpty()) return;
  const auto info = console.exchange(u"info"_s, kIdleCommandTimeoutMs);
  const auto uid = info.value(u"board_uid"_s).toString();
  if (!info.value(u"ok"_s).toBool() || uid.isEmpty())
    bench::fail(u"无法核对板卡 UID，请重新读取设备状态。"_s);
  if (uid != expectedUid) {
    QMetaObject::invokeMethod(
        q, [controller = q] { emit controller->parameterDeviceChanged(); },
        Qt::QueuedConnection);
    bench::fail(u"板卡 UID 已变化，请重新读取设备状态。"_s);
  }
}

SpinController::SpinController(QObject* parent)
    : QObject(parent), impl_(std::make_unique<Impl>(this)) {}

SpinController::~SpinController() = default;

SpinPhase SpinController::phase() const { return impl_->phase; }

bool SpinController::isBusy() const {
  return impl_->phase == SpinPhase::Running ||
         impl_->phase == SpinPhase::Stopping || impl_->worker != nullptr;
}

bool SpinController::simulated() const { return impl_->simulated; }

bool SpinController::calibratedSimulation() const {
  return impl_->simCalibrated;
}

void SpinController::setSimulatedMode(bool simulated, bool calibrated) {
  if (isBusy()) return;
  impl_->simulated = simulated;
  impl_->simCalibrated = calibrated;
  impl_->simulator.resetToIdle();
  if (impl_->phase != SpinPhase::Idle) {
    impl_->setPhase(SpinPhase::Idle);
  }
}

void SpinController::setSimulatedParameters(const QJsonObject& parameters) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->simParameters = parameters;
  if (!parameters.isEmpty()) impl_->target.parameters = parameters;
}

void SpinController::updateTarget(const SpinTarget& target) {
  const bool runningOuter =
      impl_->phase == SpinPhase::Running && target.mode == SpinMode::Outer;
  if (runningOuter) {
    const auto& p = impl_->simulated && !impl_->simParameters.isEmpty()
                        ? impl_->simParameters
                        : target.parameters;
    if (target.outerLoop == SpinOuterLoop::Impedance) {
      const auto impCheck = validateImpedanceTarget(target.impedance, p);
      if (!impCheck.ok) {
        emit operationFailed(
            u"设定预检未通过，保持上一合法目标：%1"_s.arg(impCheck.message));
        return;
      }
    } else if (isCurveExcitation(impl_->target.excitation)) {
      std::lock_guard<std::mutex> lock(impl_->mutex);
      const bool ffChanged =
          impl_->target.refCurve.feedforward != target.refCurve.feedforward;
      impl_->target.refCurve.feedforward = target.refCurve.feedforward;
      if (!impl_->simulated && ffChanged) {
        impl_->pendingTargetUpdate = true;
      }
      return;
    } else if (p.value(u"outer_loop_mode"_s).toInt() == 1) {
      const auto reason =
          cascadeMotionBlocker(target.outerCmd, target.velSpeedRps, p);
      if (!reason.isEmpty()) {
        emit operationFailed(
            u"目标更新被拒绝：%1"_s.arg(ReasonMessage(reason)));
        return;
      }
    }
  }
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->target = target;
  if (!impl_->simulated && impl_->phase == SpinPhase::Running) {
    impl_->pendingTargetUpdate = true;
  }
}

void SpinController::setStreamRateHz(int hz) {
  const int clamped = std::clamp(hz, int(STREAM_MIN_HZ), int(STREAM_MAX_HZ));
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->target.streamRateHz = clamped;
  if (!impl_->simulated && impl_->phase == SpinPhase::Running) {
    impl_->pendingStreamRateUpdate = true;
  }
}

void SpinController::sendRelativeMove(double turns) {
  if (impl_->phase != SpinPhase::Running) return;
  std::lock_guard<std::mutex> lock(impl_->mutex);
  if (impl_->target.mode != SpinMode::Outer ||
      impl_->target.outerLoop != SpinOuterLoop::Position ||
      impl_->target.outerCmd != SpinOuterCmd::Position) {
    return;
  }
  if (impl_->simulated) {
    impl_->simulator.setRelativeGoal(turns);
    emit eventLogged(u"发送相对位移"_s, u"%1 rev"_s.arg(turns, 0, 'f', 2));
    return;
  }
  impl_->pendingMoves.push_back(turns);
}

void SpinController::setPositionReference(const ConsoleFactory& factory,
                                          double turns,
                                          const QString& expectedUid) {
  if (impl_->phase != SpinPhase::Idle || impl_->worker != nullptr) {
    emit operationFailed(u"仅允许在停机空闲状态设置机械参考。"_s);
    return;
  }
  if (!std::isfinite(turns)) {
    emit operationFailed(u"机械参考值无效。"_s);
    return;
  }
  if (impl_->simulated) {
    impl_->simulator.setPositionTurns(turns);
    const QString msg =
        u"机械参考已设为 %1 rev（0 rad）"_s.arg(bench::decimal(turns));
    emit positionReferenceSet(msg);
    emit eventLogged(u"设置机械参考"_s, msg);
    return;
  }
  impl_->startWorker(
      [this, factory, turns, expectedUid](
          const std::shared_ptr<bench::EmergencyStopRequest>& estop,
          const std::shared_ptr<std::atomic_bool>& cancel) {
        try {
          if (!factory) bench::fail(u"缺少连接句柄。"_s);
          auto console = factory();
          impl_->attachShortTaskControls(*console, estop, cancel);
          impl_->verifyParameterDevice(*console, expectedUid);
          const auto status =
              console->exchange(u"status"_s, kIdleCommandTimeoutMs);
          if (!IsStoppedStatus(status) ||
              status.value(u"state"_s) != u"idle"_s) {
            bench::fail(u"请先确认设备处于健康空闲关桥态。"_s);
          }
          const auto reply =
              console->exchange(u"reference %1"_s.arg(bench::decimal(turns)),
                                kIdleCommandTimeoutMs);
          if (!reply.value(u"ok"_s).toBool()) {
            bench::fail(FormatCommandError(u"设置机械参考失败"_s, reply));
          }
          console.reset();
          if (impl_->shutdownRequested.load()) return;
          const QString msg =
              u"机械参考已设为 %1 rev（0 rad）"_s.arg(bench::decimal(turns));
          QMetaObject::invokeMethod(
              this,
              [this, msg] {
                emit positionReferenceSet(msg);
                emit eventLogged(u"设置机械参考"_s, msg);
              },
              Qt::QueuedConnection);
        } catch (const std::exception& error) {
          if (estop) estop->complete(false);
          if (impl_->shutdownRequested.load()) return;
          const auto msg = QString::fromUtf8(error.what());
          QMetaObject::invokeMethod(
              this, [this, msg] { emit operationFailed(msg); },
              Qt::QueuedConnection);
        }
      });
}

void SpinController::triggerSimulationDisturbance(double torqueNm) {
  if (!impl_->simulated || impl_->phase != SpinPhase::Running ||
      !std::isfinite(torqueNm)) {
    return;
  }
  impl_->simulator.triggerDisturbance(torqueNm);
}

void SpinController::startSpin(const SpinTarget& target,
                               const ConsoleFactory& factory) {
  if (isBusy() || impl_->phase == SpinPhase::Fault ||
      impl_->phase == SpinPhase::Uncertain) {
    emit operationFailed(
        u"当前状态不允许启动试转，请先确认停机并清除故障或重读状态。"_s);
    return;
  }
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->target = target;
    if (impl_->simParameters.isEmpty() && !target.parameters.isEmpty()) {
      impl_->simParameters = target.parameters;
    }
    impl_->pendingTargetUpdate = false;
    impl_->pendingStreamRateUpdate = false;
    impl_->pendingMoves.clear();
    impl_->telemetryQueue.clear();
    impl_->telemetryDrainQueued = false;
  }

  if (impl_->simulated) {
    const auto& p = !impl_->simParameters.isEmpty() ? impl_->simParameters
                                                    : target.parameters;
    if (target.mode != SpinMode::OpenLoop) {
      const bool hasComm = ParamOr(p, u"commutation_calibrated"_s,
                                   impl_->simCalibrated ? 1.0 : 0.0) != 0.0;
      const bool hasZero = (int(ParamOr(p, u"current_zero_valid_mask"_s,
                                        impl_->simCalibrated ? 7.0 : 0.0)) &
                            3) == 3;
      if (!hasComm || !hasZero) {
        emit operationFailed(
            u"当前模拟电机尚未完成闭环标定，请先标定或切到开环模式。"_s);
        return;
      }
    }
    if (target.mode == SpinMode::Outer &&
        target.outerLoop == SpinOuterLoop::Impedance) {
      QString reason;
      if (!(p.value(u"torque_constant_nm_per_a"_s).toDouble() > 0.0))
        reason = u"torque_constant"_s;
      else if (!(p.value(u"torque_limit_nm"_s).toDouble() > 0.0))
        reason = u"torque_limit"_s;
      else if (!(p.value(u"velocity_limit_turns_s"_s).toDouble() > 0.0))
        reason = u"velocity_limit"_s;
      else if (!(p.value(u"pll_filter_hz"_s).toDouble() > 0.0))
        reason = u"pll_filter_hz"_s;
      if (!reason.isEmpty()) {
        emit operationFailed(u"未就绪：%1"_s.arg(ReasonMessage(reason)));
        return;
      }
      const auto impCheck = validateImpedanceTarget(target.impedance, p);
      if (!impCheck.ok) {
        emit operationFailed(u"设定预检未通过：%1"_s.arg(impCheck.message));
        return;
      }
    } else if (target.mode == SpinMode::Outer &&
               p.value(u"outer_loop_mode"_s).toInt() == 1) {
      QString reason;
      if (!(p.value(u"pll_filter_hz"_s).toDouble() > 0.0))
        reason = u"pll_filter_hz"_s;
      else if (!(p.value(u"velocity_kp"_s).toDouble() > 0.0))
        reason = u"velocity_kp"_s;
      else if (isCurveExcitation(target.excitation)) {
        const auto curveKind = curveKindFromExcitation(target.excitation);
        const auto check = validateRefCurve(
            *curveKind, target.outerCmd == SpinOuterCmd::Velocity, p, true,
            target.durationSec, target.refCurve);
        if (!check.ok) {
          emit operationFailed(u"设定预检未通过：%1"_s.arg(check.message));
          return;
        }
      } else {
        const QJsonObject motion{
            {u"velocity_limit_turns_s"_s,
             p.value(u"velocity_limit_turns_s"_s).toDouble()},
            {u"cascade_position_kp"_s,
             p.value(u"cascade_position_kp"_s).toDouble()},
            {u"trajectory_velocity_turns_s"_s,
             p.value(u"trajectory_velocity_turns_s"_s).toDouble()}};
        reason =
            cascadeMotionBlocker(target.outerCmd, target.velSpeedRps, motion);
      }
      if (!reason.isEmpty()) {
        emit operationFailed(u"未就绪：%1"_s.arg(ReasonMessage(reason)));
        return;
      }
    } else if (target.mode == SpinMode::Outer &&
               isCurveExcitation(target.excitation)) {
      const auto curveKind = curveKindFromExcitation(target.excitation);
      const auto check = validateRefCurve(
          *curveKind, target.outerCmd == SpinOuterCmd::Velocity, p, false,
          target.durationSec, target.refCurve);
      if (!check.ok) {
        emit operationFailed(u"设定预检未通过：%1"_s.arg(check.message));
        return;
      }
    }
    impl_->simulator.startRun(target);
    return;
  }

  impl_->startWorker(
      [this, target, factory](
          const std::shared_ptr<bench::EmergencyStopRequest>& estop,
          const std::shared_ptr<std::atomic_bool>&) {
        impl_->runRealSpin(target, factory, estop);
      });
}

void SpinController::stopSpin() {
  if (impl_->simulated) {
    if (impl_->phase != SpinPhase::Running) return;
    impl_->simulator.beginRampStop(u"手动停止"_s);
    return;
  }
  if (impl_->worker) impl_->stopRequested.store(true);
}

void SpinController::emergencyStop(const ConsoleFactory& factory) {
  requestEmergencyStopAsync({}, factory);
}

void SpinController::requestEmergencyStopAsync(
    std::function<void(bool sent, const QString& error)> done,
    const ConsoleFactory& factory) {
  impl_->estopRequested.store(true);
  impl_->stopRequested.store(true);
  if (impl_->simulated) {
    impl_->simulator.emergencyStop(impl_->simParameters);
    if (done) done(true, {});
    return;
  }
  if (impl_->worker != nullptr) {
    auto estop = impl_->currentEstop();
    if (!estop) {
      if (done) {
        done(false, u"工作线程未绑定急停通道，请立即物理断电检查。"_s);
      }
      return;
    }
    estop->beginRequest();
    if (!done) return;
    auto elapsed = std::make_shared<QElapsedTimer>();
    elapsed->start();
    auto* poll = new QTimer(this);
    QObject::connect(
        poll, &QTimer::timeout, this,
        [this, poll, estop, elapsed, done = std::move(done)] {
          const auto result = estop->pollResult();
          if (impl_->worker == nullptr || result.has_value() ||
              elapsed->elapsed() >= 1500) {
            poll->stop();
            poll->deleteLater();
            const bool sent = result.value_or(false);
            done(sent, sent
                           ? QString{}
                           : u"试转线程未确认急停写出，请立即物理断电检查。"_s);
          }
        });
    poll->start(5);
    return;
  }
  if (!factory) {
    if (done) {
      done(false, u"缺少急停连接句柄，请立即物理断电检查。"_s);
    }
    return;
  }
  auto donePtr =
      std::make_shared<std::function<void(bool sent, const QString& error)>>(
          std::move(done));
  impl_->startWorker(
      [this, factory, donePtr](
          const std::shared_ptr<bench::EmergencyStopRequest>& estop,
          const std::shared_ptr<std::atomic_bool>&) {
        bool sent = false;
        bool faultConfirmed = false;
        try {
          auto console = factory();
          sent = TryEmergencyStop(console.get());
          if (estop) estop->complete(sent);
          if (sent && !impl_->shutdownRequested.load()) {
            faultConfirmed =
                ConfirmStopped(*console, kStopConfirmDeadlineMs, {});
          }
          console.reset();
        } catch (...) {
          if (estop) estop->complete(sent);
          faultConfirmed = false;
        }
        if (impl_->shutdownRequested.load()) return;
        QMetaObject::invokeMethod(
            this,
            [this, sent, faultConfirmed, donePtr] {
              if (faultConfirmed) {
                impl_->setPhase(SpinPhase::Fault, u"已急停，PWM 已关断"_s);
                emit eventLogged(u"急停"_s, u"已发送急停并确认关断 PWM"_s);
              } else {
                impl_->setPhase(
                    SpinPhase::Uncertain,
                    u"急停未能确认关桥，请使用独立断电手段并重新核对状态。"_s);
                emit operationFailed(
                    u"急停未能确认关桥，请独立断电并重新核对。"_s);
              }
              if (*donePtr) {
                (*donePtr)(
                    sent,
                    sent ? QString{}
                         : u"急停命令未能确认写出，请立即物理断电检查。"_s);
              }
            },
            Qt::QueuedConnection);
      });
}

bool SpinController::requestEmergencyStopSync(QString* error) {
  impl_->estopRequested.store(true);
  impl_->stopRequested.store(true);
  if (impl_->simulated) {
    requestEmergencyStopAsync({});
    return true;
  }
  auto estop = impl_->currentEstop();
  if (impl_->worker == nullptr || !estop) {
    if (error) {
      *error = u"试转线程未确认急停写出，请立即物理断电检查。"_s;
    }
    return false;
  }
  const bool sent = estop->request();
  if (!sent && error) {
    *error = u"试转线程未确认急停写出，请立即物理断电检查。"_s;
  }
  return sent;
}

void SpinController::clearFault(const ConsoleFactory& factory,
                                const QString& expectedUid) {
  if (isBusy()) return;
  if (impl_->simulated) {
    impl_->setPhase(SpinPhase::Idle);
    emit faultCleared(u"已清除故障，设备处于待机。"_s, {});
    emit eventLogged(u"清除故障"_s, u"已恢复待机"_s);
    return;
  }
  impl_->startWorker(
      [this, factory, expectedUid](
          const std::shared_ptr<bench::EmergencyStopRequest>& estop,
          const std::shared_ptr<std::atomic_bool>& cancel) {
        try {
          if (!factory) bench::fail(u"缺少连接句柄。"_s);
          auto console = factory();
          impl_->attachShortTaskControls(*console, estop, cancel);
          if (!expectedUid.isEmpty()) {
            const auto info = console->exchange("info", kIdleCommandTimeoutMs);
            if (info["ok"] != true || info["board_uid"] != expectedUid)
              bench::fail(u"板卡身份已变化，请重新读取设备状态。"_s);
          }
          const auto stopped = [](const QJsonObject& st) {
            const auto off = [&](const QString& k) {
              return st[k] == 0 || st[k] == false;
            };
            return IsStoppedStatus(st) && off("pwm") && off("armed") &&
                   off("zero_active");
          };
          const auto before =
              console->exchange("status", kIdleCommandTimeoutMs);
          if (!stopped(before))
            bench::fail(u"请先确认设备已关桥且校零结束。"_s);
          const bool fault = before["state"] == "fault" ||
                             bench::flag(before, "fault") ||
                             bench::flag(before, "board_fault");
          const bool acknowledged =
              !fault || console->exchange(u"clear"_s,
                                          kIdleCommandTimeoutMs)["ok"] == true;
          const auto st = console->exchange(u"status"_s, kIdleCommandTimeoutMs);
          if (!acknowledged || !stopped(st) || st["state"] != "idle" ||
              st["fault"] != 0 || st["board_fault"] != 0)
            bench::fail(u"未确认清除故障，请先排除故障源。 "_s +
                        bench::faultDescriptions(st).join(u" · "_s));
          QJsonObject ram;
          QString message = u"故障已清除，已确认空闲关桥。"_s;
          if (!expectedUid.isEmpty()) {
            try {
              ram = bench::readConfigurationSnapshot(*console, expectedUid, {});
            } catch (const std::exception& e) {
              message += u" RAM 读回失败："_s + QString::fromUtf8(e.what());
            }
          }
          console.reset();
          if (impl_->shutdownRequested.load()) return;
          QMetaObject::invokeMethod(
              this,
              [this, message, ram] {
                impl_->setPhase(SpinPhase::Idle);
                emit faultCleared(message, ram);
                emit eventLogged(u"清除故障"_s, message);
              },
              Qt::QueuedConnection);
        } catch (const std::exception& error) {
          if (estop) estop->complete(false);
          if (impl_->shutdownRequested.load()) return;
          const auto msg = QString::fromUtf8(error.what());
          QMetaObject::invokeMethod(
              this, [this, msg] { emit operationFailed(msg); },
              Qt::QueuedConnection);
        }
      });
}

void SpinController::reprobe(const ConsoleFactory& factory) {
  if (isBusy()) return;
  if (impl_->simulated) {
    impl_->setPhase(SpinPhase::Idle);
    emit eventLogged(u"读取设备状态"_s, u"模拟设备已确认待机"_s);
    return;
  }
  impl_->startWorker(
      [this, factory](const std::shared_ptr<bench::EmergencyStopRequest>& estop,
                      const std::shared_ptr<std::atomic_bool>& cancel) {
        try {
          if (!factory) bench::fail(u"缺少连接句柄。"_s);
          auto console = factory();
          impl_->attachShortTaskControls(*console, estop, cancel);
          const auto st = console->exchange(u"status"_s, kIdleCommandTimeoutMs);
          console.reset();
          if (impl_->shutdownRequested.load()) return;
          const bool safeIdle =
              IsStoppedStatus(st) && st.value(u"state"_s) == u"idle"_s;
          const bool faultLatched =
              st.value(u"state"_s) == u"fault"_s && IsStoppedStatus(st);
          QMetaObject::invokeMethod(
              this,
              [this, safeIdle, faultLatched] {
                if (safeIdle) {
                  impl_->setPhase(SpinPhase::Idle);
                  emit eventLogged(u"状态已核对"_s,
                                   u"确认设备处于健康空闲关桥态"_s);
                } else if (faultLatched) {
                  impl_->setPhase(SpinPhase::Fault,
                                  u"已关桥并锁存故障，请排查后清除故障"_s);
                } else {
                  const QString msg = u"未能确认安全关桥空闲，请独立断电。"_s;
                  impl_->setPhase(SpinPhase::Uncertain, msg);
                  emit operationFailed(msg);
                }
              },
              Qt::QueuedConnection);
        } catch (const std::exception& error) {
          if (estop) estop->complete(false);
          if (impl_->shutdownRequested.load()) return;
          const auto msg = QString::fromUtf8(error.what());
          QMetaObject::invokeMethod(
              this,
              [this, msg] {
                impl_->setPhase(
                    SpinPhase::Uncertain,
                    u"核对设备状态失败：%1（请独立断电并重新核对）"_s.arg(msg));
                emit operationFailed(msg);
              },
              Qt::QueuedConnection);
        }
      });
}

void SpinController::readParameters(const ConsoleFactory& factory,
                                    const QStringList& keys,
                                    const QString& expectedUid) {
  if (isBusy()) {
    emit operationFailed(u"试转运行期间不读取参数或变更配置。"_s);
    return;
  }
  if (impl_->simulated) {
    QJsonObject subset;
    for (const auto& k : keys) {
      if (impl_->simParameters.contains(k))
        subset.insert(k, impl_->simParameters.value(k));
    }
    emit parametersLoaded(subset);
    return;
  }
  impl_->startWorker(
      [this, factory, keys, expectedUid](
          const std::shared_ptr<bench::EmergencyStopRequest>& estop,
          const std::shared_ptr<std::atomic_bool>& cancel) {
        try {
          if (!factory) bench::fail(u"缺少连接句柄。"_s);
          auto console = factory();
          impl_->attachShortTaskControls(*console, estop, cancel);
          impl_->verifyParameterDevice(*console, expectedUid);
          QJsonObject loaded;
          for (const auto& key : keys) {
            if (cancel->load() || impl_->shutdownRequested.load()) {
              bench::fail(u"操作已取消。"_s);
            }
            const auto reply =
                console->exchange(u"get "_s + key, kIdleCommandTimeoutMs);
            if (reply.value(u"ok"_s).toBool() && reply.contains(u"value"_s)) {
              loaded.insert(key, reply.value(u"value"_s));
            }
          }
          console.reset();
          if (impl_->shutdownRequested.load()) return;
          QMetaObject::invokeMethod(
              this,
              [this, loaded] {
                setSimulatedParameters(loaded);
                emit parametersLoaded(loaded);
              },
              Qt::QueuedConnection);
        } catch (const std::exception& error) {
          if (estop) estop->complete(false);
          if (impl_->shutdownRequested.load()) return;
          const auto msg = QString::fromUtf8(error.what());
          QMetaObject::invokeMethod(
              this, [this, msg] { emit operationFailed(msg); },
              Qt::QueuedConnection);
        }
      });
}

void SpinController::writeParameters(const ConsoleFactory& factory,
                                     const QJsonObject& values,
                                     const QString& expectedUid) {
  const auto reject = [this](const QString& message) {
    emit parameterWriteFailed(message, false);
    emit operationFailed(message);
  };
  if (impl_->phase != SpinPhase::Idle) {
    reject(u"仅允许在停机空闲状态修改 RAM 参数。"_s);
    return;
  }
  if (impl_->worker != nullptr) {
    reject(u"工作线程正忙，请稍后再试。"_s);
    return;
  }
  if (values.isEmpty()) return;

  for (auto it = values.begin(); it != values.end(); ++it) {
    if (!guiAllowsParameter(it.key())) {
      reject(u"此参数不在 GUI 停机调参白名单内：%1"_s.arg(it.key()));
      return;
    }
    if (!it.value().isDouble() || !std::isfinite(it.value().toDouble())) {
      reject(u"参数数值无效：%1"_s.arg(it.key()));
      return;
    }
  }

  if (impl_->simulated) {
    QJsonObject merged = impl_->simParameters;
    if (values.contains(u"pole_pairs"_s) &&
        values.value(u"pole_pairs"_s) != merged.value(u"pole_pairs"_s)) {
      merged.insert(u"commutation_calibrated"_s, 0);
    }
    for (auto it = values.begin(); it != values.end(); ++it) {
      merged.insert(it.key(), it.value());
    }
    setSimulatedParameters(merged);
    emit parametersWritten(values,
                           u"已写入 %1 项参数到模拟 RAM"_s.arg(values.size()));
    emit eventLogged(u"写入 RAM"_s,
                     u"模拟参数已同步（%1 项）"_s.arg(values.size()));
    return;
  }

  impl_->startWorker(
      [this, factory, values, expectedUid](
          const std::shared_ptr<bench::EmergencyStopRequest>& estop,
          const std::shared_ptr<std::atomic_bool>& cancel) {
        QJsonObject readbacks;
        bool attemptedWrite = false;
        try {
          if (!factory) bench::fail(u"缺少连接句柄。"_s);
          auto console = factory();
          impl_->attachShortTaskControls(*console, estop, cancel);
          impl_->verifyParameterDevice(*console, expectedUid);
          const auto status =
              console->exchange(u"status"_s, kIdleCommandTimeoutMs);
          if (!IsStoppedStatus(status) ||
              status.value(u"state"_s) != u"idle"_s) {
            bench::fail(u"仅允许在停机空闲且关桥态写入 RAM 参数。"_s);
          }

          const QStringList order =
              guide::orderParameterWrites(values, [&](const QString& key) {
                if (cancel->load() || impl_->shutdownRequested.load()) {
                  bench::fail(u"操作已取消。"_s);
                }
                return bench::value(
                    console->exchange(u"get "_s + key, kIdleCommandTimeoutMs),
                    u"value"_s);
              });

          for (const auto& key : order) {
            if (cancel->load() || impl_->shutdownRequested.load()) {
              bench::fail(u"操作已取消。"_s);
            }
            const double req = values.value(key).toDouble();
            const auto dec = bench::decimal(req);
            attemptedWrite = true;
            const auto setReply = console->exchange(
                u"set %1 %2"_s.arg(key, dec), kIdleCommandTimeoutMs);
            if (!setReply.value(u"ok"_s).toBool()) {
              bench::fail(u"写入 RAM 被拒绝：%1"_s.arg(key));
            }
            const double actual = bench::value(
                console->exchange(u"get "_s + key, kIdleCommandTimeoutMs),
                u"value"_s);
            if (!bench::sameRamValue(actual, dec.toDouble())) {
              bench::fail(u"RAM 写后读回不匹配：%1"_s.arg(key));
            }
            readbacks.insert(key, actual);
          }
          console.reset();
          if (impl_->shutdownRequested.load()) return;
          QMetaObject::invokeMethod(
              this,
              [this, readbacks] {
                QJsonObject merged = impl_->simParameters;
                for (auto it = readbacks.begin(); it != readbacks.end(); ++it) {
                  merged.insert(it.key(), it.value());
                }
                setSimulatedParameters(merged);
                emit parametersWritten(
                    readbacks,
                    u"已写入并读回校验 %1 项 RAM 参数"_s.arg(readbacks.size()));
                emit eventLogged(
                    u"写入 RAM"_s,
                    u"实机 %1 项参数已写后读回核对"_s.arg(readbacks.size()));
              },
              Qt::QueuedConnection);
        } catch (const std::exception& error) {
          if (estop) estop->complete(false);
          if (impl_->shutdownRequested.load()) return;
          auto msg = QString::fromUtf8(error.what());
          if (attemptedWrite)
            msg += u"；部分参数可能已生效，请重新读取 RAM 核对。"_s;
          QMetaObject::invokeMethod(
              this,
              [this, msg, readbacks, attemptedWrite] {
                if (!readbacks.isEmpty()) {
                  QJsonObject merged = impl_->simParameters;
                  for (auto it = readbacks.begin(); it != readbacks.end(); ++it)
                    merged.insert(it.key(), it.value());
                  setSimulatedParameters(merged);
                  emit parametersLoaded(readbacks);
                }
                emit parameterWriteFailed(msg, attemptedWrite);
                emit operationFailed(msg);
              },
              Qt::QueuedConnection);
        }
      });
}

void SpinController::saveToFlash(const ConsoleFactory& factory,
                                 const QString& expectedUid) {
  if (impl_->phase != SpinPhase::Idle) {
    emit operationFailed(u"仅允许在停机空闲状态保存到 Flash。"_s);
    return;
  }
  if (impl_->worker != nullptr) {
    emit operationFailed(u"工作线程正忙，请稍后再试。"_s);
    return;
  }
  if (impl_->simulated) {
    emit flashSaved(u"整份配置已保存到模拟 Flash。"_s, {});
    emit eventLogged(u"保存到 Flash"_s,
                     u"模拟 RAM 整份配置已保存到模拟 Flash"_s);
    return;
  }
  impl_->startWorker([this, factory, expectedUid](
                         const std::shared_ptr<bench::EmergencyStopRequest>&
                             estop,
                         const std::shared_ptr<std::atomic_bool>& cancel) {
    try {
      if (!factory) bench::fail(u"缺少连接句柄。"_s);
      auto console = factory();
      impl_->attachShortTaskControls(*console, estop, cancel);
      if (!expectedUid.isEmpty()) {
        const auto info = console->exchange(u"info"_s, kIdleCommandTimeoutMs);
        if (!info.value(u"ok"_s).toBool() ||
            info.value(u"board_uid"_s).toString() != expectedUid) {
          bench::fail(u"板卡身份已变化，请重新读取设备状态。"_s);
        }
      }
      const auto status = console->exchange(u"status"_s, kIdleCommandTimeoutMs);
      if (!IsStoppedStatus(status) || status.value(u"state"_s) != u"idle"_s ||
          bench::flag(status, u"zero_active"_s)) {
        bench::fail(u"仅允许在停机空闲且关桥态保存到 Flash。"_s);
      }
      QJsonObject saved;
      if (!expectedUid.isEmpty()) {
        saved = bench::readConfigurationSnapshot(*console, expectedUid, {});
      }
      const auto reply = console->exchange(u"save"_s, kSaveCommandTimeoutMs);
      if (!reply.value(u"ok"_s).toBool()) {
        bench::fail(FormatCommandError(u"保存到 Flash 被拒绝"_s, reply));
      }
      const auto after = console->exchange(u"status"_s, kIdleCommandTimeoutMs);
      if (!IsStoppedStatus(after) || after.value(u"state"_s) != u"idle"_s) {
        bench::fail(u"保存后未能确认空闲关桥状态，请重新读取设备状态。"_s);
      }
      console.reset();
      if (impl_->shutdownRequested.load()) return;
      QMetaObject::invokeMethod(
          this,
          [this, saved] {
            emit flashSaved(u"整份配置已保存到 Flash，掉电重启后继续生效。"_s,
                            saved);
            emit eventLogged(u"保存到 Flash"_s,
                             u"实机 RAM 整份配置与补偿表已写入 Flash"_s);
          },
          Qt::QueuedConnection);
    } catch (const std::exception& error) {
      if (estop) estop->complete(false);
      if (impl_->shutdownRequested.load()) return;
      const auto msg = QString::fromUtf8(error.what());
      QMetaObject::invokeMethod(
          this, [this, msg] { emit operationFailed(msg); },
          Qt::QueuedConnection);
    }
  });
}

}  // namespace guide
