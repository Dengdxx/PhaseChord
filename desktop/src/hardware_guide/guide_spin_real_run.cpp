/** @file guide_spin_real_run.cpp
 *  @brief 实现 SpinController 实机试转的预检、通信主循环、推流与安全停机收尾。
 */

#include <QElapsedTimer>
#include <QMetaObject>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <exception>
#include <optional>
#include <utility>

#include "hardware_guide/guide_spin_session_impl.hpp"

using namespace Qt::StringLiterals;

namespace guide {

using namespace spin_session_detail;

struct RealSpinPreflight {
  bool canStream = false;
  double tickHz = 170000000.0;
  bool isImpedance = false;
  bool cascade = false;
  std::optional<RefCurveKind> curveKind;
  int normalStopDeadlineMs = kStopConfirmDeadlineMs;
  QString action;
  QJsonObject liveParams;
  int commandTimeoutMs = 500;
};

struct RealSpinRunState {
  QElapsedTimer totalClock;
  QElapsedTimer pingClock;
  QElapsedTimer statusClock;
  QElapsedTimer hbClock;
  double maxPublishedTimeSec = 0.0;
  int hbCount = 0;
  int stepSign = 1;
  int lastStepIndex = 0;
  bool lastSentCurveFf = false;
  double ktLive = 0.12;
  SpinImpedanceTarget lastAcceptedImpedance;
  SpinImpedanceFeedback latestImpFeedback;
  int lastRenewIntervalMs = kHeartbeatIntervalMs;
  qint64 nextRenewNs = 0;
  SpinTarget activeTarget;
  bool streamActive = false;
  int activeStreamRateHz = STREAM_DEFAULT_HZ;
  bool hasStreamTime = false;
  std::uint32_t lastStreamTick = 0;
  double streamTimeSec = 0.0;
  bool streamFaultDetected = false;
  int streamFaultCode = 0;
  int streamBoardFaultCode = 0;
};

RealSpinPreflight preflightRealSpin(bench::Console& console,
                                    const SpinTarget& initialTarget) {
  RealSpinPreflight ctx;
  const auto info = console.exchange(u"info"_s, kIdleCommandTimeoutMs);
  if (!info.value(u"ok"_s).toBool()) {
    bench::fail(FormatCommandError(u"读取固件信息失败"_s, info));
  }
  const bool v5 = info.value(u"fw"_s).toInt(0) >= 5;
  ctx.canStream = !console.isCan() && v5;
  const double rawTickHz = info.value(u"tick_hz"_s).toDouble(170000000.0);
  ctx.tickHz =
      (std::isfinite(rawTickHz) && rawTickHz > 0.0) ? rawTickHz : 170000000.0;
  ctx.isImpedance = initialTarget.mode == SpinMode::Outer &&
                    initialTarget.outerLoop == SpinOuterLoop::Impedance;
  ctx.curveKind = (!ctx.isImpedance && initialTarget.mode == SpinMode::Outer)
                      ? curveKindFromExcitation(initialTarget.excitation)
                      : std::nullopt;
  if (initialTarget.mode == SpinMode::OpenLoop && !v5) {
    bench::fail(
        u"当前固件不支持开环模式（需要固件协议 fw≥5），请升级固件或切换闭环模式。"_s);
  }
  if (ctx.isImpedance && !v5) {
    bench::fail(
        u"当前固件不支持串口阻抗控制（需要固件协议 fw≥5），请升级固件。"_s);
  }
  if (ctx.curveKind && !v5) {
    bench::fail(
        u"当前固件不支持板载参考曲线（需要固件协议 fw≥5），请升级固件或切回恒定/往复。"_s);
  }

  const auto initial = console.exchange(u"status"_s, kIdleCommandTimeoutMs);
  if (!IsStoppedStatus(initial) || initial.value(u"state"_s) != u"idle"_s) {
    bench::fail(u"设备当前未处于健康关桥空闲态，无法启动试转。"_s);
  }

  if (initialTarget.mode != SpinMode::OpenLoop) {
    const double ramp = bench::value(
        console.exchange(u"get stop_ramp_a_s"_s, kIdleCommandTimeoutMs),
        u"value"_s);
    const double limit = bench::value(
        console.exchange(u"get current_limit_a"_s, kIdleCommandTimeoutMs),
        u"value"_s);
    // 固件限流与斜坡参数已校验；为最坏降流时间另留关桥通信预算。
    ctx.normalStopDeadlineMs +=
        static_cast<int>(std::ceil(1000.0 * limit / ramp));
  }

  ctx.action = ModeActionName(initialTarget);
  const auto readyReply = bench::ready(console, ctx.action);
  if (!readyReply.value(u"ready"_s).toBool()) {
    bench::fail(u"未就绪：%1"_s.arg(
        ReasonMessage(readyReply.value(u"reason"_s).toString())));
  }

  ctx.liveParams = initialTarget.parameters;
  ctx.commandTimeoutMs =
      std::max(50, static_cast<int>(std::lround(ParamOr(
                       ctx.liveParams, u"command_timeout_ms"_s, 500.0))));

  if (ctx.isImpedance) {
    const auto readPos = [&](const QString& key, double fallback) {
      const auto r = console.exchange(u"get "_s + key, kIdleCommandTimeoutMs);
      if (r.value(u"ok"_s).toBool() && r.contains(u"value"_s) &&
          r.value(u"value"_s).isDouble()) {
        const double v = r.value(u"value"_s).toDouble();
        if (std::isfinite(v) && v > 0.0) return v;
      }
      return fallback;
    };
    ctx.liveParams.insert(
        u"torque_limit_nm"_s,
        readPos(u"torque_limit_nm"_s,
                ParamOr(ctx.liveParams, u"torque_limit_nm"_s, 0.6)));
    ctx.liveParams.insert(
        u"velocity_limit_turns_s"_s,
        readPos(u"velocity_limit_turns_s"_s,
                ParamOr(ctx.liveParams, u"velocity_limit_turns_s"_s, 20.0)));
    ctx.liveParams.insert(
        u"torque_constant_nm_per_a"_s,
        readPos(u"torque_constant_nm_per_a"_s,
                ParamOr(ctx.liveParams, u"torque_constant_nm_per_a"_s, 0.12)));
    ctx.commandTimeoutMs =
        std::max(50, static_cast<int>(std::lround(readPos(
                         u"command_timeout_ms"_s, ctx.commandTimeoutMs))));
    const auto check =
        validateImpedanceTarget(initialTarget.impedance, ctx.liveParams);
    if (!check.ok) {
      bench::fail(u"设定预检未通过：%1"_s.arg(check.message));
    }
  }

  ctx.cascade = !ctx.isImpedance && initialTarget.mode == SpinMode::Outer &&
                initial.value(u"outer_loop_mode"_s).toInt() == 1;
  if (ctx.cascade) {
    const auto read = [&](const QString& key) {
      return bench::value(
          console.exchange(u"get "_s + key, kIdleCommandTimeoutMs), u"value"_s);
    };
    const auto readOpt = [&](const QString& key, double fallback) {
      const auto r = console.exchange(u"get "_s + key, kIdleCommandTimeoutMs);
      if (r.value(u"ok"_s).toBool() && r.contains(u"value"_s) &&
          r.value(u"value"_s).isDouble()) {
        const double v = r.value(u"value"_s).toDouble();
        if (std::isfinite(v)) return v;
      }
      return fallback;
    };
    QJsonObject parameters;
    parameters.insert(u"velocity_limit_turns_s"_s,
                      read(u"velocity_limit_turns_s"_s));
    if (initialTarget.outerCmd == SpinOuterCmd::Position) {
      parameters.insert(u"cascade_position_kp"_s,
                        read(u"cascade_position_kp"_s));
      parameters.insert(u"trajectory_velocity_turns_s"_s,
                        read(u"trajectory_velocity_turns_s"_s));
    }
    if (ctx.curveKind) {
      parameters.insert(u"trajectory_accel_turns_s2"_s,
                        readOpt(u"trajectory_accel_turns_s2"_s,
                                ParamOr(ctx.liveParams,
                                        u"trajectory_accel_turns_s2"_s, 40.0)));
      if (ctx.liveParams.contains(u"soft_min_turns"_s)) {
        parameters.insert(u"soft_min_turns"_s,
                          ctx.liveParams.value(u"soft_min_turns"_s));
      }
      if (ctx.liveParams.contains(u"soft_max_turns"_s)) {
        parameters.insert(u"soft_max_turns"_s,
                          ctx.liveParams.value(u"soft_max_turns"_s));
      }
      const auto check = validateRefCurve(
          *ctx.curveKind, initialTarget.outerCmd == SpinOuterCmd::Velocity,
          parameters, true, initialTarget.durationSec, initialTarget.refCurve);
      if (!check.ok) {
        bench::fail(u"设定预检未通过：%1"_s.arg(check.message));
      }
    } else {
      const auto reason = cascadeMotionBlocker(
          initialTarget.outerCmd, initialTarget.velSpeedRps, parameters);
      if (!reason.isEmpty()) {
        bench::fail(u"未就绪：%1"_s.arg(ReasonMessage(reason)));
      }
    }
  } else if (ctx.curveKind) {
    QJsonObject curveParams = ctx.liveParams;
    const auto vLimReply = console.exchange(u"get velocity_limit_turns_s"_s,
                                            kIdleCommandTimeoutMs);
    if (vLimReply.value(u"ok"_s).toBool() && vLimReply.contains(u"value"_s) &&
        vLimReply.value(u"value"_s).isDouble()) {
      curveParams.insert(u"velocity_limit_turns_s"_s,
                         vLimReply.value(u"value"_s));
    }
    const auto check = validateRefCurve(
        *ctx.curveKind, initialTarget.outerCmd == SpinOuterCmd::Velocity,
        curveParams, false, initialTarget.durationSec, initialTarget.refCurve);
    if (!check.ok) {
      bench::fail(u"设定预检未通过：%1"_s.arg(check.message));
    }
  }
  return ctx;
}

void SpinController::Impl::publishStatusSample(RealSpinRunState& run,
                                               const bench::Row& st,
                                               const bench::Row& motion,
                                               int lastHbAgo, int stepSign,
                                               const SpinTarget& tgt) {
  const double elapsedSec = run.totalClock.elapsed() / 1000.0;
  const double timeSec =
      run.maxPublishedTimeSec > 0.0
          ? std::max(elapsedSec, run.maxPublishedTimeSec + 0.001)
          : elapsedSec;
  run.maxPublishedTimeSec = timeSec;
  auto tel = TelemetryFromStatus(st, motion, timeSec, elapsedSec, run.hbCount,
                                 lastHbAgo, stepSign, tgt);
  enqueueTelemetry(std::move(tel));
}

void SpinController::Impl::publishImpedanceSample(RealSpinRunState& run,
                                                  const RealSpinPreflight& pre,
                                                  const bench::Row& impReply,
                                                  int elapsedMs) {
  const double elapsedSec = run.totalClock.elapsed() / 1000.0;
  const double timeSec =
      run.maxPublishedTimeSec > 0.0
          ? std::max(elapsedSec, run.maxPublishedTimeSec + 0.001)
          : elapsedSec;
  run.maxPublishedTimeSec = timeSec;
  SpinTelemetry tel;
  tel.timeSec = timeSec;
  tel.elapsedSec = elapsedSec;
  tel.sampleRateHz = std::clamp(run.activeTarget.impedance.renewHz, 20, 100);
  tel.axisState = impReply.value(u"state"_s).toString(u"impedance"_s);
  tel.fault = impReply.value(u"fault"_s).toInt();
  tel.pwmEnabled = (tel.axisState == u"impedance"_s);
  tel.encoderValid = run.latestImpFeedback.omegaValid;
  tel.iqA =
      run.latestImpFeedback.iqValid ? impReply.value(u"iq"_s).toDouble() : 0.0;
  tel.iqRefA = tel.iqA;
  tel.speedRps = run.latestImpFeedback.omegaValid
                     ? impReply.value(u"omega"_s).toDouble() / kTwoPi
                     : 0.0;
  tel.posTurns = run.latestImpFeedback.qValid
                     ? impReply.value(u"q"_s).toDouble() / kTwoPi
                     : 0.0;
  tel.posRefTurns = (run.stepSign * run.lastAcceptedImpedance.qRefRad) / kTwoPi;
  tel.posGoalTurns = tel.posRefTurns;
  tel.speedRefRps = run.lastAcceptedImpedance.omegaRefRadS / kTwoPi;
  tel.busVoltageV = ParamOr(pre.liveParams, u"bus_voltage_v"_s, 12.0);
  tel.torqueNm = std::abs(tel.iqA) * run.ktLive;
  tel.heartbeatCount = run.hbCount;
  tel.lastHeartbeatAgoMs = elapsedMs;
  tel.isImpedance = true;
  tel.impedance = run.latestImpFeedback;
  tel.impedance.commandTorqueNm = tel.iqA * run.ktLive;
  enqueueTelemetry(std::move(tel));
}

void SpinController::Impl::startStreamIfSupported(bench::Console& console,
                                                  const RealSpinPreflight& pre,
                                                  RealSpinRunState& run) {
  if (!pre.canStream || stopRequested.load()) return;
  console.setStreamCallback([&](const StreamSample& sample) {
    const double elapsedSec = run.totalClock.elapsed() / 1000.0;
    if (!run.hasStreamTime) {
      run.hasStreamTime = true;
      run.lastStreamTick = sample.tick;
      run.streamTimeSec = elapsedSec;
    } else {
      const std::uint32_t deltaTicks = sample.tick - run.lastStreamTick;
      run.lastStreamTick = sample.tick;
      const double dtSec = static_cast<double>(deltaTicks) / pre.tickHz;
      if (dtSec > 0.0 && dtSec <= 2.0) {
        run.streamTimeSec += dtSec;
      } else {
        run.streamTimeSec = std::max(elapsedSec, run.streamTimeSec + 1e-4);
      }
    }
    run.maxPublishedTimeSec =
        std::max(run.maxPublishedTimeSec, run.streamTimeSec);
    auto tel =
        TelemetryFromStream(sample, run.streamTimeSec, elapsedSec, run.hbCount,
                            int(run.hbClock.elapsed()), run.stepSign,
                            run.activeTarget, run.activeStreamRateHz);
    if (pre.isImpedance) {
      const double effQRefRad =
          run.stepSign * run.lastAcceptedImpedance.qRefRad;
      const double qRefTurns = effQRefRad / kTwoPi;
      tel.posRefTurns = qRefTurns;
      tel.posGoalTurns = qRefTurns;
      if ((sample.flags & STREAM_FLAG_REFERENCE_VALID) != 0) {
        tel.posTurns = qRefTurns + sample.position_error;
      }
      tel.speedRefRps = run.lastAcceptedImpedance.omegaRefRadS / kTwoPi;
      tel.isImpedance = true;
      tel.impedance = run.latestImpFeedback;
      tel.impedance.watchdogRemainMs =
          std::max(0, pre.commandTimeoutMs - int(run.pingClock.elapsed()));
      tel.impedance.commandTorqueNm = tel.iqRefA * run.ktLive;
      tel.torqueNm = std::abs(tel.iqA) * run.ktLive;
    }
    enqueueTelemetry(std::move(tel));
    if (sample.state == STREAM_STATE_FAULT || sample.fault != 0 ||
        sample.board_fault != 0) {
      run.streamFaultDetected = true;
      run.streamFaultCode = sample.fault;
      run.streamBoardFaultCode = sample.board_fault;
    }
  });
  const auto streamReply = console.exchange(
      u"stream on %1"_s.arg(run.activeStreamRateHz), kRunCommandTimeoutMs);
  if (streamReply.value(u"ok"_s).toBool()) {
    run.activeStreamRateHz =
        std::clamp(streamReply.value(u"hz"_s).toInt(run.activeStreamRateHz),
                   int(STREAM_MIN_HZ), int(STREAM_MAX_HZ));
    run.streamActive = true;
  } else {
    console.setStreamCallback({});
  }
}

void SpinController::Impl::finishRealSpinStop(
    bench::Console& console,
    const std::shared_ptr<bench::EmergencyStopRequest>& estop,
    const RealSpinPreflight& pre, RealSpinRunState& run, bool& armedOrRunning,
    bool& uncertain, bool& hadError, SpinPhase& finalPhase,
    QString& finalMessage) {
  if (estopRequested.load()) {
    const auto existing =
        (estop && !estop->isIdle()) ? estop->pollResult() : std::nullopt;
    const bool sent =
        existing.has_value() ? *existing : TryEmergencyStop(&console);
    if (estop && !existing.has_value()) {
      estop->complete(sent);
    }
    if (sent && !shutdownRequested.load() &&
        ConfirmStopped(
            console, kStopConfirmDeadlineMs, [&](const bench::Row& st) {
              publishStatusSample(run, st, {}, 0, 1, snapshotTarget());
            })) {
      finalPhase = SpinPhase::Fault;
      finalMessage = u"已急停，PWM 已关断"_s;
    } else {
      uncertain = true;
      finalPhase = SpinPhase::Uncertain;
      finalMessage = sent ? u"急停后未能确认关桥，请独立断电后重新核对状态。"_s
                          : u"急停命令未能确认写出，请立即独立断电检查。"_s;
    }
    return;
  }

  if (!armedOrRunning) return;
  QMetaObject::invokeMethod(
      q, [this] { setPhase(SpinPhase::Stopping, u"正在停止并确认关桥…"_s); },
      Qt::QueuedConnection);
  const auto stopReply = console.exchange(u"stop"_s, kRunCommandTimeoutMs);
  const bool stopAccepted = stopReply.value(u"ok"_s).toBool();
  bench::Row stoppedStatus;
  const auto captureStatus = [&](const bench::Row& status) {
    stoppedStatus = status;
    publishStatusSample(run, status, {}, 0, 1, snapshotTarget());
  };
  const bool confirmed = stopAccepted
                             ? ConfirmStopped(console, pre.normalStopDeadlineMs,
                                              captureStatus, &estopRequested)
                             : ConfirmAfterRejectedStop(console, captureStatus);
  if (confirmed) {
    if (stoppedStatus.value(u"state"_s) == u"fault"_s ||
        bench::flag(stoppedStatus, u"fault"_s) ||
        bench::flag(stoppedStatus, u"board_fault"_s)) {
      finalPhase = SpinPhase::Fault;
      if (!finalMessage.isEmpty()) finalMessage += u"。"_s;
      finalMessage +=
          u"设备已锁存保护故障，已确认关桥（fault=%1，board_fault=%2）"_s
              .arg(stoppedStatus.value(u"fault"_s).toInt())
              .arg(stoppedStatus.value(u"board_fault"_s).toInt());
    } else {
      finalPhase = SpinPhase::Idle;
      if (!stopAccepted) {
        hadError = true;
        if (!finalMessage.isEmpty()) finalMessage += u"。"_s;
        finalMessage += u"停机命令被拒绝，已确认关桥。"_s;
      } else if (finalMessage.isEmpty()) {
        finalMessage = u"已正常停机并确认关桥"_s;
      }
    }
  } else if (!stopAccepted) {
    uncertain = true;
    finalPhase = SpinPhase::Uncertain;
    if (!finalMessage.isEmpty()) finalMessage += u"。"_s;
    finalMessage += u"停机命令被拒绝，尝试急停后未能确认关桥。"_s;
  } else {
    const bool sent = TryEmergencyStop(&console);
    if (estopRequested.load() && sent &&
        ConfirmStopped(
            console, kStopConfirmDeadlineMs, [&](const bench::Row& st) {
              publishStatusSample(run, st, {}, 0, 1, snapshotTarget());
            })) {
      finalPhase = SpinPhase::Fault;
      finalMessage = u"已急停，PWM 已关断"_s;
    } else {
      uncertain = true;
      finalPhase = SpinPhase::Uncertain;
      finalMessage = u"停机未确认关桥，已尝试急停；请先核对状态或独立断电。"_s;
    }
  }
}

void SpinController::Impl::runRealSpin(
    const SpinTarget& initialTarget, const ConsoleFactory& factory,
    const std::shared_ptr<bench::EmergencyStopRequest>& estop) {
  std::unique_ptr<bench::Console> console;
  bool armedOrRunning = false;
  bool uncertain = false;
  bool hadError = false;
  QString finalMessage;
  SpinPhase finalPhase = SpinPhase::Idle;
  RealSpinRunState run;
  run.totalClock.start();

  auto stopStreamBestEffort = [&] {
    if (console) {
      console->setStreamCallback({});
    }
    if (!run.streamActive || !console) {
      return;
    }
    run.streamActive = false;
    try {
      (void)console->exchange(u"stream off"_s, kRunCommandTimeoutMs);
    } catch (...) {
    }
  };

  auto checkStreamFault = [&] {
    if (!run.streamFaultDetected) {
      return false;
    }
    armedOrRunning = false;
    finalPhase = SpinPhase::Fault;
    finalMessage = u"设备触发保护故障（fault=%1，board_fault=%2）"_s
                       .arg(run.streamFaultCode)
                       .arg(run.streamBoardFaultCode);
    return true;
  };

  try {
    if (!factory) bench::fail(u"缺少串口或 CAN 连接句柄。"_s);
    console = factory();
    if (estop) {
      console->setEmergencyStopRequest(estop);
    }
    const RealSpinPreflight pre = preflightRealSpin(*console, initialTarget);

    if (stopRequested.load()) {
      finalMessage = u"启动前已取消试转"_s;
    } else {
      // 发出启动后即可能开桥；回执丢失时须按输出未知处理。
      armedOrRunning = true;
      const auto startReply =
          console->exchange(u"start "_s + pre.action, kIdleCommandTimeoutMs);
      if (!startReply.value(u"ok"_s).toBool()) {
        armedOrRunning = false;
        bench::fail(FormatCommandError(u"启动试转失败"_s, startReply));
      }

      run.lastAcceptedImpedance = initialTarget.impedance;
      run.latestImpFeedback.watchdogRemainMs = pre.commandTimeoutMs;
      run.ktLive = std::max(
          0.01, ParamOr(pre.liveParams, u"torque_constant_nm_per_a"_s, 0.12));
      bench::Row initialImpReply;
      if (!stopRequested.load()) {
        const auto initCmd =
            FormatTargetCommand(initialTarget, run.stepSign, pre.cascade);
        const auto initReply = console->exchange(initCmd, kRunCommandTimeoutMs);
        if (!initReply.value(u"ok"_s).toBool()) {
          // 初始设定被拒时走安全停机。
          stopRequested.store(true);
          hadError = true;
          finalMessage = FormatCommandError(u"目标设定被拒绝"_s, initReply);
        } else if (pre.isImpedance) {
          initialImpReply = initReply;
          run.latestImpFeedback = ParseImpedanceReply(
              initReply, pre.commandTimeoutMs, 0, run.ktLive, 0.0);
        }
      }

      if (!stopRequested.load()) {
        QMetaObject::invokeMethod(
            q,
            [this] {
              setPhase(SpinPhase::Running);
              emit q->eventLogged(u"开始试转"_s, u"实机链路已开启输出"_s);
            },
            Qt::QueuedConnection);
      }

      run.totalClock.restart();
      run.pingClock.start();
      run.statusClock.start();
      run.hbClock.start();
      run.hbCount = 1;
      run.lastRenewIntervalMs =
          pre.isImpedance
              ? std::clamp(
                    1000 / std::clamp(initialTarget.impedance.renewHz, 20, 100),
                    10, std::max(10, pre.commandTimeoutMs / 3))
              : kHeartbeatIntervalMs;
      run.nextRenewNs =
          run.totalClock.nsecsElapsed() +
          static_cast<qint64>(run.lastRenewIntervalMs) * 1'000'000LL;
      run.lastSentCurveFf = initialTarget.refCurve.feedforward;
      run.activeTarget = initialTarget;
      run.activeStreamRateHz = std::clamp(
          initialTarget.streamRateHz, int(STREAM_MIN_HZ), int(STREAM_MAX_HZ));

      if (pre.isImpedance && !pre.canStream && !stopRequested.load() &&
          !initialImpReply.isEmpty()) {
        publishImpedanceSample(run, pre, initialImpReply, 0);
      }
      startStreamIfSupported(*console, pre, run);

      while (!stopRequested.load() && !estopRequested.load()) {
        if (checkStreamFault()) break;
        SpinTarget currentTarget;
        std::optional<double> manualMove;
        bool sendTarget = false;
        bool sendStreamRate = false;
        int desiredStreamRateHz = run.activeStreamRateHz;
        {
          std::lock_guard<std::mutex> lock(mutex);
          currentTarget = target;
          if (pendingTargetUpdate) {
            pendingTargetUpdate = false;
            sendTarget = true;
          }
          if (pendingStreamRateUpdate) {
            pendingStreamRateUpdate = false;
            desiredStreamRateHz = std::clamp(
                target.streamRateHz, int(STREAM_MIN_HZ), int(STREAM_MAX_HZ));
            sendStreamRate = true;
          }
          if (!pendingMoves.empty()) {
            manualMove = pendingMoves.front();
            pendingMoves.pop_front();
          }
        }
        run.activeTarget = currentTarget;

        if (run.streamActive && sendStreamRate &&
            desiredStreamRateHz != run.activeStreamRateHz) {
          const auto sr = console->exchange(
              u"stream on %1"_s.arg(desiredStreamRateHz), kRunCommandTimeoutMs);
          if (sr.value(u"ok"_s).toBool()) {
            run.activeStreamRateHz =
                std::clamp(sr.value(u"hz"_s).toInt(desiredStreamRateHz),
                           int(STREAM_MIN_HZ), int(STREAM_MAX_HZ));
          } else {
            const QString warn =
                FormatCommandError(u"调整遥测频率被拒绝"_s, sr);
            QMetaObject::invokeMethod(
                q, [this, warn] { emit q->operationFailed(warn); },
                Qt::QueuedConnection);
          }
        }

        const double elapsedSec = run.totalClock.elapsed() / 1000.0;
        if (currentTarget.durationMode == SpinDurationMode::Timed &&
            elapsedSec >= std::max(0.5, currentTarget.durationSec)) {
          stopRequested.store(true);
          finalMessage = u"定时试转已完成"_s;
          break;
        }

        if (currentTarget.excitation == SpinExcitation::Step) {
          const double halfPeriod = std::max(0.5, currentTarget.stepPeriodSec);
          const int stepIdx =
              static_cast<int>(std::floor(elapsedSec / halfPeriod));
          if (stepIdx != run.lastStepIndex) {
            run.lastStepIndex = stepIdx;
            run.stepSign = (stepIdx % 2 == 1) ? -1 : 1;
            sendTarget = true;
          }
        } else if (run.stepSign != 1) {
          run.stepSign = 1;
          sendTarget = true;
        }

        bool sentHeartbeatEquiv = false;
        const int renewIntervalMs =
            pre.isImpedance
                ? std::clamp(1000 / std::clamp(currentTarget.impedance.renewHz,
                                               20, 100),
                             10, std::max(10, pre.commandTimeoutMs / 3))
                : kHeartbeatIntervalMs;
        const qint64 renewPeriodNs =
            static_cast<qint64>(renewIntervalMs) * 1'000'000LL;
        if (pre.isImpedance) {
          const qint64 nowNs = run.totalClock.nsecsElapsed();
          if (renewIntervalMs != run.lastRenewIntervalMs) {
            run.lastRenewIntervalMs = renewIntervalMs;
            run.nextRenewNs = std::min(run.nextRenewNs, nowNs + renewPeriodNs);
          }
          const bool needRenew = nowNs >= run.nextRenewNs;
          if (sendTarget || needRenew) {
            SpinImpedanceTarget candidate = sendTarget
                                                ? currentTarget.impedance
                                                : run.lastAcceptedImpedance;
            const auto v = validateImpedanceTarget(candidate, pre.liveParams);
            bool usingFallback = false;
            if (!v.ok) {
              run.latestImpFeedback.accepted = false;
              run.latestImpFeedback.lastError = v.message;
              const QString warn =
                  u"设定预检未通过，保持上一合法目标：%1"_s.arg(v.message);
              QMetaObject::invokeMethod(
                  q, [this, warn] { emit q->operationFailed(warn); },
                  Qt::QueuedConnection);
              candidate = run.lastAcceptedImpedance;
              usingFallback = true;
            }
            if (!usingFallback || needRenew) {
              const auto cmd = FormatImpedanceCommand(candidate, run.stepSign);
              const auto r = console->exchange(cmd, kRunCommandTimeoutMs);
              const QString st = r.value(u"state"_s).toString();
              const int flt = r.value(u"fault"_s).toInt();
              run.latestImpFeedback =
                  ParseImpedanceReply(r, pre.commandTimeoutMs, 0, run.ktLive,
                                      r.value(u"iq"_s).toDouble());
              if (st == u"fault"_s || flt != 0) {
                armedOrRunning = false;
                finalPhase = SpinPhase::Fault;
                finalMessage = u"设备触发保护故障（fault=%1）"_s.arg(flt);
                break;
              }
              if (!r.value(u"ok"_s).toBool()) {
                if (!st.isEmpty() && st != u"impedance"_s) {
                  finalMessage = FormatCommandError(u"目标更新被拒绝"_s, r);
                  hadError = true;
                  stopRequested.store(true);
                  break;
                }
                const QString warn = FormatCommandError(
                    u"目标更新被拒绝，保持上一合法目标"_s, r);
                QMetaObject::invokeMethod(
                    q, [this, warn] { emit q->operationFailed(warn); },
                    Qt::QueuedConnection);
              } else {
                if (!usingFallback) {
                  run.lastAcceptedImpedance = candidate;
                }
                ++run.hbCount;
                sentHeartbeatEquiv = true;
              }
              if (!run.streamActive) {
                publishImpedanceSample(run, pre, r, int(run.hbClock.elapsed()));
              }
              // 按单调时钟锁相推进下一次续租时刻，避免把串口 RTT 累加进周期；
              // 若因链路抖动落后整拍及以上，则以本次完成时刻重新对齐，防止连发追帧。
              const qint64 doneNs = run.totalClock.nsecsElapsed();
              if (needRenew) {
                run.nextRenewNs += renewPeriodNs;
                if (doneNs - run.nextRenewNs >= renewPeriodNs) {
                  run.nextRenewNs = doneNs + renewPeriodNs;
                }
              } else {
                run.nextRenewNs = doneNs + renewPeriodNs;
              }
            }
          }
        } else if (manualMove) {
          const auto cmd =
              FormatTargetCommand(currentTarget, 1, pre.cascade, *manualMove);
          const auto r = console->exchange(cmd, kRunCommandTimeoutMs);
          if (!r.value(u"ok"_s).toBool()) {
            finalMessage = FormatCommandError(u"相对位移指令被拒绝"_s, r);
            hadError = true;
            stopRequested.store(true);
            break;
          }
          sentHeartbeatEquiv = true;
        } else if (sendTarget) {
          if (pre.curveKind) {
            if (currentTarget.refCurve.feedforward != run.lastSentCurveFf) {
              const auto cmd = formatRefCurveFeedforwardCommand(
                  currentTarget.refCurve.feedforward);
              const auto r = console->exchange(cmd, kRunCommandTimeoutMs);
              if (!r.value(u"ok"_s).toBool()) {
                finalMessage = FormatCommandError(u"前馈切换被拒绝"_s, r);
                hadError = true;
                stopRequested.store(true);
                break;
              }
              run.lastSentCurveFf = currentTarget.refCurve.feedforward;
              sentHeartbeatEquiv = true;
            }
          } else {
            const auto cmd =
                FormatTargetCommand(currentTarget, run.stepSign, pre.cascade);
            const auto r = console->exchange(cmd, kRunCommandTimeoutMs);
            if (!r.value(u"ok"_s).toBool()) {
              finalMessage = FormatCommandError(u"目标更新被拒绝"_s, r);
              hadError = true;
              stopRequested.store(true);
              break;
            }
            sentHeartbeatEquiv = true;
          }
        }
        if (!sentHeartbeatEquiv &&
            run.pingClock.elapsed() >= kHeartbeatIntervalMs) {
          const auto pingReply =
              console->exchange(u"ping"_s, kRunCommandTimeoutMs);
          if (!pingReply.value(u"ok"_s).toBool()) {
            bench::fail(u"运行心跳被固件拒绝。"_s);
          }
          ++run.hbCount;
          sentHeartbeatEquiv = true;
        }
        if (sentHeartbeatEquiv) {
          run.pingClock.restart();
          run.hbClock.restart();
          if (checkStreamFault()) break;
        }

        if (run.streamActive) {
          int waitMs = kStreamPumpMaxMs;
          if (pre.isImpedance) {
            const qint64 remNs =
                run.nextRenewNs - run.totalClock.nsecsElapsed();
            waitMs = std::min(
                waitMs, remNs > 0 ? static_cast<int>(remNs / 1'000'000LL) : 0);
          } else {
            waitMs = std::min(
                waitMs,
                std::max(1, renewIntervalMs - int(run.pingClock.elapsed())));
          }
          if (currentTarget.excitation == SpinExcitation::Step) {
            const double halfPeriod =
                std::max(0.5, currentTarget.stepPeriodSec);
            const double nextFlipSec = (run.lastStepIndex + 1) * halfPeriod;
            const int msToFlip = int(std::ceil(
                (nextFlipSec - run.totalClock.elapsed() / 1000.0) * 1000.0));
            waitMs = std::min(waitMs, std::max(1, msToFlip));
          }
          if (currentTarget.durationMode == SpinDurationMode::Timed) {
            const double endSec = std::max(0.5, currentTarget.durationSec);
            const int msToEnd = int(std::ceil(
                (endSec - run.totalClock.elapsed() / 1000.0) * 1000.0));
            waitMs = std::min(waitMs, std::max(1, msToEnd));
          }
          console->pumpStream(waitMs);
          if (checkStreamFault()) break;
          if (pre.isImpedance && waitMs == 0 && !stopRequested.load() &&
              !estopRequested.load() &&
              run.nextRenewNs > run.totalClock.nsecsElapsed()) {
            QThread::yieldCurrentThread();
          }
        } else if (pre.isImpedance) {
          const qint64 remNs = run.nextRenewNs - run.totalClock.nsecsElapsed();
          if (remNs >= 1'000'000LL) {
            QThread::msleep(static_cast<unsigned long>(
                std::min<qint64>(remNs / 1'000'000LL, 5)));
          } else if (remNs > 0) {
            QThread::yieldCurrentThread();
          }
        } else {
          if (run.statusClock.elapsed() >= kSamplePeriodMs) {
            run.statusClock.restart();
            const auto st =
                console->exchange(u"status"_s, kRunCommandTimeoutMs);
            bench::Row motion;
            if (currentTarget.mode == SpinMode::Outer) {
              motion = console->exchange(u"motion"_s, kRunCommandTimeoutMs);
            }
            publishStatusSample(run, st, motion, int(run.hbClock.elapsed()),
                                run.stepSign, currentTarget);
            if (st.value(u"state"_s) == u"fault"_s ||
                bench::flag(st, u"fault"_s) ||
                bench::flag(st, u"board_fault"_s)) {
              armedOrRunning = false;
              finalPhase = SpinPhase::Fault;
              finalMessage = u"设备触发保护故障（fault=%1，board_fault=%2）"_s
                                 .arg(st.value(u"fault"_s).toInt())
                                 .arg(st.value(u"board_fault"_s).toInt());
              break;
            }
          }
          QThread::msleep(10);
        }
      }
      // 进入停机确认前先注销流回调，保证 ConfirmStopped 的 status
      // 时间基单调连续。
      console->setStreamCallback({});
    }

    finishRealSpinStop(*console, estop, pre, run, armedOrRunning, uncertain,
                       hadError, finalPhase, finalMessage);
    stopStreamBestEffort();
  } catch (const std::exception& error) {
    hadError = true;
    const auto existing =
        (estop && !estop->isIdle()) ? estop->pollResult() : std::nullopt;
    if (armedOrRunning || estopRequested.load()) {
      const bool sent =
          existing.has_value() ? *existing : TryEmergencyStop(console.get());
      if (estop && !existing.has_value()) {
        estop->complete(sent);
      }
      uncertain = true;
      finalPhase = SpinPhase::Uncertain;
      finalMessage =
          sent ? u"通信异常：%1（已尝试急停，状态未知）"_s.arg(
                     QString::fromUtf8(error.what()))
               : u"通信异常：%1（急停未能确认写出，请立即独立断电检查）"_s.arg(
                     QString::fromUtf8(error.what()));
    } else {
      if (estop && !existing.has_value()) {
        estop->complete(false);
      }
      finalPhase = SpinPhase::Idle;
      finalMessage = QString::fromUtf8(error.what());
    }
    stopStreamBestEffort();
  }

  if (estop) {
    estop->complete(false);
  }
  // 显式在信号回到 UI 前释放传输句柄，保证宿主可立即安全重连。
  console.reset();
  if (shutdownRequested.load()) {
    return;
  }
  QMetaObject::invokeMethod(
      q,
      [this, finalPhase, finalMessage, uncertain, hadError] {
        setPhase(finalPhase, finalMessage);
        if (!finalMessage.isEmpty()) {
          if (hadError || uncertain || finalPhase == SpinPhase::Fault) {
            emit q->operationFailed(finalMessage);
          } else {
            emit q->eventLogged(u"试转结束"_s, finalMessage);
          }
        }
      },
      Qt::QueuedConnection);
}

}  // namespace guide
