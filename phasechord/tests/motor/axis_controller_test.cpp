/** @file axis_controller_test.cpp
 *  @brief 轴控制器主机测试：覆盖启动互锁、保护、位置与阻抗控制、环路时序、
 * 编码器标定、就绪诊断与单音注入。
 */

#include "motor/axis_controller.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

#include "board/pwm_timing.h"
#include "motor/tone_sequence.hpp"

namespace phasechord {
struct AxisControllerTestAccess {
  struct PositionState {
    std::int64_t whole = 0;
    float fraction = 0.0f;
    float roundoff = 0.0f;
  };

  static ImpedanceTarget Impedance(const AxisController& axis) {
    return axis.impedance_target_;
  }

  static PositionState TargetPosition(const AxisController& axis) {
    return {axis.target_.whole, axis.target_.fraction, axis.target_.roundoff};
  }

  static void AdvancePosition(PositionState& state, float turns) {
    AxisController::Position pos{state.whole, state.fraction, state.roundoff};
    pos.Advance(turns);
    state = {pos.whole, pos.fraction, pos.roundoff};
  }

  static float PositionDifference(std::int64_t whole, float fraction,
                                  std::int64_t other_whole,
                                  float other_fraction) {
    return AxisController::Position{whole, fraction}.Difference(
        {other_whole, other_fraction});
  }

  static float OuterIq(const AxisController& axis) {
    return axis.servo_.outer_iq_a();
  }

  static void SetCalibrationPending(AxisController& axis, bool pending) {
    axis.calibration_pending_ = pending;
  }

  static void MutateRefCurveDerived(AxisController& axis) {
    axis.ref_curve_.Reset();
    ReferenceCurveConfig other{};
    other.kind = ReferenceCurveKind::kChirp;
    other.mode = ReferenceCurveMode::kPosition;
    other.amplitude = 0.2f;
    other.start_hz = 1.0f;
    other.end_hz = 5.0f;
    other.duration_s = 2.0f;
    other.ramp_s = 0.1f;
    axis.ref_curve_.Start(other);
  }
};
}  // namespace phasechord

namespace {

using namespace phasechord;

constexpr float kTwoPi = 6.28318530717958647692f;
constexpr int kCounts = PositionEstimatorConfig::counts_per_turn;

void Check(bool condition, const char* description) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", description);
    std::exit(EXIT_FAILURE);
  }
}

void Near(float actual, float expected, float tolerance, const char* description) {
  if (!(std::abs(actual - expected) <= tolerance)) {
    std::fprintf(stderr, "%s: got %.8g, expected %.8g\n", description, actual, expected);
    std::exit(EXIT_FAILURE);
  }
}

AxisConfig MotorConfig(unsigned hz = 20000) {
  AxisConfig config;
  config.outer_loop_mode = AxisConfig::kOuterLoopCombined;
  config.pwm_hz = hz;
  config.bus_voltage_v = 24.0f;
  config.phase_resistance_ohm = 0.8f;
  config.phase_inductance_h = 0.001f;
  config.pole_pairs = 2;
  config.commutation_calibrated = 1;
  config.current_limit_a = 4.0f;
  config.trip_current_a = 5.0f;
  // 三位掩码表示 A/B/C 三相零偏均已标定。
  config.current_zero_valid_mask = 7;
  config.torque_constant_nm_per_a = 0.5f;
  config.torque_limit_nm = 2.0f;
  config.position_kp = 0.5f;
  config.velocity_limit_turns_s = 30.0f;
  config.stop_ramp_a_s = 100.0f;
  config.pll_filter_hz = 0.0f;
  return config;
}

bool Off(const AxisOutput& output) {
  return output.disable && !output.enable && !output.commit;
}

struct AxisFixture {
  explicit AxisFixture(const AxisConfig& config, uint32_t tick = 0,
                       uint16_t encoder_raw = 0,
                       int32_t encoder_offset_ticks = G431_TIM2_HZ / 1000000)
      : encoder_offset_ticks_(encoder_offset_ticks) {
    const G431_PwmConfig pwm{config.pwm_hz, config.deadtime_ns, config.deadline_margin_ns,
                             config.sample_fraction, config.min_duty};
    Check(G431_PwmMakeTiming(&pwm, &timing), "test uses supported PWM timing");
    sample.current_tick = tick;
    sample.pwm_period_ticks = timing.period;
    sample.pwm_dt = static_cast<float>(timing.period) / G431_TIM2_HZ;
    sample.pwm_hz = 1.0f / sample.pwm_dt;
    sample.encoder_raw = encoder_raw;
    sample.encoder_valid = sample.current_tick_valid = sample.running = true;
    sample.reconstructed_c_valid = true;
    for (auto& phase : sample.phase) {
      phase.raw_valid = phase.current_valid = phase.zero_valid = true;
      phase.raw = 2048;
      phase.offset_counts = 2048.0f;
      phase.amps_per_count = AxisConfig::kNominalCurrentGain;
    }
    Check(axis.Configure(config), "configure controller while idle");
    Check(Off(Step()), "idle publishes a safe output decision");
  }

  AxisOutput Step(SinCosFunction sincos = SoftwareSinCos,
                  bool complete_commit = true) {
    ++sample.cycle;
    sample.current_tick += timing.period;
    // 正常夹具默认同拍晚 1 us，异步夹具保留先前实际采集的时间戳。
    sample.encoder_tick =
        sample.current_tick + static_cast<uint32_t>(encoder_offset_ticks_);
    sample.pwm_tick = G431_PwmMidpoint(&timing, sample.current_tick);
    const auto output = axis.Step(sample, sincos);
    if (complete_commit && output.commit && output.advance_position_outer) {
      Check(AfterPwmCommit(),
            "fixture's commit advances the position outer loop");
    }
    axis.UpdateCalibrationProgress();
    return output;
  }

  void SetEncoderOffsetTicks(int32_t ticks) { encoder_offset_ticks_ = ticks; }

  bool AfterPwmCommit(G431_Fault fault = G431_FAULT_NONE) {
    if (axis.AdvanceAfterPwmCommit(sample, fault)) {
      return true;
    }
    sample.pwm_enabled = sample.pwm_armed = false;
    return false;
  }

  bool Request(AxisRequestKind kind, float value = 0.0f, bool remote = false) {
    AxisRequest request{kind};
    request.value = value;
    request.remote = remote;
    return axis.Request(request, sample);
  }

  void SetCurrent(float ia, float ib) {
    // raw 由零偏与增益反推，保持 ADC 码与 amps 字段一致。
    const float amps[] = {ia, ib};
    for (unsigned i = 0; i < 2; ++i) {
      auto& phase = sample.phase[i];
      phase.amps = amps[i];
      phase.raw = static_cast<uint16_t>(std::lround(phase.offset_counts + amps[i] / phase.amps_per_count));
    }
    sample.reconstructed_c_amps = -ia - ib;
  }

  void Enable(SinCosFunction sincos = SoftwareSinCos) {
    // 模拟板卡三步使能握手：请求中性占空比、等待 MOE、再提交有效占空比。
    const auto arm = Step(sincos);
    Check(arm.enable && !arm.commit && !arm.disable, "first sample only requests neutral arming");
    Near(arm.duty_a, 0.5f, 1e-7f, "neutral arming duty A");
    Near(arm.duty_b, 0.5f, 1e-7f, "neutral arming duty B");
    Near(arm.duty_c, 0.5f, 1e-7f, "neutral arming duty C");
    sample.pwm_armed = true;
    const auto wait = Step(sincos);
    Check(!wait.enable && !wait.commit && !wait.disable, "wait for the board to complete arming");
    sample.pwm_armed = false;
    sample.pwm_enabled = true;
    const auto drive = Step(sincos);
    Check(drive.commit && !drive.enable && !drive.disable, "commit starts after the board reports MOE");
  }

  void Run(unsigned steps) {
    for (unsigned i = 0; i < steps; ++i) {
      Check(Step().commit, "active axis commits a duty each cycle");
    }
  }

  AxisController axis;
  G431_Snapshot sample{};
  G431_PwmTiming timing{};

 private:
  int32_t encoder_offset_ticks_;
};

void TestStartup() {
  // 默认配置没有电机参数和校准结果，任何闭环启动都应被拒绝。
  AxisFixture unknown(AxisConfig{});
  Check(!unknown.Request(AxisRequestKind::kStartCurrent) &&
        !unknown.Request(AxisRequestKind::kStartPosition), "default config cannot start closed loop");
  auto config = MotorConfig();
  config.commutation_calibrated = 0;
  AxisFixture uncalibrated(config);
  Check(!uncalibrated.Request(AxisRequestKind::kStartCurrent), "unknown commutation cannot start current control");
  config = MotorConfig();
  config.torque_constant_nm_per_a = 0.0f;
  AxisFixture missing_kt(config);
  Check(!missing_kt.Request(AxisRequestKind::kStartPosition), "position mode requires a known motor torque constant");

  config.bus_voltage_v = config.phase_resistance_ohm = config.phase_inductance_h = 0.0f;
  config.pole_pairs = config.commutation_calibrated = 0;
  AxisFixture open_loop(config);
  AxisRequest pwm{AxisRequestKind::kPwmTest};
  pwm.duration_ms = 1;
  pwm.duty[0] = 0.55f;
  open_loop.sample.phase[0].current_valid = false;
  Check(!open_loop.axis.Request(pwm, open_loop.sample), "direct PWM requires calibrated current feedback");
  open_loop.sample.phase[0].current_valid = true;
  Check(open_loop.axis.Request(pwm, open_loop.sample), "direct PWM permits commissioning before motor measurements");
  open_loop.Enable();
  open_loop.SetCurrent(6.0f, -3.0f);
  Check(Off(open_loop.Step()) && open_loop.axis.status().fault == AxisFault::kOvercurrent,
        "direct PWM enforces the software current trip");

  AxisFixture axis(MotorConfig());
  axis.sample.running = false;
  Check(!axis.Request(AxisRequestKind::kStartCurrent), "stale acquisition cannot arm");
  axis.sample.running = true;
  axis.sample.current_tick_valid = false;
  Check(!axis.Request(AxisRequestKind::kStartCurrent), "invalid trigger timestamp cannot arm");
  axis.sample.current_tick_valid = true;
  axis.sample.zero_active = true;
  Check(!axis.Request(AxisRequestKind::kStartCurrent), "zero calibration owns the sensors until complete");
  axis.sample.zero_active = false;
  axis.sample.phase[1].current_valid = false;
  Check(!axis.Request(AxisRequestKind::kStartCurrent), "invalid phase current cannot arm");
  axis.sample.phase[1].current_valid = true;
  axis.sample.encoder_valid = false;
  Check(!axis.Request(AxisRequestKind::kStartCurrent), "invalid encoder cannot arm");
  axis.sample.encoder_valid = true;
  Check(axis.Request(AxisRequestKind::kStartCurrent), "known motor and fresh sensors may arm");
  Check(!axis.Request(AxisRequestKind::kCurrentTarget, 4.01f), "target outside the configured current limit is rejected");
  Check(axis.Request(AxisRequestKind::kCurrentTarget, 1.0f), "accept target within configured current limit");
  axis.Enable();
  Near(axis.axis.status().current.iq_target_a, 1.0f, 1e-7f, "first closed-loop commit uses accepted target");
}

void TestCurrentStartAfterCoggingStop() {
  auto config = MotorConfig();
  config.calibration_current_a = 0.25f;
  // 保持转子静止，使斜坡起转后的跟踪误差足以触及标定限流。
  config.position_kp = 100.0f;
  AxisFixture f(config);
  AxisRequest calibrate{AxisRequestKind::kCalibrate};
  calibrate.calibration = CalibrationKind::kCogging;
  Check(f.axis.Request(calibrate, f.sample),
        "start current-limited cogging calibration");
  f.Enable();
  // 先越过 256
  // 拍工作表清零进入斜坡起转阶段，再核对限流及高于校准限流时的过流余量。
  f.Run(256 + 2000);
  Near(std::abs(f.axis.status().current.iq_target_a),
       config.calibration_current_a, 1e-6f,
       "cogging uses the lower calibration current limit");
  f.SetCurrent(0.30f, -0.15f);
  Check(f.Step().commit,
        "measured current slightly above calibration_current_a stays below "
        "trip threshold");

  Check(
      f.Request(AxisRequestKind::kStop) && f.axis.idle() && Off(f.Step()) &&
          f.axis.status().calibration_failure == CalibrationFailure::kCancelled,
      "stop cancels cogging and disables its output");
  f.sample.pwm_enabled = false;
  Check(f.Request(AxisRequestKind::kStartCurrent) &&
            f.Request(AxisRequestKind::kCurrentTarget, 1.0f),
        "restart above the calibration limit without reconfiguring");
  f.Enable();
  Near(f.axis.status().current.iq_target_a, 1.0f, 1e-6f,
       "current startup restores the drive current limit");
}

void TestCurrentStartAfterReconfigure() {
  auto config = MotorConfig();
  config.current_limit_a = 0.5f;
  AxisFixture f(config);

  config.current_limit_a = 1.5f;
  config.phase_resistance_ohm = 1.2f;
  config.phase_inductance_h = 0.0015f;
  Check(f.axis.Configure(config) && Off(f.Step()),
        "reconfigure and observe while idle");
  Check(f.Request(AxisRequestKind::kStartCurrent),
        "start after reconfiguration");
  Check(!f.Request(AxisRequestKind::kCurrentTarget, 2.0f) &&
            f.Request(AxisRequestKind::kCurrentTarget, config.current_limit_a),
        "accept the new current limit and reject higher targets");
  f.Enable();
  const auto& first = f.axis.status().current;
  Near(first.iq_target_a, config.current_limit_a, 1e-6f,
       "first commit uses the new limit instead of the old lower limit");

  // 零实测电流时，首拍电压包含比例项和一次积分，后续一拍只增加积分项。
  const float omega = kTwoPi * config.current_bandwidth_hz;
  const float integral_step = omega * config.phase_resistance_ohm *
                              config.current_limit_a * f.sample.pwm_dt;
  const float first_vq = first.vq_v;
  Near(first_vq,
       omega * config.phase_inductance_h * config.current_limit_a +
           integral_step,
       1e-5f,
       "first commit uses the new proportional gain and starts with zero "
       "integral");
  Check(f.Step().commit, "commit the next current sample");
  Near(f.axis.status().current.vq_v - first_vq, integral_step, 1e-5f,
       "the next integral step uses the new phase resistance");
}

void TestFaultLatch(AxisFault fault) {
  AxisFixture f(MotorConfig());
  Check(f.Request(AxisRequestKind::kStartCurrent), "start before testing fault");
  f.Enable();
  // 逐类注入故障条件；过流取 A/B 合成后的相峰值。
  switch (fault) {
    case AxisFault::kSample: f.sample.phase[0].raw_valid = f.sample.phase[0].current_valid = false; break;
    case AxisFault::kEncoder: f.sample.encoder_valid = false; break;
    case AxisFault::kOvercurrent: f.SetCurrent(2.6f, 2.5f); break;
    case AxisFault::kBoard: f.sample.fault = G431_FAULT_BREAK; break;
    default: Check(false, "fault test needs an injected condition");
  }
  Check(Off(f.Step()) && f.axis.status().state == AxisState::kFault && f.axis.status().fault == fault,
        "fault latches and disables outputs in the detecting cycle");
  const uint32_t fault_tick = f.sample.current_tick;
  Check(f.axis.status().fault_tick == fault_tick && f.axis.status().fault_cycle == f.sample.cycle,
        "fault records detecting sample identity");
  Check(!f.Request(AxisRequestKind::kClear), "clearing with enabled hardware is refused");
  f.sample.pwm_enabled = false;
  Check(!f.Request(AxisRequestKind::kClear), "clear requires the fault condition to recover");
  f.sample.phase[0].raw_valid = f.sample.phase[0].current_valid = true;
  f.SetCurrent(0.0f, 0.0f);
  f.sample.fault = G431_FAULT_NONE;
  f.sample.encoder_valid = true;
  Check(Off(f.Step()) && f.axis.status().fault_tick == fault_tick && f.axis.status().fault == fault,
        "restored measurements leave the first fault latched");
  Check(!f.Request(AxisRequestKind::kStartCurrent), "fault state refuses restart");
  Check(f.Request(AxisRequestKind::kClear) && f.axis.idle(), "clear returns to idle after recovery");
  Check(Off(f.Step()), "clear alone does not rearm");
  Check(f.Request(AxisRequestKind::kStartCurrent), "an explicit start may rearm after clear");
  f.Enable();
}

void TestFaultThenAcquisitionOutage() {
  AxisFixture f(MotorConfig());
  Check(f.Request(AxisRequestKind::kSetPositionReference, 0.25f),
        "establish a position reference before a board fault");
  f.sample.fault = G431_FAULT_BREAK;
  Check(Off(f.Step()) && f.axis.status().fault == AxisFault::kBoard &&
            f.axis.status().position_reference_valid,
        "a board fault disables the bridge while preserving valid position");
  const uint32_t fault_tick = f.axis.status().fault_tick;
  const uint32_t fault_cycle = f.axis.status().fault_cycle;
  Check(Off(f.Step()) && f.axis.status().fault_tick == fault_tick &&
            f.axis.status().fault_cycle == fault_cycle,
        "another sample with the board fault keeps the original evidence");

  f.axis.InvalidateSample(f.sample);
  f.axis.InvalidateSample(f.sample);
  Check(!f.axis.status().position.valid &&
            !f.axis.status().position_reference_valid &&
            f.axis.status().continuity_losses == 1 &&
            f.axis.status().fault == AxisFault::kBoard &&
            f.axis.status().fault_tick == fault_tick &&
            f.axis.status().fault_cycle == fault_cycle,
        "subsequent acquisition loss clears position and retains the first "
        "fault");

  f.sample.fault = G431_FAULT_NONE;
  f.Step();
  Check(f.Request(AxisRequestKind::kClear), "clear after acquisition recovers");
  f.sample.fault = G431_FAULT_BREAK;
  Check(
      Off(f.Step()) && f.axis.status().fault == AxisFault::kBoard &&
          f.axis.status().fault_tick == f.sample.current_tick &&
          f.axis.status().fault_cycle == f.sample.cycle,
      "a board fault after clear disables the bridge and records new evidence");
}

void TestMissingCallbackAndUncalibratedClear() {
  AxisFixture f(MotorConfig());
  Check(f.Request(AxisRequestKind::kStartCurrent), "start before simulating an acquisition outage");
  f.Enable();
  // 回调停止后，前台看门狗只能看到最后一个快照。
  f.axis.InvalidateSample(f.sample);
  f.axis.InvalidateSample(f.sample);
  Check(f.axis.status().fault == AxisFault::kSample && !f.axis.status().position.valid &&
        f.axis.status().continuity_losses == 1, "missing callbacks latch one sampling and continuity fault");
  Check(Off(f.Step()), "a recovered callback cannot rearm the axis");

  AxisFixture uncalibrated(AxisConfig{});
  for (auto& phase : uncalibrated.sample.phase) {
    phase.current_valid = phase.zero_valid = false;
  }
  Check(uncalibrated.Request(AxisRequestKind::kEmergencyStop), "emergency stop is accepted before calibration");
  uncalibrated.sample.zero_active = true;
  Check(!uncalibrated.Request(AxisRequestKind::kClear), "clear waits while zero acquisition is running");
  uncalibrated.sample.zero_active = false;
  Check(
      uncalibrated.Request(AxisRequestKind::kClear) && Off(uncalibrated.Step()),
      "fresh raw measurements can clear an idle emergency stop before current "
      "zeroing");
}

void TestRemoteTimeoutAcrossWrap() {
  auto config = MotorConfig();
  config.command_timeout_ms = 2;
  // 从 TIM2 回绕前约 1.1 ms 开始，使命令超时窗口跨越计数器回绕。
  AxisFixture f(config, UINT32_MAX - 22U * 8500U);
  Check(f.Request(AxisRequestKind::kStartCurrent, 0.0f, true), "start remote current mode before a tick wrap");
  f.Enable();
  f.Run(16);
  Check(f.Request(AxisRequestKind::kHeartbeat, 0.0f, true), "heartbeat renews a live remote command");
  f.Run(39);
  AxisRequest pwm_query{AxisRequestKind::kPwmTest};
  const char* blocker = f.axis.ReadyBlocker(pwm_query, f.sample);
  Check(blocker && std::strcmp(blocker, "axis_busy") == 0,
        "PWM readiness during remote operation does not refresh the heartbeat");
  Check(Off(f.Step()) && f.axis.status().fault == AxisFault::kCommandTimeout,
        "timeout is counted from the heartbeat across a timer wrap");
}

void TestStops() {
  auto config = MotorConfig();
  config.cogging_enabled = 1;
  config.cogging_scale_a = 0.2f;
  config.cogging[0] = 32767;
  AxisFixture f(config);
  Check(f.Request(AxisRequestKind::kStartCurrent) && f.Request(AxisRequestKind::kCurrentTarget, 0.3f),
        "start current mode for stop tests");
  f.Enable();
  Near(f.axis.status().current.iq_target_a, 0.5f, 1e-6f, "pre-stop reference includes cogging");
  Check(f.Request(AxisRequestKind::kStop), "accept normal stop");
  f.Run(20);
  Near(f.axis.status().current.iq_target_a, 0.4f, 1e-5f, "stop ramps from the effective current at the configured slope");
  Check(f.Request(AxisRequestKind::kStop), "repeat normal stop during ramp");
  f.Run(20);
  Near(f.axis.status().current.iq_target_a, 0.3f, 1e-5f, "repeat stop preserves ramp progress");
  f.Run(59);
  Check(Off(f.Step()) && f.axis.idle(), "normal stop disables once the reference reaches zero");
  f.sample.pwm_enabled = false;
  Check(f.Request(AxisRequestKind::kStartCurrent) && f.Request(AxisRequestKind::kCurrentTarget, -1.0f),
        "start again for emergency stop");
  f.Enable();
  Check(f.Request(AxisRequestKind::kEmergencyStop) && f.axis.status().fault == AxisFault::kEmergencyStop &&
        Off(f.Step()), "emergency stop latches and disables without ramping");
}

void TestCoggingConfigurationRefresh() {
  auto config = MotorConfig();
  config.cogging_enabled = 1;
  config.cogging_scale_a = 0.2f;
  for (auto& point : config.cogging) {
    point = 32767;
  }
  AxisFixture f(config);
  auto start_and_check = [&](float expected) {
    Check(f.Request(AxisRequestKind::kStartCurrent),
          "start after each cogging configuration");
    f.Enable();
    Near(f.axis.status().current.iq_target_a, expected, 1e-7f,
         "cogging uses the current table and scale");
    Check(f.Request(AxisRequestKind::kStop),
          "stop before changing cogging configuration");
    for (unsigned i = 0; i < 200 && !f.axis.idle(); ++i) {
      f.Step();
    }
    Check(f.axis.idle(), "cogging test reaches idle before reconfiguration");
    f.sample.pwm_enabled = f.sample.pwm_armed = false;
  };
  start_and_check(0.2f);

  config.cogging_scale_a = 0.4f;
  for (auto& point : config.cogging) {
    point = -16384;
  }
  Check(f.axis.Configure(config), "refresh both cogging table and scale");
  Check(Off(f.Step()), "reconfiguration establishes a new idle observation");
  start_and_check((0.4f / 32767.0f) * -16384.0f);

  config.cogging_scale_a = 0.0f;
  Check(f.axis.Configure(config),
        "turn off cogging scale without disabling the table");
  Check(Off(f.Step()), "observe after zero scale reconfiguration");
  start_and_check(0.0f);
}

void TestPositionCommands() {
  AxisFixture f(MotorConfig(), 0, kCounts - 1024);
  Check(f.Request(AxisRequestKind::kStartPosition), "enter position hold");
  f.Enable();
  f.Run(24);
  Near(f.axis.status().current.iq_target_a, 0.0f, 1e-6f, "hold initializes to measured position");
  Check(f.Request(AxisRequestKind::kMove, 0.25f), "request forward move across encoder zero");
  f.Run(24);
  Near(f.axis.status().current.iq_target_a, 0.25f, 1e-5f, "forward position error gives positive current");
  f.sample.encoder_raw = 1024;
  f.Run(24);
  Check(f.axis.status().position.whole_turns == 1, "position feedback preserves a whole turn at the encoder wrap");
  Near(f.axis.status().current.iq_target_a, 0.125f, 1e-5f, "crossing encoder zero reduces forward position error");
  Check(f.Request(AxisRequestKind::kMove, -0.5f), "move request is relative to present feedback");
  f.Run(24);
  Near(f.axis.status().current.iq_target_a, -0.5f, 1e-5f, "reverse position target across zero retains sign and magnitude");
  Check(f.Request(AxisRequestKind::kMove, 0.0f), "hold at new position");
  Check(f.Request(AxisRequestKind::kVelocity, 5.0f) && !f.Request(AxisRequestKind::kVelocity, 31.0f),
        "velocity target respects the configured limit");
  f.Run(200);
  Near(f.axis.status().current.iq_target_a, 0.05f, 0.006f, "velocity mode advances the position reference over wall time");
  Check(f.Request(AxisRequestKind::kVelocity, 0.0f), "zero velocity retains the advanced reference");
  f.Run(24);
  Near(f.axis.status().current.iq_target_a, 0.05f, 1e-5f, "advanced target is held after setting zero velocity");
}

void TestTrajectoryAndFollowingError() {
  auto config = MotorConfig();
  config.trajectory_velocity_turns_s = 1.0f;
  config.trajectory_accel_turns_s2 = 8.0f;
  AxisFixture f(config, 0, kCounts - 1024);
  Check(f.Request(AxisRequestKind::kStartPosition), "start trajectory position mode");
  f.Enable();
  Check(f.Request(AxisRequestKind::kMove, 0.25f), "start a trajectory across the encoder wrap");
  f.Run(200);
  Check(f.axis.status().reference_velocity_turns_s > 0.0f &&
        f.axis.status().reference_velocity_turns_s < 0.1f, "move starts with bounded acceleration");
  f.Run(5400);
  Check(f.axis.status().reference_velocity_turns_s > 0.0f &&
        f.axis.status().reference_velocity_turns_s < 0.9f, "profile brakes before the destination");
  f.Run(3800);
  Near(f.axis.status().reference_velocity_turns_s, 0.0f, 1e-6f, "move ends at zero velocity");
  Near(f.axis.status().following_position_error_turns, -0.25f, 1e-6f, "trajectory holds the exact multi-turn goal");
  Check(!f.Request(AxisRequestKind::kVelocity,
                   config.velocity_limit_turns_s + 1.0f),
        "velocity command above the hard limit is rejected");
  Check(f.Request(AxisRequestKind::kVelocity, 1.2f),
        "velocity command accepted above the move speed limit");
  f.Run(4000);
  Near(f.axis.status().reference_velocity_turns_s, 1.2f, 1e-6f,
       "velocity reaches its own target");
  Check(f.Request(AxisRequestKind::kMove, -0.25f), "retarget the running trajectory in reverse");
  f.Run(200);
  Check(f.axis.status().reference_velocity_turns_s > 0.8f, "retargeting preserves bounded deceleration");
  f.Run(24000);
  Near(f.axis.status().following_position_error_turns, 0.25f, 1e-6f, "retarget remains relative to actual measured position");
  Near(f.axis.status().reference_velocity_turns_s, 0.0f, 1e-6f, "reverse move ends at zero velocity");

  auto velocity_config = config;
  velocity_config.trajectory_velocity_turns_s = 0.0f;
  velocity_config.soft_min_turns = -0.25f;
  velocity_config.soft_max_turns = 0.25f;
  AxisFixture velocity(velocity_config);
  Check(velocity.Request(AxisRequestKind::kSetPositionReference),
        "establish the soft travel reference");
  Check(velocity.Request(AxisRequestKind::kStartPosition),
        "start with only an acceleration limit");
  velocity.Enable();
  Check(velocity.Request(AxisRequestKind::kVelocity, -0.6f),
        "accept reverse velocity without a move speed limit");
  velocity.Run(200);
  Check(velocity.axis.status().reference_velocity_turns_s < 0.0f &&
            velocity.axis.status().reference_velocity_turns_s > -0.1f,
        "reverse velocity ramps using acceleration alone");
  velocity.Run(2000);
  Near(velocity.axis.status().reference_velocity_turns_s, -0.6f, 1e-6f,
       "reverse ramp reaches the requested speed");
  Check(velocity.Request(AxisRequestKind::kMove, 0.25f),
        "switch to a move with planning disabled");
  velocity.Run(25);
  Near(velocity.axis.status().following_position_error_turns, -0.25f, 1e-6f,
       "unprofiled move holds its exact goal");
  Near(velocity.axis.status().reference_velocity_turns_s, 0.0f, 1e-6f,
       "unprofiled move clears the velocity reference");
  Check(velocity.Request(AxisRequestKind::kVelocity, -0.6f),
        "travel toward the lower soft limit");
  velocity.Run(24000);
  Near(velocity.axis.status().following_position_error_turns, 0.25f, 1e-6f,
       "velocity reference stops at the soft travel boundary without a move "
       "speed limit");
  Near(velocity.axis.status().reference_velocity_turns_s, 0.0f, 1e-6f,
       "velocity reference settles at zero on the soft limit");

  config.following_position_turns = 0.1f;
  config.following_timeout_ms = 5;
  config.trajectory_accel_turns_s2 = 0.0f;
  AxisFixture stalled(config);
  Check(stalled.Request(AxisRequestKind::kStartPosition), "start position with following protection");
  stalled.Enable();
  Check(stalled.Request(AxisRequestKind::kMove, 0.2f), "apply error threshold test move");
  stalled.Run(40);
  Check(stalled.Request(AxisRequestKind::kMove, 0.0f), "recover from a brief tracking error");
  stalled.Run(40);
  Check(stalled.Request(AxisRequestKind::kMove, 0.2f), "apply sustained tracking error");
  stalled.Run(70);
  AxisOutput fault_output;
  for (unsigned j = 0;
       j < 80 && stalled.axis.status().fault == AxisFault::kNone; ++j) {
    fault_output = stalled.Step();
  }
  Check(stalled.axis.status().fault == AxisFault::kFollowingError &&
            Off(fault_output),
        "a following fault disables the bridge before this sample can commit");
  Near(stalled.axis.status().following_position_error_turns, -0.2f, 1e-6f, "fault retains signed tracking error");

  config.following_position_turns = 0.0f;
  config.following_velocity_turns_s = 0.5f;
  AxisFixture slow(config);
  Check(slow.Request(AxisRequestKind::kStartPosition), "start before testing speed following error");
  slow.Enable();
  Check(slow.Request(AxisRequestKind::kVelocity, 1.0f), "request velocity while the rotor remains stationary");
  slow.Run(80);
  for (unsigned j = 0; j < 70 && slow.axis.status().fault == AxisFault::kNone; ++j) { slow.Step(); }
  Check(slow.axis.status().fault == AxisFault::kFollowingError, "velocity-only following threshold can trip");
  Near(slow.axis.status().following_velocity_error_turns_s, -1.0f, 1e-6f, "fault retains signed speed error");

  config.trajectory_accel_turns_s2 = 8.0f;
  config.command_timeout_ms = 4;
  AxisFixture remote(config);
  Check(remote.Request(AxisRequestKind::kStartPosition, 0.0f, true), "start trajectory under remote supervision");
  remote.Enable();
  Check(remote.Request(AxisRequestKind::kMove, 0.25f), "start a remote trajectory without a heartbeat");
  remote.Run(79);
  Check(Off(remote.Step()) && remote.axis.status().fault == AxisFault::kCommandTimeout,
        "an unfinished trajectory cannot extend the remote deadline");
}

void TestPositionDifferenceAcrossInt32Range() {
  constexpr std::int64_t origin = std::int64_t{1} << 40;
  constexpr auto difference = AxisControllerTestAccess::PositionDifference;
  Near(difference(origin + 123, 0.25f, origin, 0.75f), 122.5f, 0.0f,
       "large positive coordinates retain narrow positive differences and "
       "fractions");
  Near(difference(-origin - 123, 0.75f, -origin, 0.25f), -122.5f, 0.0f,
       "large negative coordinates retain narrow negative differences and "
       "fractions");
  constexpr std::int64_t wide = std::int64_t{1} << 33;
  Near(difference(origin + wide, 0.25f, origin, 0.75f),
       static_cast<float>(wide), 0.0f,
       "positive differences outside int32 still use the wide conversion");
  Near(difference(-origin - wide, 0.75f, -origin, 0.25f),
       static_cast<float>(-wide), 0.0f,
       "negative differences outside int32 still use the wide conversion");
}

void TestPositionAdvanceFastPath() {
  using State = AxisControllerTestAccess::PositionState;
  const auto reference_advance = [](State& state, float turns) {
    const float step = turns + state.roundoff;
    const float value = state.fraction + step;
    const float integer = std::floor(value);
    state.roundoff = step - (value - state.fraction);
    state.whole += static_cast<std::int64_t>(integer);
    state.fraction = value - integer;
    state.roundoff += value - (state.fraction + integer);
  };
  const auto check_step = [&](State& expected, State& actual, float turns,
                              const char* label) {
    reference_advance(expected, turns);
    AxisControllerTestAccess::AdvancePosition(actual, turns);
    Check(
        actual.whole == expected.whole &&
            !std::memcmp(&actual.fraction, &expected.fraction, sizeof(float)) &&
            !std::memcmp(&actual.roundoff, &expected.roundoff, sizeof(float)),
        label);
  };

  // [0, 1)、[1, 2)、[-1, 0) 与宽输入路径逐位对齐 std::floor + int64_t 原实现。
  const float denorm = std::numeric_limits<float>::denorm_min();
  const float below_one = std::nextafter(1.0f, 0.0f);
  const float below_two = std::nextafter(2.0f, 0.0f);
  struct Case {
    State initial;
    float turns;
  };
  const Case cases[] = {
      {{0, 0.0f, 0.0f}, 0.0f},
      {{0, 0.0f, 0.0f}, -0.0f},
      {{0, -0.0f, 0.0f}, -0.0f},
      {{0, -0.0f, -0.0f}, -0.0f},
      {{0, 0.0f, 0.0f}, denorm},
      {{0, 0.0f, 0.0f}, 1e-9f},
      {{0, 0.25f, 0.0f}, 0.25f},
      {{0, 0.0f, 0.0f}, below_one},
      {{0, 0.0f, 0.0f}, 1.0f},
      {{0, 0.75f, 0.0f}, 0.5f},
      {{0, 0.0f, 0.0f}, below_two},
      {{0, 0.0f, 0.0f}, -1.0f},
      {{0, 0.0f, 0.0f}, -0.5f},
      {{0, 0.25f, 0.0f}, -0.5f},
      {{0, 0.0f, 0.0f}, -1e-10f},
      {{0, 0.0f, 0.0f}, -denorm},
      {{0, 0.0f, 0.0f}, -below_one},
      {{0, 0.5f, 0.0f}, 2.0f},
      {{0, 0.5f, 0.0f}, -2.0f},
      {{std::int64_t{1} << 40, 0.25f, 0.0f}, 123.75f},
      {{-(std::int64_t{1} << 40), 0.75f, 0.0f}, -123.75f},
      {{10, 0.25f, 0.0f}, 1e6f},
      {{-10, 0.75f, 0.0f}, -1e6f},
      {{0, 0.5f, 0.0f}, 1e9f},
      {{0, 0.5f, 0.0f}, -1e9f},
  };
  for (const auto& entry : cases) {
    State expected = entry.initial;
    State actual = entry.initial;
    check_step(expected, actual, entry.turns,
               "Position::Advance matches reference across all branches");
  }

  // 极小负值加 1 舍入为 1.0 时，roundoff 必须保留 -1e-10f 供后续步骤恢复。
  State tiny_neg_expected{5, 0.0f, 0.0f};
  State tiny_neg_actual{5, 0.0f, 0.0f};
  check_step(tiny_neg_expected, tiny_neg_actual, -1e-10f,
             "tiny negative cross-zero preserves roundoff");
  Check(tiny_neg_actual.whole == 4 && tiny_neg_actual.fraction == 1.0f &&
            tiny_neg_actual.roundoff == -1e-10f,
        "tiny negative step stores exact negative residual in roundoff");
  check_step(tiny_neg_expected, tiny_neg_actual, 1e-10f,
             "subsequent positive step cancels tiny negative residual");
  Check(tiny_neg_actual.whole == 5 && tiny_neg_actual.fraction == 0.0f,
        "tiny negative residual cancels cleanly back to whole=5");

  // 慢速小增量累计（20 万次 ±1e-9）不被 float 精度吞掉。
  for (const float delta : {1e-9f, -1e-9f}) {
    for (const float start_fraction : {0.0f, 0.75f}) {
      State expected{100, start_fraction, 0.0f};
      State actual{100, start_fraction, 0.0f};
      for (unsigned i = 0; i < 200000; ++i) {
        check_step(expected, actual, delta,
                   "slow sub-ulp accumulation matches reference");
      }
      const double total = static_cast<double>(actual.whole - 100) +
                           static_cast<double>(actual.fraction) +
                           static_cast<double>(actual.roundoff) -
                           static_cast<double>(start_fraction);
      Near(static_cast<float>(total), 200000.0f * delta, 1e-6f,
           "slow accumulation preserves total sub-ulp displacement");
    }
  }

  // 正负交错、跨零及宽跳变混合序列。
  State mixed_expected{0, 0.0f, 0.0f};
  State mixed_actual{0, 0.0f, 0.0f};
  const float sequence[] = {1e-8f, -3e-8f, 0.9999f, 0.0002f, -0.0003f,
                            -1.0f, 3.5f,   -7.25f,  1e-9f};
  for (unsigned round = 0; round < 50; ++round) {
    for (const float delta : sequence) {
      check_step(mixed_expected, mixed_actual, delta,
                 "mixed cross-zero and wide sequence matches reference");
    }
  }

  // 无轨迹且无参考曲线时，仍须在每拍（而非仅 1 kHz 外环拍）推进规划位置。
  auto per_tick_config = MotorConfig();
  per_tick_config.trajectory_accel_turns_s2 = 0.0f;
  per_tick_config.trajectory_velocity_turns_s = 0.0f;
  AxisFixture f(per_tick_config);
  Check(f.Request(AxisRequestKind::kStartPosition),
        "start non-trajectory position mode");
  f.Enable();
  const auto before = AxisControllerTestAccess::TargetPosition(f.axis);
  Check(f.Request(AxisRequestKind::kVelocity, 2.0f),
        "set velocity without trajectory");
#if PHASECHORD_DEFER_POSITION_OUTER
  const auto pre_commit = f.Step(SoftwareSinCos, false);
  Check(pre_commit.commit && pre_commit.advance_position_outer,
        "non-trajectory position step requests outer update on commit");
  const auto before_commit = AxisControllerTestAccess::TargetPosition(f.axis);
  Check(before_commit.whole == before.whole &&
            before_commit.fraction == before.fraction,
        "deferred outer does not advance target before PWM commit");
  Check(f.AfterPwmCommit(), "commit advances per-tick non-trajectory outer");
#else
  Check(f.Step().commit, "non-trajectory position step commits");
#endif
  const auto after = AxisControllerTestAccess::TargetPosition(f.axis);
  const float delta_turns = AxisControllerTestAccess::PositionDifference(
      after.whole, after.fraction, before.whole, before.fraction);
  Near(
      delta_turns, 2.0f * f.sample.pwm_dt, 1e-7f,
      "non-trajectory velocity still advances target on the first 20 kHz tick");
}

#if PHASECHORD_DEFER_POSITION_OUTER
void TestPositionOuterAfterPwmCommit() {
  auto config = MotorConfig();
  config.trajectory_velocity_turns_s = 1.0f;
  config.trajectory_accel_turns_s2 = 8.0f;
  AxisFixture f(config);
  Check(
      f.Request(AxisRequestKind::kStartPosition) &&
          f.Request(AxisRequestKind::kVelocity, 1.0f),
      "start position mode and request a trajectory before opening the bridge");
  for (unsigned i = 0; i < 24; ++i) {
    const auto output = f.Step();
    Check(output.enable && !output.commit && !output.advance_position_outer,
          "unarmed PWM does not report an outer-loop action");
  }
  Near(f.axis.status().reference_velocity_turns_s, 0.0f, 0.0f,
       "the trajectory does not advance with the bridge off");
  f.sample.pwm_enabled = true;

  bool advanced = false;
  for (unsigned i = 0; i < 24 && !advanced; ++i) {
    const auto output = f.Step(SoftwareSinCos, false);
    Check(output.commit && output.advance_position_outer,
          "position asks to advance only after a successful commit");
    Near(f.axis.status().reference_velocity_turns_s, 0.0f, 0.0f,
         "the uncommitted sample uses the previous reference");
    Check(f.AfterPwmCommit(),
          "apply the position action after the simulated CCR write");
    advanced = f.axis.status().reference_velocity_turns_s > 0.0f;
  }
  Check(advanced,
        "a successfully committed outer-loop sample publishes the new "
        "trajectory reference");
  Near(f.axis.status().current.iq_target_a, 0.0f, 0.0f,
       "the update cannot change the Iq already committed");
  const auto next_output = f.Step(SoftwareSinCos, false);
  Check(next_output.commit && f.axis.status().current.iq_target_a > 0.0f,
        "the following PWM sample consumes the just-published outer-loop Iq");

  Check(!f.AfterPwmCommit(G431_FAULT_BREAK) &&
            f.axis.status().state == AxisState::kFault &&
            f.axis.status().fault == AxisFault::kBoard &&
            f.axis.status().fault_cycle == f.sample.cycle &&
            !f.sample.pwm_enabled && !f.sample.pwm_armed,
        "a late board fault is latched on this sample and the actuator closes "
        "the bridge");
  Check(Off(f.Step()), "faulted position cannot keep generating PWM");
}
#endif

void TestSlowTrajectoryAtDifferentLoopRates() {
  for (const unsigned hz : {20000U, 30000U, 40000U}) {
    auto config = MotorConfig(hz);
    config.trajectory_velocity_turns_s = 0.00001f;
    config.trajectory_accel_turns_s2 = 0.001f;
    AxisFixture f(config, 0, kCounts - 1);
    Check(f.Request(AxisRequestKind::kStartPosition), "start a very slow profile near encoder zero");
    f.Enable();
    // 目标略大于一个编码器计数（1/16384 圈），迫使增量跨过零位。
    Check(f.Request(AxisRequestKind::kMove, 0.000065f), "profile eventually crosses encoder zero");
    for (unsigned j = 0; j < hz * 7; ++j) {
      const float previous_position_error = f.axis.status().following_position_error_turns;
      Check(f.Step().commit, "slow profile stays active at every carrier rate");
      Check(std::abs(f.axis.status().reference_acceleration_turns_s2) <= config.trajectory_accel_turns_s2 + 1e-8f,
            "acceleration is bounded with rate-dependent outer periods");
      Check(std::abs(f.axis.status().following_position_error_turns - previous_position_error) < 1e-7f,
            "profile is continuous across the whole-turn boundary");
    }
    Near(f.axis.status().following_position_error_turns, -0.000065f, 8e-8f,
         "tiny increments accumulate and reach the goal across encoder zero");
    Near(f.axis.status().reference_velocity_turns_s, 0.0f, 1e-8f, "tiny move settles without hunting");
  }
}

void TestSoftTravelAndFeedforward() {
  auto config = MotorConfig();
  config.soft_min_turns = -0.25f;
  config.soft_max_turns = 0.25f;
  AxisFixture f(config, 0, kCounts - 1024);
  Check(!f.Request(AxisRequestKind::kStartPosition), "soft travel requires an explicit reference");
  AxisRequest pwm{AxisRequestKind::kPwmTest};
  pwm.duration_ms = 1;
  Check(!f.axis.Request(pwm, f.sample), "direct PWM is refused with soft travel limits");
  Check(f.Request(AxisRequestKind::kSetPositionReference, 0.125f), "establish a known referenced position while idle");
  Check(f.Request(AxisRequestKind::kStartPosition), "start after referencing the axis");
  f.Enable();
  Check(!f.Request(AxisRequestKind::kSetPositionReference), "active position reference cannot be changed");
  Check(!f.Request(AxisRequestKind::kFeedforwardTorque, 3.0f) &&
        f.Request(AxisRequestKind::kFeedforwardTorque, 0.1f), "position feedforward observes the torque limit");
  f.Run(24);
  Near(f.axis.status().current.iq_target_a, 0.2f, 1e-6f, "position torque feedforward reaches Iq command");
  Check(f.Request(AxisRequestKind::kFeedforwardTorque, 0.0f) &&
        f.Request(AxisRequestKind::kMove, 0.5f), "command move past the positive soft stop");
  f.Run(24);
  Near(f.axis.status().following_position_error_turns, -0.125f, 1e-6f, "soft stop bounds the position goal");
  f.sample.encoder_raw = 1024;
  Check(f.Request(AxisRequestKind::kFeedforwardTorque, 0.5f), "command outward torque to exercise the soft clamp");
  f.Run(24);
  Near(f.axis.status().referenced_position_turns, 0.25f, 1e-6f, "referenced coordinate remains continuous at the wrap");
  Near(f.axis.status().current.iq_target_a, 0.0f, 1e-6f, "soft stop clamps outward torque at the boundary");
  Check(f.Request(AxisRequestKind::kFeedforwardTorque, -0.5f), "command inward feedforward torque");
  f.Run(24);
  Near(f.axis.status().current.iq_target_a, -1.0f, 1e-6f, "soft stop permits return torque");
  f.sample.encoder_valid = false;
  Check(Off(f.Step()) && !f.axis.status().position_reference_valid, "loss of continuity clears the travel reference");
  f.sample.encoder_valid = true;
  f.sample.pwm_enabled = false;
  Check(Off(f.Step()) && f.Request(AxisRequestKind::kClear) &&
        !f.Request(AxisRequestKind::kStartCurrent), "fault clear requires a new travel reference before start");

  Check(f.Request(AxisRequestKind::kSetPositionReference, 0.5f) &&
            f.Request(AxisRequestKind::kStartCurrent),
        "soft travel permits a restart outside the positive bound after "
        "referencing");
  f.Enable();
  Check(f.Request(AxisRequestKind::kCurrentTarget, 3.0f), "request directly commanded outward current");
  f.Run(1);
  Near(f.axis.status().current.iq_target_a, 0.0f, 1e-6f, "direct Iq control still clamps outward current beyond the limit");
  Check(f.Request(AxisRequestKind::kCurrentTarget, -3.0f), "request directly commanded return current");
  f.Run(1);
  Near(f.axis.status().current.iq_target_a, -3.0f, 1e-6f, "direct current permits return from beyond the limit");
  Check(f.Request(AxisRequestKind::kStop), "stop directly commanded return current");
  f.Run(1);
  Check(f.axis.status().current.iq_target_a < 0.0f && f.axis.status().current.iq_target_a > -3.0f,
        "normal stop ramps current without enabling outward torque");
  Check(f.Request(AxisRequestKind::kEmergencyStop) && Off(f.Step()), "emergency stop disables even during return");
}

// 24 拍覆盖首个 1 kHz 外环周期、不到第二个，返回值只反映首个外环拍的 Iq 目标。
float FirstOuterIq(AxisFixture& f) {
  Check(f.Request(AxisRequestKind::kStartPosition), "start position mode");
  f.Enable();
  f.Run(24);
  return f.axis.status().current.iq_target_a;
}

void StopToIdle(AxisFixture& f) {
  Check(f.Request(AxisRequestKind::kStop), "request a stop");
  for (unsigned i = 0; i < 2000 && !f.axis.idle(); ++i) {
    f.Step();
  }
  Check(f.axis.idle(), "stop returns the axis to idle");
  f.sample.pwm_enabled = false;
}

void TestTorqueFeedforwardPreset() {
  constexpr auto kFeedforward = AxisRequestKind::kFeedforwardTorque;
  const auto config = MotorConfig();
  constexpr float kPresetIq = 0.2f;  // 0.1 N·m / 0.5 N·m/A。
  {
    AxisFixture f(config);
    Check(!f.Request(kFeedforward, 2.01f) &&
              !f.Request(kFeedforward, std::numeric_limits<float>::quiet_NaN()),
          "idle preset observes the torque limit and rejects non-finite input");
    Check(f.Request(kFeedforward, 0.1f), "idle accepts a torque preset");
    Check(f.axis.idle() && Off(f.Step()), "torque preset keeps the bridge off");
    Near(FirstOuterIq(f), kPresetIq, 1e-6f,
         "preset torque applies on the first outer tick");
    Check(f.Request(AxisRequestKind::kStop), "stop after a preset start");
    Check(!f.Request(kFeedforward, 0.1f),
          "stop ramp rejects torque feedforward");
    StopToIdle(f);
    Near(FirstOuterIq(f), 0.0f, 1e-6f, "stop clears torque feedforward");
  }
  {
    AxisFixture f(config);
    Check(f.Request(kFeedforward, 0.1f, true), "remote preset while idle");
    AxisRequest start{AxisRequestKind::kStartPosition};
    start.remote = true;
    Check(f.axis.Request(start, f.sample), "remote position start");
    f.Enable();
    f.Run(24);
    Near(f.axis.status().current.iq_target_a, kPresetIq, 1e-6f,
         "remote start applies the preset");
  }
  {
    AxisFixture f(config);
    Check(f.Request(kFeedforward, 0.1f) &&
              f.Request(AxisRequestKind::kEmergencyStop),
          "fault after a torque preset");
    Check(!f.Request(kFeedforward, 0.1f), "fault rejects torque feedforward");
    f.Step();
    Check(f.Request(AxisRequestKind::kClear), "clear the fault");
    Near(FirstOuterIq(f), 0.0f, 1e-6f, "fault clears the torque preset");
  }
  {
    AxisFixture f(config);
    Check(f.Request(kFeedforward, 0.1f) && f.Request(AxisRequestKind::kStop),
          "stop while idle");
    Near(FirstOuterIq(f), 0.0f, 1e-6f, "idle stop clears the torque preset");
  }
  {
    AxisFixture f(config);
    Check(f.Request(kFeedforward, 0.1f) && f.axis.Configure(config),
          "reconfigure after a torque preset");
    f.Step();
    Near(FirstOuterIq(f), 0.0f, 1e-6f,
         "reconfiguration clears the torque preset");
  }
  {
    AxisFixture f(config);
    Check(f.Request(kFeedforward, 0.1f) &&
              f.Request(AxisRequestKind::kStartCurrent),
          "start another mode after a torque preset");
    f.Enable();
    Check(!f.Request(kFeedforward, 0.1f),
          "current mode rejects torque feedforward");
    StopToIdle(f);
    Near(FirstOuterIq(f), 0.0f, 1e-6f,
         "starting another mode discards the torque preset");
  }
  {
    AxisFixture f(config);
    AxisRequest pwm{AxisRequestKind::kPwmTest};
    pwm.duration_ms = 1;
    Check(f.Request(kFeedforward, 0.1f) && f.axis.Request(pwm, f.sample),
          "direct PWM after a torque preset");
    f.Enable();
    for (unsigned i = 0; i < 40 && !f.axis.idle(); ++i) {
      f.Step();
    }
    Check(f.axis.idle(), "direct PWM expires to idle");
    f.sample.pwm_enabled = false;
    Near(FirstOuterIq(f), 0.0f, 1e-6f, "direct PWM discards the torque preset");
  }
  {
    AxisFixture f(config);
    AxisControllerTestAccess::SetCalibrationPending(f.axis, true);
    Check(!f.Request(kFeedforward, 0.1f),
          "unconsumed calibration would clear the preset, so reject it");
  }
}

void TestIqSlewAndDirectionalSpeedLimit() {
  auto config = MotorConfig();
  config.iq_slew_a_s = 100.0f;
  config.soft_velocity_turns_s = 10.0f;
  config.soft_min_turns = -1.0f;
  config.soft_max_turns = 1.8f;
  config.pll_filter_hz = 200.0f;
  AxisFixture f(config);
  Check(f.Request(AxisRequestKind::kSetPositionReference) &&
        f.Request(AxisRequestKind::kStartCurrent) && f.Request(AxisRequestKind::kCurrentTarget, 2.0f),
        "start with optional Iq slew");
  f.Enable();
  f.Run(19);
  Near(f.axis.status().current.iq_target_a, 0.1f, 1e-6f, "Iq slew uses the actual carrier interval");
  for (unsigned j = 1; j < 1000; ++j) {
    f.sample.encoder_raw = static_cast<uint16_t>(std::lround(j * 20.0f * f.sample.pwm_dt * kCounts)) & (kCounts - 1);
    Check(f.Step().commit, "approach the positive soft speed threshold without hard trip");
  }
  Check(f.Request(AxisRequestKind::kCurrentTarget, 4.0f), "request accelerating torque");
  for (unsigned j = 1000; j < 1600; ++j) {
    f.sample.encoder_raw = static_cast<uint16_t>(std::lround(j * 20.0f * f.sample.pwm_dt * kCounts)) & (kCounts - 1);
    Check(f.Step().commit, "directional speed limiter keeps the bridge enabled");
  }
  Near(f.axis.status().current.iq_target_a, 2.0f, 0.05f, "soft speed folds only accelerating torque");
  for (unsigned j = 1600; j < 1900; ++j) {
    f.sample.encoder_raw = static_cast<uint16_t>(std::lround(j * 20.0f * f.sample.pwm_dt * kCounts)) & (kCounts - 1);
    Check(f.Step().commit, "the bridge remains enabled for braking torque");
  }
  Near(f.axis.status().current.iq_target_a, 0.0f, 1e-6f, "soft travel removes outward torque during speed foldback");
  Check(f.Request(AxisRequestKind::kCurrentTarget, -4.0f), "request full braking torque");
  for (unsigned j = 1900; j < 3600; ++j) {
    f.sample.encoder_raw = static_cast<uint16_t>(std::lround(j * 20.0f * f.sample.pwm_dt * kCounts)) & (kCounts - 1);
    Check(f.Step().commit, "opposing torque is permitted during motion");
  }
  Near(f.axis.status().current.iq_target_a, -4.0f, 1e-6f, "speed foldback leaves braking current available");
}

void TestLoopTiming() {
  const unsigned rates[] = {20000, 30000, 40000};
  for (const auto hz : rates) {
    auto config = MotorConfig(hz);
    AxisFixture current(config);
    Check(current.Request(AxisRequestKind::kStartCurrent) &&
          current.Request(AxisRequestKind::kCurrentTarget, 1.0f), "apply current reference at each PWM rate");
    current.Enable();
    const float initial_vq = current.axis.status().current.vq_v;
    const auto initial_tick = current.sample.current_tick;
    current.Run(hz / 500);
    const float elapsed = static_cast<float>(current.sample.current_tick - initial_tick) / G431_TIM2_HZ;
    const float expected_rise = kTwoPi * config.current_bandwidth_hz * config.phase_resistance_ohm * elapsed;
    Near(current.axis.status().current.vq_v - initial_vq, expected_rise, 1e-5f,
         "current PI uses the actual carrier period reported by the board");

    config.position_ki = 2.0f;
    config.position_integral_limit_nm = 1.0f;
    AxisFixture f(config);
    Check(f.Request(AxisRequestKind::kStartPosition), "start position mode at each PWM rate");
    f.Enable();
    Check(f.Request(AxisRequestKind::kMove, 0.25f), "apply constant position error for scheduler test");
    const auto start = f.sample.current_tick;
    auto last_update = start;
    float previous = f.axis.status().current.iq_target_a;
    unsigned updates = 0;
    // 外环 1 kHz 由累计实际载波时间触发，允许一个 PWM 周期的抖动。
    while (f.sample.current_tick - start < G431_TIM2_HZ / 10) {
      Check(f.Step().commit, "current loop continues between scheduled outer steps");
      const float target = f.axis.status().current.iq_target_a;
      if (target != previous) {
        const uint32_t elapsed = f.sample.current_tick - last_update;
        Check(elapsed >= G431_TIM2_HZ / 1000 - f.timing.period &&
                  elapsed <= G431_TIM2_HZ / 1000 + f.timing.period,
              "each outer update stays within one PWM cycle of the 1 kHz "
              "interval");
        ++updates;
        last_update = f.sample.current_tick;
        previous = target;
      }
    }
    Check(updates >= 99 && updates <= 101, "roughly 100 outer updates occur in 100 ms at every PWM rate");
    Near(previous, 0.35f, 0.002f, "position integration uses actual elapsed time at every PWM rate");
  }
}

unsigned sincos_calls;

std::array<float, 2> sincos_arguments{};
ServoSinCos CountSinCos(float radians) {
  if (sincos_calls < sincos_arguments.size()) {
    sincos_arguments[sincos_calls] = radians;
  }
  ++sincos_calls;
  return SoftwareSinCos(radians);
}

ServoSinCos InvalidSinCos(float) {
  return {std::numeric_limits<float>::quiet_NaN(), 1.0f};
}

void TestPreviousCycleEncoderFrames() {
  auto config = MotorConfig();
  config.pll_filter_hz = 400.0f;
  config.pole_pairs = 7;
  config.electrical_offset_rad = -0.35f;
  config.angle_delay_us = 4.0f;
  constexpr uint32_t period = G431_TIM2_HZ / 20000;
  constexpr uint32_t encoder_age = 3 * period / 5;
  constexpr uint32_t sensor_delay = 4 * (G431_TIM2_HZ / 1000000);
  constexpr uint32_t start_tick = UINT32_MAX - 5 * period + 200;
  constexpr uint16_t start_raw = kCounts - 10;
  AxisFixture f(config, start_tick, start_raw,
                -static_cast<int32_t>(encoder_age));
  Check(f.Request(AxisRequestKind::kStartCurrent),
        "start with a valid earlier encoder frame");
  f.Enable();
  Check(f.Request(AxisRequestKind::kCurrentTarget, 0.25f),
        "set target for delayed angle test");

  PositionEstimatorConfig estimator_config;
  estimator_config.tick_hz = G431_TIM2_HZ;
  estimator_config.pll_filter_hz = config.pll_filter_hz;
  estimator_config.direction = static_cast<int8_t>(config.direction);
  estimator_config.pole_pairs = static_cast<uint16_t>(config.pole_pairs);
  estimator_config.electrical_offset_rad = config.electrical_offset_rad;
  PositionEstimator reference;
  // 开桥前保持原始角度不变，独立估计器可从最后一个静止帧开始。
  Check(reference.configure(estimator_config) &&
            reference.update(f.sample.encoder_raw,
                             f.sample.encoder_tick - sensor_delay, true),
        "initialize a stationary reference estimate");

  bool capture_wrapped_before_encoder = false;
  for (unsigned step = 1; step <= 40; ++step) {
    const uint32_t previous_encoder_tick = f.sample.encoder_tick;
    f.sample.encoder_raw =
        static_cast<uint16_t>((start_raw + step * 4u) % kCounts);
    sincos_calls = 0;
    const auto output = f.Step(CountSinCos);
    Check(output.commit && sincos_calls == 2,
          "new earlier frame drives both control angles");
    Check(f.sample.encoder_tick - previous_encoder_tick == period &&
              f.sample.current_tick - f.sample.encoder_tick == encoder_age,
          "each earlier frame retains its own timestamp");
    capture_wrapped_before_encoder |= f.sample.current_tick < encoder_age &&
                                      f.sample.encoder_tick > start_tick;
    const uint32_t angle_tick = f.sample.encoder_tick - sensor_delay;
    Check(reference.update(f.sample.encoder_raw, angle_tick, true),
          "feed each real frame once");
    const auto expected =
        reference.predict(f.sample.current_tick, f.sample.pwm_tick);
    Check(expected.valid && f.axis.status().position.angle_tick == angle_tick,
          "axis keeps the compensated encoder timestamp");
    Near(std::remainder(sincos_arguments[0] - expected.current_rad, kTwoPi),
         0.0f, 2e-5f, "current transforms at the present ADC tick");
    Near(std::remainder(sincos_arguments[1] - expected.pwm_rad, kTwoPi), 0.0f,
         2e-5f, "PWM transforms at the present output midpoint");
  }

  const auto& position = f.axis.status().position;
  Check(capture_wrapped_before_encoder && f.sample.encoder_raw < start_raw &&
            position.whole_turns == 1 && position.velocity_turns_s > 0.0f,
        "delayed measurements remain continuous across raw and TIM2 rollover");
  Check(std::abs(std::remainder(sincos_arguments[1] - sincos_arguments[0],
                                kTwoPi)) > 0.001f,
        "nonzero speed distinguishes the current and PWM angles");

  // 在相同运行初态分别模拟重放旧帧和收到一帧无效的新测量。
  for (const bool duplicate : {true, false}) {
    auto broken = f;
    ++broken.sample.cycle;
    broken.sample.current_tick += period;
    broken.sample.pwm_tick =
        G431_PwmMidpoint(&broken.timing, broken.sample.current_tick);
    if (!duplicate) {
      broken.sample.encoder_tick += period;
      broken.sample.encoder_valid = false;
    }
    sincos_calls = 0;
    const auto output = broken.axis.Step(broken.sample, CountSinCos);
    Check(Off(output) && sincos_calls == 0 &&
              broken.axis.status().fault == AxisFault::kEncoder &&
              broken.axis.status().fault_tick == broken.sample.current_tick &&
              !broken.axis.status().position.valid &&
              broken.axis.status().continuity_losses == 1,
          duplicate ? "duplicate earlier frame faults in the detecting cycle"
                    : "invalid earlier frame faults in the detecting cycle");
  }
}

void TestEncoderHandoffToCalibration() {
  auto config = MotorConfig();
  config.pll_filter_hz = 3000.0f;
  config.calibration_current_a = 1.0f;
  config.calibration_voltage_v = 0.5f;
  config.calibration_settle_s = 0.02f;
  config.angle_delay_us = 3.0f;
  constexpr uint32_t period = G431_TIM2_HZ / 20000;
  constexpr uint32_t sensor_delay = 3 * (G431_TIM2_HZ / 1000000);
  constexpr int32_t sync_offset = G431_TIM2_HZ / 1000000;
  AxisFixture f(config, 0, 1024);
  Check(f.Request(AxisRequestKind::kSetPositionReference, 0.25f),
        "record a reference during synchronous priming");
  f.SetEncoderOffsetTicks(-static_cast<int32_t>(3 * period / 5));
  for (unsigned step = 0; step < 4; ++step) {
    Check(Off(f.Step()) && f.axis.status().position.valid,
          "fresh prefetched frames preserve the high-bandwidth PLL while idle");
  }
  AxisRequest request{AxisRequestKind::kCalibrate};
  request.calibration = CalibrationKind::kResistance;
  Check(f.axis.Request(request, f.sample), "start calibration after prefetch");
  f.SetEncoderOffsetTicks(sync_offset);

  // 跨过预取直接提交同步帧，真实间隔超过 3000 Hz PLL 的有效范围。
  auto without_bridge = f;
  Check(Off(without_bridge.Step()) &&
            without_bridge.axis.status().fault == AxisFault::kEncoder,
        "switching to a synchronous frame without the bridge loses continuity");

  // 补交失败后由板层发布无效帧，本拍不能用下一次读数掩盖失效。
  auto bad_bridge = f;
  const uint32_t intermediate_tick = f.sample.encoder_tick + period;
  Check(!bad_bridge.axis.ObserveEncoder(f.sample.encoder_raw, intermediate_tick,
                                        false) &&
            !bad_bridge.axis.status().position_reference_valid &&
            bad_bridge.axis.status().continuity_losses == 1 &&
            bad_bridge.axis.status().state == AxisState::kCalibration,
        "invalid bridge clears tracking without advancing the control state");
  bad_bridge.sample.encoder_valid = false;
  Check(Off(bad_bridge.Step()) && !bad_bridge.axis.status().position.valid &&
            bad_bridge.axis.status().fault == AxisFault::kEncoder &&
            bad_bridge.axis.status().continuity_losses == 1,
        "invalid bridge remains invalid for this control frame");

  Check(f.axis.ObserveEncoder(f.sample.encoder_raw, intermediate_tick, true) &&
            f.axis.status().position.angle_tick ==
                intermediate_tick - sensor_delay &&
            f.axis.status().position_reference_valid &&
            f.axis.status().continuity_losses == 0 &&
            f.axis.status().state == AxisState::kCalibration,
        "the still-unconsumed prefetch bridges both real observation times");
  f.Enable();
  Check(f.axis.status().position.angle_tick ==
                f.sample.encoder_tick - sensor_delay &&
            f.axis.status().continuity_losses == 0 &&
            f.axis.status().position_reference_valid,
        "the subsequent synchronous observation preserves the reference");

  f.SetCurrent(0.2f, -0.1f);
  for (unsigned step = 0; step < 410 + config.pwm_hz / 1000; ++step) {
    Check(f.Step().commit, "entered synchronous resistance measurement");
  }
  const auto samples = f.axis.calibration_motion_diagnostics().samples;
  const float progress = f.axis.status().calibration_progress;
  Check(samples > 0 && progress > 0.0f,
        "fixture reached the resistance window");
  // 用已开始计数的窗口确认独立观测不会多记一次校准采样。
  Check(f.axis.ObserveEncoder(f.sample.encoder_raw,
                              f.sample.encoder_tick + period / 2, true),
        "accept a distinct intermediate observation");
  f.axis.UpdateCalibrationProgress();
  Check(f.axis.calibration_motion_diagnostics().samples == samples &&
            f.axis.status().calibration_progress == progress,
        "observation alone never advances calibration");
  Check(f.Step().commit &&
            f.axis.calibration_motion_diagnostics().samples == samples + 1 &&
            f.axis.status().calibration_progress > progress,
        "one synchronous control tick advances calibration once");
}

void TestVoltageCalibrationAngles() {
  for (auto kind :
       {CalibrationKind::kResistance, CalibrationKind::kInductance,
        CalibrationKind::kCommutation, CalibrationKind::kEncoderCorrection}) {
    auto config = MotorConfig();
    config.commutation_calibrated = 0;
    config.calibration_voltage_v = 1.0f;
    config.calibration_current_a = 1.0f;
    const bool sweeps = kind == CalibrationKind::kCommutation ||
                        kind == CalibrationKind::kEncoderCorrection;
    if (sweeps) {
      config.phase_resistance_ohm = config.phase_inductance_h = 0.0f;
    }
    AxisFixture f(config);
    AxisRequest calibrate{AxisRequestKind::kCalibrate};
    calibrate.calibration = kind;
    Check(f.axis.Request(calibrate, f.sample),
          "open-loop calibration starts without a commutation fit");

    const unsigned expected_calls = sweeps ? 1U : 0U;
    sincos_calls = 0;
    f.Enable(CountSinCos);
    Check(sincos_calls == expected_calls,
          "first calibration duty only computes the commanded sweep angle");

    if (!sweeps) {
      for (unsigned i = 2; i < config.pwm_hz / 1000; ++i) {
        const auto neutral = f.Step(CountSinCos);
        Check(neutral.commit && neutral.duty_a == 0.5f &&
                  neutral.duty_b == 0.5f && neutral.duty_c == 0.5f,
              "electrical calibration records a position reference at neutral "
              "duty");
      }
    }
    sincos_calls = 0;
    const auto output = f.Step(CountSinCos);
    Check(output.commit && !output.disable && !output.enable &&
              sincos_calls == expected_calls,
          "voltage calibration never computes feedback angles");
    for (float duty : {output.duty_a, output.duty_b, output.duty_c}) {
      Check(duty >= config.min_duty && duty <= 1.0f - config.min_duty,
            "calibration commits duty within the configured limits");
    }
    Check(output.duty_a > output.duty_b,
          "initial calibration voltage drives positive alpha");
    Near(output.duty_b, output.duty_c, 1e-6f,
         "initial calibration voltage leaves beta at zero");

    if (kind == CalibrationKind::kCommutation) {
      Check(
          Off(f.Step(InvalidSinCos)) &&
              f.axis.status().fault == AxisFault::kCalibration &&
              f.axis.status().calibration_failure ==
                  CalibrationFailure::kInvalidSample,
          "a nonfinite sweep angle faults the calibration and disables output");
    }
  }
}

void TestElectricalCalibrationHardOverspeed() {
  auto config = MotorConfig();
  config.calibration_voltage_v = 1.0f;
  config.calibration_current_a = 1.0f;
  config.pll_filter_hz = 400.0f;
  config.velocity_limit_turns_s = 0.1f;
  AxisFixture f(config);
  AxisRequest request{AxisRequestKind::kCalibrate};
  request.calibration = CalibrationKind::kResistance;
  Check(f.axis.Request(request, f.sample), "start R for overspeed test");
  f.Enable();
  f.Run(config.pwm_hz / 1000);
  f.sample.encoder_raw = 40;
  Check(Off(f.Step()) && f.axis.status().fault == AxisFault::kOverspeed &&
            f.axis.calibration_motion_diagnostics().position_span_counts == 0,
        "hard overspeed disables drive before the position range can trigger");
}

void TestCascadeSpeedAndPositionCommands() {
  auto config = MotorConfig();
  config.outer_loop_mode = AxisConfig::kOuterLoopCascade;
  config.pll_filter_hz = 100.0f;
  config.position_kp = 0.0f;
  config.following_position_turns = 0.0001f;
  config.following_timeout_ms = 4;
  config.trajectory_velocity_turns_s = 0.1f;
  AxisFixture unconfigured(config);
  const AxisRequest start{AxisRequestKind::kStartPosition};
  const char* reason =
      unconfigured.axis.ReadyBlocker(start, unconfigured.sample);
  Check(reason && std::strcmp(reason, "velocity_kp") == 0,
        "cascade startup requires a configured velocity gain");

  config.velocity_kp = 0.1f;
  AxisFixture speed(config);
  Check(speed.axis.Request(start, speed.sample),
        "cascade permits speed tuning before setting position gain");
  speed.Enable();
  auto combined = config;
  combined.outer_loop_mode = AxisConfig::kOuterLoopCombined;
  Check(!speed.axis.Configure(combined),
        "axis cannot change controller while powered");
  const AxisRequest move{AxisRequestKind::kMove, 0.1f};
  reason = nullptr;
  Check(!speed.axis.Request(move, speed.sample, &reason) && reason &&
            std::strcmp(reason, "cascade_position_kp") == 0,
        "cascade position command needs its own proportional gain");
  Check(speed.Request(AxisRequestKind::kVelocity, 0.3f),
        "direct speed command has its own given speed");
  speed.Run(200);
  Near(speed.axis.status().reference_velocity_turns_s, 0.3f, 1e-6f,
       "cascade speed reference ignores move speed cap");
  Check(speed.axis.status().following_position_error_turns == 0.0f &&
            speed.axis.status().current.iq_target_a > 0.0f,
        "velocity PI controls torque without accumulating a position error");
  Check(speed.Request(AxisRequestKind::kVelocity, 0.0f),
        "zero speed is still a direct velocity command");
  speed.Run(40);
  Near(speed.axis.status().current.iq_target_a, 0.0f, 1e-6f,
       "stopped shaft at zero speed does not chase position reference");

  config.cascade_position_kp = 2.0f;
  config.following_timeout_ms = 0;
  AxisFixture position(config);
  Check(position.axis.Request(start, position.sample),
        "start cascade position hold");
  position.Enable();
  Check(position.Request(AxisRequestKind::kVelocity, 0.3f),
        "switch cascade position hold to direct velocity");
  position.Run(200);
  Check(position.Request(AxisRequestKind::kMove, -0.1f),
        "switch cascade velocity to relative move");
  position.Run(40);
  Check(position.axis.status().current.iq_target_a < 0.0f,
        "position gain supplies a signed speed command after the switch");
}

AxisConfig CascadeConfig() {
  auto config = MotorConfig();
  config.outer_loop_mode = AxisConfig::kOuterLoopCascade;
  config.pll_filter_hz = 100.0f;
  config.velocity_kp = 0.2f;
  config.cascade_position_kp = 5.0f;
  config.trajectory_velocity_turns_s = 0.25f;
  config.velocity_limit_turns_s = 2.0f;
  return config;
}

void TestCascadeMotionPreparation() {
  const AxisRequest start{AxisRequestKind::kStartPosition};
  const AxisRequest move{AxisRequestKind::kMove, 0.1f};
  AxisRequest cogging{AxisRequestKind::kCalibrate};
  cogging.calibration = CalibrationKind::kCogging;
  for (int scenario = 0; scenario < 3; ++scenario) {
    auto config = CascadeConfig();
    if (scenario == 0) config.cascade_position_kp = 0.0f;
    if (scenario == 1) config.trajectory_velocity_turns_s = 0.0f;
    if (scenario == 2) {
      config.trajectory_velocity_turns_s = config.velocity_limit_turns_s;
    }
    config.following_position_turns = 0.001f;
    config.following_timeout_ms = 5;
    config.calibration_voltage_v = 1.0f;
    config.calibration_current_a = 1.0f;
    const char* blocker =
        scenario == 0 ? "cascade_position_kp" : "trajectory_velocity_turns_s";
    AxisFixture fixture(config);
    const auto* reason = fixture.axis.ReadyBlocker(cogging, fixture.sample);
    Check(reason && std::strcmp(reason, blocker) == 0,
          "cogging needs a prepared cascade position reference");
    Check(fixture.axis.Request(start, fixture.sample),
          "speed loop may start before position parameters are configured");
    fixture.Enable();
    fixture.sample.encoder_raw = 66;
    fixture.Run(220);
    Check(fixture.axis.status().following_position_error_turns == 0.0f,
          "speed-only startup skips position following before a command");
    reason = nullptr;
    Check(
        !fixture.axis.Request(move, fixture.sample, &reason) && reason &&
            std::strcmp(reason, blocker) == 0,
        "move requires position gain and an explicit cap below hard overspeed");
    Check(!fixture.Request(AxisRequestKind::kVelocity, 2.0f) &&
              !fixture.Request(AxisRequestKind::kVelocity, -2.0f) &&
              fixture.Request(AxisRequestKind::kVelocity, 1.9f),
          "cascade velocity references stay below the hard trip threshold");
  }

  auto config = MotorConfig();
  config.velocity_limit_turns_s = 2.0f;
  AxisFixture combined(config);
  Check(combined.axis.Request(start, combined.sample) &&
            combined.Request(AxisRequestKind::kVelocity, 2.0f),
        "combined velocity commands may still equal the hard trip threshold");
}

void TestMechanicsUpdatePreservesReference() {
  auto config = MotorConfig();
  // 速度参考须在 50 ms 内完成换向，否则测不到反向摩擦。
  config.trajectory_accel_turns_s2 = 200.0f;
  auto updated = config;
  updated.inertia_kg_m2 = 1.0e-3f;
  updated.friction_positive_nm = 0.05f;
  updated.friction_negative_nm = 0.08f;
  updated.friction_blend_turns_s = 0.5f;
  updated.viscous_nm_s_per_turn = 0.02f;

  AxisFixture f(config);
  Check(f.Request(AxisRequestKind::kSetPositionReference, 0.25f),
        "establish a reference before updating mechanics");
  // 空闲时外力转动 2.5 圈，确认保留的是多圈估计而非单圈角度。
  for (unsigned i = 0; i < 2500; ++i) {
    f.sample.encoder_raw = static_cast<std::uint16_t>(
        std::lround(0.001f * (i + 1) * kCounts) % kCounts);
    f.Step();
  }
  Near(f.axis.status().referenced_position_turns, 2.75f, 1e-4f,
       "idle rotation accumulates whole turns");
  const float position = f.axis.status().referenced_position_turns;
  Check(f.axis.UpdateMechanics(updated), "update mechanics while idle");
  f.Step();
  Check(f.axis.status().position_reference_valid &&
            f.axis.status().referenced_position_turns == position &&
            f.axis.status().continuity_losses == 0,
        "mechanics update keeps the multi-turn reference");

  // 与整份重配的控制器逐拍对照，两个方向都须使用同一组新参数。
  AxisFixture reference(updated, 0, f.sample.encoder_raw);
  AxisFixture previous(config, 0, f.sample.encoder_raw);
  for (auto* fixture : {&f, &reference, &previous}) {
    Check(fixture->Request(AxisRequestKind::kStartPosition),
          "start position mode after a mechanics update");
    fixture->Enable();
  }
  bool differs = false;
  for (const float speed : {2.0f, -2.0f}) {
    for (auto* fixture : {&f, &reference, &previous}) {
      Check(fixture->Request(AxisRequestKind::kVelocity, speed),
            "command velocity");
    }
    for (unsigned i = 0; i < 1000; ++i) {
      f.Run(1);
      reference.Run(1);
      previous.Run(1);
      const float iq = f.axis.status().current.iq_target_a;
      Near(iq, reference.axis.status().current.iq_target_a, 1e-4f,
           "mechanics update matches a full reconfiguration");
      differs |=
          std::abs(iq - previous.axis.status().current.iq_target_a) > 0.05f;
    }
    Near(f.axis.status().reference_velocity_turns_s, speed, 1e-4f,
         "velocity reference settles in each direction");
  }
  Check(differs, "updated mechanics change the feedforward current");
  Check(!f.axis.UpdateMechanics(config),
        "active control rejects a mechanics update");

  Check(f.Request(AxisRequestKind::kEmergencyStop) && Off(f.Step()) &&
            !f.axis.UpdateMechanics(config),
        "latched fault rejects a mechanics update");
  f.sample.pwm_enabled = false;
  f.Step();
  Check(f.Request(AxisRequestKind::kClear) && f.axis.Configure(updated) &&
            !f.axis.status().position_reference_valid,
        "full reconfiguration still invalidates the reference");
}

void TestCascadeVelocityFollowingAcrossCommands() {
  auto config = CascadeConfig();
  config.velocity_limit_turns_s = 10.0f;
  config.following_velocity_turns_s = 0.5f;
  config.following_timeout_ms = 5;
  AxisFixture fixture(config);
  const AxisRequest start{AxisRequestKind::kStartPosition};
  unsigned encoder_sample = 0;
  const auto advance_encoder = [&] {
    fixture.sample.encoder_raw = static_cast<std::uint16_t>(
        std::lround(2.0f * ++encoder_sample * fixture.sample.pwm_dt * kCounts));
  };
  // 使能前先让估计器收敛到外力拖动的 2 圈/s。
  for (unsigned i = 0; i < 500; ++i) {
    advance_encoder();
    fixture.Step();
  }
  Check(fixture.axis.Request(start, fixture.sample),
        "start for following test");
  fixture.Enable();
  for (unsigned i = 0;
       i < 400 && fixture.axis.status().fault == AxisFault::kNone; ++i) {
    if (i % 40 == 0) {
      const auto command =
          i % 80 == 0 ? AxisRequestKind::kVelocity : AxisRequestKind::kMove;
      Check(fixture.Request(command, 0.0f),
            "switch tracking commands every 2 ms");
    }
    advance_encoder();
    fixture.Step();
  }
  Check(fixture.axis.status().fault == AxisFault::kFollowingError &&
            fixture.axis.status().following_velocity_error_turns_s > 1.5f,
        "continuous speed following error trips despite command switches");
}

void TestCascadeFollowingTimersResetIndependently() {
  auto config = CascadeConfig();
  config.following_position_turns = 0.001f;
  config.following_velocity_turns_s = 0.5f;
  config.following_timeout_ms = 15;
  AxisFixture fixture(config);
  Check(fixture.Request(AxisRequestKind::kStartPosition),
        "start independent following test");
  fixture.Enable();
  Check(fixture.Request(AxisRequestKind::kMove, 0.1f),
        "begin position-only tracking error on a stationary shaft");
  fixture.Run(200);
  Check(fixture.Request(AxisRequestKind::kVelocity, 1.0f),
        "switch into a speed-only tracking error");
  fixture.Run(200);
  Check(fixture.Request(AxisRequestKind::kVelocity, 0.0f),
        "let velocity error recover before its timeout");
  fixture.Run(200);
  Check(fixture.Request(AxisRequestKind::kMove, 0.1f),
        "begin a new position tracking error");
  fixture.Run(200);
  for (unsigned i = 0;
       i < 200 && fixture.axis.status().fault == AxisFault::kNone; ++i) {
    fixture.Step();
  }
  Check(fixture.axis.status().fault == AxisFault::kFollowingError &&
            std::abs(fixture.axis.status().following_position_error_turns) >
                0.05f,
        "position timeout starts over after direct velocity");
}

void TestCascadeVelocityHandoffStartsFromAppliedReference() {
  auto config = CascadeConfig();
  config.trajectory_accel_turns_s2 = 1.3f;
  const float speed_cap = config.trajectory_velocity_turns_s;
  for (float direction : {1.0f, -1.0f}) {
    AxisFixture fixture(config);
    Check(fixture.Request(AxisRequestKind::kStartPosition),
          "start ramp handoff test");
    fixture.Enable();
    Check(fixture.Request(AxisRequestKind::kMove, direction * 0.1f),
          "move with shaft held stationary");
    fixture.Run(16000);
    Near(fixture.axis.status().reference_velocity_turns_s, 0.0f, 1e-6f,
         "planner has stopped at the goal");
    Near(fixture.axis.status().current.iq_target_a,
         direction * speed_cap * config.velocity_kp /
             config.torque_constant_nm_per_a,
         1e-5f, "position correction still commands the capped speed");
    Check(fixture.Request(AxisRequestKind::kVelocity, 0.0f),
          "switch to direct zero speed");
    Near(fixture.axis.status().reference_velocity_turns_s,
         direction * speed_cap, 1e-6f,
         "ramp is seeded from the speed PI input");
    fixture.Run(40);
    const float ramped_speed =
        direction * fixture.axis.status().reference_velocity_turns_s;
    Check(ramped_speed < speed_cap && ramped_speed >= speed_cap - 0.003f &&
              direction * fixture.axis.status().current.iq_target_a > 0.09f,
          "applied speed and current ramp down instead of stepping to zero");
  }
}

void TestEncoderCalibration() {
  auto config = MotorConfig(40000);
  config.calibration_settle_s = 0.005f;
  config.calibration_voltage_v = 1.0f;
  config.calibration_current_a = 1.0f;
  config.calibration_speed_turns_s = 5.0f;
  config.cogging_enabled = 1;
  AxisFixture f(config);
  AxisRequest calibrate{AxisRequestKind::kCalibrate};
  calibrate.calibration = CalibrationKind::kEncoderCorrection;
  Check(f.axis.Request(calibrate, f.sample), "encoder calibration may replace a previous commutation fit");
  Check(!f.axis.ConsumeCalibration(config), "no result is published during acquisition");

  constexpr float rotor_offset_turns = 0.19f;
  float electrical_turns = 0.0f;
  float previous_angle = 0.0f;
  unsigned off_samples = 0;
  for (unsigned i = 0; i < 30000 && f.axis.status().state == AxisState::kCalibration; ++i) {
    // 理想转子跟随施加的空间矢量；编码器额外引入零偏、量化和小幅周期误差。
    const float rotor_turns = electrical_turns / config.pole_pairs + rotor_offset_turns;
    const float sensor_turns = rotor_turns + 0.001f * std::sin(kTwoPi * rotor_turns);
    f.sample.encoder_raw = static_cast<uint16_t>(std::lround(sensor_turns * kCounts)) & (kCounts - 1);
    const auto output = f.Step();
    if (off_samples > 0) {
      Check(Off(output) && !f.sample.pwm_enabled, "table processing keeps physical output off on every sample");
    }
    if (output.enable) {
      f.sample.pwm_armed = true;
    } else if (Off(output)) {
      f.sample.pwm_enabled = false;
      ++off_samples;
    } else if (f.sample.pwm_armed) {
      f.sample.pwm_armed = false;
      f.sample.pwm_enabled = true;
    } else if (output.commit) {
      const float alpha = 2.0f * output.duty_a - output.duty_b - output.duty_c;
      const float beta = std::sqrt(3.0f) * (output.duty_b - output.duty_c);
      const float angle = std::atan2(beta, alpha);
      electrical_turns += std::remainder(angle - previous_angle, kTwoPi) / kTwoPi;
      previous_angle = angle;
    }
  }
  Check(f.axis.idle() && f.axis.status().calibration_progress == 1.0f,
        "synthetic encoder sweep completes and returns to idle");
  Check(off_samples >= AxisConfig::kTableSize, "PWM stays off across incremental table reduction and quantization");
  Check(!f.Request(AxisRequestKind::kStartCurrent),
        "pending calibration blocks a start with the previous commutation "
        "parameters");
  Check(!f.axis.Request(calibrate, f.sample),
        "a new calibration cannot discard a pending result");
  AxisRequest pwm{AxisRequestKind::kPwmTest};
  pwm.duration_ms = 1;
  const auto pending_before = f.axis.status();
  const char* pwm_blocker = f.axis.ReadyBlocker(pwm, f.sample);
  Check(pwm_blocker && std::strcmp(pwm_blocker, "calibration_pending") == 0 &&
            !f.axis.Request(pwm, f.sample),
        "PWM query and original request preserve pending calibration");
  Check(std::memcmp(&pending_before, &f.axis.status(),
                    sizeof(pending_before)) == 0 &&
            f.axis.calibration_pending(),
        "PWM query cannot consume or change calibration results");
  Check(f.axis.ConsumeCalibration(config) && !f.axis.ConsumeCalibration(config),
        "adopt the calibration result once");
  Check(config.encoder_correction_enabled && config.commutation_calibrated &&
            !config.cogging_enabled,
        "encoder fit enables the new correction and invalidates the old "
        "cogging table");
  Near(config.encoder_correction_scale_turns, 0.001f, 0.00008f,
       "correction scale matches synthetic encoder distortion");
  Near(config.electrical_offset_rad,
       -kTwoPi * rotor_offset_turns * config.pole_pairs, 0.004f,
       "calibration publishes the fitted electrical offset");
  Check(f.axis.Configure(config), "adopted calibration config can replace the idle controller parameters");
  Check(Off(f.Step()) && f.Request(AxisRequestKind::kStartCurrent), "adopted commutation permits a fresh explicit start");
  f.Enable();
}

// 诊断查询与请求拒绝必须返回同一个阻塞原因，并且不得改变轴状态。
void CheckBlocked(AxisFixture& f, const AxisRequest& request, const char* expected) {
  const auto before = f.axis.status();
  const char* query = f.axis.ReadyBlocker(request, f.sample);
  Check(query && std::strcmp(query, expected) == 0, expected);
  const char* rejected = nullptr;
  Check(!f.axis.Request(request, f.sample, &rejected) && rejected == query,
        "request rejects with the same blocker as the query");
  const auto& after = f.axis.status();
  Check(after.state == before.state && after.fault == before.fault &&
        after.calibration_progress == before.calibration_progress &&
        after.calibration_failure == before.calibration_failure, "diagnosis preserves axis state");
}

void TestReadyDiagnosis() {
  AxisRequest current{AxisRequestKind::kStartCurrent};
  AxisRequest position{AxisRequestKind::kStartPosition};
  AxisRequest calibrate{AxisRequestKind::kCalibrate};
  calibrate.calibration = CalibrationKind::kResistance;
  auto config = MotorConfig();
  config.calibration_current_a = 1.0f;
  config.calibration_voltage_v = 0.5f;
  AxisFixture f(config);
  // 分别注入采样和板层异常，核对查询与启动拒绝是否报告对应原因。
  f.sample.running = false;
  CheckBlocked(f, current, "sample_stale");
  f.sample.running = true;
  f.sample.zero_active = true;
  CheckBlocked(f, current, "zero_in_progress");
  f.sample.zero_active = false;
  f.sample.phase[0].current_valid = f.sample.phase[0].zero_valid = false;
  CheckBlocked(f, current, "current_zero");
  f.sample.phase[0].zero_valid = true;
  CheckBlocked(f, current, "current_sample");
  f.sample.phase[0].current_valid = true;
  f.sample.encoder_valid = false;
  CheckBlocked(f, current, "encoder_sample");
  f.sample.encoder_valid = true;
  f.sample.fault = G431_FAULT_BREAK;
  CheckBlocked(f, current, "board_fault");
  f.sample.fault = G431_FAULT_NONE;
  Check(!f.axis.ReadyBlocker(current, f.sample) && !f.axis.ReadyBlocker(position, f.sample) &&
        f.axis.idle(), "healthy diagnostic leaves the controller idle");
  Check(f.axis.Request(current, f.sample), "healthy current start is accepted");
  CheckBlocked(f, position, "axis_busy");

  auto initial = config;
  initial.phase_resistance_ohm = initial.phase_inductance_h = 0.0f;
  initial.commutation_calibrated = initial.pole_pairs = 0;
  AxisFixture new_motor(initial);
  CheckBlocked(new_motor, current, "pole_pairs");
  calibrate.calibration = CalibrationKind::kInductance;
  CheckBlocked(new_motor, calibrate, "phase_resistance");
  calibrate.calibration = CalibrationKind::kEncoderCorrection;
  CheckBlocked(new_motor, calibrate, "pole_pairs");
  calibrate.calibration = CalibrationKind::kResistance;
  Check(!new_motor.axis.ReadyBlocker(calibrate, new_motor.sample) && new_motor.axis.idle() &&
        new_motor.axis.Request(calibrate, new_motor.sample), "R can start before motor calibration");

  auto no_position = config;
  no_position.torque_constant_nm_per_a = 0.0f;
  AxisFixture tuning(no_position);
  CheckBlocked(tuning, position, "torque_constant");
  calibrate.calibration = CalibrationKind::kCogging;
  CheckBlocked(tuning, calibrate, "torque_constant");

  auto travel_limits = config;
  travel_limits.soft_min_turns = -1.0f;
  travel_limits.soft_max_turns = 1.0f;
  AxisFixture limited(travel_limits);
  CheckBlocked(limited, current, "position_reference");
  CheckBlocked(limited, calibrate, "soft_travel");

  auto excitation = config;
  excitation.calibration_resistance_target_a = 1.0f;
  AxisFixture bad_target(excitation);
  calibrate.calibration = CalibrationKind::kResistance;
  CheckBlocked(bad_target, calibrate, "calibration_resistance_target");
  excitation.calibration_voltage_v = 24.0f;
  AxisFixture voltage(excitation);
  CheckBlocked(voltage, calibrate, "calibration_voltage_headroom");
}

void TestReadyPwmBeforeMotorMeasurements() {
  auto config = MotorConfig();
  config.bus_voltage_v = config.current_limit_a = 0.0f;
  config.phase_resistance_ohm = config.phase_inductance_h = 0.0f;
  config.pole_pairs = config.commutation_calibrated = 0;
  AxisFixture f(config);
  // PWM 就绪不依赖 R/L、换相或位置估计；查询也不验证具体占空比和时长。
  f.axis.InvalidateSample(f.sample);
  const auto before = f.axis.status();
  const auto sample_before = f.sample;
  AxisRequest pwm{AxisRequestKind::kPwmTest};
  Check(!f.axis.ReadyBlocker(pwm, f.sample),
        "PWM readiness permits commissioning before motor measurements");
  Check(std::memcmp(&before, &f.axis.status(), sizeof(before)) == 0 &&
            std::memcmp(&sample_before, &f.sample, sizeof(sample_before)) == 0,
        "PWM query preserves all public status and snapshot bytes");
  pwm.duration_ms = 1;
  Check(f.axis.Request(pwm, f.sample),
        "original PWM request accepts the same healthy prerequisites");
}

void TestOpenLoopMode() {
  // 开环允许未完成
  // R/L、换相、极对数或编码器失效/无磁铁时启动，仅要求基本保护参数与 A/B
  // 电流有效。
  auto config = MotorConfig();
  config.phase_resistance_ohm = 0.0f;
  config.phase_inductance_h = 0.0f;
  config.pole_pairs = 0;
  config.commutation_calibrated = 0;
  config.current_limit_a = 0.0f;
  config.torque_constant_nm_per_a = 0.0f;
  config.position_kp = 0.0f;
  config.velocity_limit_turns_s = 10.0f;
  config.command_timeout_ms = 5;

  AxisConfig bad_vbus = config;
  bad_vbus.bus_voltage_v = 0.0f;
  AxisFixture vbus_f(bad_vbus);
  AxisRequest ol_start{AxisRequestKind::kStartOpenLoop};
  Check(std::strcmp(vbus_f.axis.ReadyBlocker(ol_start, vbus_f.sample),
                    "bus_voltage") == 0 &&
            !vbus_f.axis.Request(ol_start, vbus_f.sample),
        "open loop requires positive bus voltage");

  AxisConfig bad_trip = config;
  bad_trip.trip_current_a = 0.0f;
  AxisFixture trip_f(bad_trip);
  Check(std::strcmp(trip_f.axis.ReadyBlocker(ol_start, trip_f.sample),
                    "trip_current") == 0 &&
            !trip_f.axis.Request(ol_start, trip_f.sample),
        "open loop requires positive overcurrent trip threshold");

  AxisConfig soft_cfg = config;
  soft_cfg.soft_min_turns = -1.0f;
  soft_cfg.soft_max_turns = 1.0f;
  AxisFixture soft_f(soft_cfg);
  Check(std::strcmp(soft_f.axis.ReadyBlocker(ol_start, soft_f.sample),
                    "soft_travel") == 0 &&
            !soft_f.axis.Request(ol_start, soft_f.sample),
        "open loop rejects startup when soft travel limits are enabled");

  AxisFixture f(config);
  f.sample.encoder_valid = false;
  Check(!f.axis.ReadyBlocker(ol_start, f.sample),
        "open loop permits uncalibrated motor without valid encoder");
  Check(f.Request(AxisRequestKind::kStartOpenLoop, 0.0f, true),
        "start remote open loop without encoder");
  Check(f.axis.status().state == AxisState::kOpenLoop &&
            !std::strcmp(AxisStateName(f.axis.status().state), "open_loop"),
        "axis reports open_loop state");
  f.Enable();
  Near(f.axis.status().current.vq_v, 0.0f, 1e-6f,
       "open loop starts at neutral 0 V vector");

  const float max_v =
      (1.0f - 2.0f * config.min_duty) * config.bus_voltage_v * 0.5773502692f;
  AxisRequest bad_target{AxisRequestKind::kOpenLoopTarget};
  bad_target.value = -(max_v + 0.05f);
  bad_target.elec_hz = 0.0f;
  Check(!f.axis.Request(bad_target, f.sample),
        "open loop rejects negative voltage beyond modulation headroom");
  bad_target.value = max_v + 0.05f;
  bad_target.elec_hz = 10.0f;
  Check(!f.axis.Request(bad_target, f.sample),
        "open loop rejects voltage above modulation headroom");
  bad_target.value = 1.5f;
  bad_target.elec_hz = 1001.0f;
  Check(!f.axis.Request(bad_target, f.sample),
        "open loop rejects electrical frequency above 1000 Hz");

  AxisRequest neg_target{AxisRequestKind::kOpenLoopTarget};
  neg_target.value = -1.5f;
  neg_target.elec_hz = 0.0f;
  Check(f.axis.Request(neg_target, f.sample),
        "open loop accepts negative voltage within modulation headroom");
  const auto neg_out = f.Step();
  Check(neg_out.commit && !neg_out.disable &&
            std::abs(neg_out.duty_a - 0.5f) < 1e-5f && neg_out.duty_b < 0.5f &&
            neg_out.duty_c > 0.5f,
        "open loop negative voltage drives symmetric negative beta duties");
  Near(f.axis.status().current.vq_v, -1.5f, 1e-5f,
       "open loop publishes signed negative q-axis voltage");

  // 静止开环（elec_hz == 0）对每 2 ms 全量样本做盒式均值，切换目标时立即清零。
  AxisRequest avg_target{AxisRequestKind::kOpenLoopTarget};
  avg_target.value = -1.2f;
  avg_target.elec_hz = 0.0f;
  Check(f.axis.Request(avg_target, f.sample),
        "open loop accepts static target for boxcar mean check");
  const unsigned window_ticks =
      static_cast<unsigned>(std::lround(0.002f / f.sample.pwm_dt));
  for (unsigned i = 0; i < window_ticks; ++i) {
    const float ib = -0.40f + ((i & 1U) ? 0.12f : -0.12f);
    f.SetCurrent(0.0f, ib);
    f.Step();
  }
  constexpr float kInvSqrt3Test = 0.5773502692f;
  Near(f.axis.status().current.iq_a, -0.80f * kInvSqrt3Test, 1e-4f,
       "static open loop publishes full 2 ms boxcar mean iq");
  f.SetCurrent(0.0f, 0.50f);
  f.Step();
  Near(f.axis.status().current.iq_a, -0.80f * kInvSqrt3Test, 1e-4f,
       "static open loop holds last completed 2 ms mean until next window");

  AxisRequest reset_target{AxisRequestKind::kOpenLoopTarget};
  reset_target.value = 1.0f;
  reset_target.elec_hz = 0.0f;
  Check(f.axis.Request(reset_target, f.sample),
        "open loop accepts new static voltage target");
  f.SetCurrent(0.0f, 0.30f);
  f.Step();
  Near(f.axis.status().current.iq_a, 0.60f * kInvSqrt3Test, 1e-4f,
       "changing open loop target clears stale boxcar mean immediately");
  f.SetCurrent(0.0f, 0.0f);

  AxisRequest target{AxisRequestKind::kOpenLoopTarget};
  target.value = 3.0f;
  target.elec_hz = 50.0f;
  Check(f.axis.Request(target, f.sample),
        "open loop accepts valid voltage and electrical frequency");
  float prev_da = 0.5f;
  bool rotated = false;
  for (unsigned i = 0; i < 40; ++i) {
    const auto out = f.Step();
    Check(out.commit && !out.disable,
          "open loop commits PWM without valid encoder");
    if (i > 0 && std::abs(out.duty_a - prev_da) > 1e-3f) {
      rotated = true;
    }
    prev_da = out.duty_a;
  }
  Check(rotated && f.axis.status().current.valid,
        "open loop rotates voltage vector across PWM cycles");
  Near(f.axis.status().current.vq_v, 3.0f, 1e-5f,
       "open loop publishes requested q-axis voltage");

  // 有编码器且超速时开环同样执行超速保护；无编码器且过流时触发过流保护。
  f.SetCurrent(2.6f, 2.5f);
  Check(Off(f.Step()) && f.axis.status().state == AxisState::kFault &&
            f.axis.status().fault == AxisFault::kOvercurrent,
        "open loop preserves overcurrent protection");
  f.sample.pwm_enabled = false;
  f.SetCurrent(0.0f, 0.0f);
  Check(f.Request(AxisRequestKind::kClear) && f.axis.idle(),
        "open loop clears non-encoder fault without encoder_valid");

  // 远程看门狗超时保护同样约束开环运行。
  Check(f.Request(AxisRequestKind::kStartOpenLoop, 0.0f, true),
        "restart remote open loop for watchdog check");
  f.Enable();
  Check(f.axis.Request(target, f.sample), "set open loop target");
  f.Run(99);
  Check(Off(f.Step()) && f.axis.status().state == AxisState::kFault &&
            f.axis.status().fault == AxisFault::kCommandTimeout &&
            !f.axis.Request(target, f.sample),
        "open loop trips on command watchdog timeout and blocks target writes");
  f.sample.pwm_enabled = false;
  Check(f.Request(AxisRequestKind::kClear) && f.axis.idle(),
        "clear watchdog fault without encoder");

  // 编码器有效时超速保护仍对开环生效。
  auto enc_cfg = config;
  enc_cfg.pll_filter_hz = 400.0f;
  AxisFixture enc_f(enc_cfg);
  Check(enc_f.Request(AxisRequestKind::kStartOpenLoop, 0.0f, true),
        "start open loop with valid encoder");
  enc_f.Enable();
  Check(enc_f.axis.Request(target, enc_f.sample),
        "set open loop target with valid encoder");
  for (unsigned i = 0; i < 60 && !enc_f.axis.idle() &&
                       enc_f.axis.status().state != AxisState::kFault;
       ++i) {
    enc_f.sample.encoder_raw = static_cast<uint16_t>(
        (enc_f.sample.encoder_raw + kCounts / 200) % kCounts);
    enc_f.Step();
  }
  Check(
      Off(enc_f.Step()) && enc_f.axis.status().state == AxisState::kFault &&
          enc_f.axis.status().fault == AxisFault::kOverspeed,
      "open loop triggers overspeed fault when encoder velocity exceeds limit");

  // stop 直接关桥回空闲；非 kOpenLoop 状态拒绝 kOpenLoopTarget。
  Check(f.Request(AxisRequestKind::kStartOpenLoop, 0.0f, true),
        "restart open loop for stop check");
  f.Enable();
  Check(f.Request(AxisRequestKind::kStop) && f.axis.idle() && Off(f.Step()),
        "stop in open loop immediately returns to idle and disables PWM");
  Check(!f.axis.Request(target, f.sample),
        "open loop target rejected outside kOpenLoop");
}

AxisRequest ToneRequest(float hz = 1000.0f, float volts = 0.5f,
                        uint32_t ms = 20, unsigned channel = 0) {
  AxisRequest tone{AxisRequestKind::kTone};
  tone.tone_channel = channel;
  tone.tone_hz = hz;
  tone.tone_v = volts;
  tone.duration_ms = ms;
  return tone;
}

void CheckToneRejected(AxisFixture& f, const AxisRequest& tone,
                       const char* expected) {
  const bool was_active = f.axis.status().tone_active;
  const auto state = f.axis.status().state;
  const char* reason = nullptr;
  Check(!f.axis.Request(tone, f.sample, &reason) && reason &&
            std::strcmp(reason, expected) == 0,
        expected);
  Check(f.axis.status().tone_active == was_active &&
            f.axis.status().state == state,
        "a rejected tone changes nothing");
}

void TestToneAcceptance() {
  // 12 V 母线、min_duty 0.15：可用相电压幅值 0.7 × 12 / √3 ≈ 4.85 V，
  // 单音上限 ≈ 1.21 V。
  auto config = MotorConfig();
  config.bus_voltage_v = 12.0f;
  AxisFixture f(config);
  const auto tone = ToneRequest();
  AxisRequest pwm{AxisRequestKind::kPwmTest};
  pwm.duration_ms = 100;
  Check(f.axis.Request(pwm, f.sample), "start a PWM test");
  CheckToneRejected(f, tone, "tone_state");
  Check(f.Request(AxisRequestKind::kStop), "stop the PWM test");

  auto calibration_config = config;
  calibration_config.calibration_voltage_v = 0.5f;
  calibration_config.calibration_current_a = 1.0f;
  AxisFixture calibrating(calibration_config);
  AxisRequest calibrate{AxisRequestKind::kCalibrate};
  calibrate.calibration = CalibrationKind::kResistance;
  Check(calibrating.axis.Request(calibrate, calibrating.sample),
        "start a calibration");
  CheckToneRejected(calibrating, tone, "tone_state");
  Check(calibrating.Request(AxisRequestKind::kEmergencyStop), "latch a fault");
  CheckToneRejected(calibrating, tone, "tone_state");

  Check(f.Request(AxisRequestKind::kStartCurrent),
        "start current mode for tones");
  f.Enable();
  CheckToneRejected(f, ToneRequest(1000.0f, 0.5f, 20, ToneGenerator::kChannels),
                    "tone_channel");
  CheckToneRejected(f, ToneRequest(99.0f), "tone_frequency");
  CheckToneRejected(f, ToneRequest(5001.0f), "tone_frequency");
  CheckToneRejected(f, ToneRequest(std::numeric_limits<float>::quiet_NaN()),
                    "tone_frequency");
  CheckToneRejected(f, ToneRequest(1000.0f, 0.5f, 0), "tone_duration");
  CheckToneRejected(f, ToneRequest(1000.0f, 0.5f, 10001), "tone_duration");
  CheckToneRejected(f, ToneRequest(1000.0f, 0.0f), "tone_voltage");
  CheckToneRejected(f, ToneRequest(1000.0f, 1.25f), "tone_voltage");
  CheckToneRejected(
      f, ToneRequest(1000.0f, std::numeric_limits<float>::quiet_NaN()),
      "tone_voltage");
  // 100 Hz 下阻抗约 1.02 Ω，1 V 的纹波估计约 0.98 A，
  // 超过余量 (5 − 4) / 2 = 0.5 A。
  CheckToneRejected(f, ToneRequest(100.0f, 1.0f), "tone_current");
  Near(f.axis.ToneRippleA(1000.0f, 0.5f), 0.5f / std::sqrt(0.64f + 39.478418f),
       1e-6f, "ripple estimate follows the RL impedance");
  Check(f.axis.Request(ToneRequest(100.0f, 0.5f), f.sample) &&
            f.axis.status().tone_active,
        "accept the lowest frequency within the current margin");
  Check(f.axis.Request(ToneRequest(5000.0f, 1.2f, 10000), f.sample),
        "accept the highest frequency, voltage and duration");

  AxisFixture position(config);
  Check(position.Request(AxisRequestKind::kStartPosition),
        "start position mode for tones");
  position.Enable();
  Check(position.axis.Request(tone, position.sample) &&
            position.axis.status().tone_active,
        "position mode accepts a tone");
  position.Run(4);
  Check(position.axis.status().tone_active &&
            position.axis.status().state == AxisState::kPosition,
        "position mode keeps playing");
}

void TestToneMelodyPreflight() {
  auto config = MotorConfig();
  config.bus_voltage_v = 12.0f;
  config.phase_resistance_ohm = 0.8f;
  config.phase_inductance_h = 0.0001f;
  AxisFixture f(config);
  const auto& alert = *FindToneMelody("alert");
  // 空闲独占发声使用放宽预算（0.75 * available_v，0.75 * current_limit_a =
  // 3.0 A）：2.5 V 全程通过，2.8 V 首音 880 Hz 通过但后续 660 Hz 超 3.0 A。
  Check(!f.axis.ToneMelodyBlocker(alert, 2.5f),
        "idle melody preflight uses enlarged 75% budget");
  const auto* idle_reason = f.axis.ToneMelodyBlocker(alert, 2.8f);
  Check(idle_reason && std::strcmp(idle_reason, "tone_current") == 0 &&
            f.axis.idle() && !f.axis.status().tone_active,
        "idle melody preflight rejects notes exceeding 0.75 * limit");

  // 进入闭环后切回严格的 1/4 相压与 1/2 过流余量（0.5 A）。
  Check(f.Request(AxisRequestKind::kStartCurrent),
        "start current mode for strict melody preflight");
  f.Enable();
  Check(f.axis.ToneRippleA(880.0f, 0.46f) < 0.5f &&
            f.axis.ToneRippleA(660.0f, 0.46f) > 0.5f,
        "a later alert note can exceed the current margin when its first note "
        "fits");
  const auto* reason = f.axis.ToneMelodyBlocker(alert, 0.46f);
  Check(
      reason && std::strcmp(reason, "tone_current") == 0 &&
          f.axis.status().state == AxisState::kCurrent &&
          !f.axis.status().tone_active,
      "preflight rejects the whole melody before starting a partial sequence");
  Check(!f.axis.ToneMelodyBlocker(alert, 0.44f),
        "preflight accepts a melody whose every note fits the current margin");
  Check(f.axis.Request(ToneRequest(100.0f, 0.4f, 100, 1), f.sample),
        "another tone channel can already occupy part of the current margin");
  Check(f.axis.ToneMelodyBlocker(alert, 0.44f),
        "melody preflight includes the already playing channels");
}

void TestToneLifecycle() {
  auto config = MotorConfig();
  config.bus_voltage_v = 12.0f;
  AxisFixture f(config);
  Check(f.Request(AxisRequestKind::kStartCurrent), "start current mode");
  f.Enable();
  f.Run(4);
  const float quiet_vq = f.axis.status().current.vq_v;
  // 5 kHz 为采样率的四分之一，持续段的 vq 在 0 和 ±幅值之间交替。
  Check(f.axis.Request(ToneRequest(5000.0f, 0.5f, 10), f.sample),
        "accept a 10 ms tone");
  float peak = 0.0f;
  for (unsigned step = 0; step < 200; ++step) {
    Check(f.Step().commit && f.axis.status().tone_active,
          "the tone plays for its duration");
    peak = std::max(peak, std::abs(f.axis.status().current.vq_v - quiet_vq));
  }
  Near(peak, 0.5f, 1e-4f, "status Vq carries the injected amplitude");
  f.Run(45);
  Check(!f.axis.status().tone_active,
        "the tone ends after its duration and release");
  Near(f.axis.status().current.vq_v, quiet_vq, 1e-6f,
       "Vq returns to the quiet value");
  Check(f.axis.status().state == AxisState::kCurrent,
        "an expired tone leaves the axis running");

  Check(f.axis.Request(ToneRequest(1000.0f, 0.5f, 10000), f.sample),
        "accept a long tone");
  f.Run(100);
  Check(f.Request(AxisRequestKind::kToneStop) && f.axis.status().tone_active,
        "tone stop releases through the envelope");
  f.Run(45);
  Check(!f.axis.status().tone_active &&
            f.axis.status().state == AxisState::kCurrent,
        "tone stop silences the tone and keeps the axis running");
  Check(f.Request(AxisRequestKind::kToneStop),
        "tone stop without a tone is accepted");

  Check(f.Request(AxisRequestKind::kCurrentTarget, 0.3f),
        "command a current before stopping");
  f.Run(4);
  Check(f.axis.Request(ToneRequest(1000.0f, 0.5f, 10000), f.sample),
        "accept a tone before stop");
  Check(f.Request(AxisRequestKind::kStop) && !f.axis.status().tone_active,
        "stop silences the tone at once");
  CheckToneRejected(f, ToneRequest(), "tone_state");  // 停机斜坡中。
  f.Run(10);
  Check(f.axis.status().state == AxisState::kStopping,
        "the stop ramp continues without the tone");

  AxisFixture faulted(config);
  Check(faulted.Request(AxisRequestKind::kStartCurrent),
        "start current mode before a fault");
  faulted.Enable();
  Check(faulted.axis.Request(ToneRequest(1000.0f, 0.5f, 10000), faulted.sample),
        "accept a tone before a fault");
  faulted.Run(10);
  faulted.SetCurrent(5.5f, 0.0f);
  Check(Off(faulted.Step()) &&
            faulted.axis.status().fault == AxisFault::kOvercurrent &&
            !faulted.axis.status().tone_active,
        "a fault silences the tone");

  // 播放期间不发心跳：tone 和 tone stop 都不刷新远程命令时限。
  config.command_timeout_ms = 2;
  AxisFixture remote(config);
  Check(remote.Request(AxisRequestKind::kStartCurrent, 0.0f, true),
        "start remote current mode");
  remote.Enable();
  remote.Run(16);
  auto remote_tone = ToneRequest(1000.0f, 0.5f, 10000);
  remote_tone.remote = true;
  Check(remote.axis.Request(remote_tone, remote.sample),
        "accept a tone in remote mode");
  remote.Run(10);
  auto remote_stop = AxisRequest{AxisRequestKind::kToneStop};
  remote_stop.remote = true;
  Check(remote.axis.Request(remote_stop, remote.sample),
        "accept tone stop in remote mode");
  Check(remote.axis.Request(remote_tone, remote.sample),
        "retrigger the tone in remote mode");
  remote.Run(10);
  Check(Off(remote.Step()) &&
            remote.axis.status().fault == AxisFault::kCommandTimeout &&
            !remote.axis.status().tone_active,
        "a playing tone does not hold off the command timeout");
}

void TestToneChannels() {
  auto config = MotorConfig();
  config.bus_voltage_v = 12.0f;
  AxisFixture f(config);
  Check(f.Request(AxisRequestKind::kStartCurrent),
        "start current mode for chords");
  f.Enable();
  f.Run(4);
  const float quiet_vq = f.axis.status().current.vq_v;
  // 5 kHz 同频同相的两个通道：vq 的峰值是两者之和。
  Check(f.axis.Request(ToneRequest(5000.0f, 0.5f, 100, 0), f.sample) &&
            f.axis.Request(ToneRequest(5000.0f, 0.3f, 100, 1), f.sample),
        "accept two channels");
  float peak = 0.0f;
  for (unsigned step = 0; step < 200; ++step) {
    Check(f.Step().commit, "a chord keeps committing");
    peak = std::max(peak, std::abs(f.axis.status().current.vq_v - quiet_vq));
  }
  Near(peak, 0.8f, 1e-4f, "status Vq carries the sum of both channels");
  // 电压上限约 1.21 V，按各通道幅值之和检查：已占 0.8 V，再加 0.5 V 超限。
  CheckToneRejected(f, ToneRequest(1000.0f, 0.5f, 100, 2), "tone_voltage");
  Check(f.axis.Request(ToneRequest(1000.0f, 0.4f, 100, 2), f.sample),
        "accept a third channel inside the summed voltage limit");
  // 改写通道 0：过渡期间按新旧幅值的较大者计入，0.5 + 0.3 + 0.4 已满，
  // 不能再升。
  CheckToneRejected(f, ToneRequest(5000.0f, 0.6f, 100, 0), "tone_voltage");
  Check(f.axis.Request(ToneRequest(5000.0f, 0.2f, 100, 0), f.sample),
        "lowering a playing channel is accepted");
  // 纹波也按通道求和：100 Hz 下 0.4 V 约 0.39 A，单独可受理，
  // 叠在已有通道上超过 0.5 A。
  Check(f.Request(AxisRequestKind::kToneStop), "release every channel");
  f.Run(45);
  Check(!f.axis.status().tone_active, "tone stop silences all channels");
  Check(f.axis.Request(ToneRequest(100.0f, 0.4f, 100, 0), f.sample),
        "one low tone fits the current margin");
  CheckToneRejected(f, ToneRequest(100.0f, 0.4f, 100, 1), "tone_current");
}

void TestIdleTone() {
  auto config = MotorConfig();
  config.bus_voltage_v = 12.0f;
  config.cogging_enabled = 1;
  config.cogging_scale_a = 0.2f;
  config.cogging[0] = 32767;
  config.command_timeout_ms = 2;
  AxisFixture f(config);
  AxisRequest query{AxisRequestKind::kTone};
  Check(!f.axis.ReadyBlocker(query, f.sample),
        "an idle healthy axis is ready for a tone");
  // 参数不合法时保持空闲，不开桥。
  CheckToneRejected(f, ToneRequest(50.0f), "tone_frequency");
  Check(f.axis.idle() && Off(f.Step()),
        "a rejected idle tone leaves the bridge off");

  auto tone = ToneRequest(5000.0f, 0.5f, 10);
  tone.remote = true;
  Check(f.axis.Request(tone, f.sample) &&
            f.axis.status().state == AxisState::kTone &&
            f.axis.status().tone_active,
        "an idle tone enters the tone state");
  Check(std::strcmp(AxisStateName(AxisState::kTone), "tone") == 0 &&
            static_cast<int>(AxisState::kTone) == 9,
        "the tone state is appended after the existing CAN state values");
  Check(!f.axis.ReadyBlocker(query, f.sample),
        "a playing axis accepts more tones");
  CheckBlocked(f, AxisRequest{AxisRequestKind::kStartCurrent}, "axis_busy");
  Check(!f.Request(AxisRequestKind::kCurrentTarget, 0.1f) &&
            !f.Request(AxisRequestKind::kMove, 0.1f),
        "the tone state takes no motion commands");
  f.Enable();
  float peak = 0.0f;
  // 开桥握手不推进发生器；10 ms 加 2 ms 释放，
  // 远超 2 ms 的命令时限也不触发超时。
  for (unsigned step = 0; step < 235; ++step) {
    Check(f.Step().commit && f.axis.status().state == AxisState::kTone,
          "the idle tone plays its full duration");
    Near(f.axis.status().current.iq_target_a, 0.0f, 0.0f,
         "the idle tone holds zero Iq without cogging compensation");
    peak = std::max(peak, std::abs(f.axis.status().current.vq_v));
  }
  Near(peak, 0.5f, 1e-4f, "the idle tone reaches its amplitude");
  bool off = false;
  for (unsigned step = 0; step < 10 && !off; ++step) {
    off = Off(f.Step());
  }
  Check(off && f.axis.idle() && !f.axis.status().tone_active &&
            f.axis.status().fault == AxisFault::kNone,
        "the idle tone disables the bridge and returns to idle when it ends");
  f.sample.pwm_enabled = false;

  // idle 下尚未完成开桥握手即收到 tone stop，须立即退回空闲且绝不能触发开桥。
  // 同时验证空闲单音与实时流共用放宽的 75% 相压 / 限流预算（可受理 2.0 V）。
  CheckToneRejected(f, ToneRequest(5000.0f, 3.7f, 100), "tone_voltage");
  CheckToneRejected(f, ToneRequest(100.0f, 3.2f, 100), "tone_current");
  Check(f.axis.Request(ToneRequest(1000.0f, 2.0f, 10000), f.sample) &&
            f.axis.status().state == AxisState::kTone && !f.sample.pwm_enabled,
        "idle tone enters kTone at enlarged 2.0 V headroom before PWM enables");
  Check(f.Request(AxisRequestKind::kToneStop) && f.axis.idle() &&
            !f.axis.status().tone_active && Off(f.Step()),
        "stopping an unstarted idle tone returns to idle without arming PWM");

  // stop 立即结束并关桥，不走电流斜坡。
  Check(f.axis.Request(ToneRequest(1000.0f, 0.5f, 10000), f.sample),
        "start a long idle tone");
  f.Enable();
  f.Run(50);
  Check(f.Request(AxisRequestKind::kStop) && f.axis.idle() &&
            !f.axis.status().tone_active && Off(f.Step()),
        "stop ends an idle tone at once");
  f.sample.pwm_enabled = false;

  // tone stop 走释放，再自动关桥。
  Check(f.axis.Request(ToneRequest(1000.0f, 0.5f, 10000), f.sample),
        "start another idle tone");
  f.Enable();
  f.Run(50);
  Check(f.Request(AxisRequestKind::kToneStop), "release the idle tone");
  f.Run(30);
  off = false;
  for (unsigned step = 0; step < 15 && !off; ++step) {
    off = Off(f.Step());
  }
  Check(off && f.axis.idle(),
        "tone stop releases and then disables the bridge");
  f.sample.pwm_enabled = false;

  // 故障照常锁存。
  Check(f.axis.Request(ToneRequest(1000.0f, 0.5f, 10000), f.sample),
        "start a tone before a fault");
  f.Enable();
  f.SetCurrent(5.5f, 0.0f);
  Check(Off(f.Step()) && f.axis.status().fault == AxisFault::kOvercurrent &&
            !f.axis.status().tone_active,
        "protection still trips during an idle tone");

  // 空闲发声的前提与电流模式启动相同。
  auto uncalibrated = config;
  uncalibrated.commutation_calibrated = 0;
  AxisFixture blocked(uncalibrated);
  CheckToneRejected(blocked, ToneRequest(), "commutation");
  Check(blocked.axis.idle(), "a blocked idle tone stays idle");
  auto travel = config;
  travel.soft_min_turns = -1.0f;
  travel.soft_max_turns = 1.0f;
  AxisFixture unreferenced(travel);
  CheckToneRejected(unreferenced, ToneRequest(), "position_reference");
}

void TestIdleToneAfterReconfigure() {
  auto config = MotorConfig();
  AxisFixture f(config);

  config.phase_resistance_ohm = 1.2f;
  config.phase_inductance_h = 0.0015f;
  Check(f.axis.Configure(config) && Off(f.Step()),
        "reconfigure the idle axis before tone startup");
  Check(f.axis.Request(ToneRequest(), f.sample),
        "start an idle tone after reconfiguration");

  constexpr float kMeasuredId = 0.25f;
  f.SetCurrent(kMeasuredId, -0.5f * kMeasuredId);
  f.Enable();
  // 单音只叠加 q 轴电压，用首拍 d 轴输出检查新电流环参数。
  const float omega = kTwoPi * config.current_bandwidth_hz;
  const float expected_vd = -kMeasuredId * omega *
                            (config.phase_inductance_h +
                             config.phase_resistance_ohm * f.sample.pwm_dt);
  Near(f.axis.status().current.vd_v, expected_vd, 1e-5f,
       "first idle tone commit uses the reconfigured current loop gains");
}

void TestToneRotatingSidebandAndPreflightSnapshot() {
  auto config = MotorConfig();
  config.bus_voltage_v = 12.0f;
  config.pole_pairs = 8;
  config.phase_resistance_ohm = 0.8f;
  config.phase_inductance_h = 0.001f;
  config.velocity_limit_turns_s = 40.0f;
  config.pll_filter_hz = 400.0f;
  AxisFixture f(config);
  Check(f.Request(AxisRequestKind::kStartCurrent),
        "start current mode for rotating sideband test");
  f.Enable();
  // 以每拍 20 码（24.414 rev/s，电频率约 195.3 Hz）推进编码器，待 PLL 收敛。
  for (unsigned step = 0; step < 160; ++step) {
    f.sample.encoder_raw =
        static_cast<uint16_t>((f.sample.encoder_raw + 20U) % kCounts);
    Check(f.Step().commit, "rotating axis commits each cycle");
  }
  const float elec_hz = f.axis.CurrentElecFrequencyHz();
  Check(f.axis.status().position.valid && elec_hz > 190.0f,
        "fixture establishes positive electrical rotor speed");
  // 200 Hz·0.48 V 在静止时纹波约 0.32 A（低于 0.5 A）；旋转时 200-195.3 Hz
  // 下边带仅剩 4.7 Hz，按近直流阻抗超限。
  Check(f.axis.ToneRippleA(200.0f, 0.48f, 0.0f) < 0.5f &&
            f.axis.ToneRippleA(200.0f, 0.48f, elec_hz) > 0.5f,
        "rotating sideband increases estimated ripple near elec frequency");
  CheckToneRejected(f, ToneRequest(200.0f, 0.48f, 200), "tone_current");
  Check(f.axis.Request(ToneRequest(200.0f, 0.35f, 200), f.sample),
        "lower amplitude within sideband ripple margin is accepted");
  Check(f.Request(AxisRequestKind::kToneStop), "stop sideband tone");
  f.Run(45);

  // 用锁外快照验证 ToneMelodyBlocker 在高速旋转下的整段预检。
  auto rot_melody_cfg = config;
  rot_melody_cfg.pole_pairs = 10;
  rot_melody_cfg.phase_inductance_h = 0.0005f;
  AxisFixture mf(rot_melody_cfg);
  Check(mf.Request(AxisRequestKind::kStartCurrent),
        "start current mode for snapshot melody preflight");
  mf.Enable();
  for (unsigned step = 0; step < 160; ++step) {
    mf.sample.encoder_raw =
        static_cast<uint16_t>((mf.sample.encoder_raw + 20U) % kCounts);
    Check(mf.Step().commit, "snapshot fixture rotates smoothly");
  }
  const auto snap = mf.axis.ToneSnapshot();
  Check(snap.elec_speed_hz > 240.0f,
        "snapshot captures current electrical speed for lock-free preflight");
  const auto& alert = *FindToneMelody("alert");
  // 660 Hz 静止时 0.90 V 约 0.405 A 可通过；旋转 f_elec≈244 Hz 下有效频差约 416
  // Hz、纹波约 0.588 A，须拒绝。
  const auto* rot_blocker = mf.axis.ToneMelodyBlocker(alert, 0.90f, snap);
  Check(rot_blocker && std::strcmp(rot_blocker, "tone_current") == 0,
        "snapshot melody preflight rejects sideband current over-limit");
  Check(!mf.axis.ToneMelodyBlocker(alert, 0.70f, snap),
        "snapshot melody preflight accepts safe rotating amplitude");
}

AxisConfig ImpedanceAxisConfig() {
  auto config = MotorConfig();
  config.position_kp = 0.0f;
  return config;
}

bool ImpedanceRequest(AxisFixture& fixture, const ImpedanceTarget& target,
                      const char** blocker = nullptr) {
  AxisRequest request{AxisRequestKind::kImpedanceTarget};
  request.impedance = target;
  return fixture.axis.Request(request, fixture.sample, blocker);
}

void StartImpedance(AxisFixture& fixture, float reference = 0.0f,
                    bool remote = false) {
  Check(fixture.Request(AxisRequestKind::kSetPositionReference, reference),
        "establish the motor-shaft mechanical reference before impedance");
  Check(fixture.Request(AxisRequestKind::kStartImpedance, 0.0f, remote),
        "start impedance with a known mechanical reference");
  fixture.Enable();
}

void TestImpedanceReadinessAndStartup() {
  static_assert(static_cast<int>(AxisState::kImpedance) == 8);
  static_assert(static_cast<int>(AxisState::kOpenLoop) == 7);
  auto config = ImpedanceAxisConfig();
  AxisRequest start{AxisRequestKind::kStartImpedance};
  AxisFixture f(config, 0, kCounts / 4);
  CheckBlocked(f, start, "position_reference");
  Check(!ImpedanceRequest(f, {}),
        "a five-field target cannot implicitly start impedance");
  Check(f.Request(AxisRequestKind::kSetPositionReference, 0.375f),
        "reference impedance in a coordinate different from raw encoder "
        "position");
  Check(!f.axis.ReadyBlocker(start, f.sample) && f.axis.idle(),
        "impedance readiness does not require the legacy position Kp");
  Check(!f.Request(AxisRequestKind::kStartPosition),
        "legacy position mode still requires its own configured Kp");
  Check(f.axis.Request(start, f.sample) &&
            f.axis.status().state == AxisState::kImpedance &&
            !std::strcmp(AxisStateName(f.axis.status().state), "impedance"),
        "explicit start publishes the appended impedance state");
  const auto initial = AxisControllerTestAccess::Impedance(f.axis);
  Near(initial.position_rad, 0.375f * kTwoPi, 1e-6f,
       "startup target captures referenced mechanical radians");
  Check(initial.velocity_rad_s == 0.0f &&
            initial.stiffness_nm_per_rad == 0.0f &&
            initial.damping_nm_s_per_rad == 0.0f &&
            initial.feedforward_torque_nm == 0.0f,
        "impedance startup cannot reuse gains, velocity or feedforward");
  f.Enable();
  f.Run(24);
  Near(f.axis.status().current.iq_target_a, 0.0f, 1e-7f,
       "default zero-gain impedance starts without torque");

  for (auto member :
       {&AxisConfig::torque_constant_nm_per_a, &AxisConfig::torque_limit_nm,
        &AxisConfig::velocity_limit_turns_s, &AxisConfig::phase_resistance_ohm,
        &AxisConfig::phase_inductance_h}) {
    auto missing = config;
    missing.*member = 0.0f;
    AxisFixture blocked(missing);
    Check(blocked.Request(AxisRequestKind::kSetPositionReference),
          "a missing motor parameter does not prevent referencing");
    Check(blocked.axis.ReadyBlocker(start, blocked.sample) &&
              !blocked.axis.Request(start, blocked.sample),
          "impedance still requires Kt, torque/speed limits, R and L");
  }
  config.commutation_calibrated = 0;
  AxisFixture uncalibrated(config);
  Check(uncalibrated.Request(AxisRequestKind::kSetPositionReference) &&
            uncalibrated.axis.ReadyBlocker(start, uncalibrated.sample) &&
            !uncalibrated.axis.Request(start, uncalibrated.sample),
        "impedance cannot bypass commutation calibration");
}

void TestImpedanceTargetReplacementAndUnits() {
  auto config = ImpedanceAxisConfig();
  AxisFixture f(config, 0, kCounts / 4);
  StartImpedance(f, 0.375f);
  const float position = 0.375f * kTwoPi;
  Check(ImpedanceRequest(f, {position + 0.2f, 0, 0.5f, 0, 0}),
        "accept a spring target in referenced motor-shaft radians");
  f.Run(24);
  Near(f.axis.status().current.iq_target_a, 0.2f, 2e-6f,
       "axis converts its referenced turns to radians before the spring law");
  Check(ImpedanceRequest(f, {position, 0.25f * kTwoPi, 0, 0.1f, 0}),
        "accept desired angular velocity in radians per second");
  f.Run(24);
  Near(f.axis.status().current.iq_target_a, 0.05f * kTwoPi, 2e-6f,
       "desired velocity is not incorrectly treated as turns per second");

  const ImpedanceTarget first{position + 0.3f, 0.4f, 0.2f, 0.03f, 0.1f};
  const ImpedanceTarget last{position - 0.1f, -0.2f, 0.3f, 0.04f, -0.02f};
  Check(ImpedanceRequest(f, first) && ImpedanceRequest(f, last),
        "multiple complete impedance frames can arrive before the next outer "
        "step");
  const auto accepted = AxisControllerTestAccess::Impedance(f.axis);
  Check(accepted.position_rad == last.position_rad &&
            accepted.velocity_rad_s == last.velocity_rad_s &&
            accepted.stiffness_nm_per_rad == last.stiffness_nm_per_rad &&
            accepted.damping_nm_s_per_rad == last.damping_nm_s_per_rad &&
            accepted.feedforward_torque_nm == last.feedforward_torque_nm,
        "the latest accepted frame replaces all five fields together");
  f.Run(24);
  Near(f.axis.status().current.iq_target_a, -0.116f, 3e-6f,
       "one outer step consumes the last complete frame rather than mixed "
       "fields");
  Check(ImpedanceRequest(f, {}),
        "zero gains and feedforward are valid replacement values");
  f.Run(24);
  Near(f.axis.status().current.iq_target_a, 0.0f, 1e-7f,
       "a zero frame clears every previously active impedance contribution");

  config.pll_filter_hz = 400.0f;
  AxisFixture moving(config);
  StartImpedance(moving);
  Check(ImpedanceRequest(moving, {0, 0, 0, 0.01f, 0}),
        "accept pure damping of measured mechanical velocity");
  for (unsigned j = 1; j <= 800; ++j) {
    moving.sample.encoder_raw =
        static_cast<uint16_t>(std::lround(j * moving.sample.pwm_dt * kCounts)) &
        (kCounts - 1);
    Check(moving.Step().commit,
          "measured damping remains active during smooth encoder motion");
  }
  Check(moving.axis.status().position.velocity_turns_s > 0.8f,
        "the encoder fixture establishes nonzero measured velocity");
  Near(moving.axis.status().current.iq_target_a,
       -moving.axis.status().position.velocity_turns_s * kTwoPi * 0.01f / 0.5f,
       0.005f,
       "measured velocity is converted from turns per second to radians per "
       "second");
}

void TestImpedanceValidationAndWatchdog() {
  AxisFixture idle(ImpedanceAxisConfig());
  const char* blocker = nullptr;
  Check(!ImpedanceRequest(idle, {}, &blocker) && blocker &&
            !std::strcmp(blocker, "impedance_state"),
        "impedance target outside impedance state reports impedance_state");

  AxisFixture f(ImpedanceAxisConfig());
  StartImpedance(f);
  const ImpedanceTarget valid{0, 0, 0, 0, 0.1f};
  float ImpedanceTarget::* fields[] = {
      &ImpedanceTarget::position_rad,
      &ImpedanceTarget::velocity_rad_s,
      &ImpedanceTarget::stiffness_nm_per_rad,
      &ImpedanceTarget::damping_nm_s_per_rad,
      &ImpedanceTarget::feedforward_torque_nm,
  };
  for (const auto field : fields) {
    for (const float bad : {std::numeric_limits<float>::quiet_NaN(),
                            std::numeric_limits<float>::infinity(),
                            -std::numeric_limits<float>::infinity()}) {
      auto invalid = valid;
      invalid.*field = bad;
      blocker = nullptr;
      Check(ImpedanceRequest(f, valid) &&
                !ImpedanceRequest(f, invalid, &blocker) && blocker &&
                !std::strcmp(blocker, "impedance_parameter"),
            "axis rejects every nonfinite target field without replacing the "
            "accepted frame");
      f.Run(24);
      Near(f.axis.status().current.iq_target_a, 0.2f, 1e-6f,
           "rejected impedance frames preserve the previous accepted torque");
    }
  }
  for (const auto gain : {&ImpedanceTarget::stiffness_nm_per_rad,
                          &ImpedanceTarget::damping_nm_s_per_rad}) {
    auto invalid = valid;
    invalid.*gain = -0.001f;
    blocker = nullptr;
    Check(!ImpedanceRequest(f, invalid, &blocker) && blocker &&
              !std::strcmp(blocker, "impedance_parameter"),
          "axis rejects negative stiffness and damping");
  }
  for (const float sign : {-1.0f, 1.0f}) {
    auto invalid = valid;
    invalid.velocity_rad_s = sign * (30.0f * kTwoPi + 0.01f);
    blocker = nullptr;
    Check(!ImpedanceRequest(f, invalid, &blocker) && blocker &&
              !std::strcmp(blocker, "velocity_limit"),
          "target speed must respect the configured angular-speed limit");
    invalid = valid;
    invalid.feedforward_torque_nm = sign * 2.001f;
    blocker = nullptr;
    Check(!ImpedanceRequest(f, invalid, &blocker) && blocker &&
              !std::strcmp(blocker, "torque_limit"),
          "target feedforward must respect the configured torque limit");
  }
  const AxisRequestKind legacy[] = {
      AxisRequestKind::kHeartbeat,         AxisRequestKind::kMove,
      AxisRequestKind::kVelocity,          AxisRequestKind::kCurrentTarget,
      AxisRequestKind::kFeedforwardTorque, AxisRequestKind::kOpenLoopTarget,
  };
  for (const auto kind : legacy)
    Check(!f.Request(kind),
          "legacy motion, current, torque and heartbeat commands cannot update "
          "impedance");

  auto remote_config = ImpedanceAxisConfig();
  remote_config.command_timeout_ms = 3;
  AxisFixture remote(remote_config);
  StartImpedance(remote, 0.0f, true);
  Check(ImpedanceRequest(remote, {}),
        "a valid zero frame refreshes the impedance watchdog");
  remote.Run(30);
  for (const auto kind : legacy)
    Check(!remote.Request(kind, 0.0f, true),
          "legacy commands cannot act as impedance heartbeats");
  auto invalid = valid;
  invalid.stiffness_nm_per_rad = -1.0f;
  Check(!ImpedanceRequest(remote, invalid),
        "rejected frames cannot renew the command deadline");
  AxisRequest query{AxisRequestKind::kStartImpedance};
  Check(remote.axis.ReadyBlocker(query, remote.sample) != nullptr,
        "readiness queries do not renew active impedance commands");
  remote.Run(29);
  Check(Off(remote.Step()) &&
            remote.axis.status().fault == AxisFault::kCommandTimeout,
        "impedance times out from its last valid five-field frame despite "
        "legacy traffic");
  Check(!ImpedanceRequest(remote, valid),
        "a faulted impedance axis cannot resume from another target");

  AxisFixture forced_remote(remote_config);
  StartImpedance(forced_remote, 0.0f, false);
  Check(ImpedanceRequest(forced_remote, {}),
        "accept a valid frame after an impedance start marked local by its "
        "caller");
  forced_remote.Run(59);
  Check(
      Off(forced_remote.Step()) &&
          forced_remote.axis.status().fault == AxisFault::kCommandTimeout,
      "impedance forces command supervision even when request.remote is false");

  remote_config.command_timeout_ms = 2;
  AxisFixture wrapped(remote_config, UINT32_MAX - 22U * 8500U);
  StartImpedance(wrapped, 0.0f, true);
  Check(ImpedanceRequest(wrapped, {}),
        "accept an impedance frame across the timer wrap");
  wrapped.Run(39);
  Check(ImpedanceRequest(wrapped, {}),
        "only a valid impedance frame extends the wrapped deadline");
  wrapped.Run(39);
  Check(Off(wrapped.Step()) &&
            wrapped.axis.status().fault == AxisFault::kCommandTimeout,
        "unsigned watchdog timing remains correct for remote impedance");
}

void TestImpedanceCompensationAndDirectionalLimits() {
  auto config = ImpedanceAxisConfig();
  config.position_kp = 20.0f;
  config.position_ki = 20.0f;
  config.position_kd = 10.0f;
  config.position_integral_limit_nm = 1.0f;
  config.trajectory_velocity_turns_s = 0.01f;
  config.trajectory_accel_turns_s2 = 0.02f;
  config.inertia_kg_m2 = 0.1f;
  config.friction_positive_nm = 0.3f;
  config.friction_negative_nm = 0.4f;
  config.cogging_enabled = 1;
  config.cogging_scale_a = 0.25f;
  for (auto& entry : config.cogging) entry = 32767;
  AxisFixture compensated(config);
  StartImpedance(compensated, 0.125f);
  Check(
      ImpedanceRequest(compensated, {0.125f * kTwoPi + 0.2f, 2.0f, 0.1f, 0, 0}),
      "apply impedance with legacy trajectory and compensation configured");
  compensated.Run(300);
  Near(compensated.axis.status().current.iq_target_a, 0.04f, 3e-6f,
       "axis impedance excludes trajectory, legacy PID, mechanical feedforward "
       "and cogging");
  Near(compensated.axis.status().reference_acceleration_turns_s2, 0.0f, 0.0f,
       "impedance does not publish a trajectory acceleration");

  config = ImpedanceAxisConfig();
  config.soft_min_turns = -0.25f;
  config.soft_max_turns = 0.25f;
  AxisFixture travel(config);
  StartImpedance(travel, 0.25f);
  ImpedanceTarget target{0.25f * kTwoPi, 0, 0, 0, 0.5f};
  auto outside = target;
  outside.position_rad += 0.01f;
  const char* travel_blocker = nullptr;
  Check(!ImpedanceRequest(travel, outside, &travel_blocker) && travel_blocker &&
            !std::strcmp(travel_blocker, "soft_travel"),
        "impedance refuses rather than clips targets beyond soft travel");
  outside.position_rad = -0.25f * kTwoPi - 0.01f;
  Check(!ImpedanceRequest(travel, outside),
        "negative soft-travel target is checked in radians");
  Check(ImpedanceRequest(travel, target),
        "an exact soft-boundary target is legal");
  travel.Run(24);
  Near(travel.axis.status().current.iq_target_a, 0.0f, 1e-7f,
       "positive soft boundary blocks outward impedance torque");
  target.feedforward_torque_nm = -0.5f;
  Check(ImpedanceRequest(travel, target),
        "negative impedance torque may return from the soft boundary");
  travel.Run(24);
  Near(travel.axis.status().current.iq_target_a, -1.0f, 1e-6f,
       "soft travel preserves inward impedance torque");

  config = ImpedanceAxisConfig();
  config.soft_velocity_turns_s = 10.0f;
  config.pll_filter_hz = 200.0f;
  AxisFixture speed(config);
  StartImpedance(speed);
  Check(ImpedanceRequest(speed, {0, 0, 0, 0, 2.0f}),
        "request torque before soft-speed foldback");
  for (unsigned j = 1; j < 1200; ++j) {
    speed.sample.encoder_raw = static_cast<uint16_t>(std::lround(
                                   j * 20.0f * speed.sample.pwm_dt * kCounts)) &
                               (kCounts - 1);
    Check(speed.Step().commit,
          "impedance remains active inside the hard velocity limit");
  }
  Near(speed.axis.status().current.iq_target_a, 2.0f, 0.05f,
       "soft speed folds accelerating impedance torque through directional Iq "
       "limits");
  Check(ImpedanceRequest(speed, {0, 0, 0, 0, -2.0f}),
        "reverse torque is valid during positive motion");
  speed.Run(24);
  Near(speed.axis.status().current.iq_target_a, -4.0f, 1e-6f,
       "soft speed leaves full braking impedance torque available");
}

void TestImpedanceStopsAndProtection() {
  auto config = ImpedanceAxisConfig();
  AxisFixture stopped(config);
  StartImpedance(stopped);
  Check(ImpedanceRequest(stopped, {0, 0, 0, 0, 0.25f}),
        "set a pre-stop impedance torque");
  stopped.Run(24);
  Check(stopped.Request(AxisRequestKind::kStop) &&
            stopped.axis.status().state == AxisState::kStopping,
        "impedance stop enters the existing controlled current ramp");
  stopped.Run(20);
  Near(stopped.axis.status().current.iq_target_a, 0.4f, 1e-5f,
       "impedance stop ramps from effective Iq at stop_ramp_a_s");
  AxisOutput output;
  for (unsigned j = 0; j < 120 && !stopped.axis.idle(); ++j)
    output = stopped.Step();
  Check(stopped.axis.idle() && Off(output),
        "controlled impedance stop eventually closes the bridge");
  stopped.sample.pwm_enabled = false;
  Check(stopped.Request(AxisRequestKind::kStartImpedance),
        "restart requires a fresh explicit start");
  stopped.Enable();
  stopped.Run(24);
  Near(stopped.axis.status().current.iq_target_a, 0.0f, 1e-7f,
       "an explicit impedance restart cannot restore the previous torque");
  Check(stopped.Request(AxisRequestKind::kEmergencyStop) &&
            Off(stopped.Step()) &&
            stopped.axis.status().fault == AxisFault::kEmergencyStop,
        "impedance emergency stop latches and disables immediately");

  AxisFixture encoder(config);
  StartImpedance(encoder);
  encoder.sample.encoder_valid = false;
  Check(Off(encoder.Step()) &&
            encoder.axis.status().fault == AxisFault::kEncoder &&
            !encoder.axis.status().position_reference_valid,
        "encoder loss disables impedance and invalidates its mechanical "
        "reference");
  encoder.sample.encoder_valid = true;
  encoder.sample.pwm_enabled = false;
  encoder.Step();
  Check(encoder.Request(AxisRequestKind::kClear) &&
            !encoder.Request(AxisRequestKind::kStartImpedance),
        "clearing an encoder fault does not recreate the impedance reference");
  AxisFixture current(config);
  StartImpedance(current);
  current.SetCurrent(6.0f, -3.0f);
  Check(Off(current.Step()) &&
            current.axis.status().fault == AxisFault::kOvercurrent,
        "impedance retains phase overcurrent protection");
  AxisFixture sample(config);
  StartImpedance(sample);
  sample.sample.phase[1].current_valid = false;
  Check(Off(sample.Step()) && sample.axis.status().fault == AxisFault::kSample,
        "impedance cannot drive with invalid A/B current samples");

  for (const bool velocity : {false, true}) {
    auto guarded = config;
    guarded.following_timeout_ms = 3;
    guarded.following_position_turns = velocity ? 0.0f : 0.05f;
    guarded.following_velocity_turns_s = velocity ? 0.1f : 0.0f;
    AxisFixture following(guarded);
    StartImpedance(following);
    Check(
        ImpedanceRequest(following, {velocity ? 0.0f : 0.1f * kTwoPi,
                                     velocity ? 0.2f * kTwoPi : 0.0f, 0, 0, 0}),
        "following protection also observes zero-gain impedance targets");
    AxisOutput fault_output;
    for (unsigned j = 0;
         j < 200 && following.axis.status().fault == AxisFault::kNone; ++j)
      fault_output = following.Step();
    Check(following.axis.status().fault == AxisFault::kFollowingError &&
              Off(fault_output),
          "sustained impedance following error faults before committing the "
          "failing sample");
    Near(velocity ? following.axis.status().following_velocity_error_turns_s
                  : following.axis.status().following_position_error_turns,
         velocity ? -0.2f : -0.1f, 2e-6f,
         "following diagnostics preserve signed mechanical turn units");
  }
  config.pll_filter_hz = 400.0f;
  config.velocity_limit_turns_s = 5.0f;
  AxisFixture overspeed(config);
  StartImpedance(overspeed);
  for (unsigned j = 1;
       j <= 400 && overspeed.axis.status().fault == AxisFault::kNone; ++j) {
    overspeed.sample.encoder_raw =
        static_cast<uint16_t>(
            std::lround(j * 10.0f * overspeed.sample.pwm_dt * kCounts)) &
        (kCounts - 1);
    output = overspeed.Step();
  }
  Check(overspeed.axis.status().fault == AxisFault::kOverspeed && Off(output),
        "impedance retains the hard measured-velocity trip");
}

void TestImpedanceWithEitherOuterLoop() {
  for (const auto mode :
       {AxisConfig::kOuterLoopCombined, AxisConfig::kOuterLoopCascade}) {
    auto config = ImpedanceAxisConfig();
    config.outer_loop_mode = mode;
    config.position_kp = 10.0f;
    config.cascade_position_kp = 10.0f;
    config.velocity_kp = 5.0f;
    config.velocity_ki = 2.0f;
    config.torque_constant_nm_per_a = 0.5f;
    AxisFixture f(config);
    StartImpedance(f);
    Check(ImpedanceRequest(f, {0.1f, 0.2f, 1.0f, 0.5f, 0.03f}),
          "impedance accepts one SI target with either configured position "
          "outer loop");
    CheckToneRejected(f, ToneRequest(), "tone_state");
    f.Run(40);
    Near(f.axis.status().current.iq_target_a, 0.46f, 1e-6f,
         "impedance torque excludes the selected position and velocity gains");
  }
}

#if PHASECHORD_DEFER_POSITION_OUTER
void TestImpedanceOuterAfterPwmCommit() {
  AxisFixture f(ImpedanceAxisConfig());
  StartImpedance(f);
  Check(ImpedanceRequest(f, {0, 0, 0, 0, 0.25f}),
        "set torque before testing deferred impedance updates");
  for (unsigned j = 0; j < 24; ++j) {
    const auto output = f.Step(SoftwareSinCos, false);
    Check(output.commit && output.advance_position_outer,
          "impedance asks for an outer update after a successful PWM commit");
    Near(f.axis.status().current.iq_target_a, 0.0f, 1e-7f,
         "without commit completion the new impedance torque remains "
         "unconsumed");
  }
  bool consumed = false;
  for (unsigned j = 0; j < 26; ++j) {
    Check(f.Step(SoftwareSinCos, false).commit,
          "the deferred fixture continues to produce valid PWM");
    consumed |= f.axis.status().current.iq_target_a > 0.4f;
    Check(f.AfterPwmCommit(),
          "advance impedance only after the simulated PWM write");
  }
  Check(consumed,
        "a later PWM sample consumes the committed 1 kHz impedance update");
  Check(!f.AfterPwmCommit(G431_FAULT_BREAK) &&
            f.axis.status().fault == AxisFault::kBoard && Off(f.Step()),
        "a late board fault also closes the impedance bridge");
}
#endif

void TestReferenceCurveCommandsAndScheduling() {
  // 1. 串联参数边界校验（无 trajectory_accel 仍按 1 kHz 推进）。
  {
    auto config = CascadeConfig();
    config.trajectory_accel_turns_s2 = 0.0f;
    config.trajectory_velocity_turns_s = 1.5f;
    config.velocity_limit_turns_s = 4.0f;
    config.following_timeout_ms = 0;
    AxisFixture f(config);

    // 未启动到 position 状态前拒绝曲线请求。
    AxisRequest bad_state{AxisRequestKind::kReferenceCurve};
    bad_state.ref_curve.config = {ReferenceCurveKind::kSine,
                                  ReferenceCurveMode::kPosition, 0.25f, 0.5f};
    const char* blocker = nullptr;
    Check(!f.axis.Request(bad_state, f.sample, &blocker) && blocker &&
              std::strcmp(blocker, "position_state") == 0,
          "reference curve requires active position state");

    Check(f.Request(AxisRequestKind::kStartPosition), "start cascade position");
    f.Enable();

    // 位置正弦 v_pk = 2π * 0.5 * 1.0 = 3.14 >= trajectory_velocity(1.5) ->
    // 拒绝。
    AxisRequest over_traj{AxisRequestKind::kReferenceCurve};
    over_traj.ref_curve.config = {ReferenceCurveKind::kSine,
                                  ReferenceCurveMode::kPosition, 0.5f, 1.0f};
    blocker = nullptr;
    Check(!f.axis.Request(over_traj, f.sample, &blocker) && blocker &&
              std::strcmp(blocker, "trajectory_velocity_turns_s") == 0,
          "cascade position curve enforces trajectory_velocity_turns_s");

    // 定速正弦 v_pk = |2.0| + 2.5 = 4.5 >= velocity_limit(4.0) -> 拒绝。
    AxisRequest over_vel{AxisRequestKind::kReferenceCurve};
    over_vel.ref_curve.config = {ReferenceCurveKind::kSine,
                                 ReferenceCurveMode::kVelocity, 2.5f, 0.5f};
    over_vel.ref_curve.config.bias = 2.0f;
    blocker = nullptr;
    Check(!f.axis.Request(over_vel, f.sample, &blocker) && blocker &&
              std::strcmp(blocker, "velocity_limit") == 0,
          "velocity curve enforces velocity_limit_turns_s");

    // 合法位置正弦启动后在 1 kHz 节拍上推进参考速度（不依赖
    // trajectory_accel）。
    AxisRequest valid_pos{AxisRequestKind::kReferenceCurve};
    valid_pos.ref_curve.config = {ReferenceCurveKind::kSine,
                                  ReferenceCurveMode::kPosition, 0.2f, 0.5f};
    valid_pos.ref_curve.feedforward = true;
    Check(f.axis.Request(valid_pos, f.sample, &blocker),
          "accept valid cascade position curve");
    // 跑满 1.0 s（1000 次 1 kHz 外环 = 20000 次 20 kHz 快环；0.5 Hz
    // 正弦在此过零并达峰值速度）。
    f.Run(20000);
    const float ref_v_before = f.axis.status().reference_velocity_turns_s;
    Check(std::abs(ref_v_before) > 0.5f,
          "1 kHz reference curve advances reference velocity");

    // 在线切换 v/a 前馈关闭，不得清零当前相位或参考速度；经 80 ms
    // 斜坡平滑过渡， 1 ms 时仍保留大部分前馈力矩，40 ms 处于中间值，>= 80 ms
    // 完全收敛到纯反馈。
    const float iq_before = f.axis.status().current.iq_target_a;
    AxisRequest toggle_ff{AxisRequestKind::kReferenceFeedforward};
    toggle_ff.ref_curve.feedforward = false;
    Check(f.axis.Request(toggle_ff, f.sample, &blocker),
          "toggle feedforward live while curve running");
    Near(f.axis.status().reference_velocity_turns_s, ref_v_before, 1e-6f,
         "live feedforward toggle preserves curve phase");
    f.Run(20);
    Check(f.axis.status().reference_velocity_turns_s != ref_v_before,
          "curve keeps running smoothly after feedforward toggle");
    const float iq_after_1ms = f.axis.status().current.iq_target_a;
    Check(std::abs(iq_after_1ms - iq_before) < 0.02f,
          "live feedforward toggle ramps smoothly without 1 ms step spike");

    f.Run(780);  // 累计 40 ms（半斜坡）
    const auto& st_mid = f.axis.status();
    const float iq_pure_fb_mid =
        (-config.velocity_kp * config.cascade_position_kp *
         st_mid.following_position_error_turns) /
        config.torque_constant_nm_per_a;
    const float iq_full_ff_mid =
        iq_pure_fb_mid +
        (config.velocity_kp * st_mid.reference_velocity_turns_s) /
            config.torque_constant_nm_per_a;
    const float iq_expected_mid = 0.5f * (iq_pure_fb_mid + iq_full_ff_mid);
    Near(st_mid.current.iq_target_a, iq_expected_mid, 0.02f,
         "feedforward ramp reaches midpoint near 40 ms");

    f.Run(1000);  // 累计 90 ms（>= 80 ms，完全进入纯反馈）
    const auto& st_done = f.axis.status();
    const float iq_pure_fb_done =
        (-config.velocity_kp * config.cascade_position_kp *
         st_done.following_position_error_turns) /
        config.torque_constant_nm_per_a;
    Near(st_done.current.iq_target_a, iq_pure_fb_done, 0.01f,
         "feedforward ramp settles to pure feedback after 80 ms");

    // stop / move / velocity 会退出参考曲线。
    Check(f.Request(AxisRequestKind::kReferenceStop),
          "stop active reference curve back to position hold");
    Near(f.axis.status().reference_velocity_turns_s, 0.0f, 1e-6f,
         "ref stop zeroes reference velocity");
    AxisRequest bad_ff{AxisRequestKind::kReferenceFeedforward};
    blocker = nullptr;
    Check(!f.axis.Request(bad_ff, f.sample, &blocker) && blocker &&
              std::strcmp(blocker, "ref_inactive") == 0,
          "live feedforward toggle requires an active curve");
  }

  // 2. 缺失 cascade_position_kp 时：位置曲线阻断，但定速曲线允许执行。
  {
    auto config = CascadeConfig();
    config.cascade_position_kp = 0.0f;
    config.following_timeout_ms = 0;
    AxisFixture f(config);
    Check(f.Request(AxisRequestKind::kStartPosition),
          "start speed-only cascade");
    f.Enable();

    AxisRequest pos_curve{AxisRequestKind::kReferenceCurve};
    pos_curve.ref_curve.config = {ReferenceCurveKind::kSine,
                                  ReferenceCurveMode::kPosition, 0.1f, 0.2f};
    const char* blocker = nullptr;
    Check(!f.axis.Request(pos_curve, f.sample, &blocker) && blocker &&
              std::strcmp(blocker, "cascade_position_kp") == 0,
          "position curve requires cascade_position_kp");

    AxisRequest vel_curve{AxisRequestKind::kReferenceCurve};
    vel_curve.ref_curve.config = {ReferenceCurveKind::kTriangle,
                                  ReferenceCurveMode::kVelocity, 1.0f, 0.5f};
    vel_curve.ref_curve.config.bias = 0.5f;
    Check(f.axis.Request(vel_curve, f.sample, &blocker),
          "velocity curve succeeds without cascade_position_kp");
    f.Run(10000);
    Check(std::abs(f.axis.status().reference_velocity_turns_s) > 0.1f,
          "cascade velocity curve advances velocity reference");
    Check(f.axis.status().following_position_error_turns == 0.0f,
          "cascade velocity curve skips position following error");
  }

  // 3. 软行程保护：位置曲线越出软行程时阻断启动，定速曲线开启软行程时阻断。
  {
    auto config = MotorConfig();
    config.soft_min_turns = -0.2f;
    config.soft_max_turns = 0.2f;
    config.following_timeout_ms = 0;
    AxisFixture f(config);
    Check(f.Request(AxisRequestKind::kSetPositionReference, 0.0f),
          "establish reference at 0");
    Check(f.Request(AxisRequestKind::kStartPosition), "start with soft travel");
    f.Enable();

    AxisRequest too_wide{AxisRequestKind::kReferenceCurve};
    too_wide.ref_curve.config = {ReferenceCurveKind::kSine,
                                 ReferenceCurveMode::kPosition, 0.3f, 0.2f};
    const char* blocker = nullptr;
    Check(!f.axis.Request(too_wide, f.sample, &blocker) && blocker &&
              std::strcmp(blocker, "soft_travel") == 0,
          "position curve exceeding soft travel is blocked");

    AxisRequest vel_blocked{AxisRequestKind::kReferenceCurve};
    vel_blocked.ref_curve.config = {ReferenceCurveKind::kSine,
                                    ReferenceCurveMode::kVelocity, 0.5f, 0.5f};
    blocker = nullptr;
    Check(!f.axis.Request(vel_blocked, f.sample, &blocker) && blocker &&
              std::strcmp(blocker, "soft_travel") == 0,
          "velocity curve is blocked when soft travel is enabled");
  }

  // 4. 配置了 trajectory_accel_turns_s2 时，kReferenceStop
  // 从实测速度平滑减速到零，并遵守软限位。
  {
    auto config = CascadeConfig();
    config.trajectory_accel_turns_s2 = 20.0f;
    config.trajectory_velocity_turns_s = 1.5f;
    config.velocity_limit_turns_s = 4.0f;
    config.soft_min_turns = -0.2f;
    config.soft_max_turns = 0.2f;
    config.following_timeout_ms = 0;
    AxisFixture f(config);
    Check(f.Request(AxisRequestKind::kSetPositionReference, 0.0f),
          "establish reference for smooth ref stop");
    Check(f.Request(AxisRequestKind::kStartPosition),
          "start cascade position for smooth ref stop");
    f.Enable();

    AxisRequest pos_curve{AxisRequestKind::kReferenceCurve};
    pos_curve.ref_curve.config = {ReferenceCurveKind::kSine,
                                  ReferenceCurveMode::kPosition, 0.1f, 0.5f};
    const char* blocker = nullptr;
    Check(f.axis.Request(pos_curve, f.sample, &blocker),
          "start curve before smooth ref stop");

    // 让编码器以 1.0 rev/s 稳定旋转 120 ms（到达 0.12 rev），随后退出曲线。
    for (unsigned j = 1; j <= 2400; ++j) {
      f.sample.encoder_raw = static_cast<uint16_t>(std::lround(
                                 j * 1.0f * f.sample.pwm_dt * kCounts)) &
                             (kCounts - 1);
      Check(f.Step().commit, "run forward before smooth ref stop");
    }
    const float v_exit = f.axis.status().position.velocity_turns_s;
    Check(v_exit > 0.8f, "measured velocity settled before ref stop");

    Check(f.Request(AxisRequestKind::kReferenceStop),
          "smooth ref stop accepted");
    Near(f.axis.status().reference_velocity_turns_s, v_exit, 1e-4f,
         "smooth ref stop seeds reference velocity from measured velocity");

    // 1 ms 后仍在平滑减速，100 ms 后完全停稳到 0。
    f.Run(20);
    Check(f.axis.status().reference_velocity_turns_s > 0.7f &&
              f.axis.status().reference_velocity_turns_s < v_exit,
          "smooth ref stop decelerates gradually instead of hard zero");
    f.Run(2000);
    Near(f.axis.status().reference_velocity_turns_s, 0.0f, 1e-4f,
         "smooth ref stop settles reference velocity to zero");
    Check(f.axis.status().state == AxisState::kPosition,
          "smooth ref stop keeps position state active");
  }
}

void TestCoggingClosedLoopSimulation() {
  // 在真实 AxisController + 14 位量化编码器 + 200 Hz PLL + 刚体动力学闭环中，
  // 分别验证串联外环（含非零 velocity_ki）与单外环（含非零
  // position_ki）下的齿槽收敛与纹波抑制。
  auto cogging_true = [](double turns) {
    return 0.07 * std::cos(kTwoPi * turns) +
           0.11 * std::sin(kTwoPi * 7.0 * turns) +
           0.05 * std::cos(kTwoPi * 14.0 * turns) +
           0.03 * std::cos(kTwoPi * 28.0 * turns);
  };

  for (std::uint32_t loop_mode :
       {AxisConfig::kOuterLoopCascade, AxisConfig::kOuterLoopCombined}) {
    AxisConfig config = MotorConfig(20000);
    config.outer_loop_mode = loop_mode;
    config.bus_voltage_v = 12.4f;
    config.phase_resistance_ohm = 3.0f;
    config.phase_inductance_h = 0.00043f;
    config.pole_pairs = 7;
    config.torque_constant_nm_per_a = 0.04f;
    config.current_limit_a = 1.5f;
    config.trip_current_a = 2.5f;
    config.torque_limit_nm = 0.1f;
    config.velocity_limit_turns_s = 10.0f;
    config.pll_filter_hz = 200.0f;
    config.calibration_current_a = 0.6f;
    config.calibration_speed_turns_s = 0.1f;
    config.calibration_settle_s = 0.1f;
    config.velocity_kp = 0.08f;
    config.velocity_ki = 0.5f;
    config.cascade_position_kp = 20.0f;
    config.trajectory_velocity_turns_s = 2.0f;
    config.position_kp = 0.8f;
    config.position_kd = 0.015f;
    config.position_ki = 0.5f;
    config.position_integral_limit_nm = 0.05f;
    config.velocity_integral_limit_nm = 0.05f;

    // 低速稳态纹波对比在零外部摩擦/偏置负载下进行，单独隔离齿槽补偿收益；
    // 标定过程本身注入库仑摩擦、粘滞阻尼与恒定直流负载。
    auto measure_speed_ripple_rms = [&](AxisConfig& run_cfg) {
      AxisFixture f(run_cfg);
      Check(f.Request(AxisRequestKind::kStartPosition), "start ripple probe");
      f.Enable();
      Check(f.Request(AxisRequestKind::kVelocity, 0.1f), "command 0.1 rev/s");
      double rotor_turns = 0.0;
      double rotor_vel = 0.0;
      double iq_actual = 0.0;
      double sq_sum = 0.0;
      unsigned count = 0;
      const double dt = f.sample.pwm_dt;
      for (unsigned step = 0; step < 60000; ++step) {
        const double elec_rad = rotor_turns * run_cfg.pole_pairs * kTwoPi;
        const double i_alpha = -iq_actual * std::sin(elec_rad);
        const double i_beta = iq_actual * std::cos(elec_rad);
        f.SetCurrent(
            static_cast<float>(i_alpha),
            static_cast<float>(0.5 * (std::sqrt(3.0) * i_beta - i_alpha)));
        f.sample.encoder_raw =
            static_cast<uint16_t>(std::lround(rotor_turns * kCounts)) &
            (kCounts - 1);
        const auto out = f.Step();
        Check(out.commit, "ripple probe keeps driving");
        iq_actual = f.axis.status().current.iq_target_a;
        const double accel = (iq_actual - cogging_true(rotor_turns)) *
                             run_cfg.torque_constant_nm_per_a /
                             (2.0e-5 * kTwoPi);
        rotor_vel += accel * dt;
        rotor_turns += rotor_vel * dt;
        // 丢弃前 1 s 起步暂态，统计后 2 s（1 圈以上）转速纹波 RMS。
        if (step >= 20000) {
          const double err = rotor_vel - 0.1;
          sq_sum += err * err;
          ++count;
        }
      }
      return std::sqrt(sq_sum / count);
    };

    const double baseline_ripple = measure_speed_ripple_rms(config);

    // 启动齿槽标定并执行完整双向 20 kHz 闭环仿真（注入方向性摩擦与 0.12 A
    // 负载）。
    AxisFixture cal(config);
    AxisRequest calibrate{AxisRequestKind::kCalibrate};
    calibrate.calibration = CalibrationKind::kCogging;
    const char* blocker = nullptr;
    Check(cal.axis.ReadyBlocker(calibrate, cal.sample) == nullptr,
          "cogging readiness passes");
    Check(cal.axis.Request(calibrate, cal.sample, &blocker),
          "start closed-loop cogging calibration");
    double rotor_turns = 0.0;
    double rotor_vel = 0.0;
    double iq_actual = 0.0;
    const double dt = cal.sample.pwm_dt;
    unsigned off_steps = 0;
    for (unsigned step = 0;
         step < 1400000 && cal.axis.status().state == AxisState::kCalibration;
         ++step) {
      const double elec_rad = rotor_turns * config.pole_pairs * kTwoPi;
      const double i_alpha = -iq_actual * std::sin(elec_rad);
      const double i_beta = iq_actual * std::cos(elec_rad);
      cal.SetCurrent(
          static_cast<float>(i_alpha),
          static_cast<float>(0.5 * (std::sqrt(3.0) * i_beta - i_alpha)));
      cal.sample.encoder_raw =
          static_cast<uint16_t>(std::lround(rotor_turns * kCounts)) &
          (kCounts - 1);
      const auto out = cal.Step();
      if (out.enable) {
        cal.sample.pwm_armed = true;
      } else if (Off(out)) {
        cal.sample.pwm_enabled = false;
        iq_actual = 0.0;
        ++off_steps;
      } else if (cal.sample.pwm_armed) {
        cal.sample.pwm_armed = false;
        cal.sample.pwm_enabled = true;
      } else if (out.commit) {
        iq_actual = cal.axis.status().current.iq_target_a;
        const double friction =
            0.07 * std::tanh(rotor_vel / 0.02) + 0.04 * rotor_vel;
        const double accel =
            (iq_actual - cogging_true(rotor_turns) - friction - 0.12) *
            config.torque_constant_nm_per_a / (2.0e-5 * kTwoPi);
        rotor_vel += accel * dt;
        rotor_turns += rotor_vel * dt;
      }
    }
    Check(
        cal.axis.idle() && cal.axis.status().calibration_progress == 1.0f &&
            cal.axis.status().calibration_failure == CalibrationFailure::kNone,
        "closed-loop cogging calibration completes cleanly");
    Check(off_steps >= AxisConfig::kTableSize * 3U,
          "table combine, reduce and quantize run with bridge off");
    Check(cal.axis.ConsumeCalibration(config) && config.cogging_enabled == 1,
          "consume calibrated cogging table");

    CoggingTable cog_table{};
    std::copy(std::begin(config.cogging), std::end(config.cogging),
              cog_table.begin());
    double err_sq = 0.0;
    for (int i = 0; i < kCoggingTableSize; ++i) {
      const float frac = static_cast<float>(i) / kCoggingTableSize;
      const double est =
          CoggingCurrent(cog_table, config.cogging_scale_a, frac);
      const double diff = est - cogging_true(frac);
      err_sq += diff * diff / kCoggingTableSize;
    }
    const double table_rms_err = std::sqrt(err_sq);
    const double compensated_ripple = measure_speed_ripple_rms(config);
    Check(table_rms_err < 0.025,
          "closed-loop calibration recovers true cogging waveform despite "
          "friction and load");
    Check(compensated_ripple < 0.35 * baseline_ripple,
          "calibrated cogging table reduces 0.1 rev/s velocity ripple by >65%");
  }

  // 压力测试：低带宽串联速度环（~19 Hz，velocity_kp = 0.015）+ 7 极对 12N14P 的
  // 84x 高频齿槽 + 重摩擦负载。
  {
    auto stress_cogging = [](double turns) {
      return 0.06 * std::sin(kTwoPi * 7.0 * turns) +
             0.05 * std::cos(kTwoPi * 14.0 * turns) +
             0.05 * std::cos(kTwoPi * 84.0 * turns);
    };
    AxisConfig config = MotorConfig(20000);
    config.outer_loop_mode = AxisConfig::kOuterLoopCascade;
    config.bus_voltage_v = 12.4f;
    config.phase_resistance_ohm = 3.0f;
    config.phase_inductance_h = 0.00043f;
    config.pole_pairs = 7;
    config.torque_constant_nm_per_a = 0.04f;
    config.current_limit_a = 1.5f;
    config.trip_current_a = 2.5f;
    config.torque_limit_nm = 0.1f;
    config.velocity_limit_turns_s = 10.0f;
    config.pll_filter_hz = 200.0f;
    config.calibration_current_a = 0.6f;
    config.calibration_speed_turns_s = 0.1f;
    config.calibration_settle_s = 0.1f;
    config.velocity_kp = 0.015f;
    config.velocity_ki = 0.15f;
    config.cascade_position_kp = 10.0f;
    config.trajectory_velocity_turns_s = 2.0f;
    config.velocity_integral_limit_nm = 0.05f;

    auto measure_stress_ripple = [&](AxisConfig& run_cfg) {
      AxisFixture f(run_cfg);
      Check(f.Request(AxisRequestKind::kStartPosition),
            "start stress ripple probe");
      f.Enable();
      Check(f.Request(AxisRequestKind::kVelocity, 0.1f),
            "command 0.1 rev/s stress");
      double rotor_turns = 0.0;
      double rotor_vel = 0.0;
      double iq_actual = 0.0;
      double sq_sum = 0.0;
      unsigned count = 0;
      const double dt = f.sample.pwm_dt;
      for (unsigned step = 0; step < 60000; ++step) {
        const double elec_rad = rotor_turns * run_cfg.pole_pairs * kTwoPi;
        const double i_alpha = -iq_actual * std::sin(elec_rad);
        const double i_beta = iq_actual * std::cos(elec_rad);
        f.SetCurrent(
            static_cast<float>(i_alpha),
            static_cast<float>(0.5 * (std::sqrt(3.0) * i_beta - i_alpha)));
        f.sample.encoder_raw =
            static_cast<uint16_t>(std::lround(rotor_turns * kCounts)) &
            (kCounts - 1);
        Check(f.Step().commit, "stress ripple probe keeps driving");
        iq_actual = f.axis.status().current.iq_target_a;
        const double accel = (iq_actual - stress_cogging(rotor_turns)) *
                             run_cfg.torque_constant_nm_per_a /
                             (2.0e-5 * kTwoPi);
        rotor_vel += accel * dt;
        rotor_turns += rotor_vel * dt;
        if (step >= 20000) {
          const double err = rotor_vel - 0.1;
          sq_sum += err * err;
          ++count;
        }
      }
      return std::sqrt(sq_sum / count);
    };

    const double baseline = measure_stress_ripple(config);
    AxisFixture cal(config);
    AxisRequest calibrate{AxisRequestKind::kCalibrate};
    calibrate.calibration = CalibrationKind::kCogging;
    Check(cal.axis.Request(calibrate, cal.sample),
          "start 84x weak-loop cogging cal");
    double rotor_turns = 0.0;
    double rotor_vel = 0.0;
    double iq_actual = 0.0;
    const double dt = cal.sample.pwm_dt;
    for (unsigned step = 0;
         step < 1400000 && cal.axis.status().state == AxisState::kCalibration;
         ++step) {
      const double elec_rad = rotor_turns * config.pole_pairs * kTwoPi;
      const double i_alpha = -iq_actual * std::sin(elec_rad);
      const double i_beta = iq_actual * std::cos(elec_rad);
      cal.SetCurrent(
          static_cast<float>(i_alpha),
          static_cast<float>(0.5 * (std::sqrt(3.0) * i_beta - i_alpha)));
      cal.sample.encoder_raw =
          static_cast<uint16_t>(std::lround(rotor_turns * kCounts)) &
          (kCounts - 1);
      const auto out = cal.Step();
      if (out.enable) {
        cal.sample.pwm_armed = true;
      } else if (Off(out)) {
        cal.sample.pwm_enabled = false;
        iq_actual = 0.0;
      } else if (cal.sample.pwm_armed) {
        cal.sample.pwm_armed = false;
        cal.sample.pwm_enabled = true;
      } else if (out.commit) {
        iq_actual = cal.axis.status().current.iq_target_a;
        const double friction =
            0.12 * std::tanh(rotor_vel / 0.02) + 0.04 * rotor_vel;
        const double accel =
            (iq_actual - stress_cogging(rotor_turns) - friction - 0.15) *
            config.torque_constant_nm_per_a / (2.0e-5 * kTwoPi);
        rotor_vel += accel * dt;
        rotor_turns += rotor_vel * dt;
      }
    }
    Check(
        cal.axis.idle() && cal.axis.status().calibration_progress == 1.0f &&
            cal.axis.status().calibration_failure == CalibrationFailure::kNone,
        "84x weak-loop cogging completes cleanly");
    Check(cal.axis.ConsumeCalibration(config) && config.cogging_enabled == 1,
          "consume 84x weak-loop cogging table");
    CoggingTable cog_table{};
    std::copy(std::begin(config.cogging), std::end(config.cogging),
              cog_table.begin());
    double err_sq = 0.0;
    for (int i = 0; i < kCoggingTableSize; ++i) {
      const float frac = static_cast<float>(i) / kCoggingTableSize;
      const double diff =
          CoggingCurrent(cog_table, config.cogging_scale_a, frac) -
          stress_cogging(frac);
      err_sq += diff * diff / kCoggingTableSize;
    }
    const double rms_err = std::sqrt(err_sq);
    const double compensated = measure_stress_ripple(config);
    Check(rms_err < 0.03,
          "84x weak-loop calibration recovers cogging table within tolerance");
    Check(compensated < 0.5 * baseline,
          "84x weak-loop cogging calibration cuts 0.1 rev/s ripple by >=50%");
  }
}

void TestCoggingStartupAsyncAndStallGuard() {
  auto config = MotorConfig();
  config.outer_loop_mode = AxisConfig::kOuterLoopCascade;
  config.pll_filter_hz = 200.0f;
  config.velocity_kp = 0.01f;
  config.velocity_ki = 0.3f;
  config.velocity_integral_limit_nm = 0.1f;
  config.cascade_position_kp = 20.0f;
  config.trajectory_velocity_turns_s = 100.0f;
  config.velocity_limit_turns_s = 200.0f;
  config.soft_velocity_turns_s = 150.0f;
  config.current_limit_a = 1.2f;
  config.trip_current_a = 1.5f;
  config.torque_constant_nm_per_a = 0.04f;
  config.calibration_voltage_v = 1.0f;
  config.calibration_current_a = 0.5f;
  config.calibration_speed_turns_s = 0.1f;
  config.friction_positive_nm = 0.05f;
  config.friction_negative_nm = 0.05f;
  config.inertia_kg_m2 = 1.0e-4f;

  // 1.
  // 验证空闲、电压校准与齿槽校准的编码器同步切换标志，以及软速启用时的标定限流。
  {
    AxisFixture f(config);
    Check(!f.axis.calibration_needs_sync_encoder(),
          "idle axis keeps async encoder prefetch");
    AxisRequest r_cal{AxisRequestKind::kCalibrate};
    r_cal.calibration = CalibrationKind::kResistance;
    Check(f.axis.Request(r_cal, f.sample) &&
              f.axis.calibration_needs_sync_encoder(),
          "resistance calibration switches to synchronous encoder reads");
    f.axis.Trip(AxisFault::kBoard, f.sample);
    Check(
        f.axis.status().calibration_failure == CalibrationFailure::kCancelled &&
            !f.axis.calibration_needs_sync_encoder(),
        "tripping during calibration propagates kCancelled and drops sync "
        "flag");
  }

  {
    AxisFixture f(config);
    AxisRequest cogging{AxisRequestKind::kCalibrate};
    cogging.calibration = CalibrationKind::kCogging;
    Check(f.axis.Request(cogging, f.sample) &&
              !f.axis.calibration_needs_sync_encoder(),
          "closed-loop cogging keeps async encoder prefetch");
    f.Enable();
    f.Run(256 + 2000);
    Check(std::abs(f.axis.status().current.iq_target_a) <=
              config.calibration_current_a + 1e-6f,
          "reused startup_servo_ enforces cogging_current_limit_a with soft "
          "velocity enabled");
  }

  // 2. 在 0.1 rev/s 弱串联环中注入 0.4 s 硬卡滞，确认不堆出 0.5 A
  // 虚拟刚度墙并仍能平顺收敛。
  AxisFixture cal(config);
  AxisRequest cogging{AxisRequestKind::kCalibrate};
  cogging.calibration = CalibrationKind::kCogging;
  Check(cal.axis.Request(cogging, cal.sample),
        "start cascade cogging with injected mid-run stall");
  auto cogging_true = [](double turns) {
    return 0.015 * std::sin(kTwoPi * 14.0 * turns) +
           0.008 * std::cos(kTwoPi * 7.0 * turns);
  };
  double rotor_turns = 0.13;
  double rotor_vel = 0.0;
  double iq_actual = 0.0;
  const double dt = cal.sample.pwm_dt;
  bool stall_done = false;
  for (unsigned step = 0;
       step < 1400000 && cal.axis.status().state == AxisState::kCalibration;
       ++step) {
    const double elec_rad = rotor_turns * config.pole_pairs * kTwoPi;
    const double i_alpha = -iq_actual * std::sin(elec_rad);
    const double i_beta = iq_actual * std::cos(elec_rad);
    cal.SetCurrent(
        static_cast<float>(i_alpha),
        static_cast<float>(0.5 * (std::sqrt(3.0) * i_beta - i_alpha)));
    cal.sample.encoder_raw =
        static_cast<uint16_t>(std::lround(rotor_turns * kCounts)) &
        (kCounts - 1);
    const auto out = cal.Step();
    if (out.enable) {
      cal.sample.pwm_armed = true;
    } else if (Off(out)) {
      cal.sample.pwm_enabled = false;
      iq_actual = 0.0;
    } else if (cal.sample.pwm_armed) {
      cal.sample.pwm_armed = false;
      cal.sample.pwm_enabled = true;
    } else if (out.commit) {
      iq_actual = cal.axis.status().current.iq_target_a;
      // 在精调阶段注入 0.4 s 机械卡死，复现高积分推力堆滞工况。
      if (step >= 200000 && step < 208000) {
        rotor_vel = 0.0;
        stall_done = true;
      } else {
        const double friction =
            0.005 * std::tanh(rotor_vel / 0.02) + 0.002 * rotor_vel;
        const double accel =
            (iq_actual - cogging_true(rotor_turns) - friction) *
            config.torque_constant_nm_per_a / (2.0e-5 * kTwoPi);
        rotor_vel += accel * dt;
        rotor_turns += rotor_vel * dt;
      }
    }
  }
  Check(stall_done && cal.axis.idle() &&
            cal.axis.status().calibration_progress == 1.0f &&
            cal.axis.status().calibration_failure == CalibrationFailure::kNone,
        "cogging with mid-run stall completes cleanly");
  Check(cal.axis.ConsumeCalibration(config) && config.cogging_enabled == 1,
        "consume cogging table after mid-run stall");
  Check(config.cogging_scale_a > 0.005f && config.cogging_scale_a < 0.08f,
        "stall guard prevents saturation walls after hard stall");
}
void TestAudioStreamLifecycleAndBudget() {
  auto config = MotorConfig();
  config.bus_voltage_v = 12.0f;
  config.phase_resistance_ohm = 0.8f;
  config.phase_inductance_h = 0.0001f;
  AxisFixture f(config);

  AxisRequest ready_q{AxisRequestKind::kAudioStart};
  Check(!f.axis.ReadyBlocker(ready_q, f.sample),
        "idle healthy axis reports ready for audio stream");

  auto make_audio = [](float sample_hz, float volts, bool d_axis = false,
                       float min_hz = 150.0f) {
    AxisRequest r{AxisRequestKind::kAudioStart};
    r.audio_sample_hz = sample_hz;
    r.tone_v = volts;
    r.audio_d_axis = d_axis;
    r.tone_hz = min_hz;
    return r;
  };
  const char* blocker = nullptr;
  Check(!f.axis.Request(make_audio(2000.0f, 0.4f), f.sample, &blocker) &&
            blocker && std::strcmp(blocker, "audio_sample_rate") == 0,
        "reject audio sample rate below 4 kHz");
  Check(!f.axis.Request(make_audio(16000.0f, 0.4f, false, 80.0f), f.sample,
                        &blocker) &&
            blocker && std::strcmp(blocker, "audio_frequency") == 0,
        "reject min_hz below 100 Hz");
  // 空闲态实时音频流可使用独立放宽预算（0.75 * available_v，0.75 *
  // min(current_limit_a, trip_current_a)）。
  Check(f.axis.Request(make_audio(16000.0f, 1.0f, false, 100.0f), f.sample,
                       &blocker) &&
            f.Request(AxisRequestKind::kAudioStop) && f.axis.idle(),
        "idle audio stream accepts high-headroom 1.0 V playback and cancels "
        "cleanly");
  Check(!f.axis.Request(make_audio(16000.0f, 3.2f, false, 100.0f), f.sample,
                        &blocker) &&
            blocker && std::strcmp(blocker, "tone_current") == 0,
        "reject idle audio stream exceeding 0.75 * current_limit_a ripple");
  Check(!f.axis.Request(make_audio(16000.0f, 3.8f, false, 1000.0f), f.sample,
                        &blocker) &&
            blocker && std::strcmp(blocker, "tone_voltage") == 0,
        "reject idle audio stream exceeding 0.75 * available_v voltage");

  // 从空闲状态启动 q 轴音频流，开桥后进入 kTone 并按样本驱动 Vq。
  Check(f.axis.Request(make_audio(16000.0f, 0.38f, false, 200.0f), f.sample,
                       &blocker) &&
            f.axis.status().state == AxisState::kTone &&
            f.axis.status().audio_active,
        "idle audio start enters kTone and marks audio_active");
  Check(f.axis.AudioSnapshot().active &&
            f.axis.AudioSnapshot().capacity_samples ==
                AudioStreamPlayer::kCapacity,
        "audio snapshot exposes active capacity");

  // 与已启动的音频流叠加单音时，单音与实时流共用同一放宽后的空闲预算。
  Check(!f.axis.Request(ToneRequest(500.0f, 2.3f), f.sample, &blocker) &&
            blocker && std::strcmp(blocker, "tone_current") == 0,
        "tone preflight shares idle ripple budget with active audio stream");
  Check(!f.axis.Request(ToneRequest(2000.0f, 3.3f), f.sample, &blocker) &&
            blocker && std::strcmp(blocker, "tone_voltage") == 0,
        "tone preflight shares idle voltage budget with active audio stream");

  f.Enable();
  Check(f.axis.Request(ToneRequest(500.0f, 0.25f), f.sample, &blocker) &&
            f.axis.status().tone_active && f.axis.status().audio_active,
        "idle tone within shared 75% headroom coexists with audio stream");
  Check(f.Request(AxisRequestKind::kToneStop),
        "stop overlay tone before checking dc stream output");
  f.Run(50);
  Check(!f.axis.status().tone_active && f.axis.status().audio_active &&
            f.axis.status().state == AxisState::kTone,
        "overlay tone release keeps active audio stream in kTone");
  std::array<std::int16_t, AudioStreamPlayer::kPrimeSamples> dc_half{};
  dc_half.fill(32767);
  Check(f.axis.PushAudioSamples(dc_half.data(), dc_half.size(), 1),
        "push full prime block");
  f.Run(50);
  Check(f.axis.status().audio_active &&
            std::abs(f.axis.status().current.vq_v) > 0.2f &&
            std::abs(f.axis.status().current.vd_v) < 0.05f,
        "q-axis stream drives Vq after priming and attack");

  // kAudioStop 释放后自动关桥回 IDLE。
  Check(f.Request(AxisRequestKind::kAudioStop), "request audio stop");
  bool off = false;
  for (int i = 0; i < 60 && !off; ++i) {
    off = Off(f.Step());
  }
  Check(off && f.axis.idle() && !f.axis.status().audio_active,
        "audio stop fades out and disables bridge");
  f.sample.pwm_enabled = false;

  // 电流模式下测试 d 轴注入与 Fault 自动静音。
  AxisFixture d_axis(config);
  Check(d_axis.Request(AxisRequestKind::kStartCurrent), "start current mode");
  d_axis.Enable();
  d_axis.Run(4);
  const float quiet_vd = d_axis.axis.status().current.vd_v;
  const float quiet_vq = d_axis.axis.status().current.vq_v;
  // 闭环运行时叠加音频流仍严格受 1/4 相压与 1/2 过流余量限制。
  Check(!d_axis.axis.Request(make_audio(16000.0f, 1.0f, true, 100.0f),
                             d_axis.sample, &blocker) &&
            blocker && std::strcmp(blocker, "tone_current") == 0,
        "closed-loop audio stream keeps strict ripple budget");
  Check(!d_axis.axis.Request(make_audio(16000.0f, 1.3f, true, 1000.0f),
                             d_axis.sample, &blocker) &&
            blocker && std::strcmp(blocker, "tone_voltage") == 0,
        "closed-loop audio stream keeps strict quarter-bus voltage limit");
  Check(d_axis.axis.Request(make_audio(16000.0f, 0.35f, true, 300.0f),
                            d_axis.sample, &blocker) &&
            d_axis.axis.AudioSnapshot().d_axis,
        "accept d-axis audio stream in current mode");
  Check(d_axis.axis.PushAudioSamples(dc_half.data(), dc_half.size(), 1),
        "push samples to d-axis audio");
  d_axis.Run(50);
  Check(std::abs(d_axis.axis.status().current.vd_v - quiet_vd) > 0.2f &&
            std::abs(d_axis.axis.status().current.vq_v - quiet_vq) < 0.05f,
        "d-axis audio stream drives Vd without disturbing Vq");
  Check(d_axis.Request(AxisRequestKind::kStop) &&
            !d_axis.axis.status().audio_active,
        "axis stop immediately silences active audio stream");
}

void TestToneRetriggerAndStartupServoRestore() {
  auto config = MotorConfig();
  config.calibration_current_a = 0.25f;
  config.position_kp = 100.0f;
  AxisFixture f(config);

  // 先执行一次齿槽校准，使 servo_
  // 处于改写过的校准限流与前馈配置（servo_config_dirty_）。
  AxisRequest calibrate{AxisRequestKind::kCalibrate};
  calibrate.calibration = CalibrationKind::kCogging;
  Check(f.axis.Request(calibrate, f.sample),
        "start cogging calibration before tone retrigger test");
  f.Enable();
  f.Run(10);
  Check(f.Request(AxisRequestKind::kStop) && f.axis.idle() && Off(f.Step()),
        "stop cogging calibration back to idle");
  f.sample.pwm_enabled = false;

  // 连续多轮从空闲触发提示音，并在 kTone 态内切音，验证不会卡死且保持无故障。
  for (unsigned cycle = 0; cycle < 4; ++cycle) {
    Check(f.axis.Request(ToneRequest(880.0f + 110.0f * cycle, 0.8f, 6, 0),
                         f.sample) &&
              f.axis.status().state == AxisState::kTone &&
              f.axis.status().tone_active,
          "idle tone triggers cleanly on repeated playback");
    f.Enable();
    f.Run(20);
    Check(f.axis.Request(ToneRequest(1320.0f + 55.0f * cycle, 0.6f, 6, 0),
                         f.sample) &&
              f.axis.status().state == AxisState::kTone,
          "melody note retrigger inside kTone succeeds");
    f.Run(20);
    if (cycle % 2 == 0) {
      Check(f.Request(AxisRequestKind::kToneStop),
            "tone stop starts release back to idle");
    }
    bool off = false;
    for (unsigned step = 0; step < 200 && !off; ++step) {
      off = Off(f.Step());
    }
    Check(off && f.axis.idle() && !f.axis.status().tone_active &&
              f.axis.status().fault == AxisFault::kNone,
          "tone returns cleanly to idle between repeated clicks");
    f.sample.pwm_enabled = false;
  }

  // 进入 kTone 时应已将 startup_servo_ 的完整电流限幅恢复并清脏标志；
  // 随后切到 kCurrent 即使走仅恢复限幅的快路径，也应保留完整的 4 A 限幅而非
  // 0.25 A。
  Check(f.Request(AxisRequestKind::kStartCurrent) &&
            f.Request(AxisRequestKind::kCurrentTarget, 1.0f),
        "start current mode above calibration current limit after tones");
  f.Enable();
  Near(f.axis.status().current.iq_target_a, 1.0f, 1e-6f,
       "startup servo limits remain intact after cogging -> tone -> current");
}

void TestPositionInputFilterClosedLoopAndHandoffs() {
  // 1. 验证闭环刚体模型下，启用 position_filter_hz 相对无滤波阶跃显著降低
  // 峰值 |Iq| 与峰值跟随误差，且无超调并按二阶动态延迟平滑收敛。
  struct StepMetrics {
    float peak_abs_iq = 0.0f;
    float peak_pos_err = 0.0f;
    float final_turns = 0.0f;
    float max_turns = 0.0f;
    float min_turns = 0.0f;
    float ref_at_32ms = 0.0f;
  };
  auto run_closed_loop_step = [&](std::uint32_t outer_mode, float filter_hz) {
    AxisConfig cfg = MotorConfig();
    cfg.outer_loop_mode = outer_mode;
    cfg.bus_voltage_v = 24.0f;
    cfg.pole_pairs = 2;
    cfg.torque_constant_nm_per_a = 0.5f;
    cfg.current_limit_a = 10.0f;
    cfg.trip_current_a = 12.0f;
    cfg.torque_limit_nm = 3.0f;
    cfg.pll_filter_hz = 250.0f;
    cfg.velocity_limit_turns_s = 30.0f;
    cfg.trajectory_accel_turns_s2 = 0.0f;
    cfg.position_filter_hz = filter_hz;
    cfg.inertia_kg_m2 = 2.0e-4f;
    cfg.following_position_turns = 0.5f;
    cfg.following_timeout_ms = 200u;
    if (outer_mode == AxisConfig::kOuterLoopCombined) {
      cfg.position_kp = 10.0f;
      cfg.position_kd = 0.25f;
    } else {
      cfg.cascade_position_kp = 20.0f;
      cfg.velocity_kp = 0.12f;
      cfg.velocity_ki = 0.8f;
      cfg.trajectory_velocity_turns_s = 25.0f;
    }

    AxisFixture f(cfg);
    // 注册位置参考前先让估计器稳定数拍，检查 kStartPosition 零冲击。
    for (int i = 0; i < 20; ++i) {
      Check(Off(f.Step()), "idle warmup keeps bridge off");
    }
    Check(f.Request(AxisRequestKind::kSetPositionReference, 0.0f),
          "set zero position reference");
    Check(f.Request(AxisRequestKind::kStartPosition),
          "start position with filter");
    f.Enable();
    f.Run(20);
    Near(f.axis.status().reference_velocity_turns_s, 0.0f, 1e-6f,
         "start position holds zero ref velocity");
    Near(f.axis.status().reference_acceleration_turns_s2, 0.0f, 1e-6f,
         "start position holds zero ref accel");

    Check(f.Request(AxisRequestKind::kMove, 0.2f), "command 0.2 turn move");
    if (filter_hz > 0.0f) {
      // 刚发出 move 时参考不瞬跳，延迟到外环按 dt 推进。
      const auto target_now = AxisControllerTestAccess::TargetPosition(f.axis);
      Near(AxisControllerTestAccess::PositionDifference(
               target_now.whole, target_now.fraction, 0, 0.0f),
           0.0f, 1e-4f, "filtered move does not jump target on Request");
    }

    StepMetrics m{};
    double rotor_turns = 0.0;
    double rotor_vel = 0.0;
    double iq_actual = 0.0;
    const double dt = f.sample.pwm_dt;
    for (unsigned step = 1; step <= 6000; ++step) {
      const double elec_rad = rotor_turns * cfg.pole_pairs * kTwoPi;
      const double i_alpha = -iq_actual * std::sin(elec_rad);
      const double i_beta = iq_actual * std::cos(elec_rad);
      f.SetCurrent(
          static_cast<float>(i_alpha),
          static_cast<float>(0.5 * (std::sqrt(3.0) * i_beta - i_alpha)));
      f.sample.encoder_raw =
          static_cast<uint16_t>(std::lround(rotor_turns * kCounts)) &
          (kCounts - 1);
      Check(f.Step().commit, "closed-loop step commits");
      Check(f.axis.status().fault == AxisFault::kNone,
            "closed-loop step stays fault-free");
      const auto& st = f.axis.status();
      m.peak_abs_iq = std::max(m.peak_abs_iq, std::abs(st.current.iq_a));
      m.peak_pos_err =
          std::max(m.peak_pos_err, std::abs(st.following_position_error_turns));
      iq_actual = st.current.iq_target_a;
      const double torque = iq_actual * cfg.torque_constant_nm_per_a -
                            0.001 * (rotor_vel * kTwoPi);
      const double accel = torque / (cfg.inertia_kg_m2 * kTwoPi);
      rotor_vel += accel * dt;
      rotor_turns += rotor_vel * dt;
      m.max_turns = std::max(m.max_turns, static_cast<float>(rotor_turns));
      m.min_turns = std::min(m.min_turns, static_cast<float>(rotor_turns));
      if (step == 640) {
        const auto target_32ms =
            AxisControllerTestAccess::TargetPosition(f.axis);
        m.ref_at_32ms = AxisControllerTestAccess::PositionDifference(
            target_32ms.whole, target_32ms.fraction, 0, 0.0f);
      }
    }
    m.final_turns = static_cast<float>(rotor_turns);
    return m;
  };

  for (const auto mode :
       {AxisConfig::kOuterLoopCombined, AxisConfig::kOuterLoopCascade}) {
    const auto raw = run_closed_loop_step(mode, 0.0f);
    const auto filtered = run_closed_loop_step(mode, 5.0f);
    Check(filtered.peak_abs_iq < 0.6f * raw.peak_abs_iq,
          "2nd-order filter cuts peak |Iq| cleanly");
    Check(filtered.peak_pos_err < 0.25f * raw.peak_pos_err,
          "2nd-order filter cuts peak position following error cleanly");
    Check(filtered.max_turns <= 0.205f && filtered.min_turns >= -0.002f,
          "2nd-order filter has negligible overshoot");
    Near(filtered.final_turns, 0.2f, 0.005f, "filtered step settles to goal");
    // 5 Hz 时 t = 1/(2π·5) ≈ 31.8 ms，临界阻尼位置参考应推进约 0.2·(1-2/e) ≈
    // 0.053 turns。
    Check(filtered.ref_at_32ms > 0.04f && filtered.ref_at_32ms < 0.07f,
          "filtered reference exhibits expected 2nd-order phase lag");
  }

  // 2. 验证相对 move 语义、软限位钳制、不均匀更新与掉帧后平滑收敛。
  AxisConfig cfg = MotorConfig();
  cfg.outer_loop_mode = AxisConfig::kOuterLoopCascade;
  cfg.pll_filter_hz = 120.0f;
  cfg.cascade_position_kp = 18.0f;
  cfg.velocity_kp = 0.4f;
  cfg.velocity_ki = 1.0f;
  cfg.trajectory_velocity_turns_s = 25.0f;
  cfg.trajectory_accel_turns_s2 = 0.0f;
  cfg.position_filter_hz = 10.0f;
  cfg.soft_min_turns = -0.25f;
  cfg.soft_max_turns = 0.35f;
  cfg.following_position_turns = 0.5f;
  cfg.following_timeout_ms = 200u;

  AxisFixture f(cfg);
  for (int i = 0; i < 20; ++i) {
    Check(Off(f.Step()), "soft-travel idle warmup keeps bridge off");
  }
  Check(f.Request(AxisRequestKind::kSetPositionReference, 0.0f),
        "set soft-travel reference");
  Check(f.Request(AxisRequestKind::kStartPosition),
        "start cascade position with soft travel");
  f.Enable();

  // 不均匀更新 + 18 ms
  // 掉帧空窗期间，用近似刚体位置跟随确保不超跟随门限且参考连续。
  const unsigned gaps_ms[] = {3u, 11u, 2u, 18u, 4u};
  double sim_turns = 0.0;
  float prev_ref = 0.0f;
  for (unsigned idx = 0; idx < 5; ++idx) {
    // 末次给出大 delta 测试软限位上限 0.35 钳制，前几次递增相对目标。
    const float cmd_delta = (idx == 4u) ? 1.0f : 0.06f;
    Check(f.Request(AxisRequestKind::kMove, cmd_delta),
          "irregular/dropout move update accepted");
    for (unsigned step = 0; step < gaps_ms[idx] * 20u; ++step) {
      f.sample.encoder_raw =
          static_cast<uint16_t>(std::lround(sim_turns * kCounts)) &
          (kCounts - 1);
      Check(f.Step().commit, "irregular move keeps committing");
      const auto& st = f.axis.status();
      Check(st.fault == AxisFault::kNone,
            "no following fault across uneven update intervals");
      sim_turns += st.reference_velocity_turns_s * f.sample.pwm_dt;
      const auto t_pos = AxisControllerTestAccess::TargetPosition(f.axis);
      const float cur_ref = AxisControllerTestAccess::PositionDifference(
          t_pos.whole, t_pos.fraction, 0, 0.0f);
      Check(std::abs(cur_ref - prev_ref) < 0.02f,
            "target stays continuous across dropped command updates");
      Check(cur_ref <= cfg.soft_max_turns + 1e-4f,
            "filtered reference obeys clamped soft_max_turns");
      prev_ref = cur_ref;
    }
  }
  for (unsigned step = 0; step < 4000; ++step) {
    f.sample.encoder_raw =
        static_cast<uint16_t>(std::lround(sim_turns * kCounts)) & (kCounts - 1);
    Check(f.Step().commit, "settle after irregular updates");
    sim_turns += f.axis.status().reference_velocity_turns_s * f.sample.pwm_dt;
  }
  Near(prev_ref, 0.0f, 1.0f, "keeps compiler happy on loop read");
  Near(f.axis.status().referenced_position_turns, cfg.soft_max_turns, 0.01f,
       "clamped move settles at soft_max_turns");
  Near(f.axis.status().reference_velocity_turns_s, 0.0f, 1e-3f,
       "settled move zeros ref velocity");

  // 3. 启停与切换衔接：反向 move、kVelocity -> kMove（双外环）、kReferenceStop
  // 无反冲停稳、kStop 重启。 反向 move：先启动负向移动，运行 15 ms
  // 取得负向速度后再下发反向 move。
  Check(f.Request(AxisRequestKind::kMove, -0.5f), "reverse move from 0.35");
  for (unsigned step = 0; step < 300; ++step) {
    f.sample.encoder_raw =
        static_cast<uint16_t>(std::lround(sim_turns * kCounts)) & (kCounts - 1);
    Check(f.Step().commit, "reverse phase commits");
    sim_turns += f.axis.status().reference_velocity_turns_s * f.sample.pwm_dt;
  }
  const float vel_before_retarget = f.axis.status().reference_velocity_turns_s;
  const auto target_before_retarget =
      AxisControllerTestAccess::TargetPosition(f.axis);
  Check(vel_before_retarget < -0.5f, "moving in negative direction");
  Check(f.Request(AxisRequestKind::kMove, 0.35f),
        "retarget opposite direction mid-flight");
  const auto target_after_retarget =
      AxisControllerTestAccess::TargetPosition(f.axis);
  Near(AxisControllerTestAccess::PositionDifference(
           target_after_retarget.whole, target_after_retarget.fraction,
           target_before_retarget.whole, target_before_retarget.fraction),
       0.0f, 1e-6f, "retarget preserves target position continuously");
  Near(f.axis.status().reference_velocity_turns_s, vel_before_retarget, 1e-6f,
       "retarget preserves reference velocity continuously");
  // 次外环节拍上位置仍靠负初速延续一拍后再平滑减速并回转（无速度阶跃）。
  for (unsigned step = 0; step < 20; ++step) {
    f.sample.encoder_raw =
        static_cast<uint16_t>(std::lround(sim_turns * kCounts)) & (kCounts - 1);
    Check(f.Step().commit, "first outer tick after reversal");
    sim_turns += f.axis.status().reference_velocity_turns_s * f.sample.pwm_dt;
  }
  const float vel_after_first_tick = f.axis.status().reference_velocity_turns_s;
  const auto target_after_first_tick =
      AxisControllerTestAccess::TargetPosition(f.axis);
  const float delta_first_tick = AxisControllerTestAccess::PositionDifference(
      target_after_first_tick.whole, target_after_first_tick.fraction,
      target_before_retarget.whole, target_before_retarget.fraction);
  Check(delta_first_tick < 0.0f && vel_after_first_tick < 0.0f &&
            vel_after_first_tick > vel_before_retarget,
        "first outer tick decelerates smoothly without instant sign reversal");
  Check(std::abs(vel_after_first_tick - vel_before_retarget) < 3.0f,
        "reference velocity evolves continuously without step jump");

  // kVelocity -> kMove 平滑接续（串联与单外环）及 kReferenceCurve ->
  // kReferenceStop 无反冲停稳。
  for (const auto mode :
       {AxisConfig::kOuterLoopCascade, AxisConfig::kOuterLoopCombined}) {
    AxisConfig handoff_cfg = MotorConfig();
    handoff_cfg.outer_loop_mode = mode;
    handoff_cfg.pll_filter_hz = 120.0f;
    handoff_cfg.position_filter_hz = 10.0f;
    handoff_cfg.trajectory_accel_turns_s2 = 0.0f;
    handoff_cfg.velocity_limit_turns_s = 30.0f;
    if (mode == AxisConfig::kOuterLoopCascade) {
      handoff_cfg.cascade_position_kp = 10.0f;
      handoff_cfg.velocity_kp = 0.5f;
      handoff_cfg.trajectory_velocity_turns_s = 20.0f;
    } else {
      handoff_cfg.position_kp = 8.0f;
      handoff_cfg.position_kd = 0.2f;
    }
    AxisFixture h(handoff_cfg);
    for (int i = 0; i < 20; ++i) {
      Check(Off(h.Step()), "handoff idle warmup keeps bridge off");
    }
    Check(h.Request(AxisRequestKind::kStartPosition), "start handoff test");
    h.Enable();
    double turns = 0.0;
    Check(h.Request(AxisRequestKind::kVelocity, 2.0f),
          "command steady velocity");
    for (unsigned step = 0; step < 600; ++step) {
      h.sample.encoder_raw =
          static_cast<uint16_t>(std::lround(turns * kCounts)) & (kCounts - 1);
      Check(h.Step().commit, "velocity run");
      turns += 2.0 * h.sample.pwm_dt;
    }
    Check(h.Request(AxisRequestKind::kMove, 0.3f), "velocity to move handoff");
    Check(h.axis.status().reference_velocity_turns_s > 0.5f,
          "velocity -> move retains non-zero velocity state");
    for (unsigned step = 0; step < 200; ++step) {
      h.sample.encoder_raw =
          static_cast<uint16_t>(std::lround(turns * kCounts)) & (kCounts - 1);
      Check(h.Step().commit, "filtered move after velocity");
      Check(h.axis.status().reference_velocity_turns_s > 0.0f,
            "smooth handoff stays forward without negative spike");
      turns += h.axis.status().reference_velocity_turns_s * h.sample.pwm_dt;
    }

    // 验证仅启用 position_filter_hz（无 trajectory_accel）时的 kReferenceStop
    // 单调减速停稳。
    if (mode == AxisConfig::kOuterLoopCombined) {
      AxisRequest ref_req{AxisRequestKind::kReferenceCurve};
      ref_req.ref_curve.config = {ReferenceCurveKind::kSine,
                                  ReferenceCurveMode::kPosition, 0.1f, 2.0f};
      ref_req.ref_curve.config.ramp_s = 0.0f;
      Check(h.axis.Request(ref_req, h.sample), "start sine ref curve");
      const double curve_base = turns;
      for (unsigned step = 0; step < 500; ++step) {
        // 连续推进机械位置至正向高速区后再触发 ref stop。
        h.sample.encoder_raw =
            static_cast<uint16_t>(std::lround(turns * kCounts)) & (kCounts - 1);
        Check(h.Step().commit, "sine curve runs");
        turns = curve_base +
                0.1 * std::sin(kTwoPi * 2.0 * (step + 1) * h.sample.pwm_dt);
      }
      const float stop_v0 = h.axis.status().position.velocity_turns_s;
      Check(stop_v0 > 0.3f, "ref curve has positive velocity before ref stop");
      Check(h.Request(AxisRequestKind::kReferenceStop), "ref stop with filter");
      float prev_v = h.axis.status().reference_velocity_turns_s;
      Check(prev_v > 0.3f, "ref stop initializes filter velocity from v0");
      for (unsigned step = 0; step < 3000; ++step) {
        h.sample.encoder_raw =
            static_cast<uint16_t>(std::lround(turns * kCounts)) & (kCounts - 1);
        Check(h.Step().commit, "ref stop settles smoothly");
        const float v = h.axis.status().reference_velocity_turns_s;
        Check(v >= -1e-5f && v <= prev_v + 1e-4f,
              "filter-assisted ref stop decelerates monotonically");
        prev_v = v;
        turns += v * h.sample.pwm_dt;
      }
      Near(h.axis.status().reference_velocity_turns_s, 0.0f, 1e-3f,
           "filter-assisted ref stop settles to rest");

      // kStop 关桥后再次启动保持零初速、无残留状态。
      Check(h.Request(AxisRequestKind::kStop), "request stop");
      bool stopped = false;
      for (int k = 0; k < 40 && !stopped; ++k) {
        stopped = Off(h.Step());
      }
      Check(stopped && h.axis.idle(), "axis stops cleanly to idle");
      h.sample.pwm_enabled = false;
      Check(h.Request(AxisRequestKind::kStartPosition),
            "restart position after filtered stop");
      h.Enable();
      Near(h.axis.status().reference_velocity_turns_s, 0.0f, 1e-6f,
           "restarted axis has clean zero ref velocity");
    }
  }

  // 4. 大位移启用 position_filter_hz 时严格遵守 trajectory_velocity_turns_s。
  for (const auto mode :
       {AxisConfig::kOuterLoopCascade, AxisConfig::kOuterLoopCombined}) {
    AxisConfig cap_cfg = MotorConfig();
    cap_cfg.outer_loop_mode = mode;
    cap_cfg.bus_voltage_v = 24.0f;
    cap_cfg.pole_pairs = 2;
    cap_cfg.torque_constant_nm_per_a = 0.5f;
    cap_cfg.current_limit_a = 10.0f;
    cap_cfg.trip_current_a = 12.0f;
    cap_cfg.torque_limit_nm = 3.0f;
    cap_cfg.pll_filter_hz = 250.0f;
    cap_cfg.velocity_limit_turns_s = 30.0f;
    cap_cfg.trajectory_velocity_turns_s = 0.25f;
    cap_cfg.trajectory_accel_turns_s2 = 0.0f;
    cap_cfg.position_filter_hz = 5.0f;
    cap_cfg.inertia_kg_m2 = 2.0e-4f;
    cap_cfg.following_position_turns = 0.1f;
    cap_cfg.following_timeout_ms = 200u;
    if (mode == AxisConfig::kOuterLoopCombined) {
      cap_cfg.position_kp = 10.0f;
      cap_cfg.position_kd = 0.25f;
    } else {
      cap_cfg.cascade_position_kp = 20.0f;
      cap_cfg.velocity_kp = 0.12f;
      cap_cfg.velocity_ki = 0.8f;
    }

    AxisFixture cap(cap_cfg);
    for (int i = 0; i < 20; ++i) {
      Check(Off(cap.Step()), "speed-capped filter warmup keeps bridge off");
    }
    Check(cap.Request(AxisRequestKind::kSetPositionReference, 0.0f),
          "set zero reference for speed-capped filtered move");
    Check(cap.Request(AxisRequestKind::kStartPosition),
          "start position for speed-capped filtered move");
    cap.Enable();
    Check(cap.Request(AxisRequestKind::kMove, 1.0f),
          "command 1.0 turn move under 0.25 turns/s filter cap");

    double rotor_turns = 0.0;
    double rotor_vel = 0.0;
    double iq_actual = 0.0;
    float peak_ref_vel = 0.0f;
    float max_turns = 0.0f;
    const double dt = cap.sample.pwm_dt;
    for (unsigned step = 0; step < 96000; ++step) {
      const double elec_rad = rotor_turns * cap_cfg.pole_pairs * kTwoPi;
      const double i_alpha = -iq_actual * std::sin(elec_rad);
      const double i_beta = iq_actual * std::cos(elec_rad);
      cap.SetCurrent(
          static_cast<float>(i_alpha),
          static_cast<float>(0.5 * (std::sqrt(3.0) * i_beta - i_alpha)));
      cap.sample.encoder_raw =
          static_cast<uint16_t>(std::lround(rotor_turns * kCounts)) &
          (kCounts - 1);
      Check(cap.Step().commit, "speed-capped filtered move keeps committing");
      const auto& st = cap.axis.status();
      Check(st.fault == AxisFault::kNone,
            "speed-capped filtered move avoids following faults");
      Check(
          std::abs(st.reference_velocity_turns_s) <= 0.25f + 1e-5f,
          "filtered move reference speed respects trajectory_velocity_turns_s");
      peak_ref_vel =
          std::max(peak_ref_vel, std::abs(st.reference_velocity_turns_s));
      iq_actual = st.current.iq_target_a;
      const double torque = iq_actual * cap_cfg.torque_constant_nm_per_a -
                            0.001 * (rotor_vel * kTwoPi);
      const double accel = torque / (cap_cfg.inertia_kg_m2 * kTwoPi);
      rotor_vel += accel * dt;
      rotor_turns += rotor_vel * dt;
      max_turns = std::max(max_turns, static_cast<float>(rotor_turns));
    }
    Check(peak_ref_vel > 0.24f, "filtered move reaches cruise speed cap");
    Check(max_turns <= 1.01f, "speed-capped filtered move avoids overshoot");
    Near(static_cast<float>(rotor_turns), 1.0f, 0.01f,
         "speed-capped filtered move settles cleanly to 1.0 turn");
  }
}

void TestAsymmetricTrajectoryDeceleration() {
  struct Stats {
    float max_accel_seen = 0.0f;
    float max_decel_seen = 0.0f;
    float peak_speed = 0.0f;
    float min_target = 0.0f;
    float max_target = 0.0f;
    unsigned accel_ticks = 0;
    unsigned decel_ticks = 0;
    unsigned zero_crossings = 0;
  };

  auto check_and_step = [](AxisFixture& f, float origin_turns, float accel,
                           float decel, unsigned fast_steps, bool track_ref,
                           double& enc_turns, Stats& stats) {
    // 用 1.05 ms 作为外环节拍间隔上界，吸收 float32 累加到 kPositionPeriodS
    // 的微漂移。
    constexpr float kMaxOuterDt = 0.00105f;
    const auto t0 = AxisControllerTestAccess::TargetPosition(f.axis);
    float prev_target = AxisControllerTestAccess::PositionDifference(
                            t0.whole, t0.fraction, 0, 0.0f) -
                        origin_turns;
    float prev_v = f.axis.status().reference_velocity_turns_s;
    stats.min_target = std::min(stats.min_target, prev_target);
    stats.max_target = std::max(stats.max_target, prev_target);

    for (unsigned i = 0; i < fast_steps; ++i) {
      f.sample.encoder_raw =
          static_cast<uint16_t>(std::lround(enc_turns * kCounts)) &
          (kCounts - 1);
      Check(f.Step().commit, "asymmetric trajectory step commits");
      const auto& st = f.axis.status();
      Check(st.fault == AxisFault::kNone,
            "asymmetric trajectory stays fault-free");
      const auto tn = AxisControllerTestAccess::TargetPosition(f.axis);
      const float cur_target = AxisControllerTestAccess::PositionDifference(
                                   tn.whole, tn.fraction, 0, 0.0f) -
                               origin_turns;
      if (track_ref) {
        enc_turns = cur_target + origin_turns;
      }
      const float cur_v = st.reference_velocity_turns_s;
      const float dv = cur_v - prev_v;
      const float dp = cur_target - prev_target;
      stats.peak_speed = std::max(stats.peak_speed, std::abs(cur_v));
      stats.min_target = std::min(stats.min_target, cur_target);
      stats.max_target = std::max(stats.max_target, cur_target);

      const bool updated = std::abs(dv) > 1e-7f || std::abs(dp) > 1e-7f;
      if (updated) {
        Check(
            std::abs(dp) <=
                std::max(std::abs(prev_v), std::abs(cur_v)) * kMaxOuterDt +
                    0.5f * std::min(accel, decel) * kMaxOuterDt * kMaxOuterDt +
                    1e-5f,
            "target position step obeys velocity bound");
        if (prev_v * cur_v < -1e-10f) {
          ++stats.zero_crossings;
          const float t_rem = kMaxOuterDt - std::abs(prev_v) / decel;
          Check(t_rem > 0.0f && std::abs(cur_v) <= accel * t_rem + 2e-3f,
                "zero-crossing velocity splits decel then accel cleanly");
          Check(std::abs(st.reference_acceleration_turns_s2) <=
                    std::max(accel, decel) + 0.1f,
                "zero-crossing acceleration stays within bounds");
        } else if (std::abs(dv) > 1e-6f) {
          const bool accelerating =
              (prev_v == 0.0f && cur_v != 0.0f) ||
              (cur_v != 0.0f && std::abs(cur_v) > std::abs(prev_v));
          const float limit = accelerating ? accel : decel;
          Check(std::abs(dv) <= limit * kMaxOuterDt + 1e-3f,
                accelerating ? "per-tick delta v obeys accel limit"
                             : "per-tick delta v obeys decel limit");
          const float mag_a = std::abs(st.reference_acceleration_turns_s2);
          Check(mag_a <= limit + 0.1f,
                accelerating ? "reported acceleration obeys accel limit"
                             : "reported acceleration obeys decel limit");
          if (accelerating) {
            ++stats.accel_ticks;
            stats.max_accel_seen = std::max(stats.max_accel_seen, mag_a);
          } else {
            ++stats.decel_ticks;
            stats.max_decel_seen = std::max(stats.max_decel_seen, mag_a);
          }
        }
      }
      prev_v = cur_v;
      prev_target = cur_target;
    }
  };

  auto run_move_case = [&](float accel, float decel, float vmax, float move,
                           unsigned fast_steps) {
    auto cfg = MotorConfig();
    cfg.trajectory_accel_turns_s2 = accel;
    cfg.trajectory_decel_turns_s2 = decel;
    cfg.trajectory_velocity_turns_s = vmax;
    AxisFixture f(cfg);
    Check(f.Request(AxisRequestKind::kStartPosition), "start position");
    f.Enable();
    double enc_turns = 0.0;
    Stats stats{};
    const float eff_decel = decel > 0.0f ? decel : accel;
    Check(f.Request(AxisRequestKind::kMove, move), "issue test move");
    check_and_step(f, 0.0f, accel, eff_decel, fast_steps, true, enc_turns,
                   stats);
    const auto tend = AxisControllerTestAccess::TargetPosition(f.axis);
    const float final_target = AxisControllerTestAccess::PositionDifference(
        tend.whole, tend.fraction, 0, 0.0f);
    Near(final_target, move, 2e-4f, "move reaches destination");
    Near(f.axis.status().reference_velocity_turns_s, 0.0f, 1e-6f,
         "move settles with zero velocity");
    Near(f.axis.status().reference_acceleration_turns_s2, 0.0f, 1e-6f,
         "move settles with zero acceleration");
    return stats;
  };

  // 1. 默认减速度为 0 时沿用 trajectory_accel_turns_s2 对称加减速。
  {
    const auto s = run_move_case(20.0f, 0.0f, 2.0f, 0.5f, 10000);
    Check(s.max_accel_seen > 19.5f && s.max_decel_seen > 19.5f,
          "decel=0 falls back to symmetric accel/decel");
    Check(s.min_target >= -1e-5f && s.max_target <= 0.5f + 1e-5f,
          "default symmetric move has zero overshoot");
  }

  // 2. 长距离梯形运动：校验正反不对称加减速斜率与加减速时长比。
  {
    const auto slow_brake = run_move_case(40.0f, 10.0f, 4.0f, 2.0f, 20000);
    Near(slow_brake.peak_speed, 4.0f, 1e-4f, "slow brake hits cruise speed");
    Check(
        slow_brake.max_accel_seen > 39.0f && slow_brake.max_decel_seen <= 10.1f,
        "slow brake accelerates fast and brakes slowly");
    Check(slow_brake.decel_ticks > 3u * slow_brake.accel_ticks,
          "slow brake takes ~4x longer to decelerate than accelerate");
    Check(slow_brake.min_target >= -1e-5f &&
              slow_brake.max_target <= 2.0f + 1e-5f,
          "slow brake trapezoidal move has zero overshoot");

    const auto fast_brake = run_move_case(10.0f, 40.0f, 4.0f, 2.0f, 20000);
    Near(fast_brake.peak_speed, 4.0f, 1e-4f, "fast brake hits cruise speed");
    Check(
        fast_brake.max_accel_seen <= 10.1f && fast_brake.max_decel_seen > 39.0f,
        "fast brake accelerates slowly and brakes hard");
    Check(fast_brake.accel_ticks > 3u * fast_brake.decel_ticks,
          "fast brake takes ~4x longer to accelerate than decelerate");
    Check(fast_brake.min_target >= -1e-5f &&
              fast_brake.max_target <= 2.0f + 1e-5f,
          "fast brake trapezoidal move has zero overshoot");
  }

  // 3. 短距与微距三角轨迹：检验峰值速度 sqrt(2*a*d*R/(a+d)) 与零超调停稳。
  for (const auto pair : std::array<std::pair<float, float>, 2>{{
           {80.0f, 5.0f},
           {5.0f, 80.0f},
       }}) {
    const float a = pair.first;
    const float d = pair.second;
    const auto tri = run_move_case(a, d, 10.0f, 0.05f, 8000);
    const float expected_peak = std::sqrt(2.0f * a * d * 0.05f / (a + d));
    Near(tri.peak_speed, expected_peak, 0.06f,
         "triangular move matches asymmetric peak velocity");
    Check(tri.min_target >= -1e-5f && tri.max_target <= 0.05f + 1e-5f,
          "triangular move stays monotonic without overshoot");

    const auto tiny = run_move_case(a, d, 10.0f, 0.0005f, 4000);
    Check(tiny.min_target >= -1e-5f && tiny.max_target <= 0.0005f + 1e-5f,
          "tiny asymmetric move settles cleanly without chatter");
  }

  // 4 & 5. 非零初速同向长/短位移与反向重定目标。
  for (const auto pair : std::array<std::pair<float, float>, 2>{{
           {50.0f, 8.0f},
           {8.0f, 50.0f},
       }}) {
    const float a = pair.first;
    const float d = pair.second;
    auto cfg = MotorConfig();
    cfg.trajectory_accel_turns_s2 = a;
    cfg.trajectory_decel_turns_s2 = d;
    cfg.trajectory_velocity_turns_s = 4.0f;
    AxisFixture f(cfg);
    Check(f.Request(AxisRequestKind::kStartPosition), "start nonzero vel");
    f.Enable();
    double enc_turns = 0.0;
    Stats s{};
    Check(f.Request(AxisRequestKind::kVelocity, 3.0f), "spin to +3.0 turns/s");
    check_and_step(f, 0.0f, a, d, 10000, true, enc_turns, s);
    Near(f.axis.status().reference_velocity_turns_s, 3.0f, 1e-5f,
         "velocity reaches +3.0 before move handoff");

    // 反向 move (-0.5 turns)：先按 d 减速过零，再按 a 反向加速，再按 d
    // 制动停稳。
    const auto t_before = AxisControllerTestAccess::TargetPosition(f.axis);
    const auto meas_rev = f.axis.status().position;
    const float p0 = AxisControllerTestAccess::PositionDifference(
        meas_rev.whole_turns, meas_rev.fractional_turns, 0, 0.0f);
    Check(f.Request(AxisRequestKind::kMove, -0.5f), "reverse move from +3.0");
    Near(f.axis.status().reference_velocity_turns_s, 3.0f, 1e-6f,
         "reverse move retains initial velocity without jump");
    const auto t_req = AxisControllerTestAccess::TargetPosition(f.axis);
    Near(AxisControllerTestAccess::PositionDifference(
             t_req.whole, t_req.fraction, t_before.whole, t_before.fraction),
         0.0f, 1e-6f, "reverse move retains target position on Request");
    Stats rev_stats{};
    check_and_step(f, p0, a, d, 30000, true, enc_turns, rev_stats);
    Check(rev_stats.zero_crossings >= 1u,
          "reverse move crosses zero smoothly in-flight");
    Near(AxisControllerTestAccess::PositionDifference(
             AxisControllerTestAccess::TargetPosition(f.axis).whole,
             AxisControllerTestAccess::TargetPosition(f.axis).fraction,
             meas_rev.whole_turns, meas_rev.fractional_turns),
         -0.5f, 2e-4f, "reverse move lands on relative -0.5 target");
    Near(f.axis.status().reference_velocity_turns_s, 0.0f, 1e-6f,
         "reverse move settles at rest");
  }

  // 非零初速同向远目标 (move +1.5) 与制动距离内短目标 (move +0.1)。
  {
    auto cfg = MotorConfig();
    cfg.trajectory_accel_turns_s2 = 40.0f;
    cfg.trajectory_decel_turns_s2 = 8.0f;
    cfg.trajectory_velocity_turns_s = 4.0f;
    AxisFixture f(cfg);
    Check(f.Request(AxisRequestKind::kStartPosition), "start forward handoff");
    f.Enable();
    double enc_turns = 0.0;
    Stats s{};
    Check(f.Request(AxisRequestKind::kVelocity, 3.0f), "ramp to +3.0");
    check_and_step(f, 0.0f, 40.0f, 8.0f, 4000, true, enc_turns, s);
    const float base_far = AxisControllerTestAccess::PositionDifference(
        f.axis.status().position.whole_turns,
        f.axis.status().position.fractional_turns, 0, 0.0f);
    Check(f.Request(AxisRequestKind::kMove, 1.5f), "forward move +1.5");
    Stats far_stats{};
    check_and_step(f, base_far, 40.0f, 8.0f, 20000, true, enc_turns, far_stats);
    Check(far_stats.max_target <= 1.5f + 1e-4f,
          "nonzero vel long move hits goal without overshoot");
    Near(AxisControllerTestAccess::PositionDifference(
             AxisControllerTestAccess::TargetPosition(f.axis).whole,
             AxisControllerTestAccess::TargetPosition(f.axis).fraction, 0,
             0.0f) -
             base_far,
         1.5f, 2e-4f, "nonzero vel long move settles cleanly");

    // 制动距离 9/(2*8)=0.5625 > 0.1：立即减速越过目标、平滑反向并折返停稳在
    // +0.1。
    Check(f.Request(AxisRequestKind::kVelocity, 3.0f), "ramp again to +3.0");
    check_and_step(f, 0.0f, 40.0f, 8.0f, 4000, true, enc_turns, s);
    const float base_short = AxisControllerTestAccess::PositionDifference(
        f.axis.status().position.whole_turns,
        f.axis.status().position.fractional_turns, 0, 0.0f);
    Check(f.Request(AxisRequestKind::kMove, 0.1f),
          "short move inside braking distance");
    Stats short_stats{};
    check_and_step(f, base_short, 40.0f, 8.0f, 30000, true, enc_turns,
                   short_stats);
    Check(short_stats.max_target > 0.5f && short_stats.zero_crossings >= 1u,
          "move inside braking distance decelerates and reverses cleanly");
    Near(AxisControllerTestAccess::PositionDifference(
             AxisControllerTestAccess::TargetPosition(f.axis).whole,
             AxisControllerTestAccess::TargetPosition(f.axis).fraction, 0,
             0.0f) -
             base_short,
         0.1f, 2e-4f, "short move returns smoothly to +0.1");
    Near(f.axis.status().reference_velocity_turns_s, 0.0f, 1e-6f,
         "short move stops at zero velocity");
  }

  // 6. 运动中延长及缩短重定目标：全程 p/v 连续且遵循各自加/减速约束。
  {
    auto cfg = MotorConfig();
    cfg.trajectory_accel_turns_s2 = 40.0f;
    cfg.trajectory_decel_turns_s2 = 8.0f;
    cfg.trajectory_velocity_turns_s = 4.0f;
    AxisFixture f(cfg);
    Check(f.Request(AxisRequestKind::kStartPosition), "start retarget test");
    f.Enable();
    double enc_turns = 0.0;
    Stats s{};
    Check(f.Request(AxisRequestKind::kMove, 1.0f), "initial +1.0 move");
    check_and_step(f, 0.0f, 40.0f, 8.0f, 2000, true, enc_turns, s);
    Check(f.Request(AxisRequestKind::kMove, 1.5f), "extend mid-flight");
    check_and_step(f, 0.0f, 40.0f, 8.0f, 1500, true, enc_turns, s);
    const float p_shorten = AxisControllerTestAccess::PositionDifference(
        f.axis.status().position.whole_turns,
        f.axis.status().position.fractional_turns, 0, 0.0f);
    Check(f.Request(AxisRequestKind::kMove, 0.05f),
          "shorten inside braking distance mid-flight");
    Stats shorten_stats{};
    check_and_step(f, p_shorten, 40.0f, 8.0f, 30000, true, enc_turns,
                   shorten_stats);
    Check(shorten_stats.zero_crossings >= 1u,
          "mid-flight shorten reverses continuously without step");
    Near(AxisControllerTestAccess::PositionDifference(
             AxisControllerTestAccess::TargetPosition(f.axis).whole,
             AxisControllerTestAccess::TargetPosition(f.axis).fraction, 0,
             0.0f) -
             p_shorten,
         0.05f, 2e-4f, "mid-flight shorten converges to final target");
    Near(f.axis.status().reference_velocity_turns_s, 0.0f, 1e-6f,
         "mid-flight shorten settles at rest");
  }

  // 7. 软限位制动（含负边界与 kVelocity 降速/换向）及 kReferenceStop 单调制动。
  {
    auto cfg = MotorConfig();
    cfg.soft_min_turns = -1.0f;
    cfg.soft_max_turns = 1.0f;
    cfg.trajectory_accel_turns_s2 = 40.0f;
    cfg.trajectory_decel_turns_s2 = 6.0f;
    cfg.pll_filter_hz = 150.0f;
    AxisFixture f(cfg);
    for (int i = 0; i < 20; ++i) {
      Check(Off(f.Step()), "warmup before soft-travel braking");
    }
    Check(f.Request(AxisRequestKind::kSetPositionReference, 0.0f),
          "set soft-travel zero");
    Check(f.Request(AxisRequestKind::kStartPosition), "start soft braking");
    f.Enable();
    double enc_turns = 0.0;
    Stats pos_brake{};
    Check(f.Request(AxisRequestKind::kVelocity, 2.0f), "cruise toward +soft");
    check_and_step(f, 0.0f, 40.0f, 6.0f, 20000, true, enc_turns, pos_brake);
    Check(pos_brake.max_target <= 1.0f + 1e-4f,
          "positive soft-limit brakes with decel=6 without overshoot");
    Near(f.axis.status().referenced_position_turns, 1.0f, 2e-4f,
         "settles on soft_max");
    Near(f.axis.status().reference_velocity_turns_s, 0.0f, 1e-6f,
         "zeros ref velocity at soft_max");

    Stats neg_brake{};
    Check(f.Request(AxisRequestKind::kVelocity, -2.0f), "cruise toward -soft");
    check_and_step(f, 0.0f, 40.0f, 6.0f, 40000, true, enc_turns, neg_brake);
    Check(neg_brake.min_target >= -1.0f - 1e-4f &&
              neg_brake.max_target <= 1.0f + 1e-4f,
          "negative soft-limit brakes cleanly without overshoot or bounce");
    Near(f.axis.status().referenced_position_turns, -1.0f, 2e-4f,
         "settles cleanly on soft_min");
    Near(f.axis.status().reference_velocity_turns_s, 0.0f, 1e-6f,
         "zeros ref velocity at soft_min without oscillation");
    // 静止贴靠负极限后再给同向速度仍保持静止无反弹。
    check_and_step(f, 0.0f, 40.0f, 6.0f, 1000, true, enc_turns, neg_brake);
    Near(f.axis.status().reference_velocity_turns_s, 0.0f, 1e-6f,
         "holding negative velocity against soft_min keeps v=0");
  }

  {
    auto cfg = MotorConfig();
    cfg.trajectory_accel_turns_s2 = 40.0f;
    cfg.trajectory_decel_turns_s2 = 8.0f;
    cfg.pll_filter_hz = 150.0f;
    AxisFixture f(cfg);
    for (int i = 0; i < 20; ++i) {
      Check(Off(f.Step()), "warmup before velocity changes & ref stop");
    }
    Check(f.Request(AxisRequestKind::kStartPosition), "start velocity ramps");
    f.Enable();
    double enc_turns = 0.0;
    Stats s{};
    Check(f.Request(AxisRequestKind::kVelocity, 3.0f), "ramp to +3.0");
    check_and_step(f, 0.0f, 40.0f, 8.0f, 4000, true, enc_turns, s);
    Stats ramp_down{};
    Check(f.Request(AxisRequestKind::kVelocity, 1.0f), "slow down +3 -> +1");
    check_and_step(f, 0.0f, 40.0f, 8.0f, 8000, true, enc_turns, ramp_down);
    Check(ramp_down.max_accel_seen == 0.0f && ramp_down.max_decel_seen <= 8.1f,
          "velocity speed reduction uses decel constraint");
    Near(f.axis.status().reference_velocity_turns_s, 1.0f, 1e-5f,
         "reaches reduced speed +1.0");

    Stats flip{};
    Check(f.Request(AxisRequestKind::kVelocity, -3.0f), "flip +1 -> -3");
    check_and_step(f, 0.0f, 40.0f, 8.0f, 8000, true, enc_turns, flip);
    Check(flip.zero_crossings >= 1u && flip.max_decel_seen <= 8.1f &&
              flip.max_accel_seen <= 40.1f,
          "velocity sign reversal switches decel then accel cleanly");
    Near(f.axis.status().reference_velocity_turns_s, -3.0f, 1e-5f,
         "reaches -3.0 after clean reversal");

    // kReferenceCurve -> kReferenceStop 仅用 decel=6 单调减速停稳。
    auto ref_cfg = cfg;
    ref_cfg.trajectory_velocity_turns_s = 10.0f;
    ref_cfg.trajectory_decel_turns_s2 = 6.0f;
    AxisFixture ref(ref_cfg);
    for (int i = 0; i < 20; ++i) {
      Check(Off(ref.Step()), "warmup before ref stop decel");
    }
    Check(ref.Request(AxisRequestKind::kStartPosition), "start ref curve axis");
    ref.Enable();
    AxisRequest req{AxisRequestKind::kReferenceCurve};
    req.ref_curve.config = {ReferenceCurveKind::kSine,
                            ReferenceCurveMode::kPosition, 0.15f, 3.0f};
    req.ref_curve.config.ramp_s = 0.0f;
    Check(ref.axis.Request(req, ref.sample), "start sine ref curve");
    double ref_enc = 0.0;
    for (unsigned step = 0; step < 500; ++step) {
      ref_enc = 0.15 * std::sin(kTwoPi * 3.0 * (step + 1) * ref.sample.pwm_dt);
      ref.sample.encoder_raw =
          static_cast<uint16_t>(std::lround(ref_enc * kCounts)) & (kCounts - 1);
      Check(ref.Step().commit, "sine ref runs before stop");
    }
    Check(ref.axis.status().position.velocity_turns_s > 0.5f,
          "ref curve reaches positive velocity");
    Check(ref.Request(AxisRequestKind::kReferenceStop), "trigger ref stop");
    const float v0 = ref.axis.status().reference_velocity_turns_s;
    Check(v0 > 0.5f, "ref stop initializes reference velocity");
    Stats stop_stats{};
    check_and_step(ref, ref_enc, 40.0f, 6.0f, 12000, true, ref_enc, stop_stats);
    Check(stop_stats.max_decel_seen > 5.5f &&
              stop_stats.max_decel_seen <= 6.1f &&
              stop_stats.accel_ticks == 0u && stop_stats.zero_crossings == 0u,
          "ref stop brakes monotonically at configured decel");
    Near(ref.axis.status().reference_velocity_turns_s, 0.0f, 1e-6f,
         "ref stop reaches full rest");
  }
}
#if PHASECHORD_DEFER_POSITION_OUTER
void TestAsyncOuterLoopPreemption() {
  using Dispatch = AxisController::OuterDispatch;
  const auto advance_to_schedule = [](AxisFixture& f, unsigned max_ticks = 30) {
    for (unsigned i = 0; i < max_ticks; ++i) {
      const auto out = f.Step(SoftwareSinCos, false);
      Check(out.commit && out.advance_position_outer,
            "async outer test expects committed servo tick");
      const auto d =
          f.axis.ScheduleOuterAfterPwmCommit(f.sample, G431_FAULT_NONE);
      if (d == Dispatch::kScheduled) {
        return true;
      }
      Check(d == Dispatch::kIdle, "unexpected fault before scheduled outer");
    }
    return false;
  };

  // 1.
  // 常规三阶段提交与同步路径数值一致（覆盖位置+轨迹+二阶滤波+参考曲线+阻抗）。
  {
    auto cfg = MotorConfig();
    cfg.trajectory_accel_turns_s2 = 20.0f;
    cfg.trajectory_velocity_turns_s = 10.0f;
    cfg.following_timeout_ms = 50;
    cfg.following_position_turns = 1.0f;
    AxisFixture sync(cfg), async(cfg);
    Check(sync.Request(AxisRequestKind::kStartPosition) &&
              async.Request(AxisRequestKind::kStartPosition),
          "start sync and async position");
    sync.Enable();
    async.Enable();
    Check(sync.Request(AxisRequestKind::kMove, 0.5f) &&
              async.Request(AxisRequestKind::kMove, 0.5f),
          "issue matching trajectory move");
    for (unsigned beat = 0; beat < 5; ++beat) {
      for (unsigned i = 0; i < 20; ++i) {
        Check(sync.Step().commit, "sync trajectory tick");
      }
      Check(advance_to_schedule(async), "async trajectory schedules at 1 kHz");
      AxisController::OuterLoopResult result{};
      Check(async.axis.ComputeScheduledOuter(result), "compute trajectory");
      Check(async.axis.CommitScheduledOuter(result), "commit trajectory");
      Near(AxisControllerTestAccess::OuterIq(async.axis),
           AxisControllerTestAccess::OuterIq(sync.axis), 1e-6f,
           "async trajectory iq matches sync");
      Near(async.axis.status().reference_velocity_turns_s,
           sync.axis.status().reference_velocity_turns_s, 1e-6f,
           "async trajectory vel matches sync");
    }

    auto filt_cfg = cfg;
    filt_cfg.position_filter_hz = 25.0f;
    AxisFixture sync_f(filt_cfg), async_f(filt_cfg);
    Check(sync_f.Request(AxisRequestKind::kStartPosition) &&
              async_f.Request(AxisRequestKind::kStartPosition),
          "start filter pair");
    sync_f.Enable();
    async_f.Enable();
    Check(sync_f.Request(AxisRequestKind::kMove, 0.25f) &&
              async_f.Request(AxisRequestKind::kMove, 0.25f),
          "move filter pair");
    for (unsigned i = 0; i < 20; ++i) {
      Check(sync_f.Step().commit, "sync filter tick");
    }
    Check(advance_to_schedule(async_f), "async filter schedules");
    AxisController::OuterLoopResult f_res{};
    Check(async_f.axis.ComputeScheduledOuter(f_res) &&
              async_f.axis.CommitScheduledOuter(f_res),
          "compute and commit filter");
    Near(AxisControllerTestAccess::OuterIq(async_f.axis),
         AxisControllerTestAccess::OuterIq(sync_f.axis), 1e-6f,
         "async filter iq matches sync");

    AxisFixture sync_r(cfg), async_r(cfg);
    Check(sync_r.Request(AxisRequestKind::kStartPosition) &&
              async_r.Request(AxisRequestKind::kStartPosition),
          "start ref curve pair");
    sync_r.Enable();
    async_r.Enable();
    AxisRequest ref_req{AxisRequestKind::kReferenceCurve};
    ref_req.ref_curve.config = {ReferenceCurveKind::kSine,
                                ReferenceCurveMode::kPosition, 0.2f, 2.0f};
    Check(sync_r.axis.Request(ref_req, sync_r.sample) &&
              async_r.axis.Request(ref_req, async_r.sample),
          "start sine ref curve pair");
    for (unsigned beat = 0; beat < 5; ++beat) {
      for (unsigned i = 0; i < 20; ++i) {
        Check(sync_r.Step().commit, "sync ref tick");
      }
      Check(advance_to_schedule(async_r), "async ref schedules");
      AxisController::OuterLoopResult r_res{};
      Check(async_r.axis.ComputeScheduledOuter(r_res) &&
                async_r.axis.CommitScheduledOuter(r_res),
            "compute and commit ref curve");
      Near(AxisControllerTestAccess::OuterIq(async_r.axis),
           AxisControllerTestAccess::OuterIq(sync_r.axis), 1e-6f,
           "async ref curve iq matches sync");
    }

    auto imp_cfg = cfg;
    imp_cfg.soft_min_turns = 0.0f;
    imp_cfg.soft_max_turns = 0.0f;
    AxisFixture sync_i(imp_cfg), async_i(imp_cfg);
    Check(sync_i.Request(AxisRequestKind::kSetPositionReference, 0.0f) &&
              async_i.Request(AxisRequestKind::kSetPositionReference, 0.0f),
          "set impedance reference");
    Check(sync_i.Request(AxisRequestKind::kStartImpedance) &&
              async_i.Request(AxisRequestKind::kStartImpedance),
          "start impedance pair");
    sync_i.Enable();
    async_i.Enable();
    AxisRequest imp_req{AxisRequestKind::kImpedanceTarget};
    imp_req.impedance = {1.0f, 0.0f, 0.2f, 0.0f, 0.05f};
    Check(sync_i.axis.Request(imp_req, sync_i.sample) &&
              async_i.axis.Request(imp_req, async_i.sample),
          "apply impedance target");
    for (unsigned i = 0; i < 20; ++i) {
      Check(sync_i.Step().commit, "sync impedance tick");
    }
    Check(advance_to_schedule(async_i), "async impedance schedules");
    AxisController::OuterLoopResult i_res{};
    Check(async_i.axis.ComputeScheduledOuter(i_res) &&
              async_i.axis.CommitScheduledOuter(i_res),
          "compute and commit impedance");
    Near(AxisControllerTestAccess::OuterIq(async_i.axis),
         AxisControllerTestAccess::OuterIq(sync_i.axis), 1e-6f,
         "async impedance iq matches sync");
  }

  // 2. ADC 无故障抢占：沿用上一拍 Iq 且不破坏在途外环任务。
  {
    auto cfg = MotorConfig();
    AxisFixture f(cfg);
    Check(f.Request(AxisRequestKind::kStartPosition), "start preemption axis");
    f.Enable();
    Check(f.Request(AxisRequestKind::kMove, 0.5f), "step position move");
    Check(advance_to_schedule(f), "schedule first outer beat");
    const float old_iq = AxisControllerTestAccess::OuterIq(f.axis);
    Near(old_iq, 0.0f, 1e-6f, "iq stays old before commit");
    for (int i = 0; i < 2; ++i) {
      const auto out = f.Step(SoftwareSinCos, false);
      Check(out.commit, "ADC preempts cleanly while outer job pending");
      Near(f.axis.status().current.iq_target_a, old_iq, 1e-6f,
           "preempting ADC still uses previous iq");
      Check(f.axis.ScheduleOuterAfterPwmCommit(f.sample, G431_FAULT_NONE) ==
                Dispatch::kIdle,
            "non-1kHz preempting ticks stay idle");
    }
    AxisController::OuterLoopResult result{};
    Check(f.axis.ComputeScheduledOuter(result), "compute after ADC preempt");
    Check(f.axis.CommitScheduledOuter(result), "commit after ADC preempt");
    const float new_iq = AxisControllerTestAccess::OuterIq(f.axis);
    Check(new_iq > 0.1f, "commit publishes non-zero outer iq");
    const auto after = f.Step(SoftwareSinCos, false);
    Check(after.commit, "next ADC tick commits with new iq");
    Near(f.axis.status().current.iq_target_a, new_iq, 1e-6f,
         "next ADC reads committed outer iq");
  }

  // 3. ADC 故障抢占丢弃过期结果：保留原故障码且外环 Iq 为零。
  {
    auto cfg = MotorConfig();
    AxisFixture f(cfg);
    Check(f.Request(AxisRequestKind::kStartPosition), "start fault-race axis");
    f.Enable();
    Check(f.Request(AxisRequestKind::kMove, 0.5f), "move before overcurrent");
    Check(advance_to_schedule(f), "schedule before overcurrent");
    AxisController::OuterLoopResult stale{};
    Check(f.axis.ComputeScheduledOuter(stale), "compute before fault");
    Check(stale.valid && stale.servo.position_iq_a > 0.1f,
          "computed stale result carries non-zero iq");
    f.SetCurrent(cfg.trip_current_a + 1.0f, 0.0f);
    Check(Off(f.Step(SoftwareSinCos, false)), "overcurrent disables output");
    Check(f.axis.status().state == AxisState::kFault &&
              f.axis.status().fault == AxisFault::kOvercurrent,
          "overcurrent fault latched");
    Check(f.axis.CommitScheduledOuter(stale), "stale commit ignored safely");
    Check(f.axis.status().state == AxisState::kFault &&
              f.axis.status().fault == AxisFault::kOvercurrent,
          "stale commit preserves fault reason");
    Near(AxisControllerTestAccess::OuterIq(f.axis), 0.0f, 1e-6f,
         "stale commit leaves outer iq zero");
  }

  // 4. 前台 kStop / 新 kMove 作废在途外环。
  {
    auto cfg = MotorConfig();
    AxisFixture f(cfg);
    Check(f.Request(AxisRequestKind::kStartPosition), "start stop-race axis");
    f.Enable();
    Check(f.Request(AxisRequestKind::kMove, 0.5f), "move before stop");
    Check(advance_to_schedule(f), "schedule before stop");
    AxisController::OuterLoopResult stale{};
    Check(f.axis.ComputeScheduledOuter(stale), "compute before stop");
    Check(f.Request(AxisRequestKind::kStop),
          "stop invalidates in-flight outer");
    Check(f.axis.CommitScheduledOuter(stale), "stale commit after stop ok");
    Check(f.axis.status().state == AxisState::kStopping,
          "stop state preserved after stale commit");
    Near(AxisControllerTestAccess::OuterIq(f.axis), 0.0f, 1e-6f,
         "outer iq remains zero after stop invalidation");

    AxisFixture fm(cfg);
    Check(fm.Request(AxisRequestKind::kStartPosition), "start move-race axis");
    fm.Enable();
    Check(fm.Request(AxisRequestKind::kMove, 0.5f), "first move");
    Check(advance_to_schedule(fm), "schedule during first move");
    AxisController::OuterLoopResult stale_m{};
    Check(fm.axis.ComputeScheduledOuter(stale_m), "compute first move");
    Check(fm.Request(AxisRequestKind::kMove, -0.25f), "retarget move");
    const auto retarget = AxisControllerTestAccess::TargetPosition(fm.axis);
    Check(fm.axis.CommitScheduledOuter(stale_m), "stale commit after retarget");
    const auto after = AxisControllerTestAccess::TargetPosition(fm.axis);
    Near(AxisControllerTestAccess::PositionDifference(
             after.whole, after.fraction, retarget.whole, retarget.fraction),
         0.0f, 1e-7f, "stale commit does not overwrite retargeted target");
    Near(AxisControllerTestAccess::OuterIq(fm.axis), 0.0f, 1e-6f,
         "stale commit does not apply old move iq");
  }

  // 5. 外环跨整 1 ms 未完成提交时自保停机。
  {
    auto cfg = MotorConfig();
    AxisFixture f(cfg);
    Check(f.Request(AxisRequestKind::kStartPosition), "start overrun axis");
    f.Enable();
    Check(f.Request(AxisRequestKind::kMove, 0.5f), "move before overrun");
    Check(advance_to_schedule(f), "schedule first beat without committing");
    bool faulted = false;
    for (unsigned i = 0; i < 25; ++i) {
      const auto out = f.Step(SoftwareSinCos, false);
      Check(out.commit, "tick runs until next 1 kHz beat");
      if (f.axis.ScheduleOuterAfterPwmCommit(f.sample, G431_FAULT_NONE) ==
          Dispatch::kFault) {
        faulted = true;
        break;
      }
    }
    Check(faulted, "pending outer job across 1 ms triggers fault");
    Check(f.axis.status().state == AxisState::kFault &&
              f.axis.status().fault == AxisFault::kControl,
          "outer overrun latches kControl fault");
  }

  // 6. 锁外 ReferenceCurveGenerator::Prepare
  // 与锁内路径输出一致，非法配置被拒绝。
  {
    ReferenceCurveConfig invalid{};
    invalid.kind = ReferenceCurveKind::kChirp;
    invalid.start_hz = 3.0f;
    invalid.end_hz = 1.0f;
    ReferenceCurveGenerator::Prepared bad{};
    Check(
        ReferenceCurveGenerator::Prepare(invalid, bad) != nullptr && !bad.valid,
        "Prepare rejects invalid chirp ordering");

    const ReferenceCurveConfig configs[] = {
        {ReferenceCurveKind::kSine, ReferenceCurveMode::kPosition, 0.2f, 2.0f},
        {ReferenceCurveKind::kTriangle, ReferenceCurveMode::kPosition, 0.15f,
         1.5f},
        {ReferenceCurveKind::kChirp, ReferenceCurveMode::kPosition, 0.1f, 0.5f,
         0.5f, 3.0f, 3.0f},
    };
    for (const auto& curve : configs) {
      auto cfg = MotorConfig();
      AxisFixture raw(cfg), prep(cfg);
      Check(raw.Request(AxisRequestKind::kStartPosition) &&
                prep.Request(AxisRequestKind::kStartPosition),
            "start prepared ref pair");
      raw.Enable();
      prep.Enable();
      ReferenceCurveGenerator::Prepared prepared{};
      Check(ReferenceCurveGenerator::Prepare(curve, prepared) == nullptr &&
                prepared.valid,
            "Prepare accepts valid reference curve");
      AxisRequest req_raw{AxisRequestKind::kReferenceCurve};
      req_raw.ref_curve.config = curve;
      AxisRequest req_prep{AxisRequestKind::kReferenceCurve};
      req_prep.ref_curve.config = curve;
      req_prep.ref_curve.prepared = &prepared;
      Check(raw.axis.Request(req_raw, raw.sample) &&
                prep.axis.Request(req_prep, prep.sample),
            "both raw and prepared ref requests accepted");
      for (unsigned beat = 0; beat < 5; ++beat) {
        for (unsigned i = 0; i < 20; ++i) {
          Check(raw.Step().commit && prep.Step().commit,
                "step prepared ref pair");
        }
        Near(AxisControllerTestAccess::OuterIq(prep.axis),
             AxisControllerTestAccess::OuterIq(raw.axis), 1e-6f,
             "prepared ref curve matches raw outer iq");
        Near(prep.axis.status().reference_velocity_turns_s,
             raw.axis.status().reference_velocity_turns_s, 1e-6f,
             "prepared ref curve matches raw velocity");
      }
    }
  }
}
#endif

#if PHASECHORD_AUDIO
void TestPreparedTone() {
  const auto cfg = MotorConfig();
  AxisFixture raw(cfg), prep(cfg);
  Check(raw.Request(AxisRequestKind::kStartPosition) &&
            prep.Request(AxisRequestKind::kStartPosition),
        "start prepared tone pair");
  raw.Enable();
  prep.Enable();

  // 1. PrepareTone 校验结果应与锁内路径一致（合法/通道/频率/时长/电压）。
  const auto snap = prep.axis.ToneSnapshot();
  Check(snap.state_allows_overlay && !snap.idle_exclusive,
        "running position snapshot marks overlay allowed and non-exclusive");
  AxisRequest valid_req{AxisRequestKind::kTone};
  valid_req.tone_channel = 0;
  valid_req.tone_hz = 440.0f;
  valid_req.tone_v = 0.2f;
  valid_req.duration_ms = 50;
  PreparedTone prepared{};
  Check(prep.axis.PrepareTone(valid_req, snap, prepared) == nullptr &&
            prepared.valid,
        "PrepareTone accepts valid running tone");

  AxisRequest bad_ch = valid_req;
  bad_ch.tone_channel = ToneGenerator::kChannels;
  PreparedTone bad_out{};
  Check(std::strcmp(prep.axis.PrepareTone(bad_ch, snap, bad_out),
                    "tone_channel") == 0 &&
            !bad_out.valid,
        "PrepareTone rejects invalid channel");

  AxisRequest bad_hz = valid_req;
  bad_hz.tone_hz = 50.0f;
  Check(std::strcmp(prep.axis.PrepareTone(bad_hz, snap, bad_out),
                    "tone_frequency") == 0 &&
            !bad_out.valid,
        "PrepareTone rejects invalid frequency");

  AxisRequest bad_dur = valid_req;
  bad_dur.duration_ms = 0;
  Check(std::strcmp(prep.axis.PrepareTone(bad_dur, snap, bad_out),
                    "tone_duration") == 0 &&
            !bad_out.valid,
        "PrepareTone rejects invalid duration");

  AxisRequest bad_v = valid_req;
  bad_v.tone_v = 10.0f;
  Check(std::strcmp(prep.axis.PrepareTone(bad_v, snap, bad_out),
                    "tone_voltage") == 0 &&
            !bad_out.valid,
        "PrepareTone rejects excessive voltage");

  // 2. 预计算启动与原始启动的 PWM 输出完全一致。
  AxisRequest prep_req = valid_req;
  prep_req.prepared_tone = &prepared;
  Check(raw.axis.Request(valid_req, raw.sample) &&
            prep.axis.Request(prep_req, prep.sample),
        "both raw and prepared tone requests accepted");
  for (unsigned i = 0; i < 40; ++i) {
    const auto o_raw = raw.Step();
    const auto o_prep = prep.Step();
    Check(o_raw.commit && o_prep.commit, "tone pair commits");
    Near(o_prep.duty_a, o_raw.duty_a, 1e-6f, "prepared tone duty A parity");
    Near(o_prep.duty_b, o_raw.duty_b, 1e-6f, "prepared tone duty B parity");
    Near(o_prep.duty_c, o_raw.duty_c, 1e-6f, "prepared tone duty C parity");
  }

  // 3. 空闲独占下预检通过的大幅值参数若在闭环态提交，须回退锁内复核并拒绝。
  AxisFixture idle_axis(cfg);
  const auto idle_snap = idle_axis.axis.ToneSnapshot();
  Check(idle_snap.idle_exclusive && !idle_snap.state_allows_overlay,
        "idle snapshot marks exclusive and non-overlay");
  AxisRequest loud{AxisRequestKind::kTone};
  loud.tone_channel = 1;
  loud.tone_hz = 440.0f;
  loud.tone_v = 2.0f;
  loud.duration_ms = 50;
  PreparedTone stale_idle{};
  Check(idle_axis.axis.PrepareTone(loud, idle_snap, stale_idle) == nullptr &&
            stale_idle.valid && stale_idle.idle_exclusive,
        "loud tone fits idle exclusive budget");
  AxisRequest stale_req = loud;
  stale_req.prepared_tone = &stale_idle;
  const char* blocker = nullptr;
  Check(!prep.axis.Request(stale_req, prep.sample, &blocker) &&
            blocker != nullptr &&
            (std::strcmp(blocker, "tone_voltage") == 0 ||
             std::strcmp(blocker, "tone_current") == 0),
        "stale idle prepared tone is rejected in position mode");
}
#endif

}  // namespace

int main() {
  TestStartup();
  TestCurrentStartAfterCoggingStop();
  TestCurrentStartAfterReconfigure();
  TestFaultLatch(AxisFault::kSample);
  TestFaultLatch(AxisFault::kEncoder);
  TestFaultLatch(AxisFault::kOvercurrent);
  TestFaultLatch(AxisFault::kBoard);
  TestFaultThenAcquisitionOutage();
  TestMissingCallbackAndUncalibratedClear();
  TestRemoteTimeoutAcrossWrap();
  TestStops();
  TestCoggingConfigurationRefresh();
  TestPositionCommands();
  TestPositionDifferenceAcrossInt32Range();
  TestPositionAdvanceFastPath();
#if PHASECHORD_DEFER_POSITION_OUTER
  TestPositionOuterAfterPwmCommit();
  TestAsyncOuterLoopPreemption();
#endif
  TestTrajectoryAndFollowingError();
  TestSlowTrajectoryAtDifferentLoopRates();
  TestSoftTravelAndFeedforward();
  TestTorqueFeedforwardPreset();
  TestIqSlewAndDirectionalSpeedLimit();
  TestLoopTiming();
  TestPreviousCycleEncoderFrames();
  TestEncoderHandoffToCalibration();
  TestVoltageCalibrationAngles();
  TestElectricalCalibrationHardOverspeed();
  TestCascadeSpeedAndPositionCommands();
  TestCascadeMotionPreparation();
  TestMechanicsUpdatePreservesReference();
  TestCascadeVelocityFollowingAcrossCommands();
  TestCascadeFollowingTimersResetIndependently();
  TestCascadeVelocityHandoffStartsFromAppliedReference();
  TestEncoderCalibration();
  TestReadyDiagnosis();
  TestReadyPwmBeforeMotorMeasurements();
  TestOpenLoopMode();
  TestToneAcceptance();
  TestToneMelodyPreflight();
  TestToneLifecycle();
  TestToneChannels();
  TestIdleTone();
  TestIdleToneAfterReconfigure();
  TestToneRotatingSidebandAndPreflightSnapshot();
  TestImpedanceReadinessAndStartup();
  TestImpedanceTargetReplacementAndUnits();
  TestImpedanceValidationAndWatchdog();
  TestImpedanceCompensationAndDirectionalLimits();
  TestImpedanceStopsAndProtection();
  TestImpedanceWithEitherOuterLoop();
#if PHASECHORD_DEFER_POSITION_OUTER
  TestImpedanceOuterAfterPwmCommit();
#endif
  TestReferenceCurveCommandsAndScheduling();
  TestCoggingClosedLoopSimulation();
  TestCoggingStartupAsyncAndStallGuard();
  TestAudioStreamLifecycleAndBudget();
  TestToneRetriggerAndStartupServoRestore();
#if PHASECHORD_AUDIO
  TestPreparedTone();
#endif
  TestPositionInputFilterClosedLoopAndHandoffs();
  TestAsymmetricTrajectoryDeceleration();
  // kEncoderRefine 就绪门限与异步编码器保持验证。
  {
    auto cfg = MotorConfig(20000);
    cfg.outer_loop_mode = AxisConfig::kOuterLoopCascade;
    cfg.cascade_position_kp = 20.0f;
    cfg.velocity_kp = 0.005f;
    cfg.velocity_ki = 0.2f;
    cfg.velocity_limit_turns_s = 40.0f;
    cfg.trajectory_velocity_turns_s = 20.0f;
    cfg.torque_constant_nm_per_a = 0.04f;
    cfg.torque_limit_nm = 0.2f;
    cfg.bus_voltage_v = 12.4f;
    cfg.current_limit_a = 1.2f;
    cfg.trip_current_a = 1.5f;
    cfg.calibration_current_a = 0.8f;
    cfg.pole_pairs = 7;
    cfg.pll_filter_hz = 0.0f;
    cfg.encoder_correction_enabled = 1;
    cfg.encoder_correction_scale_turns = 0.01f;
    cfg.cogging_enabled = 1;
    AxisRequest req{AxisRequestKind::kCalibrate};
    req.calibration = CalibrationKind::kEncoderRefine;
    {
      AxisFixture f(cfg);
      const char* blocker = nullptr;
      Check(!f.axis.Request(req, f.sample, &blocker) && blocker &&
                std::strcmp(blocker, "pll_filter_hz") == 0,
            "encoder_refine requires pll_filter_hz");
    }
    cfg.pll_filter_hz = 600.0f;
    cfg.soft_min_turns = -1.0f;
    cfg.soft_max_turns = 1.0f;
    {
      AxisFixture f(cfg);
      const char* blocker = nullptr;
      Check(!f.axis.Request(req, f.sample, &blocker) && blocker &&
                std::strcmp(blocker, "soft_travel") == 0,
            "encoder_refine rejects soft travel");
    }
    cfg.soft_min_turns = 0.0f;
    cfg.soft_max_turns = 0.0f;
    cfg.commutation_calibrated = 0;
    {
      AxisFixture f(cfg);
      const char* blocker = nullptr;
      Check(!f.axis.Request(req, f.sample, &blocker) && blocker &&
                std::strcmp(blocker, "commutation") == 0,
            "encoder_refine requires commutation");
    }
    cfg.commutation_calibrated = 1;
    {
      AxisFixture f(cfg);
      const char* blocker = nullptr;
      Check(f.axis.Request(req, f.sample, &blocker) &&
                f.axis.status().state == AxisState::kCalibration &&
                !f.axis.calibration_needs_sync_encoder(),
            "encoder_refine starts and keeps async encoder prefetch");
      // kBegin -> kClear 共 257
      // 拍保持关桥，结束后自动请求重新开桥进入闭环拉速。
      f.sample.pwm_armed = false;
      f.sample.pwm_enabled = false;
      auto out = f.Step();
      Check(out.disable && !out.enable,
            "encoder_refine keeps bridge disabled on kBegin");
      for (int i = 0; i < 256; ++i) {
        out = f.Step();
        Check(out.disable && !out.enable,
              "encoder_refine stays disabled during kClear");
      }
      out = f.Step();
      Check(out.enable && !out.disable,
            "encoder_refine requests bridge re-enable for ramp-up");
      Check(f.Request(AxisRequestKind::kStop) && f.axis.idle(),
            "stop exits encoder_refine cleanly");
    }
  }
  // F1：安全命令不因无关字段为 NaN/Inf 被拒；消费字段的命令仍拒绝非有限值。
  {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    for (const float bad : {nan, inf, -inf}) {
      AxisFixture f(MotorConfig());
      Check(f.Request(AxisRequestKind::kStartCurrent), "start current");
      AxisRequest stop{AxisRequestKind::kStop};
      stop.value = bad;
      stop.elec_hz = bad;
      Check(f.axis.Request(stop, f.sample),
            "stop accepts unrelated non-finite fields");
      AxisRequest hb{AxisRequestKind::kHeartbeat};
      hb.value = bad;
      hb.elec_hz = bad;
      Check(f.axis.Request(hb, f.sample),
            "heartbeat accepts unrelated non-finite fields");
      AxisRequest estop{AxisRequestKind::kEmergencyStop};
      estop.value = bad;
      estop.elec_hz = bad;
      Check(f.axis.Request(estop, f.sample) &&
                f.axis.status().state == AxisState::kFault &&
                f.axis.status().fault == AxisFault::kEmergencyStop,
            "estop latches fault despite unrelated non-finite fields");
      AxisRequest clear{AxisRequestKind::kClear};
      clear.value = bad;
      clear.elec_hz = bad;
      f.sample.pwm_armed = f.sample.pwm_enabled = false;
      Check(f.axis.Request(clear, f.sample) && f.axis.idle(),
            "clear accepts unrelated non-finite fields");

      Check(f.Request(AxisRequestKind::kStartCurrent), "restart current");
      AxisRequest iq{AxisRequestKind::kCurrentTarget};
      iq.value = bad;
      Check(!f.axis.Request(iq, f.sample), "current target rejects non-finite");
      Check(f.Request(AxisRequestKind::kStop), "stop after current");
      f.sample.pwm_enabled = true;
      f.Step();
      f.sample.pwm_enabled = false;
      Check(f.axis.idle(), "idle after stopping current");

      Check(f.Request(AxisRequestKind::kStartPosition), "start position");
      AxisRequest move{AxisRequestKind::kMove};
      move.value = bad;
      Check(!f.axis.Request(move, f.sample), "move rejects non-finite");
      AxisRequest vel{AxisRequestKind::kVelocity};
      vel.value = bad;
      const char* blocker = nullptr;
      Check(!f.axis.Request(vel, f.sample, &blocker) && blocker == nullptr,
            "velocity rejects non-finite without velocity_limit");
      AxisRequest ff{AxisRequestKind::kFeedforwardTorque};
      ff.value = bad;
      Check(!f.axis.Request(ff, f.sample), "feedforward rejects non-finite");
      Check(f.Request(AxisRequestKind::kStop), "stop after position");
      f.sample.pwm_enabled = true;
      f.Step();
      f.sample.pwm_enabled = false;
      Check(f.axis.idle(), "idle after stopping position");

      Check(f.Request(AxisRequestKind::kStartOpenLoop), "start open loop");
      AxisRequest ol_v{AxisRequestKind::kOpenLoopTarget};
      ol_v.value = bad;
      ol_v.elec_hz = 1.0f;
      Check(!f.axis.Request(ol_v, f.sample), "open loop rejects non-finite V");
      AxisRequest ol_hz{AxisRequestKind::kOpenLoopTarget};
      ol_hz.value = 1.0f;
      ol_hz.elec_hz = bad;
      Check(!f.axis.Request(ol_hz, f.sample),
            "open loop rejects non-finite elec_hz");
      Check(f.Request(AxisRequestKind::kStop), "stop after open loop");

      AxisRequest ref{AxisRequestKind::kSetPositionReference};
      ref.value = bad;
      f.Step();
      Check(!f.axis.Request(ref, f.sample), "reference rejects non-finite");
    }
  }
  // F2：Configure() 清除旧配置下待消费的校准结果。
  {
    auto cfg = MotorConfig();
    AxisFixture f(cfg);
    AxisControllerTestAccess::SetCalibrationPending(f.axis, true);
    Check(f.axis.calibration_pending(), "calibration_pending set");
    Check(f.axis.Configure(cfg), "reconfigure succeeds");
    Check(!f.axis.calibration_pending(),
          "Configure clears calibration_pending");
    Check(!f.axis.ConsumeCalibration(cfg),
          "ConsumeCalibration rejects cleared pending result");
  }
  // F3：CanClear 预检拒绝零偏采集、过流未回落与非故障态。
  {
    auto cfg = MotorConfig();
    AxisFixture f(cfg);
    Check(!f.axis.CanClear(f.sample, true), "CanClear rejects idle state");
    f.axis.Trip(AxisFault::kBoard, f.sample);
    f.sample.fault = G431_FAULT_BREAK;
    f.sample.pwm_armed = f.sample.pwm_enabled = false;
    Check(f.axis.CanClear(f.sample, true),
          "CanClear ignores board fault when requested");
    Check(!f.axis.CanClear(f.sample, false),
          "CanClear enforces board fault by default");
    f.sample.zero_active = true;
    Check(!f.axis.CanClear(f.sample, true), "CanClear rejects zero_active");
    f.sample.zero_active = false;
    f.sample.phase[0].amps = cfg.trip_current_a;
    Check(!f.axis.CanClear(f.sample, true),
          "CanClear rejects overcurrent peak");
  }
#if PHASECHORD_DEFER_POSITION_OUTER
  // F4：延迟外环按快照 derived_ 计算且 epoch 失效后不提交。
  {
    auto cfg = MotorConfig(20000);
    AxisFixture f(cfg);
    Check(f.Request(AxisRequestKind::kStartPosition), "start position for F4");
    f.sample.pwm_enabled = true;
    AxisRequest ref{AxisRequestKind::kReferenceCurve};
    ref.ref_curve.config.kind = ReferenceCurveKind::kSine;
    ref.ref_curve.config.mode = ReferenceCurveMode::kPosition;
    ref.ref_curve.config.amplitude = 0.25f;
    ref.ref_curve.config.freq_hz = 1.0f;
    ref.ref_curve.config.ramp_s = 0.2f;
    ref.ref_curve.feedforward = true;
    Check(f.axis.Request(ref, f.sample), "start sine reference curve");
    AxisController::OuterDispatch dispatch =
        AxisController::OuterDispatch::kIdle;
    for (int i = 0; i < 40 && dispatch == AxisController::OuterDispatch::kIdle;
         ++i) {
      f.Step(SoftwareSinCos, false);
      dispatch = f.axis.ScheduleOuterAfterPwmCommit(f.sample, G431_FAULT_NONE);
    }
    Check(dispatch == AxisController::OuterDispatch::kScheduled,
          "outer loop job scheduled");
    AxisController::OuterLoopResult res{};
    Check(
        f.axis.ComputeScheduledOuter(res) && res.valid && res.update_ref_curve,
        "scheduled outer computes with snapshotted derived_");
    Check(f.axis.CommitScheduledOuter(res), "scheduled outer commits cleanly");

    // 验证外部改写 ref_curve_.derived_ 并使 epoch 失效后，旧结果被安全丢弃。
    dispatch = AxisController::OuterDispatch::kIdle;
    for (int i = 0; i < 40 && dispatch == AxisController::OuterDispatch::kIdle;
         ++i) {
      f.Step(SoftwareSinCos, false);
      dispatch = f.axis.ScheduleOuterAfterPwmCommit(f.sample, G431_FAULT_NONE);
    }
    Check(dispatch == AxisController::OuterDispatch::kScheduled,
          "second outer loop job scheduled");
    AxisControllerTestAccess::MutateRefCurveDerived(f.axis);
    AxisController::OuterLoopResult stale_res{};
    Check(f.axis.ComputeScheduledOuter(stale_res) && stale_res.valid,
          "compute uses snapshotted derived_ even after mutation");
    Check(f.Request(AxisRequestKind::kReferenceStop),
          "stop reference curve invalidates epoch");
    Check(!f.axis.ComputeScheduledOuter(stale_res),
          "compute rejects invalidated job");
  }
#endif
}
