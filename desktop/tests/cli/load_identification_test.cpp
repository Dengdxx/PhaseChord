/** @file load_identification_test.cpp
 *  @brief 带载辨识流程的仿真回归：固件轴控制器驱动刚体负载，经 CLI 完整执行。
 */

#include <QCoreApplication>
#include <QDir>
#include <QTemporaryDir>
#include <QThread>
#include <algorithm>
#include <array>
#include <cmath>
#include <csignal>
#include <functional>
#include <random>

#include "board/pwm_timing.h"
#include "cli/experiment.hpp"
#include "communication/command.h"
#include "config/config_transfer.hpp"
#include "motor/axis_controller.hpp"

using namespace bench;
using namespace phasechord;

namespace {

constexpr double kTwoPi = 6.2831853071795864769;

void Require(bool ok, const QString& what) {
  if (!ok) fail(what);
}

// 折算到电机轴的刚体负载。粘滞占比须足够大，使恒输出 B = 0 的拟合不能通过验收。
struct Load {
  double inertia = 2e-4;            // kg·m²
  double viscous = 3e-3;            // N·m/(turn/s)
  double friction_positive = 3e-3;  // N·m
  double friction_negative = 2.5e-3;
  // 重力矩幅值，随转角按正弦变化。非零时主控以 200 Hz 按实测转角下发等量的
  // torque_ff；关桥期间负载由外部托住。
  double gravity = 0.0;
};

// 低次齿槽力矩在往复行程内不能相互抵消，未扣除补偿电流时会使拟合产生偏差。
double CoggingShape(double turns) { return std::sin(kTwoPi * 3 * turns); }

AxisConfig BoardConfig() {
  AxisConfig c;
  c.bus_voltage_v = 12.0f;
  c.pole_pairs = 7;
  c.phase_resistance_ohm = 3.17f;
  c.phase_inductance_h = 0.0015f;
  c.current_bandwidth_hz = 200.0f;
  c.torque_constant_nm_per_a = 0.0362f;
  c.current_limit_a = 2.0f;
  c.trip_current_a = 3.0f;
  c.stop_ramp_a_s = 10.0f;
  c.current_zero_valid_mask = 7;
  c.commutation_calibrated = 1;
  c.pll_filter_hz = 400.0f;
  c.torque_limit_nm = 0.04f;
  c.velocity_limit_turns_s = 20.0f;
  c.outer_loop_mode = AxisConfig::kOuterLoopCascade;
  c.trajectory_velocity_turns_s = 2.0f;
  c.trajectory_accel_turns_s2 = 20.0f;
  c.cascade_position_kp = 10.0f;
  c.velocity_kp = 0.12f;
  c.velocity_ki = 2.0f;
  c.soft_min_turns = -0.2f;
  c.soft_max_turns = 0.2f;
  // 补偿抵消同形状的齿槽力矩，拟合须从 iq 中扣除补偿电流。
  c.cogging_enabled = 1;
  c.cogging_scale_a = 0.03f;
  for (int i = 0; i < 256; ++i) {
    c.cogging[i] =
        static_cast<int16_t>(std::lround(32767 * CoggingShape(i / 256.0)));
  }
  return c;
}

// 以固件控制器、命令解析器和配置传输代替板卡。每条命令和每次等待都推进仿真时间，
// 命令时限按仿真时间生效；事件钩子在到达指定的激励时刻时调用一次。
class SimBoard final : public Console {
 public:
  explicit SimBoard(const Load& load = {},
                    const AxisConfig& config = BoardConfig())
      : load_(load), config_(config) {
    const G431_PwmConfig pwm{config.pwm_hz, config.deadtime_ns,
                             config.deadline_margin_ns, config.sample_fraction,
                             config.min_duty};
    Require(G431_PwmMakeTiming(&pwm, &timing_), "PWM timing");
    sample_.pwm_dt = static_cast<float>(timing_.period) / G431_TIM2_HZ;
    sample_.pwm_period_ticks = timing_.period;
    sample_.pwm_hz = 1.0f / sample_.pwm_dt;
    sample_.encoder_valid = sample_.current_tick_valid = sample_.running = true;
    sample_.vbus_volts = config.bus_voltage_v;
    sample_.vbus_valid = true;
    for (auto& phase : sample_.phase) {
      phase.raw_valid = phase.current_valid = phase.zero_valid = true;
      phase.offset_counts = 2048.0f;
      phase.amps_per_count = AxisConfig::kNominalCurrentGain;
    }
    Require(axis_.Configure(config_), "controller configuration");
    Advance(0.01);
    active_ = this;
  }

  QStringList commands;
  bool stalled = false;             // 停止推流，命令仍有应答。
  bool disconnected = false;        // 命令与推流均无应答。
  bool always_reconfigure = false;  // 旧固件：任何 set 都使机械参考失效。
  bool basic_stream_only = false;   // 旧固件：推流不支持 torque_ff 选项。
  double disturbance_nm = 0.0;
  double event_s = -1.0;  // 首段激励开始后的时刻，负值表示不触发。
  std::function<void()> event;

  // 激励期间的负载真值，用于验收。
  double peak_speed = 0.0;
  double torque_rms() const { return std::sqrt(torque_sq_ / torque_s_); }
  // 自上次清零起 |跟随误差| 的时间积分。
  double tracking_error = 0.0;

  bool bridge_off() const { return !sample_.pwm_enabled && !sample_.pwm_armed; }
  const AxisConfig& config() const { return config_; }
  void Trip() { sample_.encoder_valid = false; }

  void open(const QString&) override {}
  void setStreamCallback(StreamCallback callback) override {
    callback_ = std::move(callback);
  }
  void pumpStream(int wait_ms) override {
    if (stalled || disconnected) QThread::msleep(wait_ms);
    Advance(wait_ms / 1000.0);
  }
  bool emergencyStop() override {
    commands.append("estop");
    if (disconnected) return false;
    Dispatch({AxisRequestKind::kEmergencyStop});
    return true;
  }
  Row exchange(const QString& command, int) override {
    checkInterrupted();
    commands.append(command);
    if (disconnected) fail(command + ": timed out waiting for response");
    // 状态轮询之间主机会休眠 50 ms，这里等量推进。
    Advance(command == "status" ? 0.05 : 0.002);
    return Reply(command);
  }

 private:
  Row Ack(bool ok, const char* error = nullptr) const {
    Row r{{"ok", ok}};
    if (!ok) r["error"] = error ? error : "rejected";
    return r;
  }

  Row Reply(const QString& line) {
    const auto text = line.toLatin1();
    std::array<char, 512> reply{};
    if (transfer_.Handle(
            text.constData(), reply.data(), reply.size(), config_,
            [] { return active_->axis_.idle(); },
            [] { return active_->axis_.Configure(active_->config_); })) {
      return QJsonValue::fromJson(QByteArray(reply.data())).toObject();
    }
    const auto c = Command_Parse(text.constData());
    const auto& status = axis_.status();
    switch (c.kind) {
      case COMMAND_INFO:
        return {{"ok", true}, {"tick_hz", static_cast<double>(G431_TIM2_HZ)}};
      case COMMAND_STATUS:
        return {{"ok", true},
                {"state", AxisStateName(status.state)},
                {"fault", static_cast<int>(status.fault)},
                {"pwm", sample_.pwm_enabled},
                {"armed", sample_.pwm_armed},
                {"fresh", true},
                {"encoder_valid", sample_.encoder_valid},
                {"position_valid", status.position.valid}};
      case COMMAND_MOTION:
        return {
            {"ok", true},
            {"reference_valid", status.position_reference_valid ? 1 : 0},
            {"referenced_position_turns", status.referenced_position_turns}};
      case COMMAND_READY: {
        const char* reason =
            axis_.ReadyBlocker({AxisRequestKind::kStartPosition}, sample_);
        return {{"ok", true},
                {"ready", reason == nullptr},
                {"reason", reason ? reason : "ready"}};
      }
      case COMMAND_GET: {
        float value = 0.0f;
        if (!ConfigGet(config_, c.name, value)) return Ack(false);
        return {{"ok", true}, {"value", value}};
      }
      case COMMAND_SET: {
        const auto previous = config_;
        const bool ok = axis_.idle() &&
                        ConfigSet(config_, c.name, c.values[0]) &&
                        (ConfigIsMechanics(c.name) && !always_reconfigure
                             ? axis_.UpdateMechanics(config_)
                             : axis_.Configure(config_));
        if (!ok) config_ = previous;
        return Ack(ok);
      }
      case COMMAND_STREAM:
        if (c.stream_torque_ff && basic_stream_only) return Ack(false);
        stream_torque_ff_ = c.stream_torque_ff;
        streaming_ = !std::strcmp(c.name, "on");
        stream_ticks_ =
            streaming_ ? static_cast<uint32_t>(G431_TIM2_HZ / c.values[0]) : 0;
        return Ack(true);
      case COMMAND_START: {
        AxisRequest request{AxisRequestKind::kStartPosition};
        request.remote = true;
        return Dispatch(request);
      }
      case COMMAND_REFERENCE:
        return Dispatch({AxisRequestKind::kSetPositionReference, c.values[0]});
      case COMMAND_REF: {
        AxisRequest request{AxisRequestKind::kReferenceCurve};
        auto& curve = request.ref_curve.config;
        curve.kind = static_cast<ReferenceCurveKind>(c.ref_kind);
        curve.mode = static_cast<ReferenceCurveMode>(c.ref_mode);
        curve.amplitude = c.values[0];
        curve.freq_hz = c.values[1];
        request.ref_curve.feedforward = c.ref_ff != 0U;
        exciting_ = true;
        return Dispatch(request);
      }
      case COMMAND_REF_STOP:
        exciting_ = false;
        return Dispatch({AxisRequestKind::kReferenceStop});
      case COMMAND_MOVE:
        return Dispatch({AxisRequestKind::kMove, c.values[0]});
      case COMMAND_STOP:
        return Dispatch({AxisRequestKind::kStop});
      case COMMAND_PING:
        return Dispatch({AxisRequestKind::kHeartbeat});
      default:
        fail("unexpected command: " + line);
    }
  }

  Row Dispatch(const AxisRequest& request) {
    const char* blocker = nullptr;
    const bool ok = axis_.Request(request, sample_, &blocker);
    CutBridgeWhenStopped();
    return Ack(ok, blocker);
  }

  void CutBridgeWhenStopped() {
    if (axis_.idle() || axis_.status().state == AxisState::kFault) {
      sample_.pwm_enabled = sample_.pwm_armed = false;
      i_alpha_ = i_beta_ = 0.0;
    }
  }

  void Advance(double seconds) {
    const int steps = static_cast<int>(std::lround(seconds / sample_.pwm_dt));
    for (int i = 0; i < steps; ++i) Tick();
  }

  double Gravity(double turns) const {
    return load_.gravity * std::sin(kTwoPi * (turns + 0.125));
  }

  void Tick() {
    if (load_.gravity != 0.0 &&
        sample_.cycle % std::lround(0.005 / sample_.pwm_dt) == 0) {
      const auto& position = axis_.status().position;
      AxisRequest request{
          AxisRequestKind::kFeedforwardTorque,
          static_cast<float>(Gravity(position.fractional_turns))};
      request.remote = true;
      axis_.Request(request, sample_);
    }
    ++sample_.cycle;
    sample_.current_tick += timing_.period;
    sample_.encoder_tick = sample_.current_tick;
    sample_.pwm_tick = G431_PwmMidpoint(&timing_, sample_.current_tick);
    constexpr int kCounts = PositionEstimatorConfig::counts_per_turn;
    const auto raw = std::lround((turns_ - std::floor(turns_)) * kCounts +
                                 kEncoderNoiseLsb * gauss_(rng_));
    sample_.encoder_raw = static_cast<uint16_t>((raw + kCounts) % kCounts);
    SampleCurrent(G431_PHASE_A, i_alpha_);
    SampleCurrent(G431_PHASE_B, 0.5 * (-i_alpha_ + std::sqrt(3.0) * i_beta_));
    sample_.reconstructed_c_amps =
        -sample_.phase[0].amps - sample_.phase[1].amps;
    sample_.reconstructed_c_valid = true;

    const auto output = axis_.Step(sample_);
    if (output.commit && output.advance_position_outer) {
      axis_.AdvanceAfterPwmCommit(sample_, G431_FAULT_NONE);
    }
    const bool was_enabled = sample_.pwm_enabled;
    if (output.disable) CutBridgeWhenStopped();
    if (sample_.pwm_armed) {
      sample_.pwm_enabled = true;
      sample_.pwm_armed = false;
    } else if (output.enable) {
      sample_.pwm_armed = true;
    }
    // 新占空比在所选锁存边沿生效。
    const double latch =
        static_cast<double>(timing_.latch_offset) / G431_TIM2_HZ;
    Evolve(latch);
    if (was_enabled && output.commit) {
      const double v = config_.bus_voltage_v;
      v_alpha_ = v * (2.0 * output.duty_a - output.duty_b - output.duty_c) / 3;
      v_beta_ = v * (output.duty_b - output.duty_c) / std::sqrt(3.0);
    } else {
      v_alpha_ = v_beta_ = 0.0;
    }
    Evolve(sample_.pwm_dt - latch);
    tracking_error += sample_.pwm_dt *
                      std::abs(axis_.status().following_position_error_turns);

    if (exciting_) {
      excited_s_ += sample_.pwm_dt;
      if (event && event_s >= 0.0 && excited_s_ >= event_s) {
        std::exchange(event, {})();
      }
    }
    if (streaming_ &&
        sample_.current_tick - last_frame_tick_ >= stream_ticks_) {
      last_frame_tick_ = sample_.current_tick;
      if (callback_ && !stalled && !disconnected) callback_(Observe());
    }
  }

  StreamSample Observe() const {
    const auto& status = axis_.status();
    StreamSample s{};
    s.tick = sample_.current_tick;
    s.state = static_cast<uint8_t>(status.state);
    s.fault = static_cast<uint8_t>(status.fault);
    if (status.current.voltage_limited) s.flags |= STREAM_FLAG_VOLTAGE_LIMITED;
    if (status.current.current_limited) s.flags |= STREAM_FLAG_CURRENT_LIMITED;
    if (status.position.valid) s.flags |= STREAM_FLAG_POSITION_VALID;
    s.position_whole = static_cast<int32_t>(status.position.whole_turns);
    s.position_turn = status.position.fractional_turns;
    s.velocity = status.position.velocity_turns_s;
    s.iq = status.current.iq_a;
    s.iq_ref = status.current.iq_target_a;
    s.has_torque_ff = stream_torque_ff_;
    if (stream_torque_ff_) s.torque_ff = axis_.feedforward_torque_nm();
    return s;
  }

  void SampleCurrent(unsigned channel, double amps) {
    auto& phase = sample_.phase[channel];
    phase.raw = static_cast<uint16_t>(std::lround(
        phase.offset_counts +
        (amps + kCurrentNoiseA * gauss_(rng_)) / phase.amps_per_count));
    phase.amps = (phase.raw - phase.offset_counts) * phase.amps_per_count;
  }

  void Evolve(double dt) {
    const double angle = kTwoPi * config_.pole_pairs * turns_;
    const double s = std::sin(angle), c = std::cos(angle);
    const double kt = config_.torque_constant_nm_per_a;
    if (sample_.pwm_enabled) {
      const double emf = 2.0 / 3.0 * kt * omega_;
      const double r = config_.phase_resistance_ohm;
      const double gain = -std::expm1(-r * dt / config_.phase_inductance_h);
      i_alpha_ += gain * ((v_alpha_ + emf * s) / r - i_alpha_);
      i_beta_ += gain * ((v_beta_ - emf * c) / r - i_beta_);
    }
    if (load_.gravity != 0.0 && !sample_.pwm_enabled) {
      omega_ = 0.0;
      return;
    }
    const double velocity = omega_ / kTwoPi;
    // 低速用线性段近似静摩擦，避免换向处数值抖动。
    const double load_torque =
        load_.viscous * velocity +
        (velocity >= 0.0 ? load_.friction_positive : load_.friction_negative) *
            std::clamp(velocity / 0.005, -1.0, 1.0);
    const double cogging = kt * config_.cogging_scale_a * CoggingShape(turns_);
    const double accel = (kt * (-s * i_alpha_ + c * i_beta_) - cogging -
                          load_torque - Gravity(turns_) + disturbance_nm) /
                         load_.inertia;
    omega_ += dt * accel;
    turns_ += dt * omega_ / kTwoPi;
    if (exciting_) {
      const double torque = load_.inertia * accel + load_torque;
      torque_sq_ += dt * torque * torque;
      torque_s_ += dt;
      peak_speed = std::max(peak_speed, std::abs(velocity));
    }
  }

  static constexpr double kEncoderNoiseLsb = 2.0;
  static constexpr double kCurrentNoiseA = 0.01;
  // ConfigTransfer 只接受无捕获回调。
  static inline SimBoard* active_ = nullptr;

  Load load_;
  AxisConfig config_;
  AxisController axis_;
  ConfigTransfer transfer_;
  G431_Snapshot sample_{};
  G431_PwmTiming timing_{};
  std::mt19937 rng_{1};
  std::normal_distribution<double> gauss_;
  StreamCallback callback_;
  bool streaming_ = false, stream_torque_ff_ = false, exciting_ = false;
  uint32_t stream_ticks_ = 0, last_frame_tick_ = 0;
  double turns_ = 0.98, omega_ = 0.0;  // 往复会跨越编码器零点。
  double i_alpha_ = 0.0, i_beta_ = 0.0, v_alpha_ = 0.0, v_beta_ = 0.0;
  double excited_s_ = 0.0, torque_sq_ = 0.0, torque_s_ = 0.0;
};

QStringList Args(const QString& out, bool apply) {
  QStringList args{"identify-load",     "--port", "SIM",   "--power",
                   "--amplitude-turns", "0.1",    "--out", out};
  if (apply) args << "--apply";
  return args;
}

bool Wrote(const SimBoard& board) {
  return std::any_of(board.commands.begin(), board.commands.end(),
                     [](const QString& c) { return c.startsWith("set "); });
}

// 以给定机械参数移动 0.1 圈再返回，返回 |跟随误差| 的时间积分。
double MoveError(SimBoard& board, const Load& mechanics) {
  Experiment b("move", {}, board);
  b.set("inertia_kg_m2", mechanics.inertia);
  b.set("viscous_nm_s_per_turn", mechanics.viscous);
  b.set("friction_positive_nm", mechanics.friction_positive);
  b.set("friction_negative_nm", mechanics.friction_negative);
  b.start("position");
  board.tracking_error = 0.0;
  for (const char* move : {"move 0.1", "move -0.1"}) {
    b.call(move);
    for (int i = 0; i < 80; ++i) {
      board.pumpStream(10);
      if (i % 10 == 0) b.ping();
    }
  }
  const double error = board.tracking_error;
  b.stop(2);
  return error;
}

// 核对拟合结果与负载真值：J 与摩擦按相对误差，B 按力矩误差。
void CheckAccuracy(const char* name, const SimBoard& board, const Load& load,
                   const QJsonObject& metrics) {
  const auto error = [&](const char* key, double truth) {
    return std::abs(value(metrics, key) / truth - 1.0);
  };
  const double j = error("inertia_kg_m2", load.inertia);
  const double fp = error("friction_positive_nm", load.friction_positive);
  const double fn = error("friction_negative_nm", load.friction_negative);
  const double rms = board.torque_rms();
  const double b =
      std::abs(value(metrics, "viscous_nm_s_per_turn") - load.viscous) *
      board.peak_speed / rms;
  const double share = load.viscous * board.peak_speed / rms;
  std::fprintf(stderr,
               "%s: J %.1f%% f+ %.1f%% f- %.1f%% B torque %.1f%% of RMS "
               "(B share %.0f%%)\n",
               name, 100 * j, 100 * fp, 100 * fn, 100 * b, 100 * share);
  Require(share >= 0.2, "viscous torque too small to exercise the fit");
  Require(j <= 0.1 && fp <= 0.1 && fn <= 0.1, "inertia or friction error");
  Require(b <= 0.1, "viscous torque error");
}

void CompleteRun(const QDir& root) {
  const Load load;
  SimBoard board(load);
  // 起点偏离行程中部，往复上端为 0.17 圈，仍在软行程内。
  constexpr double kStart = 0.07;
  board.exchange("reference " + decimal(kStart), 500);
  const auto out = root.filePath("complete");
  Require(runCli(Args(out, true), board) == 0, "simulated run must pass");
  const auto result = loadJson(QDir(out).filePath("result.json"));
  const auto metrics = result["metrics"].toObject();
  CheckAccuracy("load run", board, load, metrics);

  Require(result["result"] == "pass" && metrics["applied"].toBool() &&
              value(metrics, "torque_rms_nm") > 0 &&
              value(metrics, "windows_positive") >= 8 &&
              value(metrics, "windows_negative") >= 8,
          "result.json must record the fit and its evidence");
  Require(QFile::exists(QDir(out).filePath("trace.csv")), "trace.csv missing");
  Require(board.commands.contains("ref sine pos 0.1 1 ff=0") &&
              board.commands.contains("ref sine pos 0.1 2 ff=0"),
          "excitation must cover both frequencies without model feedforward");
  Require(board.bridge_off() && !board.commands.contains("estop"),
          "a complete run ends with a controlled stop");
  for (const char* key : {"inertia_kg_m2", "viscous_nm_s_per_turn",
                          "friction_positive_nm", "friction_negative_nm"}) {
    float ram = 0.0f;
    Require(ConfigGet(board.config(), key, ram) &&
                sameRamValue(ram, value(metrics, key)),
            QString("fitted parameter must reach RAM: ") + key);
  }
  const auto motion = board.exchange("motion", 500);
  Require(
      flag(motion, "reference_valid") &&
          std::abs(value(motion, "referenced_position_turns") - kStart) < 0.02,
      "the run must keep the reference and end near its start");

  const Load fitted{value(metrics, "inertia_kg_m2"),
                    value(metrics, "viscous_nm_s_per_turn"),
                    value(metrics, "friction_positive_nm"),
                    value(metrics, "friction_negative_nm")};
  const double with = MoveError(board, fitted);
  const double without = MoveError(board, {0.0, 0.0, 0.0, 0.0});
  std::fprintf(stderr, "move tracking: %.3g with, %.3g without feedforward\n",
               with, without);
  Require(with < 0.7 * without, "feedforward must reduce tracking error");
}

// 重力大于摩擦且随转角变化，由主控持续下发的 torque_ff 抵消。未扣除前馈时
// 拟合摩擦为负。
void BalancedGravity(const QDir& root) {
  Load load;
  load.gravity = 0.012;
  auto config = BoardConfig();
  config.torque_limit_nm = 0.06f;
  SimBoard board(load, config);
  board.exchange("reference 0", 500);
  const auto out = root.filePath("gravity");
  const int code = runCli(Args(out, true), board);
  const auto result = loadJson(QDir(out).filePath("result.json"));
  Require(code == 0, "balanced gravity: " + result["error"].toString());
  CheckAccuracy("balanced gravity", board, load, result["metrics"].toObject());
}

// 默认只评估：参数写入 result.json，不改 RAM。
void EvaluationOnly(const QDir& root) {
  SimBoard board;
  board.exchange("reference 0", 500);
  Require(runCli(Args(root.filePath("evaluate"), false), board) == 0 &&
              !Wrote(board),
          "evaluation without --apply must not write RAM");
}

// 写入成功但机械参考丢失时结果不能为通过，否则用户会带着失效的软行程继续运行。
void ReferenceLost(const QDir& root) {
  SimBoard board;
  board.always_reconfigure = true;
  board.exchange("reference 0", 500);
  const auto out = root.filePath("reference_lost");
  Require(runCli(Args(out, true), board) == 1 &&
              loadJson(QDir(out).filePath("result.json"))["metrics"]
                  .toObject()["applied"]
                  .toBool(),
          "losing the reference must fail the run after writing");
}

// 恒定外力矩超过摩擦时激励能完成，但拟合得到负摩擦，不得写入。
void FitFailure(const QDir& root) {
  SimBoard board;
  board.disturbance_nm = -0.005;
  board.exchange("reference 0", 500);
  const auto out = root.filePath("fit_failure");
  Require(runCli(Args(out, true), board) == 1, "negative friction must fail");
  const auto result = loadJson(QDir(out).filePath("result.json"));
  Require(result["error"].toString().contains("拟合摩擦为负") &&
              value(result["metrics"].toObject(), "windows_positive") >= 8 &&
              !Wrote(board) && board.bridge_off(),
          "fit failure: " + result["error"].toString());
}

void PreflightRejections(const QDir& root) {
  const auto rejected = [&](const QString& name, SimBoard& board,
                            const QStringList& args, const QString& reason) {
    Require(runCli(args, board) == 1, name + " must fail");
    const auto result =
        loadJson(QDir(root.filePath(name)).filePath("result.json"));
    Require(result["error"].toString().contains(reason),
            name + " reason: " + result["error"].toString());
    Require(!board.commands.contains("start position") &&
                !board.commands.contains("estop"),
            name + " must be rejected before enabling the bridge");
  };
  SimBoard unreferenced;
  rejected("unreferenced", unreferenced,
           Args(root.filePath("unreferenced"), true), "机械参考");
  // 固件只核对 ±0.1 圈，会接受该起点；余量不足由上位机拒绝。
  SimBoard near_limit;
  near_limit.exchange("reference 0.09", 500);
  rejected("near_limit", near_limit, Args(root.filePath("near_limit"), true),
           "软行程");
  auto slow = BoardConfig();
  slow.trajectory_velocity_turns_s = 1.0f;
  SimBoard too_fast({}, slow);
  too_fast.exchange("reference 0", 500);
  rejected("too_fast", too_fast, Args(root.filePath("too_fast"), true),
           "trajectory_velocity_turns_s");
  SimBoard outdated;
  outdated.basic_stream_only = true;
  outdated.exchange("reference 0", 500);
  rejected("outdated", outdated, Args(root.filePath("outdated"), true),
           "更新固件");
  SimBoard silent;
  silent.exchange("reference 0", 500);
  silent.stalled = true;
  rejected("silent", silent, Args(root.filePath("silent"), true), "遥测中断");
}

// 激励中途出现异常时必须停机且不写参数。estop
// 为真表示无法确认受控停机，须急停。
void RunFailures(const QDir& root) {
  struct Case {
    QString name, reason;
    bool estop;
    std::function<void(SimBoard&)> event;
  };
  const QList<Case> cases{
      {"stalled", "遥测中断", false, [](SimBoard& b) { b.stalled = true; }},
      {"pushed", "偏离起点", false,
       // 超过力矩上限，但不触发电流或电压限幅。
       [](SimBoard& b) { b.disturbance_nm = 0.06; }},
      {"tripped", "板卡故障", true, [](SimBoard& b) { b.Trip(); }},
      {"disconnected", "遥测中断", true,
       [](SimBoard& b) { b.disconnected = true; }},
      {"interrupted", "Interrupted", true,
       [](SimBoard&) { std::raise(SIGINT); }}};
  for (const auto& c : cases) {
    SimBoard board;
    board.exchange("reference 0", 500);
    board.event_s = 1.0;
    board.event = [&] { c.event(board); };
    Require(runCli(Args(root.filePath(c.name), true), board) == 1,
            c.name + " must fail");
    const auto result =
        loadJson(QDir(root.filePath(c.name)).filePath("result.json"));
    Require(result["error"].toString().contains(c.reason),
            c.name + " reason: " + result["error"].toString());
    Require(!Wrote(board), c.name + " must not write parameters");
    Require(board.commands.contains("estop") == c.estop,
            c.name + " stop method");
    Require(board.disconnected || board.bridge_off(),
            c.name + " must leave the bridge off");
  }
}

void CurrentLimit(const QDir& root) {
  auto config = BoardConfig();
  config.current_limit_a = 0.4f;
  SimBoard board({}, config);
  board.exchange("reference 0", 500);
  Require(runCli(Args(root.filePath("limited"), true), board) == 1,
          "current limiting must fail");
  const auto result =
      loadJson(QDir(root.filePath("limited")).filePath("result.json"));
  Require(result["error"].toString().contains("持续电流限幅") &&
              !Wrote(board) && board.bridge_off(),
          "limiting: " + result["error"].toString());
}

}  // namespace

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  try {
    QTemporaryDir temporary;
    const QDir root(temporary.path());
    CompleteRun(root);
    BalancedGravity(root);
    EvaluationOnly(root);
    ReferenceLost(root);
    FitFailure(root);
    PreflightRejections(root);
    CurrentLimit(root);
    // 末项模拟 Ctrl+C，中断标志到下一次 runCli 才清除，因此放在最后。
    RunFailures(root);
  } catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL: %s\n", error.what());
    return 1;
  }
  return 0;
}
