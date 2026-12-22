/** @file axis_controller.cpp
 *  @brief 实现轴运行状态机、保护检查与伺服动作调度。
 */

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

#include "board/control_profile.h"
#include "motor/axis_controller_internal.hpp"
#include "motor/position_filter.hpp"

namespace phasechord {
using axis_detail::Fresh;
using axis_detail::kInvSqrt3;
using axis_detail::kTwoPi;
using axis_detail::PhasePeak;
using axis_detail::UsesServoCalibration;

namespace {
constexpr float kSqrt3Over2 = 0.8660254038f;
ServoConfig ServoSettings(const AxisConfig& c) {
  ServoConfig result;
  result.d_gains = result.q_gains = ServoCurrentGains::FromBandwidthHz(
    c.phase_resistance_ohm, c.phase_inductance_h, c.current_bandwidth_hz);
  result.max_current_a = c.current_limit_a;
  result.min_duty = c.min_duty;
  result.torque_constant_nm_per_a = c.torque_constant_nm_per_a;
  result.max_torque_nm = c.torque_limit_nm;
  result.position_kp = c.position_kp;
  result.position_ki = c.position_ki;
  result.position_kd = c.position_kd;
  result.position_integral_limit_nm = c.position_integral_limit_nm;
  result.deadtime_comp_v = c.deadtime_comp_v;
  result.deadtime_blend_a = c.deadtime_blend_a;
  result.phase_resistance_ohm = c.phase_resistance_ohm;
  result.phase_inductance_h = c.phase_inductance_h;
  // Ke = 2 Kt / (3 × 极对数)，即每电角 rad/s 的相电压峰值系数。
  result.back_emf_v_per_rad_s = c.pole_pairs > 0 ?
    (2.0f / 3.0f) * c.torque_constant_nm_per_a / c.pole_pairs : 0.0f;
  result.enable_resistance_feedforward = c.resistance_feedforward_enabled;
  result.enable_inductance_feedforward = c.inductance_feedforward_enabled;
  result.enable_back_emf_feedforward = c.back_emf_feedforward_enabled;
  result.inertia_kg_m2 = c.inertia_kg_m2;
  result.friction_positive_nm = c.friction_positive_nm;
  result.friction_negative_nm = c.friction_negative_nm;
  result.friction_blend_turns_s = c.friction_blend_turns_s;
  result.viscous_nm_s_per_turn = c.viscous_nm_s_per_turn;
  result.use_cascade = c.outer_loop_mode == AxisConfig::kOuterLoopCascade;
  result.cascade_position_kp = c.cascade_position_kp;
  result.velocity_kp = c.velocity_kp;
  result.velocity_ki = c.velocity_ki;
  result.velocity_integral_limit_nm = c.velocity_integral_limit_nm;
  return result;
}
// 按独立加/减速度约束单拍速度变化：远离零用 accel，趋近零用 decel；
// 单拍跨零时先按 decel 消耗归零时间，余下时间按 accel 反向加速。
float StepBoundedVelocity(float previous, float requested, float accel,
                          float decel, float dt) {
  const float max_acc = accel * dt;
  const float max_dec = decel * dt;
  if (previous > 0.0f) {
    if (requested >= previous) {
      return std::min(requested, previous + max_acc);
    }
    if (requested >= 0.0f || previous >= max_dec) {
      return std::max(requested, previous - max_dec);
    }
    return std::max(requested, -accel * (dt - previous / decel));
  }
  if (previous < 0.0f) {
    if (requested <= previous) {
      return std::max(requested, previous - max_acc);
    }
    if (requested <= 0.0f || -previous >= max_dec) {
      return std::min(requested, previous + max_dec);
    }
    return std::min(requested, accel * (dt + previous / decel));
  }
  return std::clamp(requested, -max_acc, max_acc);
}
}  // namespace

const char* AxisStateName(AxisState state) {
  switch (state) {
    case AxisState::kIdle:
      return "idle";
    case AxisState::kPwmTest:
      return "pwm_test";
    case AxisState::kCurrent:
      return "current";
    case AxisState::kPosition:
      return "position";
    case AxisState::kCalibration:
      return "calibration";
    case AxisState::kStopping:
      return "stopping";
    case AxisState::kFault:
      return "fault";
    case AxisState::kOpenLoop:
      return "open_loop";
    case AxisState::kImpedance:
      return "impedance";
    case AxisState::kTone:
      return "tone";
  }
  return "unknown";
}

PHASECHORD_COLD_CTRL
bool AxisController::Configure(const AxisConfig& config) {
  if (!idle() || !ConfigValid(config)) { return false; }
  config_ = config;
  angle_delay_ticks_ = static_cast<std::uint32_t>(config.angle_delay_us * (G431_TIM2_HZ / 1000000.0f));
  PositionEstimatorConfig p;
  p.tick_hz = G431_TIM2_HZ;
  p.pll_filter_hz = config.pll_filter_hz;
  p.direction = static_cast<int8_t>(config.direction);
  p.pole_pairs = static_cast<uint16_t>(config.pole_pairs);
  p.electrical_offset_rad = config.electrical_offset_rad;
  if (config.encoder_correction_enabled) {
    std::copy(std::begin(config.encoder_correction), std::end(config.encoder_correction),
              p.correction_table.begin());
    p.correction_scale_turns = config.encoder_correction_scale_turns;
  }
  configured_ = estimator_.configure(p);
  cogging_amps_per_count_ = config.cogging_scale_a / 32767.0f;
  startup_servo_ = Servo(ServoSettings(config));
  servo_ = startup_servo_;
  servo_config_dirty_ = false;
  status_.position = {};
  status_.position_reference_valid = false;
  status_.referenced_position_turns = 0.0f;
  // 切换配置后作废旧配置下尚未消费的标定结果，避免跨配置错写。
  calibration_pending_ = false;
  ResetDrive();
  return configured_;
}

PHASECHORD_COLD_CTRL
bool AxisController::UpdateMechanics(const AxisConfig& config) {
  if (!idle()) {
    return false;
  }
  config_.inertia_kg_m2 = config.inertia_kg_m2;
  config_.friction_positive_nm = config.friction_positive_nm;
  config_.friction_negative_nm = config.friction_negative_nm;
  config_.friction_blend_turns_s = config.friction_blend_turns_s;
  config_.viscous_nm_s_per_turn = config.viscous_nm_s_per_turn;
  startup_servo_ = Servo(ServoSettings(config_));
  // 运行中的伺服留到下次启动时由 RestoreStartupServo 整块替换。
  servo_config_dirty_ = true;
  return true;
}

PHASECHORD_COLD_CTRL
void AxisController::ResetDrive() {
  InvalidateOuterJob();
  servo_.SetMode(ServoMode::kDisabled);
  servo_.Reset();
  iq_target_ = iq_command_ = velocity_target_ = outer_elapsed_ = outer_phase_ =
      0.0f;
  feedforward_torque_nm_ = 0.0f;
  impedance_target_ = {};
  following_position_elapsed_ = following_velocity_elapsed_ = -1.0f;
  tracking_move_ = false;
  direct_velocity_ = false;
  status_.reference_velocity_turns_s = status_.reference_acceleration_turns_s2 = 0.0f;
  last_alpha_v_ = previous_alpha_v_ = 0.0f;
  calibration_cogging_iq_ = 0.0f;
  open_loop_voltage_v_ = open_loop_elec_hz_ = open_loop_angle_rad_ = 0.0f;
  open_loop_iq_sum_ = open_loop_iq_window_s_ = 0.0f;
  open_loop_iq_count_ = 0;
  open_loop_iq_ready_ = false;
  remote_ = false;
  status_.current = {};
#if PHASECHORD_AUDIO
  tone_.Reset();
  audio_.Reset();
  audio_min_hz_ = 150.0f;
#endif
  status_.tone_active = false;
  status_.audio_active = false;
  ref_curve_.Reset();
  ref_curve_origin_ = {};
  ref_curve_feedforward_ = true;
  ref_curve_ff_scale_ = 1.0f;
}

void AxisController::RestoreStartupServo() {
  if (servo_config_dirty_) {
    servo_ = startup_servo_;
    servo_config_dirty_ = false;
    return;
  }
  servo_.RestoreCurrentLimits();
}

void AxisController::Position::Advance(float turns) {
  // 累计小于分数圈 float 间隔的增量，避免慢速时被舍入吞掉。
  const float step = turns + roundoff;
  const float value = fraction + step;
  roundoff = step - (value - fraction);
  // 常规小步大多停留在 [0, 1) 或只跨一圈，绕过 Flash 中的 floorf 与
  // float->int64。
  if (value >= 0.0f && value < 1.0f) {
    // 与 value - floor(value) 一致地消除负零，且不读写 64 位整圈数。
    fraction = value + 0.0f;
    return;
  }
  if (value >= 1.0f && value < 2.0f) {
    ++whole;
    fraction = value - 1.0f;
    return;
  }
  if (value < 0.0f && value >= -1.0f) {
    --whole;
    fraction = value + 1.0f;
    // 极小负值加 1 可能舍入为 1.0，保留原实现向 roundoff 补偿的负余量。
    roundoff += value - (fraction - 1.0f);
    return;
  }
  const float integer = std::floor(value);
  whole += static_cast<int64_t>(integer);
  fraction = value - integer;
  roundoff += value - (fraction + integer);
}
namespace {
#if defined(__arm__)
// 超过 32 位整圈差才走 64 位转浮点，阻止 LLVM 投机调用 Flash 中的
// __aeabi_ul2f。
__attribute__((noinline))
#endif
float Int64ToFloatCold(std::int64_t delta) {
  return static_cast<float>(delta);
}
}  // namespace

// 返回 this - other，单位为圈；整圈部分先做整数差，避免大位置处的 float
// 精度损失。
float AxisController::Position::Difference(const Position& other) const {
  const auto delta = whole - other.whole;
  const float whole_turns =
      static_cast<std::int64_t>(static_cast<std::int32_t>(delta)) == delta
          ? static_cast<float>(static_cast<std::int32_t>(delta))
          : Int64ToFloatCold(delta);
  return whole_turns + (fraction - other.fraction);
}
// 把估计器结果转成用于轨迹运算的 Position；调用前需确认 position.valid。
AxisController::Position AxisController::MeasuredPosition() const {
  return {status_.position.whole_turns, status_.position.fractional_turns};
}
// 软行程区间有效时才启用；0/0 关闭。
bool AxisController::SoftTravelEnabled() const {
  return config_.soft_min_turns < config_.soft_max_turns;
}
// 位移轨迹还需移动限速；定速指令本身给出目标速度。
bool AxisController::TrajectoryEnabled() const {
  return config_.trajectory_accel_turns_s2 > 0.0f &&
         (!tracking_move_ || config_.trajectory_velocity_turns_s > 0.0f);
}

// 未单独配置减速度时沿用轨迹加速度，保证旧配置升级行为不变。
float AxisController::TrajectoryDecel() const {
  return config_.trajectory_decel_turns_s2 > 0.0f
             ? config_.trajectory_decel_turns_s2
             : config_.trajectory_accel_turns_s2;
}

// move 位置跟踪启用正带宽二阶滤波时优先按二阶参考滤波推进；velocity 与
// ref stop 仍沿用轨迹加速度。
bool AxisController::PositionFilterEnabled() const {
  return tracking_move_ && !direct_velocity_ &&
         config_.position_filter_hz > 0.0f;
}

// 保持独立栈帧，避免 4.5 KB 规划逻辑内联进 StepPositionOuter 或
// ComputeScheduledOuter。
#if defined(__arm__)
__attribute__((noinline, minsize))
#endif
AxisController::ReferenceStepOutput AxisController::ComputeReferenceStep(
    const OuterLoopJob& job) const {
  ReferenceStepOutput out{};
  out.target = job.target;
  out.ref_curve_state = job.ref_curve_state;
  const float dt = job.outer_dt;
  if (job.ref_curve_active) {
    const float previous_velocity = job.previous_reference_velocity;
    const auto point = ReferenceCurveGenerator::EvaluateStep(
        dt, job.ref_curve_config, job.ref_curve_derived, out.ref_curve_state);
    if (job.ref_curve_config.mode == ReferenceCurveMode::kPosition) {
      out.target = job.ref_curve_origin;
      out.target.Advance(point.position_turns);
    } else if (!job.direct_velocity) {
      out.target.Advance(0.5f * (previous_velocity + point.velocity_turns_s) *
                         dt);
    }
    out.velocity_turns_s = point.velocity_turns_s;
    out.acceleration_turns_s2 = point.acceleration_turns_s2;
    return out;
  }
  const bool position_filter = job.tracking_move && !job.direct_velocity &&
                               config_.position_filter_hz > 0.0f;
  if (position_filter) {
    const auto filtered = PositionInputFilter::Step(
        job.goal.Difference(job.target), job.previous_reference_velocity,
        config_.position_filter_hz, dt, config_.trajectory_velocity_turns_s);
    out.target.Advance(filtered.delta_turns);
    out.velocity_turns_s = filtered.velocity_turns_s;
    out.acceleration_turns_s2 = filtered.acceleration_turns_s2;
    return out;
  }
  float requested_velocity = job.velocity_target;
  const bool trajectory =
      config_.trajectory_accel_turns_s2 > 0.0f &&
      (!job.tracking_move || config_.trajectory_velocity_turns_s > 0.0f);
  const float accel = trajectory ? config_.trajectory_accel_turns_s2 : 0.0f;
  const float decel = accel > 0.0f ? TrajectoryDecel() : 0.0f;
  const float previous_velocity = job.previous_reference_velocity;
  float remaining = job.goal.Difference(job.target);
  bool finite_goal = job.tracking_move;
  if (SoftTravelEnabled() && !finite_goal && requested_velocity != 0.0f) {
    // velocity 模式没有终点：把同方向的软限位当作刹车目标。
    const float edge = requested_velocity > 0.0f ? config_.soft_max_turns
                                                 : config_.soft_min_turns;
    remaining = job.direct_velocity
                    ? edge - job.referenced_position_turns
                    : edge - job.position_reference_value -
                          job.target.Difference(job.position_reference);
    if (remaining * requested_velocity <= 0.0f) {
      remaining = 0.0f;
    }
    finite_goal = true;
  }
  if (accel > 0.0f && finite_goal) {
    if (remaining == 0.0f) {
      requested_velocity = 0.0f;
    } else {
      const float speed = job.tracking_move
                              ? config_.trajectory_velocity_turns_s
                              : std::abs(requested_velocity);
      // 预留下一拍位移与刹车距离；radicand 由 v² = 2ds 反解可用速度。
      const float signed_previous =
          remaining < 0.0f ? -previous_velocity : previous_velocity;
      const float half_step = 0.5f * decel * dt;
      const float radicand = half_step * half_step +
                             2.0f * decel * std::abs(remaining) -
                             decel * dt * signed_previous;
      const float braking_speed =
          std::max(0.0f, std::sqrt(std::max(0.0f, radicand)) - half_step);
      requested_velocity =
          std::copysign(std::min(speed, braking_speed), remaining);
    }
  }
  float next_velocity = requested_velocity;
  float delta = next_velocity * dt;
  if (accel > 0.0f) {
    // 按独立加/减速度限制每拍速度增量，再对单调段梯形积分、跨零段分两段积分。
    next_velocity = StepBoundedVelocity(previous_velocity, requested_velocity,
                                        accel, decel, dt);
    if ((previous_velocity > 0.0f && next_velocity < 0.0f) ||
        (previous_velocity < 0.0f && next_velocity > 0.0f)) {
      // 跨零拍按前段 decel 归零、后段 accel 反向加速计算精确位移。
      const float t_dec = std::abs(previous_velocity) / decel;
      const float t_rem = std::max(0.0f, dt - t_dec);
      const float t_acc = std::min(t_rem, std::abs(next_velocity) / accel);
      delta = 0.5f * previous_velocity * t_dec +
              next_velocity * (t_rem - 0.5f * t_acc);
    } else {
      delta = 0.5f * (previous_velocity + next_velocity) * dt;
    }
    const float snap_min = 0.5f * std::min(accel, decel) * dt * dt;
    const float snap_limit =
        (previous_velocity * remaining >= 0.0f)
            ? std::max(snap_min, 0.5f * std::abs(previous_velocity) * dt)
            : snap_min;
    if (finite_goal && std::abs(previous_velocity) <= decel * dt &&
        std::abs(remaining) <= snap_limit) {
      // 低速且足够接近目标时直接对齐，并把规划速度置零，避免来回修正。
      delta = remaining;
      next_velocity = 0.0f;
    }
  } else if (finite_goal && std::abs(delta) >= std::abs(remaining)) {
    // 无加速度约束时，步长足以覆盖剩余量就直接吸附到目标。
    delta = remaining;
    next_velocity = 0.0f;
  }
  if (!job.direct_velocity) {
    out.target.Advance(delta);
  }
  out.velocity_turns_s = next_velocity;
  out.acceleration_turns_s2 =
      accel > 0.0f ? (next_velocity - previous_velocity) / dt : 0.0f;
  return out;
}

#if defined(__arm__)
__attribute__((noinline))
#endif
PHASECHORD_COLD_CTRL void AxisController::UpdateReference(float dt) {
  OuterLoopJob job{};
  job.outer_dt = dt;
  job.direct_velocity = direct_velocity_;
  job.tracking_move = tracking_move_;
  job.ref_curve_active = ref_curve_.active();
  job.velocity_target = velocity_target_;
  job.previous_reference_velocity = status_.reference_velocity_turns_s;
  job.referenced_position_turns = status_.referenced_position_turns;
  job.position_reference_value = position_reference_value_;
  job.target = target_;
  job.goal = goal_;
  job.position_reference = position_reference_;
  if (job.ref_curve_active) {
    job.ref_curve_origin = ref_curve_origin_;
    job.ref_curve_config = ref_curve_.config();
    job.ref_curve_derived = ref_curve_.derived();
    job.ref_curve_state = ref_curve_.CaptureState();
  }
  const auto out = ComputeReferenceStep(job);
  if (job.ref_curve_active) {
    ref_curve_.CommitState(out.ref_curve_state);
  }
  target_ = out.target;
  status_.reference_velocity_turns_s = out.velocity_turns_s;
  status_.reference_acceleration_turns_s2 = out.acceleration_turns_s2;
}

void AxisController::UpdateFollowingTelemetry() {
  constexpr float kInvTwoPi = 1.0f / kTwoPi;
  status_.following_position_error_turns =
      status_.state == AxisState::kImpedance
          ? status_.referenced_position_turns -
                impedance_target_.position_rad * kInvTwoPi
      : direct_velocity_ ? 0.0f
                         : MeasuredPosition().Difference(target_);
  status_.following_velocity_error_turns_s =
      status_.position.velocity_turns_s - status_.reference_velocity_turns_s;
}

#if defined(__arm__)
__attribute__((noinline))
#endif
PHASECHORD_COLD_CTRL bool AxisController::FollowingError(float dt) {
  // 跟随误差取实测减规划；门限为零时跳过该项，following_timeout_ms
  // 为零时整体关闭。
  UpdateFollowingTelemetry();
  if (config_.following_timeout_ms == 0) { return false; }
  const bool position_exceeded = config_.following_position_turns > 0.0f &&
    std::abs(status_.following_position_error_turns) > config_.following_position_turns;
  const bool velocity_exceeded = config_.following_velocity_turns_s > 0.0f &&
    std::abs(status_.following_velocity_error_turns_s) > config_.following_velocity_turns_s;
  const float timeout = config_.following_timeout_ms * 0.001f;
  const auto timed_out = [dt, timeout](bool exceeded, float& elapsed) {
    if (!exceeded) {
      elapsed = -1.0f;
      return false;
    }
    elapsed = elapsed < 0.0f ? 0.0f : elapsed + dt;
    return elapsed >= timeout;
  };
  if (status_.state == AxisState::kImpedance ||
      config_.outer_loop_mode == AxisConfig::kOuterLoopCombined) {
    return timed_out(position_exceeded || velocity_exceeded,
                     following_position_elapsed_);
  }
  // 串联模式换指令时只有位置跟随可能退出，速度越限须连续计时。
  const bool position_timeout =
      timed_out(position_exceeded, following_position_elapsed_);
  const bool velocity_timeout =
      timed_out(velocity_exceeded, following_velocity_elapsed_);
  return position_timeout || velocity_timeout;
}

// 条件限位也融合进 SRAM 采样路径，避免跨区调用重复保存浮点寄存器。
#if defined(PHASECHORD_RELEASE_FAST_LOOP) && defined(__clang__)
[[gnu::always_inline]]
#endif
void AxisController::UpdateCurrentLimits() {
  // 电流软限位只限制 Iq 指令：行程边界禁止向外 Iq，超出软速度后线性降低同向 Iq 上限。
  // 惯性或外载仍可能造成越界；软限制不用于校准。
  const float max_current = config_.current_limit_a;
  float min_iq = -max_current;
  float max_iq = max_current;
  if (status_.state != AxisState::kCalibration) {
    if (SoftTravelEnabled() && status_.position_reference_valid) {
      if (status_.referenced_position_turns <= config_.soft_min_turns) { min_iq = 0.0f; }
      if (status_.referenced_position_turns >= config_.soft_max_turns) { max_iq = 0.0f; }
    }
    const float soft_velocity = config_.soft_velocity_turns_s;
    const float velocity = status_.position.velocity_turns_s;
    if (soft_velocity > 0.0f && std::abs(velocity) > soft_velocity) {
      const float fold = std::clamp((config_.velocity_limit_turns_s - std::abs(velocity)) /
        (config_.velocity_limit_turns_s - soft_velocity), 0.0f, 1.0f);
      if (velocity > 0.0f) { max_iq *= fold; }
      else { min_iq *= fold; }
    }
  }
  servo_.SetCurrentLimits(min_iq, max_iq);
}

// 校准可能主动移动电机，启用软行程时不允许启动。
#if defined(__arm__)
__attribute__((noinline))
#endif
PHASECHORD_COLD_CTRL void AxisController::Trip(AxisFault fault,
                                               const G431_Snapshot& s) {
  if (status_.state == AxisState::kFault) {
    return;
  }
  status_.fault = fault;
  status_.fault_cycle = s.cycle;
  status_.fault_tick = s.current_tick;
  status_.fault_ia = s.phase[0].amps;
  status_.fault_ib = s.phase[1].amps;
  status_.fault_encoder = s.encoder_raw;
  if (calibration_.state() == CalibrationState::kRunning) {
    calibration_.Cancel();
    status_.calibration_failure = calibration_.failure();
  }
  status_.state = AxisState::kFault;
  ResetDrive();
}

void AxisController::InvalidateSample(const G431_Snapshot& s) {
  if (status_.position.valid) { ++status_.continuity_losses; }
  estimator_.invalidate();
  status_.position = {};
  status_.position_reference_valid = false;
  status_.referenced_position_turns = 0.0f;
  if (!idle() && status_.state != AxisState::kFault) { Trip(AxisFault::kSample, s); }
}

// alpha-beta 电压转三相占空比：先加共模分量把三相压到对称区间，再按最小占空比钳位。
AxisOutput AxisController::Voltage(float alpha, float beta) const {
  AxisOutput out;
  const float inverse_bus = 1.0f / config_.bus_voltage_v;
  const float a = alpha * inverse_bus;
  const float b = (-0.5f * alpha + kSqrt3Over2 * beta) * inverse_bus;
  const float c = (-0.5f * alpha - kSqrt3Over2 * beta) * inverse_bus;
  const float common = 0.5f - 0.5f * (std::min({a,b,c}) + std::max({a,b,c}));
  out.duty_a = std::clamp(a + common, config_.min_duty, 1.0f - config_.min_duty);
  out.duty_b = std::clamp(b + common, config_.min_duty, 1.0f - config_.min_duty);
  out.duty_c = std::clamp(c + common, config_.min_duty, 1.0f - config_.min_duty);
  out.commit = true;
  return out;
}

// Release 将观测更新融合进快环，避免在每拍引入调用边界。
#if defined(PHASECHORD_RELEASE_FAST_LOOP) && defined(__clang__)
[[gnu::always_inline]]
#endif
bool AxisController::ObserveEncoder(uint16_t raw, uint32_t encoder_tick,
                                    bool valid) {
  const bool was_valid = status_.position.valid;
  // 回溯 angle_delay_us，补偿编码器事务与传感器的固定延迟。
  const bool accepted =
      estimator_.update(raw, encoder_tick - angle_delay_ticks_, valid);
  status_.position = estimator_.estimate();
  // 单圈传感器无法补回失效期间的整圈，机械参考也随连续性失效。
  if (was_valid && !status_.position.valid) { ++status_.continuity_losses; }
  if (!status_.position.valid) { status_.position_reference_valid = false; }
  status_.referenced_position_turns =
      status_.position_reference_valid
          ? position_reference_value_ +
                MeasuredPosition().Difference(position_reference_)
          : 0.0f;
  return accepted;
}

// Release 开环步进与 Step 同路内联，避免 HardwareSinCos 退化为间接分支。
#if defined(PHASECHORD_RELEASE_FAST_LOOP) && defined(__clang__)
[[gnu::always_inline]]
#endif
AxisOutput AxisController::StepOpenLoop(const G431_Snapshot& s,
                                        SinCosFunction sincos, float dt) {
  AxisOutput out;
  open_loop_angle_rad_ += open_loop_elec_hz_ * kTwoPi * dt;
  if (open_loop_angle_rad_ >= kTwoPi) {
    open_loop_angle_rad_ -= kTwoPi;
  }
  if (open_loop_angle_rad_ < 0.0f) {
    open_loop_angle_rad_ += kTwoPi;
    if (open_loop_angle_rad_ >= kTwoPi) {
      open_loop_angle_rad_ = 0.0f;
    }
  }
  const auto trig = sincos(open_loop_angle_rad_);
  const float alpha_v = -open_loop_voltage_v_ * trig.sin_theta;
  const float beta_v = open_loop_voltage_v_ * trig.cos_theta;
  out = Voltage(alpha_v, beta_v);
  const float i_alpha = s.phase[0].amps;
  const float i_beta = (s.phase[0].amps + 2.0f * s.phase[1].amps) * kInvSqrt3;
  const float iq_now = -i_alpha * trig.sin_theta + i_beta * trig.cos_theta;
  status_.current.id_a = i_alpha * trig.cos_theta + i_beta * trig.sin_theta;
  if (open_loop_elec_hz_ == 0.0f) {
    // 静止开环对 2 ms 全量快环样本做盒式均值，对齐 500 Hz 推流以压低底噪。
    open_loop_iq_sum_ += iq_now;
    open_loop_iq_window_s_ += dt;
    ++open_loop_iq_count_;
    if (open_loop_iq_window_s_ + 0.5f * dt >= 0.002f) {
      status_.current.iq_a =
          open_loop_iq_sum_ / static_cast<float>(open_loop_iq_count_);
      open_loop_iq_sum_ = open_loop_iq_window_s_ = 0.0f;
      open_loop_iq_count_ = 0;
      open_loop_iq_ready_ = true;
    } else if (!open_loop_iq_ready_) {
      status_.current.iq_a = iq_now;
    }
  } else {
    open_loop_iq_sum_ = open_loop_iq_window_s_ = 0.0f;
    open_loop_iq_count_ = 0;
    open_loop_iq_ready_ = false;
    status_.current.iq_a = iq_now;
  }
  status_.current.iq_target_a = 0.0f;
  status_.current.vd_v = 0.0f;
  status_.current.vq_v = open_loop_voltage_v_;
  status_.current.duty_a = out.duty_a;
  status_.current.duty_b = out.duty_b;
  status_.current.duty_c = out.duty_c;
  status_.current.voltage_limited = false;
  status_.current.current_limited = false;
  status_.current.valid = true;
  return out;
}

// Release 的伺服调度须融合进 SRAM 采样钩子，避免随 LTO 决策退回独立调用。
#if defined(PHASECHORD_RELEASE_FAST_LOOP) && defined(__clang__)
[[gnu::always_inline]]
#endif
AxisOutput AxisController::Step(const G431_Snapshot& s, SinCosFunction sincos) {
  AxisOutput out;
  ObserveEncoder(s.encoder_raw, s.encoder_tick, s.encoder_valid && Fresh(s));
  CONTROL_PROFILE_MARK(CONTROL_PROFILE_ESTIMATOR_DONE);
  if (status_.state == AxisState::kFault) {
    out.disable = true;
    return out;
  }
  if (s.fault != G431_FAULT_NONE) {
    Trip(AxisFault::kBoard, s);
    out.disable = true;
    return out;
  }
  if (idle()) {
    out.disable = true;
    return out;
  }
  if (!Fresh(s)) { Trip(AxisFault::kSample, s); out.disable = true; return out; }
  {
    // 保护检查按固定优先级锁存一个原因：电流换算、位置、过流、超速（开环允许无编码器）。
    if (!s.phase[0].current_valid || !s.phase[1].current_valid) {
      Trip(AxisFault::kSample, s);
    } else if (status_.state != AxisState::kOpenLoop &&
               !status_.position.valid) {
      Trip(AxisFault::kEncoder, s);
    } else if (PhasePeak(s) >= config_.trip_current_a) {
      Trip(AxisFault::kOvercurrent, s);
    } else if (status_.position.valid &&
               config_.velocity_limit_turns_s > 0.0f &&
               std::abs(status_.position.velocity_turns_s) >
                   config_.velocity_limit_turns_s) {
      Trip(AxisFault::kOverspeed, s);
    }
  }
  // 远程超时用 TIM2 无符号差，跨计数回绕仍成立。
  if (remote_ && config_.command_timeout_ms &&
      s.current_tick - last_command_tick_ >= config_.command_timeout_ms * (G431_TIM2_HZ / 1000U)) {
    Trip(AxisFault::kCommandTimeout, s);
  }
  if (status_.state == AxisState::kFault) { out.disable = true; return out; }
  if (status_.state == AxisState::kPwmTest &&
      s.current_tick - test_start_tick_ >= test_duration_ticks_) {
    status_.state = AxisState::kIdle; out.disable = true; return out;
  }
  // 尚未使能时只请求板层做中性预装载并使能；校准主动关桥期间保持关闭。
  if (!s.pwm_enabled && !(status_.state == AxisState::kCalibration && calibration_output_off_)) {
    out.enable = !s.pwm_armed; return out;
  }
  if (status_.state == AxisState::kPwmTest) {
    // PWM 测试直接提交配置占空比，不经过电流环。
    out.commit = true; out.duty_a = test_duty_[0]; out.duty_b = test_duty_[1]; out.duty_c = test_duty_[2];
    status_.current.duty_a = out.duty_a; status_.current.duty_b = out.duty_b; status_.current.duty_c = out.duty_c;
    return out;
  }

  // pwm_dt 由板层按合法 PWM 时基一次算出。
  const float dt = s.pwm_dt;
  if (status_.state == AxisState::kOpenLoop) {
    return StepOpenLoop(s, sincos, dt);
  }
  // 电压校准独立于 dq 伺服，为 PWM 提交保留计算时间。
  if (status_.state == AxisState::kCalibration &&
      !UsesServoCalibration(calibration_.kind())) {
    return StepCalibration(s, sincos, 0.0f);
  }
  return StepServo(s, sincos, dt);
}

PHASECHORD_COLD_CTRL
AxisOutput AxisController::StepCalibration(const G431_Snapshot& s,
                                           SinCosFunction sincos,
                                           float measured_iq) {
  AxisOutput out;
  CalibrationInput input;
  input.dt_s = s.pwm_dt;
  input.phase_a_a = s.phase[0].amps;
  input.phase_b_a = s.phase[1].amps;
  const bool electrical_measurement =
      calibration_.kind() == CalibrationKind::kResistance ||
      calibration_.kind() == CalibrationKind::kInductance;
  if (electrical_measurement) {
    // R/L 辨识按锁存边沿前后时长加权两组占空比，估算采样间的平均 α 电压。
    const float latch_offset = static_cast<float>(s.pwm_tick - s.current_tick -
                                                  s.pwm_period_ticks / 2U);
    const float old_weight =
        latch_offset / static_cast<float>(s.pwm_period_ticks);
    input.applied_alpha_v =
        previous_alpha_v_ * old_weight + last_alpha_v_ * (1.0f - old_weight);
    input.applied_voltage_valid = true;
  }
  input.encoder_raw = s.encoder_raw;
  input.position = status_.position;
  input.iq_a = measured_iq;
  input.current_valid = true;
  input.encoder_valid = s.encoder_valid;
  const auto action = calibration_.Step(input, sincos);
  status_.calibration_failure = calibration_.failure();
  if (calibration_.state() == CalibrationState::kFailed) {
    calibration_cogging_iq_ = 0.0f;
    Trip(AxisFault::kCalibration, s);
    out.disable = true;
    return out;
  }
  if (calibration_.state() == CalibrationState::kComplete) {
    // 结果留待前台 ConsumeCalibration 写回；先回空闲并关桥。
    calibration_cogging_iq_ = 0.0f;
    status_.state = AxisState::kIdle;
    calibration_pending_ = true;
    ResetDrive();
    out.disable = true;
    return out;
  }
  if (action.drive == CalibrationDrive::kOff) {
    // 校准要求关桥时清零已施加电压；闭环精修滑行期同时复位伺服和外环。
    calibration_cogging_iq_ = 0.0f;
    calibration_output_off_ = true;
    if (UsesServoCalibration(calibration_.kind())) {
      InvalidateOuterJob();
      servo_.Reset();
      outer_elapsed_ = outer_phase_ = 0.0f;
      status_.reference_velocity_turns_s = 0.0f;
    }
    out.disable = true;
    last_alpha_v_ = previous_alpha_v_ = 0.0f;
    return out;
  }
  if (action.drive == CalibrationDrive::kVoltage) {
    calibration_cogging_iq_ = 0.0f;
    out = Voltage(action.alpha_v, action.beta_v);
    status_.current.duty_a = out.duty_a;
    status_.current.duty_b = out.duty_b;
    status_.current.duty_c = out.duty_c;
    if (electrical_measurement) {
      // 用限幅后的占空比还原 α 轴电压，以便下一拍按 PWM 生效时间加权。
      previous_alpha_v_ = last_alpha_v_;
      last_alpha_v_ = config_.bus_voltage_v *
                      (2.0f * out.duty_a - out.duty_b - out.duty_c) / 3.0f;
    }
    return out;
  }
  // 齿槽校准与高阶滑行精修在关桥后重新要求闭环拉速时，先复位伺服并重新请求开桥。
  target_ = {action.position_whole_turns, action.position_fractional_turns};
  status_.reference_velocity_turns_s = action.velocity_turns_s;
  calibration_cogging_iq_ = action.cogging_iq_a;
  if (calibration_output_off_) {
    calibration_output_off_ = false;
    InvalidateOuterJob();
    servo_.Reset();
    outer_elapsed_ = outer_phase_ = 0.0f;
    if (!s.pwm_enabled) {
      out.enable = !s.pwm_armed;
      return out;
    }
  }
  return {};
}

#if defined(__arm__)
// 快环内联到采样路径，避免嵌套调用重复保存浮点寄存器。
[[gnu::always_inline]] inline
#endif
    AxisOutput AxisController::StepServo(const G431_Snapshot& s,
                                         SinCosFunction sincos, float dt) {
  AxisOutput out;
  const auto phase = estimator_.predict(s.current_tick, s.pwm_tick);
  const auto sample_angle = sincos(phase.current_rad);
  const auto pwm_angle = sincos(phase.pwm_rad);
  if (status_.state == AxisState::kCalibration) {
    const float beta_a = (s.phase[0].amps + 2.0f * s.phase[1].amps) * kInvSqrt3;
    const float measured_iq = sample_angle.cos_theta * beta_a -
                              sample_angle.sin_theta * s.phase[0].amps;
    const auto calibration_output = StepCalibration(s, sincos, measured_iq);
    if (calibration_output.disable || calibration_output.enable ||
        calibration_output.commit) {
      return calibration_output;
    }
  }
  if (!phase.valid) { Trip(AxisFault::kControl, s); out.disable = true; return out; }
  if (status_.state == AxisState::kStopping) {
    // 保持电流模式，按 stop_ramp_a_s 将 Iq 目标降至零附近再关桥。
    iq_target_ -= std::clamp(iq_target_, -config_.stop_ramp_a_s * dt,
                             config_.stop_ramp_a_s * dt);
    if (std::abs(iq_target_) < 0.0001f) {
      status_.state = AxisState::kIdle;
      ResetDrive();
      out.disable = true;
      return out;
    }
  }
  if (status_.state == AxisState::kCurrent) {
    // 电流模式可按 iq_slew_a_s 限制指令变化率；为零时直接阶跃。
    const float max_delta = config_.iq_slew_a_s * dt;
    iq_target_ = config_.iq_slew_a_s > 0.0f
                     ? iq_target_ + std::clamp(iq_command_ - iq_target_,
                                               -max_delta, max_delta)
                     : iq_command_;
  }
  // 无运动软限位时，沿用伺服构造时已设置的对称电流上限。
  if (SoftTravelEnabled() || config_.soft_velocity_turns_s > 0.0f) {
    UpdateCurrentLimits();
  }
#if PHASECHORD_DEFER_POSITION_OUTER
  // 跟随保护仍在原有外环节拍、提交前检查当前已发布的参考。规划只在提交成功后推进。
  // 未启用跟随超时保护时跳过提交前的 Flash 调用，仅在后置外环更新遥测。
  // 若上一拍 PendSV 尚未提交，跳过本拍检查避免与在途计算并发读取 target_。
  if ((status_.state == AxisState::kPosition ||
       status_.state == AxisState::kImpedance) &&
      config_.following_timeout_ms != 0 && !HasActiveOuterJob() &&
      outer_phase_ + dt >= Servo::kPositionPeriodS &&
      FollowingError(outer_elapsed_ + dt)) {
    Trip(AxisFault::kFollowingError, s);
    out.disable = true;
    return out;
  }
#else
  if ((status_.state == AxisState::kPosition ||
       status_.state == AxisState::kImpedance ||
       status_.state == AxisState::kCalibration) &&
      !StepPositionOuter(s, dt)) {
    out.disable = true;
    return out;
  }
#endif
  // 正常闭环叠加静态齿槽表；齿槽学习期间叠加在线迭代前馈；阻抗、停机与空闲发声不叠加。
  // 按原比例判零以保持旧接口的 +0；换算系数下溢不能改变非零比例的运算。
  const float cogging =
      status_.state == AxisState::kCalibration ? calibration_cogging_iq_
      : config_.cogging_enabled && config_.cogging_scale_a != 0.0f &&
              status_.state != AxisState::kStopping &&
              status_.state != AxisState::kImpedance
#if PHASECHORD_AUDIO
              && status_.state != AxisState::kTone
#endif
          ? CoggingCurrentFromCounts(config_.cogging, cogging_amps_per_count_,
                                     status_.position.fractional_turns)
          : 0.0f;
#if PHASECHORD_AUDIO
  // 音频只在闭环和空闲发声状态下推进；进入其他状态的路径都已清掉发生器。
  const bool audio_allowed = status_.state == AxisState::kCurrent ||
                             status_.state == AxisState::kPosition ||
                             status_.state == AxisState::kTone;
  bool audio_active = false;
  const float tone_v = audio_allowed ? tone_.Step() : 0.0f;
  const float stream_v = audio_allowed ? audio_.Step(&audio_active) : 0.0f;
  status_.tone_active = tone_.active();
  status_.audio_active = audio_active;
  if (status_.state == AxisState::kTone && !status_.tone_active &&
      !status_.audio_active) {
    // 空闲发声的最后一个通道和流通道均已释放完，本拍输出为零，直接关桥。
    status_.state = AxisState::kIdle;
    ResetDrive();
    out.disable = true;
    return out;
  }
  const bool audio_d = audio_active && audio_.d_axis();
  const float inj_q_v = tone_v + (audio_d ? 0.0f : stream_v);
  const float inj_d_v = audio_d ? stream_v : 0.0f;
#else
  constexpr float inj_q_v = 0.0f;
  constexpr float inj_d_v = 0.0f;
#endif
  // 电压前馈用 PLL 积分速度，避开相位校正带来的比例项波动。
  status_.current = servo_.StepCurrent(
      {s.phase[0].amps, s.phase[1].amps, sample_angle, pwm_angle,
       config_.bus_voltage_v, iq_target_, cogging,
       status_.position.velocity_turns_s * config_.pole_pairs * kTwoPi, inj_q_v,
       inj_d_v},
      dt);
  CONTROL_PROFILE_MARK(CONTROL_PROFILE_CURRENT_DONE);
  if (!status_.current.valid) {
    Trip(AxisFault::kControl, s);
    out.disable = true;
    return out;
  }
  out.commit = true;
#if PHASECHORD_DEFER_POSITION_OUTER
  // 能走到此处的校准只有使用位置伺服的齿槽校准。
  out.advance_position_outer = status_.state == AxisState::kPosition ||
                               status_.state == AxisState::kImpedance ||
                               status_.state == AxisState::kCalibration;
#endif
  out.duty_a = status_.current.duty_a;
  out.duty_b = status_.current.duty_b;
  out.duty_c = status_.current.duty_c;
  return out;
}

// 将 1 kHz 位置/阻抗外环到拍后的快照构造与异常分支留在 Flash，
// 确保常规非 1 kHz 拍的快环路径零 Flash 跳转。
#if defined(__arm__)
__attribute__((noinline))
#endif
AxisController::OuterDispatch AxisController::ScheduleOuterSlowPath(
    const G431_Snapshot& s) {
#if PHASECHORD_DEFER_POSITION_OUTER
  if (!s.pwm_enabled) {
    return OuterDispatch::kIdle;
  }
  if (status_.state == AxisState::kCalibration) {
    return StepPositionOuter(s, s.pwm_dt) ? OuterDispatch::kIdle
                                          : OuterDispatch::kFault;
  }
  const float dt = s.pwm_dt;
  const bool position = status_.state == AxisState::kPosition;
  const bool shaped_reference = ShapedReferenceActive();
  const bool per_tick_reference =
      PerTickReferenceActive(position, shaped_reference);
  if (per_tick_reference) {
    UpdateReference(dt);
  }
  if (outer_phase_ + dt < Servo::kPositionPeriodS) {
    outer_elapsed_ += dt;
    outer_phase_ += dt;
    return OuterDispatch::kIdle;
  }
  if (HasActiveOuterJob()) {
    // 上一拍 PendSV 跨整 1 ms 仍未完成提交，按控制故障停机保护。
    Trip(AxisFault::kControl, s);
    return OuterDispatch::kFault;
  }
  outer_elapsed_ += dt;
  outer_phase_ += dt;
  const bool update_ref = position && !per_tick_reference;
  outer_job_.state = status_.state;
  outer_job_.update_following_telemetry = config_.following_timeout_ms == 0;
  outer_job_.update_reference = update_ref;
  outer_job_.shaped_reference = shaped_reference;
  outer_job_.direct_velocity = direct_velocity_;
  outer_job_.tracking_move = tracking_move_;
  outer_job_.ref_curve_active = ref_curve_.active();
  outer_job_.ref_curve_feedforward = ref_curve_feedforward_;
  outer_job_.outer_dt = outer_elapsed_;
  outer_job_.velocity_target = velocity_target_;
  outer_job_.feedforward_torque_nm = feedforward_torque_nm_;
  outer_job_.ref_curve_ff_scale = ref_curve_ff_scale_;
  outer_job_.previous_reference_velocity = status_.reference_velocity_turns_s;
  outer_job_.previous_reference_acceleration =
      status_.reference_acceleration_turns_s2;
  outer_job_.measured_velocity_turns_s = status_.position.velocity_turns_s;
  outer_job_.referenced_position_turns = status_.referenced_position_turns;
  outer_job_.measured_position = MeasuredPosition();
  outer_job_.target = target_;
  if (update_ref && shaped_reference) {
    outer_job_.goal = goal_;
    outer_job_.position_reference = position_reference_;
    outer_job_.position_reference_value = position_reference_value_;
  }
  if (status_.state == AxisState::kImpedance) {
    outer_job_.impedance_target = impedance_target_;
  }
  if (outer_job_.ref_curve_active) {
    outer_job_.ref_curve_origin = ref_curve_origin_;
    outer_job_.ref_curve_config = ref_curve_.config();
    outer_job_.ref_curve_derived = ref_curve_.derived();
    outer_job_.ref_curve_state = ref_curve_.CaptureState();
  }
  outer_job_.servo = servo_.CaptureOuterSnapshot();
  outer_job_.sample_cycle = s.cycle;
  outer_job_.sample_tick = s.current_tick;
  outer_job_.sample_ia = s.phase[0].amps;
  outer_job_.sample_ib = s.phase[1].amps;
  outer_job_.sample_encoder = s.encoder_raw;
  outer_elapsed_ = 0.0f;
  outer_phase_ -= Servo::kPositionPeriodS;
  outer_job_epoch_.store(outer_epoch_.load(std::memory_order_relaxed),
                         std::memory_order_relaxed);
  std::atomic_signal_fence(std::memory_order_release);
  outer_job_pending_.store(true, std::memory_order_relaxed);
  CONTROL_PROFILE_MARK(CONTROL_PROFILE_OUTER_DONE);
  return OuterDispatch::kScheduled;
#else
  (void)s;
  return OuterDispatch::kIdle;
#endif
}

// Release 将非 1 kHz 拍的相位推进内联到 CCM 采样钩子。
#if defined(PHASECHORD_RELEASE_FAST_LOOP) && defined(__clang__)
[[gnu::always_inline]]
#endif
AxisController::OuterDispatch AxisController::ScheduleOuterAfterPwmCommit(
    const G431_Snapshot& s, G431_Fault board_fault) {
#if PHASECHORD_DEFER_POSITION_OUTER
  if (status_.state == AxisState::kPosition ||
      status_.state == AxisState::kImpedance ||
      (status_.state == AxisState::kCalibration &&
       UsesServoCalibration(calibration_.kind()))) {
    if (board_fault != G431_FAULT_NONE) {
      Trip(AxisFault::kBoard, s);
      return OuterDispatch::kFault;
    }
    if (s.pwm_enabled) {
      if (status_.state != AxisState::kCalibration) {
        const float dt = s.pwm_dt;
        const bool position = status_.state == AxisState::kPosition;
        const bool shaped_reference = ShapedReferenceActive();
        const bool per_tick_reference =
            PerTickReferenceActive(position, shaped_reference);
        if (outer_phase_ + dt < Servo::kPositionPeriodS &&
            !per_tick_reference) {
          if (position && !shaped_reference) {
            status_.reference_velocity_turns_s =
                direct_velocity_ ? velocity_target_ : 0.0f;
            status_.reference_acceleration_turns_s2 = 0.0f;
          }
          outer_elapsed_ += dt;
          outer_phase_ += dt;
          return OuterDispatch::kIdle;
        }
      }
      return ScheduleOuterSlowPath(s);
    }
  }
#else
  (void)s;
  (void)board_fault;
#endif
  return OuterDispatch::kIdle;
}

#if defined(__arm__)
__attribute__((noinline, minsize))
#endif
bool AxisController::ComputeScheduledOuter(OuterLoopResult& out) const {
#if PHASECHORD_DEFER_POSITION_OUTER
  if (!outer_job_pending_.load(std::memory_order_relaxed)) {
    return false;
  }
  const std::uint32_t epoch = outer_job_epoch_.load(std::memory_order_relaxed);
  if (epoch != outer_epoch_.load(std::memory_order_relaxed)) {
    return false;
  }
  // 须在确认 pending 与 epoch 之后建立 acquire 屏障，防止后续对 outer_job_
  // 的读取提前。
  std::atomic_signal_fence(std::memory_order_acquire);
  const OuterLoopJob& job = outer_job_;
  out = {};
  out.epoch = epoch;
  out.sample_cycle = job.sample_cycle;
  out.sample_tick = job.sample_tick;
  out.sample_ia = job.sample_ia;
  out.sample_ib = job.sample_ib;
  out.sample_encoder = job.sample_encoder;

  const bool impedance = job.state == AxisState::kImpedance;
  if (job.update_following_telemetry) {
    constexpr float kInvTwoPi = 1.0f / kTwoPi;
    out.update_following_telemetry = true;
    out.following_position_error_turns =
        impedance             ? job.referenced_position_turns -
                                    job.impedance_target.position_rad * kInvTwoPi
        : job.direct_velocity ? 0.0f
                              : job.measured_position.Difference(job.target);
    out.following_velocity_error_turns_s =
        job.measured_velocity_turns_s - job.previous_reference_velocity;
  }

  Position target = job.target;
  float ref_vel = job.previous_reference_velocity;
  float ref_acc = job.previous_reference_acceleration;
  if (job.update_reference) {
    if (job.shaped_reference) {
      const auto step = ComputeReferenceStep(job);
      target = step.target;
      ref_vel = step.velocity_turns_s;
      ref_acc = step.acceleration_turns_s2;
      out.target_whole = target.whole;
      out.target_fraction = target.fraction;
      out.target_roundoff = target.roundoff;
      if (job.ref_curve_active) {
        out.update_ref_curve = true;
        out.ref_curve_state = step.ref_curve_state;
      }
    } else {
      ref_vel = job.direct_velocity ? job.velocity_target : 0.0f;
      ref_acc = 0.0f;
      out.target_whole = target.whole;
      out.target_fraction = target.fraction;
      out.target_roundoff = target.roundoff;
    }
    out.update_reference = true;
    out.reference_velocity_turns_s = ref_vel;
    out.reference_acceleration_turns_s2 = ref_acc;
  }

  if (impedance) {
    const auto& t = job.impedance_target;
    out.servo = servo_.ComputeImpedance(
        {job.referenced_position_turns * kTwoPi - t.position_rad,
         job.measured_velocity_turns_s * kTwoPi, t.velocity_rad_s,
         t.stiffness_nm_per_rad, t.damping_nm_s_per_rad,
         t.feedforward_torque_nm},
        job.servo);
  } else {
    const bool track_position =
        job.ref_curve_active
            ? job.ref_curve_config.mode == ReferenceCurveMode::kPosition
            : !job.direct_velocity;
    float ff_scale = 1.0f;
    if (job.ref_curve_active) {
      ff_scale = ComputeRefCurveFeedforward(
          job.ref_curve_feedforward, job.ref_curve_ff_scale, job.outer_dt);
      out.update_ref_curve = true;
      out.ref_curve_ff_scale = ff_scale;
      if (!job.update_reference) {
        out.ref_curve_state = job.ref_curve_state;
      }
    }
    out.servo = servo_.ComputeOuter(
        {job.direct_velocity ? 0.0f : job.measured_position.Difference(target),
         job.measured_velocity_turns_s, ref_vel, job.feedforward_torque_nm,
         ref_acc, track_position, config_.trajectory_velocity_turns_s,
         ff_scale},
        job.servo, job.outer_dt);
  }
  out.valid = out.servo.valid;
  return true;
#else
  (void)out;
  return false;
#endif
}

#if defined(__arm__)
__attribute__((noinline))
#endif
PHASECHORD_COLD_CTRL bool AxisController::CommitScheduledOuter(
    const OuterLoopResult& result) {
#if PHASECHORD_DEFER_POSITION_OUTER
  const bool pending = outer_job_pending_.load(std::memory_order_relaxed);
  const std::uint32_t job_epoch =
      outer_job_epoch_.load(std::memory_order_relaxed);
  if (!pending || job_epoch != result.epoch ||
      result.epoch != outer_epoch_.load(std::memory_order_relaxed)) {
    if (job_epoch == result.epoch) {
      outer_job_pending_.store(false, std::memory_order_relaxed);
    }
    return true;
  }
  outer_job_pending_.store(false, std::memory_order_relaxed);
  if (result.update_following_telemetry) {
    status_.following_position_error_turns =
        result.following_position_error_turns;
    status_.following_velocity_error_turns_s =
        result.following_velocity_error_turns_s;
  }
  if (result.update_reference) {
    target_ = {result.target_whole, result.target_fraction,
               result.target_roundoff};
    status_.reference_velocity_turns_s = result.reference_velocity_turns_s;
    status_.reference_acceleration_turns_s2 =
        result.reference_acceleration_turns_s2;
  }
  if (result.update_ref_curve) {
    ref_curve_.CommitState(result.ref_curve_state);
    ref_curve_ff_scale_ = result.ref_curve_ff_scale;
  }
  if (!servo_.CommitOuterResult(result.servo)) {
    G431_Snapshot fault_sample{};
    fault_sample.cycle = result.sample_cycle;
    fault_sample.current_tick = result.sample_tick;
    fault_sample.phase[0].amps = result.sample_ia;
    fault_sample.phase[1].amps = result.sample_ib;
    fault_sample.encoder_raw = result.sample_encoder;
    Trip(AxisFault::kControl, fault_sample);
    return false;
  }
  return true;
#else
  (void)result;
  return true;
#endif
}

bool AxisController::AdvanceAfterPwmCommit(const G431_Snapshot& s,
                                           G431_Fault board_fault) {
#if PHASECHORD_DEFER_POSITION_OUTER
  const auto dispatch = ScheduleOuterAfterPwmCommit(s, board_fault);
  if (dispatch == OuterDispatch::kFault) {
    return false;
  }
  if (dispatch == OuterDispatch::kScheduled) {
    OuterLoopResult result{};
    if (ComputeScheduledOuter(result)) {
      return CommitScheduledOuter(result);
    }
  }
  return true;
#else
  (void)s;
  (void)board_fault;
  return true;
#endif
}

// 在线切换 ref ff 时经 80 ms
// 线性斜坡过渡前馈比例，避免速度/力矩阶跃冲击电流环。
float AxisController::ComputeRefCurveFeedforward(bool enabled,
                                                 float current_scale,
                                                 float dt) {
  constexpr float kInvFeedforwardRampS = 1.0f / 0.08f;
  const float target_ff = enabled ? 1.0f : 0.0f;
  const float step = dt * kInvFeedforwardRampS;
  if (current_scale < target_ff) {
    return std::min(target_ff, current_scale + step);
  }
  if (current_scale > target_ff) {
    return std::max(target_ff, current_scale - step);
  }
  return current_scale;
}

#if defined(__arm__)
__attribute__((noinline))
#endif
PHASECHORD_COLD_CTRL float AxisController::StepRefCurveFeedforward(float dt) {
  ref_curve_ff_scale_ = ComputeRefCurveFeedforward(ref_curve_feedforward_,
                                                   ref_curve_ff_scale_, dt);
  return ref_curve_ff_scale_;
}

// 将外环保持在独立栈帧，避免纯电流模式为位置计算占用寄存器和栈。
#if defined(__arm__)
__attribute__((noinline, minsize))
#endif
bool AxisController::StepPositionOuter(const G431_Snapshot& s, float dt) {
  const bool position = status_.state == AxisState::kPosition;
  const bool impedance = status_.state == AxisState::kImpedance;
  const bool shaped_reference = ShapedReferenceActive();
  const bool per_tick_reference =
      PerTickReferenceActive(position, shaped_reference);
#if PHASECHORD_DEFER_POSITION_OUTER
  // 未启用跟随超时保护时，在此用更新前参考刷新遥测，与提交前语义一致。
  if ((position || impedance) && config_.following_timeout_ms == 0 &&
      outer_phase_ + dt >= Servo::kPositionPeriodS) {
    UpdateFollowingTelemetry();
  }
#endif
  if (per_tick_reference) {
    UpdateReference(dt);
  }
  outer_elapsed_ += dt;
  outer_phase_ += dt;
  if (outer_phase_ >= Servo::kPositionPeriodS) {
    if (position && !per_tick_reference) {
      if (!shaped_reference) {
        status_.reference_velocity_turns_s =
            direct_velocity_ ? velocity_target_ : 0.0f;
        status_.reference_acceleration_turns_s2 = 0.0f;
      } else {
        UpdateReference(outer_elapsed_);
      }
    }
#if !PHASECHORD_DEFER_POSITION_OUTER
    // 位置和阻抗模式按外环节拍检查跟随误差，超时即锁存停机。
    if ((position || impedance) && FollowingError(outer_elapsed_)) {
      Trip(AxisFault::kFollowingError, s);
      return false;
    }
#endif
    bool accepted;
    if (impedance) {
      const auto target = impedance_target_;
      accepted = servo_.StepImpedance(
          {status_.referenced_position_turns * kTwoPi - target.position_rad,
           status_.position.velocity_turns_s * kTwoPi, target.velocity_rad_s,
           target.stiffness_nm_per_rad, target.damping_nm_s_per_rad,
           target.feedforward_torque_nm});
    } else {
      const bool track_position =
          ref_curve_.active()
              ? ref_curve_.config().mode == ReferenceCurveMode::kPosition
              : !direct_velocity_;
      // 在线切换 ref ff 时经 80 ms
      // 线性斜坡过渡前馈比例，避免速度/力矩阶跃冲击电流环。
      const float ff_scale =
          ref_curve_.active() ? StepRefCurveFeedforward(outer_elapsed_) : 1.0f;
      accepted = servo_.StepOuter(
          {direct_velocity_ ? 0.0f : MeasuredPosition().Difference(target_),
           status_.position.velocity_turns_s,
           status_.reference_velocity_turns_s, feedforward_torque_nm_,
           status_.reference_acceleration_turns_s2, track_position,
           config_.trajectory_velocity_turns_s, ff_scale},
          outer_elapsed_);
    }
    if (!accepted) {
      Trip(AxisFault::kControl, s);
      return false;
    }
    if (status_.state == AxisState::kCalibration &&
        calibration_.kind() == CalibrationKind::kCogging) {
      calibration_.StepCoggingLearning(status_.position.fractional_turns,
                                       status_.position.velocity_turns_s,
                                       servo_.outer_iq_a(), outer_elapsed_);
    }
    // 外环用实际间隔积分，调度相位保留余数以维持平均 1 kHz。
    outer_elapsed_ = 0.0f;
    outer_phase_ -= Servo::kPositionPeriodS;
#if PHASECHORD_DEFER_POSITION_OUTER
    CONTROL_PROFILE_MARK(CONTROL_PROFILE_OUTER_DONE);
#endif
  }
  return true;
}
}  // namespace phasechord
