/** @file axis_controller_request.cpp
 *  @brief 实现轴控制器的启动准入、清障判据、参考曲线应用与请求分派冷路径。
 */

#include <algorithm>
#include <cmath>
#include <iterator>

#include "motor/axis_controller_internal.hpp"
#include "motor/position_filter.hpp"

namespace phasechord {

using axis_detail::Fresh;
using axis_detail::kInvSqrt3;
using axis_detail::kTwoPi;
using axis_detail::PhasePeak;

const char* AxisController::StartStateBlocker() const {
  if (status_.state == AxisState::kFault) {
    return "axis_fault";
  }
  if (!idle()) {
    return "axis_busy";
  }
  if (calibration_pending_) {
    return "calibration_pending";
  }
  return nullptr;
}

const char* AxisController::StartSampleBlocker(const G431_Snapshot& s,
                                               bool require_encoder) const {
  if (s.zero_active) {
    return "zero_in_progress";
  }
  if (!s.phase[0].current_valid || !s.phase[1].current_valid) {
    return !s.phase[0].zero_valid || !s.phase[1].zero_valid ? "current_zero"
                                                            : "current_sample";
  }
  if (require_encoder && !s.encoder_valid) {
    return "encoder_sample";
  }
  return nullptr;
}

const char* AxisController::BaseStartBlocker(const G431_Snapshot& s,
                                             bool open_loop) const {
  if (s.fault != G431_FAULT_NONE) {
    return "board_fault";
  }
  if (const char* blocker = StartStateBlocker()) {
    return blocker;
  }
  if (!configured_) {
    return "not_configured";
  }
  if (open_loop && SoftTravelEnabled()) {
    return "soft_travel";
  }
  if (!Fresh(s)) {
    return "sample_stale";
  }
  return StartSampleBlocker(s, !open_loop);
}

const char* AxisController::DriveBlocker(const G431_Snapshot& s,
                                         bool commutation,
                                         bool position) const {
  if (const char* blocker = BaseStartBlocker(s, false)) {
    return blocker;
  }
  if (!status_.position.valid) {
    return "position_estimate";
  }
  if (!(config_.bus_voltage_v > 0.0f)) {
    return "bus_voltage";
  }
  if (!(config_.current_limit_a > 0.0f)) {
    return "current_limit";
  }
  if (!(config_.trip_current_a > config_.current_limit_a)) {
    return "trip_current";
  }
  if (PhasePeak(s) >= config_.trip_current_a) {
    return "overcurrent";
  }
  if (commutation) {
    if (config_.pole_pairs == 0) {
      return "pole_pairs";
    }
    if (!(config_.phase_resistance_ohm > 0.0f)) {
      return "phase_resistance";
    }
    if (!(config_.phase_inductance_h > 0.0f)) {
      return "phase_inductance";
    }
    if (!config_.commutation_calibrated) {
      return "commutation";
    }
  }
  if (position) {
    if (!(config_.torque_constant_nm_per_a > 0.0f)) {
      return "torque_constant";
    }
    if (!(config_.torque_limit_nm > 0.0f)) {
      return "torque_limit";
    }
    if (!(config_.velocity_limit_turns_s > 0.0f)) {
      return "velocity_limit";
    }
    if (config_.outer_loop_mode == AxisConfig::kOuterLoopCascade) {
      if (!(config_.pll_filter_hz > 0.0f)) {
        return "pll_filter_hz";
      }
      if (!(config_.velocity_kp > 0.0f)) {
        return "velocity_kp";
      }
    } else if (!(config_.position_kp > 0.0f)) {
      return "position_kp";
    }
  }
  return nullptr;
}

const char* AxisController::CascadePositionBlocker() const {
  if (config_.outer_loop_mode != AxisConfig::kOuterLoopCascade) {
    return nullptr;
  }
  if (config_.cascade_position_kp <= 0.0f) {
    return "cascade_position_kp";
  }
  const float move_speed = config_.trajectory_velocity_turns_s;
  if (move_speed <= 0.0f || move_speed >= config_.velocity_limit_turns_s) {
    return "trajectory_velocity_turns_s";
  }
  return nullptr;
}

// 与原直接 PWM 请求共用前置条件，不附加 R/L、换相、位置估计或闭环参数要求。
const char* AxisController::PwmBlocker(const G431_Snapshot& s) const {
  if (!configured_) {
    return "not_configured";
  }
  if (const char* blocker = StartStateBlocker()) {
    return blocker;
  }
  if (SoftTravelEnabled()) {
    return "soft_travel";
  }
  if (!Fresh(s)) {
    return "sample_stale";
  }
  if (s.fault != G431_FAULT_NONE) {
    return "board_fault";
  }
  if (const char* blocker = StartSampleBlocker(s, true)) {
    return blocker;
  }
  if (!(config_.trip_current_a > 0.0f)) {
    return "trip_current";
  }
  return PhasePeak(s) >= config_.trip_current_a ? "overcurrent" : nullptr;
}

// 开环允许无编码器及 R/L/换相标定启动，仍须满足母线电压、过流阈值、A/B
// 电流与软行程关闭。
const char* AxisController::OpenLoopBlocker(const G431_Snapshot& s) const {
  if (const char* blocker = BaseStartBlocker(s, true)) {
    return blocker;
  }
  if (!(config_.bus_voltage_v > 0.0f)) {
    return "bus_voltage";
  }
  if (!(config_.trip_current_a > 0.0f)) {
    return "trip_current";
  }
  return PhasePeak(s) >= config_.trip_current_a ? "overcurrent" : nullptr;
}

PHASECHORD_COLD_CTRL
const char* AxisController::ReadyBlocker(const AxisRequest& request,
                                         const G431_Snapshot& s) const {
  if (request.kind == AxisRequestKind::kPwmTest) {
    return PwmBlocker(s);
  }
  if (request.kind == AxisRequestKind::kStartOpenLoop) {
    return OpenLoopBlocker(s);
  }
  if (request.kind == AxisRequestKind::kTone ||
      request.kind == AxisRequestKind::kAudioStart) {
#if PHASECHORD_AUDIO
    return ToneStateBlocker(s);
#else
    return "audio_disabled";
#endif
  }
  if (request.kind == AxisRequestKind::kCalibrate) {
    CalibrationSettings settings;
    return CalibrationBlocker(request.calibration, s, settings);
  }
  const bool position = request.kind == AxisRequestKind::kStartPosition;
  const bool impedance = request.kind == AxisRequestKind::kStartImpedance;
  if (!position && !impedance &&
      request.kind != AxisRequestKind::kStartCurrent) {
    return "unknown_action";
  }
  if (const char* blocker = DriveBlocker(s, true, position)) {
    return blocker;
  }
  if (impedance) {
    if (!(config_.torque_constant_nm_per_a > 0.0f)) {
      return "torque_constant";
    }
    if (!(config_.torque_limit_nm > 0.0f)) {
      return "torque_limit";
    }
    if (!(config_.velocity_limit_turns_s > 0.0f)) {
      return "velocity_limit";
    }
  }
  // 阻抗总是使用机械参考；其他闭环在启用软行程时才要求该参考。
  return (impedance || SoftTravelEnabled()) && !status_.position_reference_valid
             ? "position_reference"
             : nullptr;
}

#if defined(__arm__)
[[gnu::noinline]]
#endif
PHASECHORD_COLD_CTRL bool AxisController::ApplyReferenceCurve(
    const AxisRequest& r, const ReferenceCurveGenerator::Prepared& prepared,
    const char** blocker) {
  const auto& cfg = prepared.config;
  const bool cascade = config_.outer_loop_mode == AxisConfig::kOuterLoopCascade;
  const float v_pk = prepared.peak_velocity;
  if (cfg.mode == ReferenceCurveMode::kPosition) {
    if (const char* reason = CascadePositionBlocker()) {
      if (blocker) {
        *blocker = reason;
      }
      return false;
    }
    if (cascade) {
      if (config_.trajectory_velocity_turns_s > 0.0f &&
          !(v_pk < config_.trajectory_velocity_turns_s)) {
        if (blocker) {
          *blocker = "trajectory_velocity_turns_s";
        }
        return false;
      }
      if (config_.velocity_limit_turns_s > 0.0f &&
          !(v_pk < config_.velocity_limit_turns_s)) {
        if (blocker) {
          *blocker = "velocity_limit";
        }
        return false;
      }
    } else if (config_.velocity_limit_turns_s > 0.0f &&
               v_pk > config_.velocity_limit_turns_s) {
      if (blocker) {
        *blocker = "velocity_limit";
      }
      return false;
    }
    if (SoftTravelEnabled()) {
      if (!status_.position_reference_valid) {
        if (blocker) {
          *blocker = "position_reference";
        }
        return false;
      }
      const float cur = status_.referenced_position_turns;
      if (cur - cfg.amplitude < config_.soft_min_turns ||
          cur + cfg.amplitude > config_.soft_max_turns) {
        if (blocker) {
          *blocker = "soft_travel";
        }
        return false;
      }
    }
  } else {
    if (config_.velocity_limit_turns_s > 0.0f &&
        (cascade ? !(v_pk < config_.velocity_limit_turns_s)
                 : v_pk > config_.velocity_limit_turns_s)) {
      if (blocker) {
        *blocker = "velocity_limit";
      }
      return false;
    }
    if (SoftTravelEnabled()) {
      if (blocker) {
        *blocker = "soft_travel";
      }
      return false;
    }
  }
  InvalidateOuterJob();
  ref_curve_origin_ = MeasuredPosition();
  ref_curve_.ApplyPrepared(prepared);
  ref_curve_feedforward_ = r.ref_curve.feedforward;
  ref_curve_ff_scale_ = r.ref_curve.feedforward ? 1.0f : 0.0f;
  tracking_move_ = false;
  velocity_target_ = 0.0f;
  direct_velocity_ = cascade && cfg.mode == ReferenceCurveMode::kVelocity;
  target_ = goal_ = ref_curve_origin_;
  status_.reference_velocity_turns_s = 0.0f;
  status_.reference_acceleration_turns_s2 = 0.0f;
  following_position_elapsed_ = -1.0f;
  following_velocity_elapsed_ = -1.0f;
  return true;
}

PHASECHORD_COLD_CTRL
bool AxisController::CanClear(const G431_Snapshot& s,
                              bool ignore_board_fault) const {
  // 仅当输出关闭、板层无故障（预检时可忽略）且有新鲜有效电流采样时才能清故障；
  // 清除采样或过流故障前须确认电流换算已恢复，清除编码器故障前须确认编码器恢复。
  return status_.state == AxisState::kFault && !s.pwm_enabled && !s.pwm_armed &&
         (ignore_board_fault || s.fault == G431_FAULT_NONE) && Fresh(s) &&
         (status_.fault != AxisFault::kEncoder || s.encoder_valid) &&
         !s.zero_active && s.phase[0].raw_valid && s.phase[1].raw_valid &&
         ((status_.fault != AxisFault::kSample &&
           status_.fault != AxisFault::kOvercurrent) ||
          (s.phase[0].current_valid && s.phase[1].current_valid)) &&
         (config_.trip_current_a <= 0.0f ||
          PhasePeak(s) < config_.trip_current_a);
}

PHASECHORD_COLD_CTRL
bool AxisController::Request(const AxisRequest& r, const G431_Snapshot& s,
                             const char** blocker) {
  switch (r.kind) {
    case AxisRequestKind::kEmergencyStop:
      // 急停跳过斜坡与启动条件检查。
      Trip(AxisFault::kEmergencyStop, s);
      return true;
    case AxisRequestKind::kClear:
      if (!CanClear(s, false)) {
        return false;
      }
      status_.fault = AxisFault::kNone;
      status_.state = AxisState::kIdle;
      ResetDrive();
      return true;
    case AxisRequestKind::kHeartbeat:
      if (status_.state == AxisState::kImpedance) {
        return false;
      }
      // 心跳只刷新远程时限；本地模式下忽略。
      if (remote_) {
        last_command_tick_ = s.current_tick;
      }
      return true;
    case AxisRequestKind::kStop:
      if (status_.state == AxisState::kFault) {
        return false;
      }
      if (status_.state == AxisState::kStopping) {
        return true;
      }
      if (status_.state == AxisState::kCurrent ||
          status_.state == AxisState::kPosition ||
          status_.state == AxisState::kImpedance) {
        // 由电流环执行停机，斜坡从已限幅的 Iq 目标起步。
        InvalidateOuterJob();
        iq_target_ = status_.current.iq_target_a;
        servo_.SetMode(ServoMode::kCurrent);
        status_.state = AxisState::kStopping;
        remote_ = false;
#if PHASECHORD_AUDIO
        tone_.Reset();
        audio_.Reset();
#endif
        status_.tone_active = false;
        status_.audio_active = false;
        ref_curve_.Reset();
        ref_curve_feedforward_ = true;
        ref_curve_ff_scale_ = 1.0f;
      } else {
        // 校准中停机立即取消校准并记录失败原因。
        if (status_.state == AxisState::kCalibration) {
          calibration_.Cancel();
          status_.calibration_failure = calibration_.failure();
        }
        status_.state = AxisState::kIdle;
        ResetDrive();
      }
      return true;
    case AxisRequestKind::kStartCurrent:
    case AxisRequestKind::kStartPosition:
    case AxisRequestKind::kStartImpedance: {
      if (const char* reason = ReadyBlocker(r, s)) {
        if (blocker) {
          *blocker = reason;
        }
        return false;
      }
      const float preset_torque_nm = feedforward_torque_nm_;
      // 恢复配置时准备的伺服与全局限值，位置目标从实测位置起步，避免使能时突然移动。
      ResetDrive();
      RestoreStartupServo();
      // 预置的力矩前馈须保留到首个外环拍，避免带重力负载启动时下坠。
      // 电流和阻抗模式不读此值，退出时由 ResetDrive 清除。
      feedforward_torque_nm_ = preset_torque_nm;
      status_.state =
          r.kind == AxisRequestKind::kStartCurrent    ? AxisState::kCurrent
          : r.kind == AxisRequestKind::kStartPosition ? AxisState::kPosition
                                                      : AxisState::kImpedance;
      servo_.SetMode(status_.state == AxisState::kCurrent ? ServoMode::kCurrent
                     : status_.state == AxisState::kPosition
                         ? ServoMode::kPosition
                         : ServoMode::kImpedance);
      // 只整定了速度环时，以零速启动，等待定速给定。
      direct_velocity_ =
          status_.state == AxisState::kPosition && CascadePositionBlocker();
      goal_ = target_ = MeasuredPosition();
      if (status_.state == AxisState::kImpedance)
        impedance_target_.position_rad =
            status_.referenced_position_turns * kTwoPi;
      status_.following_position_error_turns =
          status_.following_velocity_error_turns_s = 0.0f;
      remote_ = status_.state == AxisState::kImpedance || r.remote;
      last_command_tick_ = s.current_tick;
      return true;
    }
    case AxisRequestKind::kImpedanceTarget: {
      const auto& target = r.impedance;
      if (status_.state != AxisState::kImpedance) {
        if (blocker) {
          *blocker = "impedance_state";
        }
        return false;
      }
      if (!std::isfinite(target.position_rad) ||
          !std::isfinite(target.velocity_rad_s) ||
          !std::isfinite(target.stiffness_nm_per_rad) ||
          target.stiffness_nm_per_rad < 0.0f ||
          !std::isfinite(target.damping_nm_s_per_rad) ||
          target.damping_nm_s_per_rad < 0.0f ||
          !std::isfinite(target.feedforward_torque_nm)) {
        if (blocker) {
          *blocker = "impedance_parameter";
        }
        return false;
      }
      if (std::abs(target.velocity_rad_s) >
          config_.velocity_limit_turns_s * kTwoPi) {
        if (blocker) {
          *blocker = "velocity_limit";
        }
        return false;
      }
      if (std::abs(target.feedforward_torque_nm) > config_.torque_limit_nm) {
        if (blocker) {
          *blocker = "torque_limit";
        }
        return false;
      }
      if (SoftTravelEnabled() &&
          (target.position_rad < config_.soft_min_turns * kTwoPi ||
           target.position_rad > config_.soft_max_turns * kTwoPi)) {
        if (blocker) {
          *blocker = "soft_travel";
        }
        return false;
      }
      InvalidateOuterJob();
      impedance_target_ = target;
      status_.reference_velocity_turns_s = target.velocity_rad_s / kTwoPi;
      break;
    }
    case AxisRequestKind::kStartOpenLoop:
      if (const char* reason = OpenLoopBlocker(s)) {
        if (blocker) {
          *blocker = reason;
        }
        return false;
      }
      ResetDrive();
      status_.state = AxisState::kOpenLoop;
      remote_ = r.remote;
      last_command_tick_ = s.current_tick;
      return true;
    case AxisRequestKind::kOpenLoopTarget: {
      if (status_.state != AxisState::kOpenLoop || !std::isfinite(r.value) ||
          !std::isfinite(r.elec_hz)) {
        return false;
      }
      const float available =
          (1.0f - 2.0f * config_.min_duty) * kInvSqrt3 * config_.bus_voltage_v;
      if (!(std::abs(r.value) <= available) ||
          !(std::abs(r.elec_hz) <= 1000.0f)) {
        return false;
      }
      if (r.value != open_loop_voltage_v_ || r.elec_hz != open_loop_elec_hz_) {
        open_loop_iq_sum_ = open_loop_iq_window_s_ = 0.0f;
        open_loop_iq_count_ = 0;
        open_loop_iq_ready_ = false;
      }
      open_loop_voltage_v_ = r.value;
      open_loop_elec_hz_ = r.elec_hz;
      break;
    }
    case AxisRequestKind::kCurrentTarget:
      if (status_.state != AxisState::kCurrent || !std::isfinite(r.value) ||
          std::abs(r.value) > config_.current_limit_a) {
        return false;
      }
      iq_command_ = r.value;
      break;
    case AxisRequestKind::kMove: {
      if (status_.state != AxisState::kPosition || !std::isfinite(r.value) ||
          std::abs(r.value) > 1000.0f) {
        return false;
      }
      if (const char* reason = CascadePositionBlocker()) {
        if (blocker) {
          *blocker = reason;
        }
        return false;
      }
      InvalidateOuterJob();
      ref_curve_.Reset();
      ref_curve_feedforward_ = true;
      ref_curve_ff_scale_ = 1.0f;
      // move 相对实测位置。轴在软行程内时将目标限制在边界内。
      // 轴已越界时将向外的位移指令钳为零，目标仍可能在界外。
      float delta = r.value;
      if (SoftTravelEnabled()) {
        const float current = status_.referenced_position_turns;
        delta =
            std::clamp(delta, std::min(0.0f, config_.soft_min_turns - current),
                       std::max(0.0f, config_.soft_max_turns - current));
      }
      goal_ = MeasuredPosition();
      if (direct_velocity_) {
        // 定速期间没有位置参考。切回位移时从实测位置接轨，保留已规划的速度。
        target_ = goal_;
        direct_velocity_ = false;
        following_position_elapsed_ = -1.0f;
      }
      goal_.Advance(delta);
      // 有轨迹或二阶位置输入滤波时由 UpdateReference 逐步逼近
      // goal_，否则直接跳到目标。
      tracking_move_ = true;
      if (!TrajectoryEnabled() && !PositionFilterEnabled()) {
        target_ = goal_;
      }
      velocity_target_ = 0.0f;
      break;
    }
    case AxisRequestKind::kVelocity: {
      // 单外环仍推进位置参考。串联定速只更新进入速度 PI 的斜坡。
      if (status_.state != AxisState::kPosition || !std::isfinite(r.value)) {
        return false;
      }
      const bool cascade =
          config_.outer_loop_mode == AxisConfig::kOuterLoopCascade;
      const float speed = std::abs(r.value);
      if (speed > config_.velocity_limit_turns_s ||
          (cascade && speed == config_.velocity_limit_turns_s)) {
        if (blocker) {
          *blocker = "velocity_limit";
        }
        return false;
      }
      InvalidateOuterJob();
      ref_curve_.Reset();
      ref_curve_feedforward_ = true;
      ref_curve_ff_scale_ = 1.0f;
      tracking_move_ = false;
      if (cascade && !direct_velocity_) {
        // 从速度 PI 上一拍的实际给定接续斜坡，包含退出前的位置修正。
        status_.reference_velocity_turns_s =
            servo_.outer_velocity_target_turns_s();
        direct_velocity_ = true;
        following_position_elapsed_ = -1.0f;
      }
      velocity_target_ = r.value;
      break;
    }
    case AxisRequestKind::kFeedforwardTorque:
      // 未消费的校准结果写回时会重新 Configure 并清掉预置值，因此期间也拒绝。
      if ((status_.state != AxisState::kPosition && StartStateBlocker()) ||
          !std::isfinite(r.value) ||
          std::abs(r.value) > config_.torque_limit_nm) {
        return false;
      }
      feedforward_torque_nm_ = r.value;
      break;
    case AxisRequestKind::kSetPositionReference:
      // 把当前位置登记为机械坐标 r.value；仅在空闲、关桥且位置有效时允许。
      if (!idle() || calibration_pending_ || !Fresh(s) ||
          s.fault != G431_FAULT_NONE || !s.encoder_valid ||
          !status_.position.valid || s.pwm_enabled || s.pwm_armed ||
          s.zero_active || !std::isfinite(r.value) ||
          std::abs(r.value) > 1000.0f) {
        return false;
      }
      position_reference_ = MeasuredPosition();
      position_reference_value_ = status_.referenced_position_turns = r.value;
      status_.position_reference_valid = true;
      return true;
    case AxisRequestKind::kPwmTest:
      // 直接 PWM
      // 使用已装载配置的过流和占空比限制，须轴空闲、采样有效且软行程关闭。
      if (!std::isfinite(r.value) || PwmBlocker(s) || r.duration_ms == 0 ||
          r.duration_ms > 10000) {
        return false;
      }
      for (unsigned i = 0; i < 3; ++i) {
        if (!std::isfinite(r.duty[i]) || r.duty[i] < config_.min_duty ||
            r.duty[i] > 1.0f - config_.min_duty) {
          return false;
        }
      }
      std::copy(std::begin(r.duty), std::end(r.duty), test_duty_);
      test_duration_ticks_ = r.duration_ms * (G431_TIM2_HZ / 1000U);
      test_start_tick_ = s.current_tick;
      // PWM 测试到期直接回空闲，不经 ResetDrive，预置力矩须在此清除。
      feedforward_torque_nm_ = 0.0f;
      status_.state = AxisState::kPwmTest;
      return true;
    case AxisRequestKind::kCalibrate:
      return StartCalibration(r.calibration, s, r.prepared_calibration,
                              blocker);
#if PHASECHORD_AUDIO
    case AxisRequestKind::kTone:
      return StartTone(r, s, blocker);
    case AxisRequestKind::kToneStop:
      tone_.Stop();
      status_.tone_active = tone_.active();
      // 空闲发声尚未真正开桥或通道本就未起音时直接退回空闲，避免停音反而触发一次开桥。
      if (status_.state == AxisState::kTone &&
          ((!status_.tone_active && !status_.audio_active) || !s.pwm_enabled)) {
        audio_.Reset();
        status_.audio_active = false;
        status_.state = AxisState::kIdle;
        ResetDrive();
      }
      return true;
    case AxisRequestKind::kAudioStart:
      return StartAudio(r, s, blocker);
    case AxisRequestKind::kAudioStop:
      audio_.Stop();
      status_.audio_active = audio_.active();
      if (status_.state == AxisState::kTone &&
          ((!status_.tone_active && !status_.audio_active) || !s.pwm_enabled)) {
        tone_.Reset();
        status_.tone_active = false;
        status_.state = AxisState::kIdle;
        ResetDrive();
      }
      return true;
#else
    case AxisRequestKind::kTone:
    case AxisRequestKind::kToneStop:
    case AxisRequestKind::kAudioStart:
    case AxisRequestKind::kAudioStop:
      if (blocker) {
        *blocker = "audio_disabled";
      }
      return false;
#endif
    case AxisRequestKind::kReferenceCurve: {
      if (status_.state != AxisState::kPosition) {
        if (blocker) {
          *blocker = "position_state";
        }
        return false;
      }
      if (r.ref_curve.prepared != nullptr && r.ref_curve.prepared->valid) {
        if (!ApplyReferenceCurve(r, *r.ref_curve.prepared, blocker)) {
          return false;
        }
        break;
      }
      ReferenceCurveGenerator::Prepared local_prepared{};
      if (const char* reason = ReferenceCurveGenerator::Prepare(
              r.ref_curve.config, local_prepared)) {
        if (blocker) {
          *blocker = reason;
        }
        return false;
      }
      if (!ApplyReferenceCurve(r, local_prepared, blocker)) {
        return false;
      }
      break;
    }
    case AxisRequestKind::kReferenceFeedforward:
      if (status_.state != AxisState::kPosition || !ref_curve_.active()) {
        if (blocker) {
          *blocker = "ref_inactive";
        }
        return false;
      }
      ref_curve_feedforward_ = r.ref_curve.feedforward;
      break;
    case AxisRequestKind::kReferenceStop:
      if (status_.state != AxisState::kPosition) {
        if (blocker) {
          *blocker = "position_state";
        }
        return false;
      }
      InvalidateOuterJob();
      ref_curve_.Reset();
      ref_curve_feedforward_ = true;
      ref_curve_ff_scale_ = 1.0f;
      velocity_target_ = 0.0f;
      direct_velocity_ = CascadePositionBlocker() != nullptr;
      target_ = MeasuredPosition();
      status_.reference_acceleration_turns_s2 = 0.0f;
      if (TrajectoryEnabled()) {
        // 已配置轨迹加速度时从当前实测速度平滑减速到零，避免高速退出曲线时硬归零冲击。
        const float v0 = std::clamp(status_.position.velocity_turns_s,
                                    -config_.velocity_limit_turns_s,
                                    config_.velocity_limit_turns_s);
        status_.reference_velocity_turns_s = v0;
        if (!direct_velocity_) {
          float delta = (v0 * std::abs(v0)) / (2.0f * TrajectoryDecel());
          if (SoftTravelEnabled()) {
            const float current = status_.referenced_position_turns;
            delta = std::clamp(
                delta, std::min(0.0f, config_.soft_min_turns - current),
                std::max(0.0f, config_.soft_max_turns - current));
          }
          goal_ = target_;
          goal_.Advance(delta);
          tracking_move_ = true;
        } else {
          goal_ = target_;
          tracking_move_ = false;
        }
      } else if (config_.position_filter_hz > 0.0f && !direct_velocity_) {
        const float v0 = std::clamp(status_.position.velocity_turns_s,
                                    -config_.velocity_limit_turns_s,
                                    config_.velocity_limit_turns_s);
        status_.reference_velocity_turns_s = v0;
        float delta =
            v0 / (PositionInputFilter::kTwoPi * config_.position_filter_hz);
        if (SoftTravelEnabled()) {
          const float current = status_.referenced_position_turns;
          delta = std::clamp(delta,
                             std::min(0.0f, config_.soft_min_turns - current),
                             std::max(0.0f, config_.soft_max_turns - current));
        }
        goal_ = target_;
        goal_.Advance(delta);
        tracking_move_ = true;
      } else {
        goal_ = target_;
        tracking_move_ = false;
        status_.reference_velocity_turns_s = 0.0f;
      }
      break;
  }
  // 接受新的电流、运动或前馈设定时刷新远程命令时限。
  last_command_tick_ = s.current_tick;
  return true;
}

}  // namespace phasechord
