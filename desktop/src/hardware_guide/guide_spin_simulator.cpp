/** @file guide_spin_simulator.cpp
 *  @brief 实现电机试转的离线物理仿真步进、阻抗扰动与降流停机。
 */

#include "hardware_guide/guide_spin_simulator.hpp"

#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

namespace guide {
namespace {

constexpr double kTwoPi = 2.0 * 3.14159265358979323846;
constexpr int kHeartbeatIntervalMs = 75;
constexpr double kStopRampRateAs = 1.0;

double SimParamOr(const QJsonObject& params, const QString& key,
                  double fallback) {
  const auto v = params.value(key);
  return v.isDouble() && std::isfinite(v.toDouble()) ? v.toDouble() : fallback;
}

double SimOpenLoopMaxVoltage(const QJsonObject& params) {
  const double vbus =
      std::max(0.0, SimParamOr(params, u"bus_voltage_v"_s, 12.0));
  const double minDuty =
      std::clamp(SimParamOr(params, u"min_duty"_s, 0.15), 0.0001, 0.49);
  return (1.0 - 2.0 * minDuty) * vbus / std::sqrt(3.0);
}

double SimOpenLoopElecHz(const SpinTarget& target, int signOverride) {
  const int dir = signOverride * (target.olDir >= 0 ? 1 : -1);
  if (target.olUseElecHz) {
    return std::clamp(dir * std::abs(target.olElecHz), -1000.0, 1000.0);
  }
  const int pp = std::max(1, static_cast<int>(std::lround(SimParamOr(
                                 target.parameters, u"pole_pairs"_s, 7.0))));
  return std::clamp(dir * std::abs(target.olSpeedRps) * pp, -1000.0, 1000.0);
}

}  // namespace

SpinSimulator::SpinSimulator(QObject* owner, std::mutex& mutex,
                             Callbacks callbacks)
    : mutex_(mutex), callbacks_(std::move(callbacks)) {
  timer_.setInterval(kSamplePeriodMs);
  QObject::connect(&timer_, &QTimer::timeout, owner, [this] { step(); });
  clock_.start();
}

void SpinSimulator::stopTimer() { timer_.stop(); }

void SpinSimulator::resetToIdle() {
  timer_.stop();
  timer_.setInterval(kSamplePeriodMs);
  iq_ = iq_ref_ = vq_ = 0.0;
  speed_rps_ = ref_vel_rps_ = 0.0;
  pos_turns_ = ref_origin_turns_ = ref_pos_turns_ = pos_goal_turns_ = 0.0;
  curve_ff_scale_ = 1.0;
  integral_nm_ = 0.0;
  disturb_nm_ = 0.0;
  disturb_ticks_ = 0;
  active_outer_loop_ = SpinOuterLoop::Position;
}

void SpinSimulator::startRun(const SpinTarget& target) {
  active_mode_ = target.mode;
  active_outer_loop_ = target.outerLoop;
  elapsed_sec_ = 0.0;
  heartbeats_ = 1;
  last_step_sign_ = 1;
  iq_ = iq_ref_ = vq_ = 0.0;
  speed_rps_ = ref_vel_rps_ = 0.0;
  pos_turns_ = ref_origin_turns_ = ref_pos_turns_ = 0.0;
  curve_ff_scale_ = target.refCurve.feedforward ? 1.0 : 0.0;
  integral_nm_ = 0.0;
  disturb_nm_ = 0.0;
  disturb_ticks_ = 0;
  pos_goal_turns_ = target.mode == SpinMode::Outer &&
                            target.outerLoop == SpinOuterLoop::Position &&
                            !isCurveExcitation(target.excitation) &&
                            target.outerCmd == SpinOuterCmd::Position
                        ? target.posMoveTurns
                        : 0.0;
  const bool simCurve = target.mode == SpinMode::Outer &&
                        target.outerLoop == SpinOuterLoop::Position &&
                        isCurveExcitation(target.excitation);
  timer_.setInterval(simCurve ? kCurvePeriodMs : kSamplePeriodMs);
  callbacks_.setActive(true);
  callbacks_.setPhase(SpinPhase::Running, {});
  timer_.start();
  callbacks_.logEvent(u"开始试转"_s, u"离线仿真已开启"_s);
}

void SpinSimulator::setRelativeGoal(double turns) {
  pos_goal_turns_ = pos_turns_ + turns;
}

void SpinSimulator::setPositionTurns(double turns) { pos_turns_ = turns; }

void SpinSimulator::triggerDisturbance(double torqueNm) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (active_mode_ != SpinMode::Outer ||
        active_outer_loop_ != SpinOuterLoop::Impedance) {
      return;
    }
    disturb_nm_ = std::clamp(torqueNm, -1.0, 1.0);
    disturb_ticks_ = 2;
  }
  callbacks_.logEvent(u"外力扰动"_s,
                      u"施加 %1 N·m 脉冲扰动"_s.arg(torqueNm, 0, 'f', 3));
}

void SpinSimulator::beginRampStop(const QString& triggerReason) {
  if (callbacks_.phase() != SpinPhase::Running) return;
  stop_reason_ = triggerReason;
  timer_.setInterval(kSamplePeriodMs);
  if (active_mode_ == SpinMode::OpenLoop) {
    finishStop();
    return;
  }
  stop_clock_.restart();
  callbacks_.setPhase(SpinPhase::Stopping, u"正在降流停机…"_s);
}

void SpinSimulator::emergencyStop(const QJsonObject& parameters) {
  timer_.stop();
  timer_.setInterval(kSamplePeriodMs);
  iq_ = iq_ref_ = vq_ = 0.0;
  speed_rps_ = ref_vel_rps_ = 0.0;
  SpinTelemetry tel;
  tel.timeSec = std::max(clock_.elapsed() / 1000.0, elapsed_sec_);
  tel.axisState = u"fault"_s;
  tel.posTurns = pos_turns_;
  tel.busVoltageV = SimParamOr(parameters, u"bus_voltage_v"_s, 12.0);
  callbacks_.publishTelemetry(tel);
  callbacks_.setPhase(SpinPhase::Fault, u"已急停，PWM 已关断"_s);
  callbacks_.logEvent(u"急停"_s, u"模拟链路已急停关断 PWM"_s);
  callbacks_.setActive(false);
}

void SpinSimulator::finishStop() {
  timer_.stop();
  timer_.setInterval(kSamplePeriodMs);
  iq_ = 0.0;
  iq_ref_ = 0.0;
  vq_ = 0.0;
  speed_rps_ = 0.0;
  ref_vel_rps_ = 0.0;
  SpinTelemetry tel;
  tel.timeSec = std::max(clock_.elapsed() / 1000.0, elapsed_sec_);
  tel.axisState = u"idle"_s;
  tel.posTurns = pos_turns_;
  tel.busVoltageV =
      SimParamOr(callbacks_.simParameters(), u"bus_voltage_v"_s, 12.0);
  callbacks_.publishTelemetry(tel);
  callbacks_.setPhase(SpinPhase::Idle, stop_reason_);
  callbacks_.logEvent(u"已停止"_s, u"%1，已关桥"_s.arg(stop_reason_));
  callbacks_.setActive(false);
}

void SpinSimulator::step() {
  if (!callbacks_.isSimulated()) {
    timer_.stop();
    return;
  }
  const auto tgt = callbacks_.snapshotTarget();
  const auto simParams = callbacks_.simParameters();
  const bool simCurveRun = active_mode_ == SpinMode::Outer &&
                           active_outer_loop_ == SpinOuterLoop::Position &&
                           isCurveExcitation(tgt.excitation);
  const double dtSec = std::max(0.001, timer_.interval() / 1000.0);
  const double timeSec = clock_.elapsed() / 1000.0;
  const auto& p = !simParams.isEmpty() ? simParams : tgt.parameters;
  const double curLimit =
      std::max(0.2, SimParamOr(p, u"current_limit_a"_s, 1.0));
  const double vbus = std::max(6.0, SimParamOr(p, u"bus_voltage_v"_s, 12.0));
  const double kt =
      std::max(0.01, SimParamOr(p, u"torque_constant_nm_per_a"_s, 0.1));
  const SpinPhase curPhase = callbacks_.phase();

  if (curPhase == SpinPhase::Running) {
    const double stepStartSec = elapsed_sec_;
    elapsed_sec_ += dtSec;
    const bool simImp = active_mode_ == SpinMode::Outer &&
                        active_outer_loop_ == SpinOuterLoop::Impedance;
    heartbeats_ +=
        simImp
            ? std::max(1,
                       int(std::lround(
                           dtSec * std::clamp(tgt.impedance.renewHz, 20, 100))))
            : std::max(1, int(std::lround(timer_.interval() /
                                          double(kHeartbeatIntervalMs))));
    const int periodToggle =
        tgt.excitation == SpinExcitation::Step &&
                (int(std::floor(elapsed_sec_ /
                                std::max(0.5, tgt.stepPeriodSec))) %
                     2 ==
                 1)
            ? -1
            : 1;
    if (periodToggle != last_step_sign_) {
      last_step_sign_ = periodToggle;
      if (tgt.mode == SpinMode::Outer && !simImp &&
          tgt.outerCmd == SpinOuterCmd::Position) {
        pos_goal_turns_ = periodToggle > 0 ? tgt.posMoveTurns : 0.0;
      }
    }

    SpinTelemetry tel;
    tel.timeSec = simCurveRun ? elapsed_sec_ : timeSec;
    tel.elapsedSec = elapsed_sec_;
    tel.busVoltageV = vbus - std::abs(iq_) * 0.1;
    tel.pwmEnabled = true;
    tel.encoderValid = true;
    tel.heartbeatCount = heartbeats_;
    tel.lastHeartbeatAgoMs =
        int((clock_.elapsed() % kHeartbeatIntervalMs) + 12);

    if (active_mode_ == SpinMode::Current) {
      tel.axisState = u"current"_s;
      const double goal =
          std::clamp(periodToggle * tgt.iqTargetA, -curLimit, curLimit);
      const double slew = SimParamOr(p, u"iq_slew_a_s"_s, 0.0);
      if (slew > 0.0) {
        const double maxDelta = slew * dtSec;
        const double diff = goal - iq_ref_;
        iq_ref_ = std::abs(diff) <= maxDelta
                      ? goal
                      : iq_ref_ + std::copysign(maxDelta, diff);
      } else {
        iq_ref_ = goal;
      }
      tel.currentLimited =
          std::abs(periodToggle * tgt.iqTargetA) > curLimit + 1e-4;
      const double bwAlpha = std::clamp(
          0.22 + SimParamOr(p, u"current_bandwidth_hz"_s, 200.0) / 600.0, 0.25,
          0.85);
      const double ripple =
          std::sin(elapsed_sec_ * 7.2) *
          (SimParamOr(p, u"deadtime_comp_v"_s, 0.0) > 0.0 ? 0.015 : 0.03);
      iq_ += (iq_ref_ - iq_) * bwAlpha + ripple;
      speed_rps_ += (iq_ * 24.0 - speed_rps_) * 0.14;
      pos_turns_ += speed_rps_ * dtSec;
      vq_ = speed_rps_ * 0.095 + iq_ * 0.42;
    } else if (active_mode_ == SpinMode::OpenLoop) {
      tel.axisState = u"open_loop"_s;
      const double maxV = SimOpenLoopMaxVoltage(p);
      const double vTarget = std::clamp(std::abs(tgt.olVoltageV), 0.0, maxV);
      const int pp = std::max(
          1,
          static_cast<int>(std::lround(SimParamOr(p, u"pole_pairs"_s, 7.0))));
      const double targetRps = SimOpenLoopElecHz(tgt, periodToggle) / pp;
      const double signedV = std::copysign(
          vTarget, targetRps == 0.0 ? double(tgt.olDir) : targetRps);
      iq_ref_ = 0.0;
      vq_ += (signedV - vq_) * 0.45;
      const double rawIq = signedV * 0.38 + std::sin(elapsed_sec_ * 5.0) * 0.03;
      tel.currentLimited = std::abs(rawIq) > curLimit;
      iq_ = std::clamp(rawIq, -curLimit, curLimit);
      speed_rps_ += (targetRps - speed_rps_) * 0.28;
      pos_turns_ += speed_rps_ * dtSec;
      tel.speedRefRps = targetRps;
    } else if (active_outer_loop_ == SpinOuterLoop::Impedance) {
      tel.axisState = u"impedance"_s;
      SpinImpedanceTarget impCmd;
      double disturbNm = 0.0;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        impCmd = tgt.impedance;
        if (disturb_ticks_ > 0) {
          disturbNm = disturb_nm_;
          --disturb_ticks_;
          if (disturb_ticks_ == 0) disturb_nm_ = 0.0;
        }
      }
      const double effQRef = periodToggle * impCmd.qRefRad;
      const double wRef = impCmd.omegaRefRadS;
      const double kp = impCmd.kpNmPerRad;
      const double kd = impCmd.kdNmSPerRad;
      const double tauFf = impCmd.tauFfNm;
      const double tMax =
          std::max(0.01, SimParamOr(p, u"torque_limit_nm"_s, 0.6));
      const double wLimitTurns =
          std::max(0.5, SimParamOr(p, u"velocity_limit_turns_s"_s, 20.0));
      constexpr int kImpSubSteps = 20;
      const double subDt = dtSec / kImpSubSteps;
      bool saturated = false;
      double lastTorque = 0.0;
      double lastIqRef = 0.0;
      for (int s = 0; s < kImpSubSteps; ++s) {
        const double qRad = pos_turns_ * kTwoPi;
        const double wRad = speed_rps_ * kTwoPi;
        const double rawTau =
            -kp * (qRad - effQRef) + kd * (wRef - wRad) + tauFf;
        const double cmdTau = std::clamp(rawTau, -tMax, tMax);
        const double iqRef = std::clamp(cmdTau / kt, -curLimit, curLimit);
        if (std::abs(rawTau) > tMax + 1e-5 ||
            std::abs(cmdTau / kt) > curLimit + 1e-5) {
          saturated = true;
        }
        lastTorque = cmdTau;
        lastIqRef = iqRef;
        iq_ += (iqRef - iq_) * 0.25;
        const double netTau = iq_ * kt + disturbNm - wRad * 0.0025;
        const double nextWRad = wRad + (netTau / 0.0008) * subDt;
        speed_rps_ = std::clamp(nextWRad / kTwoPi, -wLimitTurns, wLimitTurns);
        pos_turns_ += speed_rps_ * subDt;
      }
      iq_ref_ = lastIqRef;
      vq_ = speed_rps_ * 0.095 + iq_ * 0.42;
      ref_pos_turns_ = effQRef / kTwoPi;
      ref_vel_rps_ = wRef / kTwoPi;
      pos_goal_turns_ = ref_pos_turns_;
      tel.torqueNm = std::abs(lastTorque);
      tel.currentLimited = saturated;
      tel.speedRefRps = ref_vel_rps_;
      tel.posRefTurns = ref_pos_turns_;
      tel.posGoalTurns = pos_goal_turns_;
      tel.isImpedance = true;
      tel.impedance.hasReply = true;
      tel.impedance.accepted = true;
      tel.impedance.qValid = true;
      tel.impedance.omegaValid = true;
      tel.impedance.iqValid = true;
      tel.impedance.commandTorqueNm = lastTorque;
      const int txHz = std::clamp(impCmd.renewHz, 20, 100);
      const int timeoutMs = std::max(
          50, static_cast<int>(
                  std::lround(SimParamOr(p, u"command_timeout_ms"_s, 500.0))));
      tel.impedance.watchdogRemainMs = std::max(
          40, timeoutMs - static_cast<int>(std::lround(1000.0 / txHz)) - 4);
    } else {
      tel.axisState = u"position"_s;
      const bool cascade = p.value(u"outer_loop_mode"_s).toInt() == 1;
      const double kp =
          SimParamOr(p, cascade ? u"velocity_kp"_s : u"position_kp"_s, 1.0);
      const double ki =
          SimParamOr(p, cascade ? u"velocity_ki"_s : u"position_ki"_s, 0.0);
      const double kd = SimParamOr(p, u"position_kd"_s, 0.05);
      const double trajV = SimParamOr(p, u"trajectory_velocity_turns_s"_s, 0.0);
      const double trajA = SimParamOr(p, u"trajectory_accel_turns_s2"_s, 0.0);
      const double tMax =
          std::max(0.05, SimParamOr(p, u"torque_limit_nm"_s, 0.6));
      const double velIntLimit =
          SimParamOr(p, u"velocity_integral_limit_nm"_s, 0.0);
      const double iMax =
          cascade ? (velIntLimit > 0.0 ? std::min(velIntLimit, tMax) : tMax)
                  : std::max(0.0, SimParamOr(p, u"position_integral_limit_nm"_s,
                                             0.2));
      const double hard = SimParamOr(p, u"velocity_limit_turns_s"_s, 20.0);
      const double vMax = cascade ? hard : std::max(0.2, hard);
      const bool velMode = tgt.outerCmd == SpinOuterCmd::Velocity;
      const bool directVelocity = cascade && velMode;
      const double positionGain = SimParamOr(p, u"cascade_position_kp"_s, 0.0);
      const double positionSpeedLimit = cascade ? trajV : vMax;
      const double reqVel =
          velMode ? std::clamp(periodToggle * (tgt.velDir >= 0 ? 1 : -1) *
                                   std::abs(tgt.velSpeedRps),
                               -vMax, vMax)
                  : 0.0;

      const auto curveKind = curveKindFromExcitation(tgt.excitation);
      const double inertiaKgM2 = SimParamOr(p, u"inertia_kg_m2"_s, 0.0);
      const double frictionPos = SimParamOr(p, u"friction_positive_nm"_s, 0.0);
      const double frictionNeg = SimParamOr(p, u"friction_negative_nm"_s, 0.0);
      const double frictionBlend =
          std::max(1e-4, SimParamOr(p, u"friction_blend_turns_s"_s, 0.01));
      const double viscousCoeff =
          SimParamOr(p, u"viscous_nm_s_per_turn"_s, 0.0);
      const int kSubSteps =
          curveKind ? std::max(1, int(std::lround(dtSec * 1000.0))) : 4;
      const double subDt = dtSec / kSubSteps;
      bool saturated =
          !curveKind && velMode && std::abs(tgt.velSpeedRps) > vMax + 1e-4;
      double lastTorque = 0.0;
      double lastSpeedRef = ref_vel_rps_;
      const double iqStepAlpha =
          curveKind ? (1.0 - std::exp(-subDt / 0.004)) : 0.28;
      for (int s = 0; s < kSubSteps; ++s) {
        double curveAccRps2 = 0.0;
        if (curveKind) {
          const double subT = stepStartSec + (s + 1) * subDt;
          const auto pt = evaluateRefCurve(*curveKind, velMode, subT,
                                           tgt.durationSec, tgt.refCurve);
          const double prevV = ref_vel_rps_;
          ref_vel_rps_ = pt.velRps;
          curveAccRps2 = pt.accRps2;
          if (!velMode) {
            ref_pos_turns_ = ref_origin_turns_ + pt.posTurns.value_or(0.0);
          } else if (!directVelocity) {
            ref_pos_turns_ += 0.5 * (prevV + pt.velRps) * subDt;
          }
          pos_goal_turns_ = ref_pos_turns_;
        } else if (velMode) {
          if (trajA > 0.0) {
            const double prevV = ref_vel_rps_;
            const double maxDv = trajA * subDt;
            const double nextV =
                prevV + std::clamp(reqVel - prevV, -maxDv, maxDv);
            ref_vel_rps_ = nextV;
            if (!directVelocity)
              ref_pos_turns_ += 0.5 * (prevV + nextV) * subDt;
          } else {
            ref_vel_rps_ = reqVel;
            if (!directVelocity) ref_pos_turns_ += reqVel * subDt;
          }
          pos_goal_turns_ = ref_pos_turns_;
        } else {
          const double remaining = pos_goal_turns_ - ref_pos_turns_;
          if (trajV > 0.0 && trajA > 0.0) {
            const double prevV = ref_vel_rps_;
            const double halfStep = 0.5 * trajA * subDt;
            const double signedPrev = remaining < 0.0 ? -prevV : prevV;
            const double rad = halfStep * halfStep +
                               2.0 * trajA * std::abs(remaining) -
                               trajA * subDt * signedPrev;
            const double brake =
                std::max(0.0, std::sqrt(std::max(0.0, rad)) - halfStep);
            const double goalV =
                std::abs(remaining) < 1e-7
                    ? 0.0
                    : std::copysign(std::min(trajV, brake), remaining);
            const double maxDv = trajA * subDt;
            double nextV = prevV + std::clamp(goalV - prevV, -maxDv, maxDv);
            double delta = 0.5 * (prevV + nextV) * subDt;
            if (std::abs(prevV) <= maxDv &&
                std::abs(remaining) <= 0.5 * trajA * subDt * subDt) {
              delta = remaining;
              nextV = 0.0;
            }
            ref_pos_turns_ += delta;
            ref_vel_rps_ = nextV;
          } else {
            ref_pos_turns_ = pos_goal_turns_;
            ref_vel_rps_ = 0.0;
          }
        }
        const double posErr = pos_turns_ - ref_pos_turns_;
        double ffScale = 1.0;
        if (curveKind) {
          constexpr double kFeedforwardRampS = 0.08;
          const double targetFf = tgt.refCurve.feedforward ? 1.0 : 0.0;
          const double step = subDt / kFeedforwardRampS;
          if (curve_ff_scale_ < targetFf) {
            curve_ff_scale_ = std::min(targetFf, curve_ff_scale_ + step);
          } else if (curve_ff_scale_ > targetFf) {
            curve_ff_scale_ = std::max(targetFf, curve_ff_scale_ - step);
          }
          ffScale = curve_ff_scale_;
        }
        const double ffVel = ffScale * ref_vel_rps_;
        const double velocityTarget =
            cascade && !velMode
                ? std::clamp(ffVel - positionGain * posErr, -positionSpeedLimit,
                             positionSpeedLimit)
                : ref_vel_rps_;
        lastSpeedRef = velocityTarget;
        const double desiredVel =
            (!cascade && !velMode && curveKind) ? ffVel : velocityTarget;
        const double velErr = speed_rps_ - desiredVel;
        const double pdNm = cascade ? kp * velErr : kp * posErr + kd * velErr;
        const double integralError = cascade ? velErr : posErr;
        double ffNm = 0.0;
        if (ffScale > 0.0) {
          const double u = ref_vel_rps_ / frictionBlend;
          const double blend = u / std::sqrt(u * u + 1.0);
          const double fric =
              ffScale * blend * (blend >= 0.0 ? frictionPos : frictionNeg);
          const double visc = ffScale * viscousCoeff * ref_vel_rps_;
          ffNm = fric + visc + ffScale * inertiaKgM2 * kTwoPi * curveAccRps2;
        }
        const double nextInt =
            std::clamp(integral_nm_ + integralError * ki * subDt, -iMax, iMax);
        const double minT = std::max(-tMax, -curLimit * kt);
        const double maxT = std::min(tMax, curLimit * kt);
        const double prevT = ffNm - (pdNm + integral_nm_);
        const double dT =
            std::clamp(integral_nm_ - nextInt, std::min(0.0, minT - prevT),
                       std::max(0.0, maxT - prevT));
        integral_nm_ -= dT;
        const double rawT = ffNm - (pdNm + integral_nm_);
        const double cmdT = std::clamp(rawT, -tMax, tMax);
        lastTorque = cmdT;
        const double rawIq = cmdT / kt;
        iq_ref_ = std::clamp(rawIq, -curLimit, curLimit);
        if (std::abs(rawT) > tMax + 1e-4 || std::abs(rawIq) > curLimit + 1e-4) {
          saturated = true;
        }
        iq_ += (iq_ref_ - iq_) * iqStepAlpha;
        const double drag =
            curveKind ? (speed_rps_ * 1.1 + 0.06 * std::tanh(speed_rps_ * 8.0))
                      : (speed_rps_ * 1.1);
        speed_rps_ =
            std::clamp(speed_rps_ + (iq_ * 12.0 - drag) * subDt, -vMax, vMax);
        pos_turns_ += speed_rps_ * subDt;
      }
      tel.torqueNm = std::abs(lastTorque);
      tel.currentLimited = saturated;
      tel.speedRefRps = (cascade && !curveKind) ? lastSpeedRef : ref_vel_rps_;
      if (!directVelocity) {
        tel.posRefTurns = ref_pos_turns_;
        tel.posGoalTurns = pos_goal_turns_;
      }
      vq_ = speed_rps_ * 0.095 + iq_ * 0.42;
    }

    tel.iqA = iq_;
    tel.iqRefA = iq_ref_;
    tel.idA = std::sin(elapsed_sec_ * 4.5) * 0.02;
    tel.vqV = vq_;
    tel.torqueNm =
        active_mode_ == SpinMode::Outer ? tel.torqueNm : std::abs(iq_) * kt;
    tel.speedRps = speed_rps_;
    tel.posTurns = pos_turns_;
    callbacks_.publishTelemetry(tel);

    if (tgt.durationMode == SpinDurationMode::Timed &&
        elapsed_sec_ >= std::max(0.5, tgt.durationSec)) {
      beginRampStop(u"定时时间到"_s);
    }
    return;
  }

  if (curPhase == SpinPhase::Stopping) {
    if (active_mode_ == SpinMode::OpenLoop) {
      finishStop();
      return;
    }
    const double stepDown = kStopRampRateAs * dtSec;
    iq_ref_ = 0.0;
    if (std::abs(iq_) <= stepDown) {
      iq_ = 0.0;
    } else {
      iq_ -= std::copysign(stepDown, iq_);
    }
    vq_ *= 0.65;
    speed_rps_ *= 0.78;
    if (std::abs(speed_rps_) < 0.05) speed_rps_ = 0.0;
    pos_turns_ += speed_rps_ * dtSec;
    if (simCurveRun) elapsed_sec_ += dtSec;

    SpinTelemetry tel;
    tel.timeSec = simCurveRun ? elapsed_sec_ : timeSec;
    tel.elapsedSec = elapsed_sec_;
    tel.axisState = u"stopping"_s;
    tel.pwmEnabled = true;
    tel.iqA = iq_;
    tel.iqRefA = 0.0;
    tel.vqV = vq_;
    tel.torqueNm = std::abs(iq_) * kt;
    tel.speedRps = speed_rps_;
    tel.speedRefRps = 0.0;
    tel.posTurns = pos_turns_;
    tel.busVoltageV = vbus;
    callbacks_.publishTelemetry(tel);

    if (iq_ == 0.0 && stop_clock_.elapsed() >= 450) {
      finishStop();
    }
  }
}

}  // namespace guide
