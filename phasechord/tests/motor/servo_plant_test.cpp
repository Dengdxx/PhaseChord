/** @file servo_plant_test.cpp
 *  @brief 伺服与电机闭环模型测试和演示录波导出。
 */

// 闭环电机模型测试：用确定性 PMSM 模型验证电阻/惯量前馈，并提供 CSV 录波与波形演示导出。
#include "motor/axis_controller.hpp"
#include "board/pwm_timing.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <string_view>

namespace {

using namespace phasechord;

constexpr double kTwoPi = 6.283185307179586;
constexpr double kSqrt3 = 1.732050807568877;
constexpr double kInertia = 0.002;
constexpr double kViscousDamping = 0.00025;  // 粘性阻尼，单位 N·m/(机械 rad/s)。
constexpr double kPositiveFriction = 0.0045;  // 库仑摩擦，单位 N·m；仅录波导出使用。
constexpr double kNegativeFriction = 0.0070;
constexpr double kFrictionBlendRadS = 0.08;
constexpr double kInitialTurns = 0.98;  // 正向行程会越过编码器零位。

struct ModelSample {
  uint32_t tick, cycle;
  float ia, ib;
  AxisStatus status;
};

// 模型在主机内生成历史波形，不受板端串口带宽或保留样本数限制。
class ModelTrace {
 public:
  static constexpr unsigned kSize = 64;
  explicit ModelTrace(unsigned decimation) : decimation_(decimation) {}

  void Sample(const G431_Snapshot& sample, const AxisStatus& status) {
    if (count_ < kSize && step_++ % decimation_ == 0) {
      records_[count_++] = {sample.current_tick, sample.cycle,
                            sample.phase[G431_PHASE_A].amps,
                            sample.phase[G431_PHASE_B].amps, status};
    }
  }
  unsigned count() const { return count_; }
  const ModelSample& operator[](unsigned index) const {
    return records_[index];
  }

 private:
  ModelSample records_[kSize]{};
  unsigned decimation_;
  unsigned count_ = 0, step_ = 0;
};

AxisConfig MotorConfig() {
  AxisConfig config;
  config.outer_loop_mode = AxisConfig::kOuterLoopCombined;
  config.bus_voltage_v = 12.0f;
  config.pole_pairs = 4;
  config.phase_resistance_ohm = 0.8f;
  config.phase_inductance_h = 0.001f;
  config.current_bandwidth_hz = 160.0f;
  config.torque_constant_nm_per_a = 0.08f;
  config.current_limit_a = 2.0f;
  config.trip_current_a = 3.0f;
  config.current_zero_valid_mask = 7;
  config.commutation_calibrated = 1;
  config.pll_filter_hz = 80.0f;
  config.position_kp = 0.8f;
  config.position_kd = 0.13f;
  config.torque_limit_nm = 0.16f;
  config.velocity_limit_turns_s = 2.0f;
  config.trajectory_velocity_turns_s = 0.25f;
  config.trajectory_accel_turns_s2 = 1.3f;
  return config;
}

// 确定性的平均表面 PMSM 模型。用于验证软件闭环行为，不模拟开关、模拟建立时间、负载间隙和发热。
class MotorFixture {
 public:
  explicit MotorFixture(const AxisConfig& config, bool shaft_locked = false, bool dry_friction = false)
      : config_(config), shaft_locked_(shaft_locked), dry_friction_(dry_friction) {
    const G431_PwmConfig pwm{config.pwm_hz, config.deadtime_ns, config.deadline_margin_ns,
                             config.sample_fraction, config.min_duty};
    assert(G431_PwmMakeTiming(&pwm, &timing_));
    sample_.pwm_dt = static_cast<float>(timing_.period) / G431_TIM2_HZ;
    sample_.pwm_period_ticks = timing_.period;
    sample_.pwm_hz = 1.0f / sample_.pwm_dt;
    sample_.encoder_valid = sample_.current_tick_valid = sample_.running = true;
    sample_.vbus_volts = config_.bus_voltage_v;
    sample_.vbus_valid = true;
    for (auto& phase : sample_.phase) {
      phase.raw_valid = phase.current_valid = phase.zero_valid = true;
      phase.offset_counts = 2048.0f;
      phase.amps_per_count = AxisConfig::kNominalCurrentGain;
    }
    assert(axis_.Configure(config));
    Tick();
    assert(axis_.idle());
  }

  void Request(AxisRequestKind kind, float value = 0.0f) {
    assert(axis_.Request({kind, value}, sample_));
  }

  void Tone(float hz, float volts, uint32_t ms) {
    AxisRequest tone{AxisRequestKind::kTone};
    tone.tone_hz = hz;
    tone.tone_v = volts;
    tone.duration_ms = ms;
    assert(axis_.Request(tone, sample_));
  }
  float ToneRippleA(float hz, float volts) const {
    return axis_.ToneRippleA(hz, volts);
  }

  void Start(AxisRequestKind kind) {
    Request(kind);
    Tick();
    assert(sample_.pwm_armed);
    Tick();
    assert(sample_.pwm_enabled);
    Tick();
  }

  void Tick(ModelTrace* trace = nullptr) {
    ++sample_.cycle;
    sample_.current_tick += timing_.period;
    sample_.encoder_tick = sample_.current_tick;
    sample_.pwm_tick = G431_PwmMidpoint(&timing_, sample_.current_tick);
    constexpr unsigned counts = PositionEstimatorConfig::counts_per_turn;
    const double fraction = turns_ - std::floor(turns_);
    sample_.encoder_raw = std::lround(fraction * counts) % counts;
    SampleCurrent(G431_PHASE_A, i_alpha_);
    SampleCurrent(G431_PHASE_B, (-i_alpha_ + kSqrt3 * i_beta_) * 0.5);
    sample_.reconstructed_c_amps = -sample_.phase[0].amps - sample_.phase[1].amps;
    sample_.reconstructed_c_valid = true;

    const auto output = axis_.Step(sample_);
    if (output.commit && output.advance_position_outer) {
      assert(axis_.AdvanceAfterPwmCommit(sample_, G431_FAULT_NONE));
    }
    assert(axis_.status().fault == AxisFault::kNone);
    if (trace) { trace->Sample(sample_, axis_.status()); }
    if (sample_.pwm_enabled && !output.disable) {
      assert(output.commit);
      for (const float duty : {output.duty_a, output.duty_b, output.duty_c}) {
        assert(duty >= config_.min_duty && duty <= 1.0f - config_.min_duty);
      }
      // 在所选锁存边沿切换到新占空比对应的平均电压。
      const double before_update =
          static_cast<double>(timing_.latch_offset) / G431_TIM2_HZ;
      Evolve(before_update);
      voltage_alpha_ = config_.bus_voltage_v * (2.0 * output.duty_a - output.duty_b - output.duty_c) / 3.0;
      voltage_beta_ = config_.bus_voltage_v * (output.duty_b - output.duty_c) / kSqrt3;
      Evolve(sample_.pwm_dt - before_update);
      return;
    }
    if (sample_.pwm_armed) {
      sample_.pwm_enabled = true;
      sample_.pwm_armed = false;
    } else if (output.enable) {
      sample_.pwm_armed = true;
    }
  }

  double iq_a() const {
    const double angle = ElectricalAngle();
    return -std::sin(angle) * i_alpha_ + std::cos(angle) * i_beta_;
  }

  double turns() const { return turns_; }
  double dt_s() const { return sample_.pwm_dt; }
  const AxisStatus& status() const { return axis_.status(); }

 private:
  double ElectricalAngle() const { return kTwoPi * config_.pole_pairs * turns_; }

  void SampleCurrent(unsigned channel, double amps) {
    // 按零偏和增益把电流量化成 ADC 码，再由码反算实际采样值。
    auto& phase = sample_.phase[channel];
    phase.raw = std::lround(phase.offset_counts + amps / phase.amps_per_count);
    phase.amps = (phase.raw - phase.offset_counts) * phase.amps_per_count;
  }

  void Evolve(double dt) {
    const double angle = ElectricalAngle();
    const double sin_theta = std::sin(angle);
    const double cos_theta = std::cos(angle);
    // 在保持的平均电压和冻结的反电势下积分各 RL 轴。
    const double back_emf = (2.0 / 3.0) * config_.torque_constant_nm_per_a * omega_;
    const double r = config_.phase_resistance_ohm;
    const double response = -std::expm1(-r * dt / config_.phase_inductance_h);
    i_alpha_ += response * ((voltage_alpha_ + back_emf * sin_theta) / r - i_alpha_);
    i_beta_ += response * ((voltage_beta_ - back_emf * cos_theta) / r - i_beta_);
    if (!shaft_locked_) {
      const double torque = config_.torque_constant_nm_per_a *
          (-sin_theta * i_alpha_ + cos_theta * i_beta_);
      const double friction = dry_friction_ ? (omega_ >= 0.0 ? kPositiveFriction : kNegativeFriction) *
        std::clamp(omega_ / kFrictionBlendRadS, -1.0, 1.0) : 0.0;
      omega_ += dt * (torque - kViscousDamping * omega_ - friction) / kInertia;
      turns_ += dt * omega_ / kTwoPi;
    }
  }

  AxisConfig config_;
  AxisController axis_;
  G431_Snapshot sample_{};
  G431_PwmTiming timing_{};
  bool shaft_locked_;
  bool dry_friction_;
  double turns_ = kInitialTurns;
  double omega_ = 0.0;
  double i_alpha_ = 0.0, i_beta_ = 0.0;
  double voltage_alpha_ = 0.0, voltage_beta_ = 0.0;
};

double SmallCurrentResponse(bool resistance_feedforward) {
  // 堵转下施加 0.25 A 阶跃，累计前 30 步的启动电流误差。
  auto config = MotorConfig();
  config.resistance_feedforward_enabled = resistance_feedforward;
  MotorFixture drive(config, true);
  drive.Start(AxisRequestKind::kStartCurrent);
  constexpr float target_a = 0.25f;
  drive.Request(AxisRequestKind::kCurrentTarget, target_a);
  double startup_error = 0.0;
  double peak_current = 0.0;
  for (unsigned step = 0; step < 400; ++step) {
    drive.Tick();
    peak_current = std::max(peak_current, std::abs(drive.iq_a()));
    if (step < 30) {
      startup_error += std::abs(target_a - drive.iq_a());
    }
  }
  assert(std::abs(drive.iq_a() - target_a) < 0.02);
  assert(peak_current < 0.45);
  assert(drive.status().state == AxisState::kCurrent);
  return startup_error;
}

void ToneRipple() {
  // 堵转、零 Iq 目标下注入 1 kHz 单音，
  // 模型里的电流纹波与受理时给出的估计值相符。
  // 电流环带宽 160 Hz，远低于音频，纹波应接近开环 RL 估计而不是被抵消。
  MotorFixture drive(MotorConfig(), true);
  drive.Start(AxisRequestKind::kStartCurrent);
  constexpr float hz = 1000.0f, volts = 0.5f;
  const double estimate = drive.ToneRippleA(hz, volts);
  drive.Tone(hz, volts, 100);
  double peak = 0.0;
  for (unsigned step = 0; step < 1600; ++step) {
    drive.Tick();
    assert(drive.status().tone_active);
    if (step >= 200) {
      peak = std::max(peak, std::abs(drive.iq_a()));
    }
  }
  // 估计不是上界：一拍半的环路延时让 160 Hz 的环在 1 kHz 处把纹波放大约 7%，
  // 模型实测比估计高约 4%。受理时只用一半过流余量正是为了盖住这部分。
  assert(peak > 0.85 * estimate && peak < 1.15 * estimate);
  for (unsigned step = 0; step < 600; ++step) {
    drive.Tick();
  }
  assert(!drive.status().tone_active);
  assert(std::abs(drive.iq_a()) < 0.01);
  assert(drive.status().state == AxisState::kCurrent);
}

double RoundTrip(bool inertia_feedforward) {
  // 正反 0.12 圈往返，用 |跟随误差|×dt 的积分衡量轨迹跟踪。
  auto config = MotorConfig();
  config.inertia_kg_m2 = inertia_feedforward ? kInertia : 0.0;
  MotorFixture drive(config);
  drive.Start(AxisRequestKind::kStartPosition);
  double tracking_error = 0.0;
  for (const float move : {0.12f, -0.12f}) {
    const double goal = drive.turns() + move;
    drive.Request(AxisRequestKind::kMove, move);
    double peak_reference_velocity = 0.0;
    for (unsigned step = 0; step < 30000; ++step) {
      drive.Tick();
      const auto& status = drive.status();
      peak_reference_velocity = std::max(peak_reference_velocity,
          std::abs(static_cast<double>(status.reference_velocity_turns_s)));
      assert(std::abs(status.reference_velocity_turns_s) <= config.trajectory_velocity_turns_s + 0.001);
      assert(std::abs(status.reference_acceleration_turns_s2) <= config.trajectory_accel_turns_s2 + 0.001);
      assert(std::abs(drive.iq_a()) < config.current_limit_a);
      tracking_error += std::abs(status.following_position_error_turns) * drive.dt_s();
    }
    assert(peak_reference_velocity > config.trajectory_velocity_turns_s * 0.8);
    assert(std::abs(drive.status().reference_velocity_turns_s) < 0.005);
    assert(std::abs(drive.turns() - goal) < 0.006);
  }
  assert(std::abs(drive.turns() - kInitialTurns) < 0.01);
  assert(drive.status().state == AxisState::kPosition);
  assert(drive.status().continuity_losses == 0);
  return tracking_error;
}

void CascadeVelocityAndMove() {
  auto config = MotorConfig();
  config.outer_loop_mode = AxisConfig::kOuterLoopCascade;
  config.cascade_position_kp = 5.0f;
  config.velocity_kp = 0.12f;
  config.velocity_ki = 0.8f;
  MotorFixture drive(config);
  drive.Start(AxisRequestKind::kStartPosition);
  for (const float velocity : {0.4f, -0.4f, 0.0f}) {
    drive.Request(AxisRequestKind::kVelocity, velocity);
    for (unsigned step = 0; step < 24000; ++step) {
      drive.Tick();
    }
    assert(std::abs(drive.status().position.velocity_turns_s - velocity) <
           0.02f);
    assert(drive.status().following_position_error_turns == 0.0f);
  }
  const double target = drive.turns() + 0.1;
  drive.Request(AxisRequestKind::kMove, 0.1f);
  for (unsigned step = 0; step < 40000; ++step) {
    drive.Tick();
  }
  assert(std::abs(drive.turns() - target) < 0.003);
  assert(std::abs(drive.status().position.velocity_turns_s) < 0.01f);
}

void CascadeRecoversFromVoltageLimit() {
  auto config = MotorConfig();
  config.outer_loop_mode = AxisConfig::kOuterLoopCascade;
  config.velocity_kp = 0.02f;
  config.velocity_ki = 0.12f;
  config.bus_voltage_v = 1.5f;
  config.velocity_limit_turns_s = 10.0f;
  config.trajectory_accel_turns_s2 = 0.0f;
  MotorFixture drive(config);
  drive.Start(AxisRequestKind::kStartPosition);
  drive.Request(AxisRequestKind::kVelocity, 7.0f);
  for (unsigned step = 0; step < 100000; ++step) {
    drive.Tick();
  }
  assert(drive.status().position.velocity_turns_s < 2.0f);
  assert(drive.status().current.voltage_limited);
  const float reached_speed = drive.status().position.velocity_turns_s;
  drive.Request(AxisRequestKind::kVelocity, reached_speed);
  for (unsigned step = 0; step < 400; ++step) {
    drive.Tick();
  }
  assert(std::abs(drive.status().position.velocity_turns_s - reached_speed) <
         0.05f);
  // 回到可达转速后，电流给定不应被长时间限压期间的积分拖在高位。
  assert(std::abs(drive.status().current.iq_target_a - drive.iq_a()) < 0.2);
}

void WriteModelSample(std::ostream& csv, const char* label, unsigned index,
                      const ModelSample& sample) {
  const auto& status = sample.status;
  const auto& current = status.current;
  csv << label << ',' << index << ',' << sample.tick << ',' << sample.cycle
      << ',' << sample.ia << ',' << sample.ib << ',' << current.id_a << ','
      << current.iq_a << ',' << current.iq_target_a << ',' << current.duty_a
      << ',' << current.duty_b << ',' << current.duty_c << ','
      << status.position.fractional_turns << ','
      << status.position.velocity_turns_s << ','
      << status.reference_velocity_turns_s << ','
      << status.reference_acceleration_turns_s2 << ','
      << status.following_position_error_turns << ',' << unsigned(status.state)
      << ',' << unsigned(status.fault) << ','
      << unsigned(current.voltage_limited) << ','
      << unsigned(current.current_limited) << '\n';
}

bool ExportTrace(const char* path) {
  // 导出带干摩擦模型的正反位置行程 CSV；200 抽点使 64 点的首末间隔为 0.63 s。
  std::ofstream csv(path);
  if (!csv) { return false; }
  csv << "label,sample,tick,cycle,ia,ib,id,iq,iq_ref,da,db,dc,position,velocity,velocity_ref,"
         "acceleration_ref,position_error,state,fault,voltage_limited,current_limited\n"
      << std::setprecision(9);
  MotorFixture drive(MotorConfig(), false, true);
  drive.Start(AxisRequestKind::kStartPosition);
  for (const float move : {0.12f, -0.12f}) {
    const char* label = move > 0.0f ? "position_forward" : "position_reverse";
    constexpr unsigned decimation = 200;
    ModelTrace capture(decimation);
    drive.Request(AxisRequestKind::kMove, move);
    for (unsigned i = 0; i < ModelTrace::kSize * decimation; ++i) { drive.Tick(&capture); }
    for (unsigned i = 0; i < capture.count(); ++i) {
      WriteModelSample(csv, label, i, capture[i]);
    }
    for (unsigned i = 0; i < 20000; ++i) { drive.Tick(); }
  }
  csv.close();
  return csv.good();
}

bool ExportWaveDemo(const char* path, bool feedforward) {
  // 导出电流/位置、正反共四组基准与候选波形，供上位机波形页演示。
  std::ofstream csv(path);
  if (!csv) { return false; }
  csv << "label,sample,tick,cycle,ia,ib,id,iq,iq_ref,da,db,dc,position,velocity,velocity_ref,"
         "acceleration_ref,position_error,state,fault,voltage_limited,current_limited\n"
      << std::setprecision(9);
  for (const bool position : {false, true}) {
    for (const float direction : {1.0f, -1.0f}) {
      auto config = MotorConfig();
      config.resistance_feedforward_enabled = !position && feedforward;
      config.inertia_kg_m2 = position && feedforward ? kInertia : 0.0;
      MotorFixture drive(config, !position);
      drive.Start(position ? AxisRequestKind::kStartPosition : AxisRequestKind::kStartCurrent);
      const char* label = position ? (direction > 0.0f ? "position_forward" : "position_reverse")
                                   : (direction > 0.0f ? "iq_positive" : "iq_negative");
      const float target = direction * (position ? 0.12f : 0.25f);
      const unsigned decimation = position ? 250 : 2;
      ModelTrace capture(decimation);
      drive.Request(position ? AxisRequestKind::kMove : AxisRequestKind::kCurrentTarget, target);
      for (unsigned step = 0; step < ModelTrace::kSize * decimation; ++step) { drive.Tick(&capture); }
      assert(capture.count() == ModelTrace::kSize);
      double absolute_error = 0.0;
      double peak_iq = 0.0;
      uint32_t previous_tick = 0;
      for (unsigned i = 0; i < capture.count(); ++i) {
        const auto& r = capture[i];
        if (i != 0) {
          assert(static_cast<uint32_t>(r.tick - previous_tick) ==
                 decimation * std::lround(drive.dt_s() * G431_TIM2_HZ));
        }
        previous_tick = r.tick;
        absolute_error +=
            position ? std::abs(r.status.following_position_error_turns)
                     : std::abs(target - r.status.current.iq_a);
        peak_iq = std::max(
            peak_iq, std::abs(static_cast<double>(r.status.current.iq_a)));
        WriteModelSample(csv, label, i, r);
      }
      std::printf("%s %s: mean absolute %s error %.9g, peak |Iq| %.9g A\n",
                  feedforward ? "candidate" : "baseline", label, position ? "position" : "current",
                  absolute_error / capture.count(), peak_iq);
    }
  }
  csv.close();
  return csv.good();
}

}  // namespace

int main(int argc, char** argv) {
  // 无参数运行断言；--trace 和 --wave-demo 供上位机测试生成 CSV。
  if (argc != 1) {
    if (argc == 4 && std::string_view(argv[1]) == "--wave-demo") {
      if (!ExportWaveDemo(argv[2], false) || !ExportWaveDemo(argv[3], true)) {
        std::fprintf(stderr, "could not write wave demo traces\n");
        return 1;
      }
      return 0;
    }
    if (argc != 3 || std::string_view(argv[1]) != "--trace") {
      std::fprintf(stderr, "usage: servo_plant_test [--trace PATH | --wave-demo BASECSV CANDCSV]\n");
      return 2;
    }
    if (!ExportTrace(argv[2])) {
      std::fprintf(stderr, "could not write trace to %s\n", argv[2]);
      return 1;
    }
    return 0;
  }
  const double current_error_without_feedforward = SmallCurrentResponse(false);
  const double current_error_with_feedforward = SmallCurrentResponse(true);
  // 电阻前馈应把启动电流误差降到无前馈的 85% 以下。
  assert(current_error_with_feedforward < current_error_without_feedforward * 0.85);

  ToneRipple();

  const double position_error_without_feedforward = RoundTrip(false);
  const double position_error_with_feedforward = RoundTrip(true);
  // 惯量前馈应把往返跟踪误差降到无前馈的 75% 以下。
  assert(position_error_with_feedforward < position_error_without_feedforward * 0.75);
  CascadeVelocityAndMove();
  CascadeRecoversFromVoltageLimit();
}
