/** @file calibration_test.cpp
 *  @brief 标定主机测试：用合成模型覆盖 R/L、换相/编码器校正和齿槽标定，以及各失败路径。
 */

#include "motor/calibration.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace {

using namespace phasechord;

constexpr double kTwoPi = 6.28318530717958647692;

void Check(bool condition, const char* description) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", description);
    std::exit(EXIT_FAILURE);
  }
}

void Near(double actual, double expected, double tolerance, const char* description) {
  if (!(std::abs(actual - expected) <= tolerance)) {
    std::fprintf(stderr, "%s (expected %.9f, got %.9f)\n", description, expected, actual);
    std::exit(EXIT_FAILURE);
  }
}

CalibrationSettings Settings() {
  CalibrationSettings settings;
  settings.voltage_v = 1.0f;
  settings.max_current_a = 2.0f;
  settings.min_current_a = 0.05f;
  settings.phase_resistance_ohm = 0.8f;
  settings.timeout_s = 5.0f;
  settings.settle_s = 0.04f;
  settings.average_s = 0.10f;
  settings.pulse_s = 0.0015f;
  settings.sweep_electrical_turns_s = 7.0f;
  settings.pole_pairs = 7;
  settings.position_tolerance_turns = 0.0005f;
  settings.velocity_tolerance_turns_s = 0.001f;
  return settings;
}

CalibrationInput Input(float dt_s) {
  CalibrationInput input;
  input.dt_s = dt_s;
  input.position.valid = true;
  input.current_valid = true;
  input.encoder_valid = true;
  input.applied_voltage_valid = true;
  return input;
}

void TestElectrical(CalibrationKind kind) {
  constexpr double resistance = 0.8;
  constexpr double inductance = 0.003;
  Calibration calibration;
  Check(calibration.Start(kind, Settings()), "start electrical calibration");
  CalibrationAction action;
  double old_voltage = 0.0;
  double current = 0.0;
  for (int i = 0; i < 10000 && calibration.state() == CalibrationState::kRunning; ++i) {
    auto input = Input(i % 2 == 0 ? 0.00005f : 0.000072f);
    Check(!calibration.result(), "result must wait for completed acquisition");
    Check(action.beta_v == 0.0f && action.alpha_v <= 1.0f, "bounded alpha excitation");
    // 在采样间隔的 30% 处切换 PWM，前 30% 用旧电压，后 70% 用新电压。
    const double voltage = action.drive == CalibrationDrive::kVoltage ? 0.9 * action.alpha_v : 0.0;
    current = old_voltage / resistance + (current - old_voltage / resistance) *
              std::exp(-resistance * 0.3 * input.dt_s / inductance);
    current = voltage / resistance + (current - voltage / resistance) *
              std::exp(-resistance * 0.7 * input.dt_s / inductance);
    input.applied_alpha_v = static_cast<float>(0.3 * old_voltage + 0.7 * voltage);
    input.phase_a_a = static_cast<float>(current + (kind == CalibrationKind::kResistance ? 0.031 : 0.0));
    input.phase_b_a = -0.5f * input.phase_a_a;
    old_voltage = voltage;
    action = calibration.Step(input);
  }
  const auto* result = calibration.result();
  Check(result && action.drive == CalibrationDrive::kOff, "electrical calibration completes and turns outputs off");
  if (kind == CalibrationKind::kResistance) {
    Near(result->phase_resistance_ohm, resistance, 1e-4, "differential plateau resistance");
  } else {
    Near(result->phase_inductance_h, inductance, 1e-6, "interval-weighted differential inductance");
  }
}

void TestElectricalMotionDiagnostics(CalibrationKind kind, unsigned window) {
  Calibration calibration;
  auto settings = Settings();
  settings.velocity_tolerance_turns_s = 0.0f;
  settings.electrical_motion_window_samples = window;
  Check(calibration.Start(kind, settings), "start motion diagnostics test");

  constexpr auto counts = PositionEstimatorConfig::counts_per_turn;
  auto input = Input(0.001f / window);
  input.encoder_raw = counts - 1;
  const auto& motion = calibration.motion_diagnostics();
  for (unsigned i = 1; i < window; ++i) {
    const auto action = calibration.Step(input);
    Check(action.drive == CalibrationDrive::kVoltage && action.alpha_v == 0.0f,
          "collect a full position reference before applying voltage");
  }
  Check(calibration.Step(input).alpha_v > 0.0f && motion.samples == window &&
            motion.position_span_counts == 0 &&
            motion.position_limit_counts == 4,
        "start excitation at the end of the position reference window");

  input.encoder_raw = 15;
  input.position.velocity_turns_s = -0.012f;
  Check(calibration.Step(input).drive == CalibrationDrive::kVoltage &&
            motion.position_span_counts == 0,
        "moving average rejects a short encoder excursion");
  input.position.velocity_turns_s = 0.0f;
  for (int raw : {counts - 1, 0, 1, 2, 0}) {
    input.encoder_raw = static_cast<std::uint16_t>(raw);
    for (unsigned i = 0; i < window; ++i) {
      Check(calibration.Step(input).drive == CalibrationDrive::kVoltage,
            "keep driving while filtered travel is below four counts");
    }
  }
  Check(motion.first_raw == counts - 1 && motion.last_raw == 0 &&
            motion.delta_counts == 1 && motion.min_delta_counts == 0 &&
            motion.max_delta_counts == 16 && motion.position_span_counts == 3,
        "unwrap across zero and keep range after a partial return");

  input.encoder_raw = counts - 2;
  for (unsigned i = 1; i < window; ++i) {
    Check(calibration.Step(input).drive == CalibrationDrive::kVoltage,
          "a fractional range below four counts remains valid");
  }
  Check(calibration.Step(input).drive == CalibrationDrive::kOff &&
            calibration.failure() == CalibrationFailure::kMotion &&
            !calibration.result() && calibration.progress() == 0.0f &&
            motion.position_span_counts == 4,
        "four counts of filtered travel during settling aborts R/L");
  Check(motion.samples == 7 * window + 1 && motion.last_raw == counts - 2 &&
            motion.delta_counts == -1 && motion.min_delta_counts == -1 &&
            motion.last_velocity_turns_s == 0.0f &&
            motion.peak_abs_velocity_turns_s == 0.012f,
        "record the triggering sample and keep the legacy velocity evidence");

  Check(calibration.Step(input).drive == CalibrationDrive::kOff &&
            motion.samples == 7 * window + 1,
        "later samples cannot change failed calibration diagnostics");
  Check(calibration.Start(kind, settings) && motion.samples == 0 &&
            motion.first_raw == 0 && motion.last_raw == 0 &&
            motion.delta_counts == 0 && motion.min_delta_counts == 0 &&
            motion.max_delta_counts == 0 &&
            motion.last_velocity_turns_s == 0.0f &&
            motion.peak_abs_velocity_turns_s == 0.0f &&
            motion.position_span_counts == 0 &&
            motion.position_limit_counts == 4,
        "new measurement resets motion diagnostics");
}

void TestElectricalIgnoresEncoderQuantization(CalibrationKind kind) {
  Calibration calibration;
  auto settings = Settings();
  settings.settle_s = 0.004f;
  settings.velocity_tolerance_turns_s = 0.01f;
  Check(calibration.Start(kind, settings), "start locked-axis calibration");

  auto input = Input(0.00005f);
  input.encoder_raw = PositionEstimatorConfig::counts_per_turn - 1;
  for (unsigned i = 0; i < 120; ++i) {
    Check(calibration.Step(input).drive == CalibrationDrive::kVoltage,
          "settle with the shaft locked");
  }
  input.encoder_raw = 0;
  input.position.velocity_turns_s = 0.01140f;
  for (unsigned i = 0; i < 40; ++i) {
    Check(calibration.Step(input).drive == CalibrationDrive::kVoltage,
          "one encoder count across zero must not abort R/L");
  }
}

void TestResistanceTracksMotionAcrossVoltageLevels() {
  auto settings = Settings();
  settings.settle_s = 0.004f;
  settings.average_s = 0.005f;
  Calibration calibration;
  Check(calibration.Start(CalibrationKind::kResistance, settings),
        "start resistance test across voltage levels");
  auto input = Input(0.00005f);
  input.encoder_raw = 100;
  for (unsigned i = 0; i < settings.electrical_motion_window_samples; ++i) {
    calibration.Step(input);
  }
  input.encoder_raw = 102;
  input.phase_a_a = 0.3f;
  input.phase_b_a = -0.15f;
  input.applied_alpha_v = settings.voltage_v / 2.0f;
  for (unsigned i = 0;
       i < 300 && !calibration.resistance_diagnostics().low.valid; ++i) {
    Check(calibration.Step(input).drive == CalibrationDrive::kVoltage,
          "two counts of travel allow completing the first voltage level");
  }
  Check(calibration.resistance_diagnostics().low.valid,
        "complete the first voltage level before further movement");
  input.encoder_raw = 98;
  input.applied_alpha_v = settings.voltage_v;
  for (unsigned i = 0; i < settings.electrical_motion_window_samples; ++i) {
    calibration.Step(input);
  }
  Check(calibration.failure() == CalibrationFailure::kMotion &&
            calibration.motion_diagnostics().position_span_counts == 4 &&
            !calibration.resistance_diagnostics().high.valid &&
            !calibration.result(),
        "travel across both voltage levels is retained and rejects the result");
}

void RunResistance(Calibration& calibration, const CalibrationSettings& settings, double resistance,
                   float low_beta_ratio, float high_beta_ratio) {
  Check(calibration.Start(CalibrationKind::kResistance, settings), "start resistance test");
  CalibrationAction action;
  float current = 0.0f;
  for (int i = 0; i < 6000 && calibration.state() == CalibrationState::kRunning; ++i) {
    auto input = Input(i % 2 == 0 ? 0.0007f : 0.001f);
    Check(action.beta_v == 0.0f && action.alpha_v >= 0.0f && action.alpha_v <= settings.voltage_v,
          "resistance excitation stays within voltage bound");
    input.applied_alpha_v = 0.9f * action.alpha_v;
    const float steady_current = static_cast<float>(input.applied_alpha_v / resistance);
    current = steady_current + (current - steady_current) * std::exp(-input.dt_s / 0.003f);
    input.phase_a_a = current;
    const float beta_ratio = action.alpha_v > 0.5f * settings.voltage_v ? high_beta_ratio : low_beta_ratio;
    input.phase_b_a = 0.5f * (1.73205080757f * beta_ratio * current - current);
    action = calibration.Step(input);
  }
  Check(action.drive == CalibrationDrive::kOff, "resistance test turns outputs off on termination");
}

void TestResistanceOptions() {
  Calibration calibration;
  auto settings = Settings();
  // β 轴注入正交电流，用于检验稳态响应是否真正沿 α 轴。
  RunResistance(calibration, settings, 0.8, 0.3f, -0.3f);
  Check(calibration.result(), "zero beta threshold retains fixed-voltage behavior");
  const auto& diagnostics = calibration.resistance_diagnostics();
  Check(diagnostics.low.valid && diagnostics.high.valid, "disabled threshold retains both measurements");
  Near(diagnostics.low.mean_alpha_v, 0.45, 1e-5, "low measured alpha voltage");
  Near(diagnostics.high.mean_alpha_v, 0.9, 1e-5, "high measured alpha voltage");
  Near(diagnostics.low.mean_alpha_a, 0.45 / 0.8, 1e-5, "low measured alpha current");
  Near(diagnostics.high.mean_alpha_a, 0.9 / 0.8, 1e-5, "high measured alpha current");
  Near(diagnostics.low.mean_beta_a, 0.3 * 0.45 / 0.8, 1e-5, "positive low beta current retained");
  Near(diagnostics.high.mean_beta_a, -0.3 * 0.9 / 0.8, 1e-5, "negative high beta current retained");
  Check(calibration.Start(CalibrationKind::kInductance, settings), "another calibration can start");
  calibration.Cancel();
  Check(diagnostics.low.valid && diagnostics.high.valid, "other calibration preserves resistance measurements");
  Check(calibration.Start(CalibrationKind::kResistance, settings), "new resistance calibration can start");
  Check(!diagnostics.low.valid && !diagnostics.high.valid, "new resistance calibration clears both measurements");
  calibration.Cancel();

  settings.resistance_max_beta_ratio = 0.1f;
  RunResistance(calibration, settings, 0.8, -0.02f, 0.04f);
  Check(calibration.result(), "small steady beta response is accepted");
  for (const float low_beta_ratio : {0.2f, 0.02f}) {
    RunResistance(calibration, settings, 0.8, low_beta_ratio, -0.2f);
    Check(calibration.failure() == CalibrationFailure::kInsufficientResponse && !calibration.result(),
          "excess steady beta on either plateau fails resistance acquisition");
    Check(diagnostics.low.valid && diagnostics.high.valid == (low_beta_ratio < 0.1f),
          "threshold failure retains the most recently completed measurement");
  }

  settings.resistance_target_a = 1.0f;
  // 固定目标电流下按绕组电阻自动选择电压；1.5 Ω 绕组无法在电压上限内达到目标。
  for (const double resistance : {0.12, 0.8}) {
    RunResistance(calibration, settings, resistance, 0.02f, -0.04f);
    Check(calibration.result(), "bounded current targets adapt to different windings");
    Near(calibration.result()->phase_resistance_ohm, resistance, 1e-4, "adaptive differential plateau resistance");
  }
  RunResistance(calibration, settings, 1.5, 0.02f, -0.04f);
  Check(calibration.failure() == CalibrationFailure::kInsufficientResponse && !calibration.result(),
        "voltage limit reached without the requested steady current");
  Check(diagnostics.low.valid && diagnostics.high.valid, "unsuccessful adaptive search retains both windows");
  Near(diagnostics.high.mean_alpha_v, 0.9, 1e-5, "last high search window retains the applied voltage limit");
  settings.resistance_target_a = settings.max_current_a;
  Check(!calibration.Start(CalibrationKind::kResistance, settings), "target must be lower than overcurrent limit");
  settings.resistance_target_a = settings.min_current_a;
  Check(!calibration.Start(CalibrationKind::kResistance, settings), "targets need enough current separation");
  settings.resistance_target_a = 0.0f;
  settings.resistance_max_beta_ratio = -0.1f;
  Check(!calibration.Start(CalibrationKind::kResistance, settings), "negative beta tolerance is invalid");
}

double EncoderError(double directed_raw_turns) {
  return 0.0015 * std::sin(kTwoPi * directed_raw_turns) + 0.0007 * std::cos(2.0 * kTwoPi * directed_raw_turns);
}

struct EncoderModel {
  int direction;
  double raw_datum = 0.972;  // 让正向扫转跨过编码器零位。
  double error_scale = 1.0;
};

void SimulateEncoderSweep(Calibration& calibration,
                          const CalibrationSettings& settings,
                          EncoderModel model, float stop_progress = 1.0f) {
  auto input = Input(0.0005f);
  double last_angle = 0.0;
  double electrical_angle = 0.0;
  double hysteresis = 0.0;
  float last_progress = 0.0f;
  for (int i = 0;
       i < 10000 && calibration.state() == CalibrationState::kRunning &&
       last_progress < stop_progress;
       ++i) {
    const double target = electrical_angle / (kTwoPi * settings.pole_pairs) +
                          model.raw_datum + hysteresis;
    double directed_raw_turns = target;
    // 用四次不动点迭代反解 encoder_raw，使读数带上待拟合的周期误差。
    for (int iteration = 0; iteration < 4; ++iteration) {
      directed_raw_turns =
          target - model.error_scale * EncoderError(directed_raw_turns);
    }
    constexpr auto counts = PositionEstimatorConfig::counts_per_turn;
    input.encoder_raw = static_cast<std::uint16_t>(std::lround(
                            model.direction * directed_raw_turns * counts)) &
                        (counts - 1);
    const auto action = calibration.Step(input);
    Check(calibration.progress() >= last_progress, "sweep progress is monotonic");
    last_progress = calibration.progress();
    if (action.drive == CalibrationDrive::kVoltage) {
      Near(std::hypot(action.alpha_v, action.beta_v), settings.voltage_v, 1e-6, "bounded rotating voltage");
      const double next_angle = std::atan2(action.beta_v, action.alpha_v);
      const double change = std::remainder(next_angle - last_angle, kTwoPi);
      electrical_angle += change;
      last_angle = next_angle;
      // 按运动方向施加 ±0.0008 圈迟滞，模拟机械回差。
      hysteresis = std::abs(change) < 1e-7 ? 0.0 : std::copysign(0.0008, change);
    }
  }
}

void TestEncoder(CalibrationKind kind, int direction) {
  Calibration calibration;
  const auto settings = Settings();
  const EncoderModel model{direction};
  Check(calibration.Start(kind, settings), "start encoder calibration");
  SimulateEncoderSweep(calibration, settings, model);

  const auto* result = calibration.result();
  Check(result && result->direction == direction, "encoder direction and sweep completed");
  Near(std::remainder(result->electrical_offset_rad +
                          model.raw_datum * kTwoPi * settings.pole_pairs,
                      kTwoPi),
       0.0, 0.001, "electrical offset in the estimator convention");
  if (kind == CalibrationKind::kCommutation) {
    Check(result->encoder_scale_turns == 0.0f, "commutation completes without encoder correction data");
    return;
  }
  double sum = 0.0;
  for (int index = 0; index < PositionEstimatorConfig::correction_size; ++index) {
    const double decoded = result->encoder_table[index] * result->encoder_scale_turns / 127.0;
    Near(decoded, EncoderError(static_cast<double>(index) / PositionEstimatorConfig::correction_size),
         5e-5, "bidirectional residual in directed raw coordinates");
    sum += decoded;
  }
  Near(sum / PositionEstimatorConfig::correction_size, 0.0, 2e-6, "encoder table mean is removed");

  PositionEstimator estimator;
  PositionEstimatorConfig position_config;
  position_config.tick_hz = 1000000;
  position_config.direction = result->direction;
  position_config.pole_pairs = settings.pole_pairs;
  position_config.electrical_offset_rad = result->electrical_offset_rad;
  position_config.correction_scale_turns = result->encoder_scale_turns;
  position_config.correction_table = result->encoder_table;
  Check(estimator.configure(position_config), "estimator accepts quantized calibration output");
  for (std::uint32_t raw : {0u, 2008u, 16381u}) {
    estimator.invalidate();
    Check(estimator.update(static_cast<std::uint16_t>(raw), 10, true), "apply encoder calibration");
    const double directed = direction * static_cast<double>(raw) / PositionEstimatorConfig::counts_per_turn;
    const double expected =
        kTwoPi * settings.pole_pairs *
        (directed + EncoderError(directed) - model.raw_datum);
    Near(std::remainder(estimator.predict(10, 10).current_rad - expected, kTwoPi),
         0.0, 0.003, "corrected electrical angle including periodic wrap");
  }
}

void TestRepeatedEncoderCalibration() {
  const auto settings = Settings();
  constexpr auto kind = CalibrationKind::kEncoderCorrection;
  Calibration calibration;
  Check(calibration.Start(kind, settings), "start first encoder calibration");
  SimulateEncoderSweep(calibration, settings, {1});
  const auto* first = calibration.result();
  Check(first && first->encoder_scale_turns > 0.0f,
        "first encoder calibration publishes a nonzero table");

  // 在量化阶段中途取消，覆盖表已部分改写的情形。
  constexpr float partial_progress = 0.975f;
  Check(calibration.Start(kind, settings) && !calibration.result(),
        "starting again hides the last encoder result");
  SimulateEncoderSweep(calibration, settings, {1, 0.613, 1.5},
                       partial_progress);
  Check(calibration.state() == CalibrationState::kRunning &&
            calibration.progress() >= partial_progress && !calibration.result(),
        "partial encoder table is hidden");
  calibration.Cancel();
  Check(calibration.failure() == CalibrationFailure::kCancelled &&
            !calibration.result(),
        "cancelled encoder calibration does not publish a partial table");

  const EncoderModel replacement{-1, 0.469, 0.45};
  Check(calibration.Start(kind, settings),
        "restart encoder calibration after cancellation");
  SimulateEncoderSweep(calibration, settings, replacement);
  Calibration fresh;
  Check(fresh.Start(kind, settings),
        "start encoder calibration on a fresh instance");
  SimulateEncoderSweep(fresh, settings, replacement);
  const auto* result = calibration.result();
  const auto* expected = fresh.result();
  Check(result && expected && result->direction == replacement.direction &&
            result->direction == expected->direction &&
            result->electrical_offset_rad == expected->electrical_offset_rad &&
            result->encoder_scale_turns == expected->encoder_scale_turns &&
            result->encoder_table == expected->encoder_table,
        "reused encoder calibration publishes the same complete result as a "
        "fresh instance");

  Check(calibration.Start(CalibrationKind::kCommutation, settings),
        "start commutation after encoder calibration");
  SimulateEncoderSweep(calibration, settings, replacement);
  result = calibration.result();
  Check(result && result->direction == replacement.direction &&
            result->encoder_scale_turns == 0.0f,
        "commutation completes without publishing an encoder scale from the "
        "prior run");
}

constexpr ServoSinCos kProbeSinCos{0.6f, 0.8f};
int sweep_sincos_calls = 0;
float sweep_angle_rad = 0.0f;

ServoSinCos RecordSweepSinCos(float radians) {
  ++sweep_sincos_calls;
  sweep_angle_rad = radians;
  return kProbeSinCos;
}

void TestEncoderSweepSinCosProvider() {
  auto settings = Settings();
  settings.settle_s = 0.001f;
  settings.voltage_v = 1.5f;
  auto input = Input(0.0005f);
  const double step_rad =
      kTwoPi * settings.sweep_electrical_turns_s * input.dt_s;

  for (const auto kind :
       {CalibrationKind::kCommutation, CalibrationKind::kEncoderCorrection}) {
    Calibration calibration;
    Check(calibration.Start(kind, settings),
          "start sweep with injected sincos");
    sweep_sincos_calls = 0;
    sweep_angle_rad = 0.0f;
    double rotor_turns = 0.0;
    bool angle_wrapped = false;
    for (int i = 0; i < 320; ++i) {
      constexpr auto counts = PositionEstimatorConfig::counts_per_turn;
      input.encoder_raw =
          static_cast<std::uint16_t>(std::lround(rotor_turns * counts));
      const int previous_calls = sweep_sincos_calls;
      const float previous_angle_rad = sweep_angle_rad;
      const auto action = calibration.Step(input, RecordSweepSinCos);
      // 首拍建立磁场，随后两拍等待；从开始推进角度时检查替换回调。
      if (i < 3) {
        continue;
      }
      Check(sweep_sincos_calls == previous_calls + 1,
            "each rotating voltage uses the injected sincos");
      Check(sweep_angle_rad >= 0.0f && sweep_angle_rad < kTwoPi,
            "sweep angle is wrapped to one electrical turn");
      const double delta_rad = std::remainder(
          static_cast<double>(sweep_angle_rad) - previous_angle_rad, kTwoPi);
      Near(delta_rad, step_rad, 3e-6,
           "sweep advances by one electrical angle step");
      rotor_turns += delta_rad / (kTwoPi * settings.pole_pairs);
      angle_wrapped = angle_wrapped || sweep_angle_rad < previous_angle_rad;
      Check(action.drive == CalibrationDrive::kVoltage,
            "sincos produces a sweep voltage action");
      Near(action.alpha_v, settings.voltage_v * kProbeSinCos.cos_theta, 1e-6,
           "alpha uses the provider cosine");
      Near(action.beta_v, settings.voltage_v * kProbeSinCos.sin_theta, 1e-6,
           "beta uses the provider sine");
    }
    Check(angle_wrapped, "sweep crosses the electrical angle origin");

    const auto invalid_sincos = [](float) -> ServoSinCos {
      return {NAN, 1.0f};
    };
    Check(calibration.Step(input, invalid_sincos).drive ==
                  CalibrationDrive::kOff &&
              calibration.failure() == CalibrationFailure::kInvalidSample &&
              !calibration.result(),
          "invalid sweep sincos fails with drive off and no result");
  }
}

void TestCogging() {
  // 从整圈坐标原点出发、从 0.998 圈开始，正向扫描会跨过 whole_turns 进位。
  constexpr std::int64_t origin = std::int64_t{1} << 40;
  Calibration calibration;
  auto settings = Settings();
  settings.average_s = 0.001f;
  settings.settle_s = 0.001f;
  Check(calibration.Start(CalibrationKind::kCogging, settings), "start cogging calibration");
  auto input = Input(0.001f);
  input.position.whole_turns = origin;
  input.position.fractional_turns = 0.998f;
  double friction_a = 0.0;
  float last_progress = 0.0f;
  bool saw_wrap = false;
  for (int i = 0; i < 5000 && calibration.state() == CalibrationState::kRunning; ++i) {
    const double position = input.position.whole_turns - origin + input.position.fractional_turns;
    input.iq_a = static_cast<float>(0.6 + 0.25 * std::cos(kTwoPi * position) + friction_a);
    input.phase_a_a = input.iq_a;
    input.phase_b_a = -0.5f * input.iq_a;
    const auto action = calibration.Step(input);
    Check(calibration.progress() >= last_progress, "cogging progress is monotonic");
    last_progress = calibration.progress();
    if (action.drive == CalibrationDrive::kPosition) {
      const double target = action.position_whole_turns - origin + action.position_fractional_turns;
      if (target != position) {
        Check(std::abs(target - position) <= 1.5 / kCoggingTableSize, "moves to adjacent hold positions in split coordinates");
        // 注入与移动同向的 0.08 A 摩擦补偿电流，验证正反向取平均能抵消该分量。
        friction_a = std::copysign(0.08, target - position);
      }
      saw_wrap = saw_wrap || action.position_whole_turns != input.position.whole_turns;
      input.position.whole_turns = action.position_whole_turns;
      input.position.fractional_turns = action.position_fractional_turns;
    }
  }
  const auto* result = calibration.result();
  Check(result && saw_wrap, "cogging completes across a multi-turn boundary");
  Near(result->cogging_scale_a, 0.25, 2e-6, "cogging scale excludes DC load and directional friction");
  double mean = 0.0;
  for (int index = 0; index < kCoggingTableSize; ++index) {
    const float fraction = static_cast<float>(index) / kCoggingTableSize;
    const float current = CoggingCurrent(result->cogging_table, result->cogging_scale_a, fraction);
    Near(current, 0.25 * std::cos(kTwoPi * fraction), 5e-6, "cogging current at a quantized bin");
    mean += current / kCoggingTableSize;
  }
  Near(mean, 0.0, 2e-6, "cogging table mean is removed");
  Near(CoggingCurrent(result->cogging_table, result->cogging_scale_a, 1.0f - 0.5f / kCoggingTableSize),
       result->cogging_scale_a / 32767.0f * (result->cogging_table.front() + result->cogging_table.back()) * 0.5f,
       1e-7, "cogging interpolates across encoder zero");
}

void TestPreparedCogging() {
  CoggingTable table{};
  table.front() = std::numeric_limits<std::int16_t>::max();
  table[1] = std::numeric_limits<std::int16_t>::min();
  table[kCoggingTableSize - 2] = 16383;
  table.back() = std::numeric_limits<std::int16_t>::min();

  constexpr float bin = 1.0f / kCoggingTableSize;
  const float positions[] = {
      0.0f,       std::nextafter(0.0f, 1.0f), 0.5f * bin,
      bin,        std::nextafter(bin, 1.0f),  0.5f,
      1.0f - bin, 1.0f - 0.25f * bin,         std::nextafter(1.0f, 0.0f)};
  for (float scale :
       {0.01f, 0.25f, 100.0f, std::numeric_limits<float>::denorm_min()}) {
    const float amps_per_count = scale / 32767.0f;
    for (float position : positions) {
      // 依原入口的运算次序重算，逐位检查插值和系数换算的舍入。
      const float index = position * kCoggingTableSize;
      const auto left = static_cast<unsigned int>(index);
      const auto right = (left + 1) % kCoggingTableSize;
      const float fraction = index - static_cast<float>(left);
      const float original =
          scale / 32767.0f *
          (table[left] * (1.0f - fraction) + table[right] * fraction);
      const float prepared =
          CoggingCurrentFromCounts(table, amps_per_count, position);
      const float compatible = CoggingCurrent(table, scale, position);
      Check(std::memcmp(&prepared, &original, sizeof(float)) == 0,
            "prepared cogging matches original interpolation bitwise");
      Check(std::memcmp(&compatible, &original, sizeof(float)) == 0,
            "compatible cogging matches original interpolation bitwise");
    }
  }

  const float disabled = CoggingCurrent(table, 0.0f, bin);
  Check(disabled == 0.0f && !std::signbit(disabled),
        "zero cogging scale keeps positive zero at a negative table entry");
}

void TestFailures() {
  Calibration calibration;
  Check(!calibration.Start(CalibrationKind::kResistance, {}), "empty settings cannot energize");
  Check(calibration.failure() == CalibrationFailure::kSettings, "invalid settings reason");
  Check(calibration.progress() == 0.0f, "invalid settings expose no progress");
  Check(calibration.Start(CalibrationKind::kResistance, Settings()), "restart after invalid settings");
  Check(!calibration.Start(CalibrationKind::kInductance, Settings()), "active stage rejects restart");
  Check(calibration.Step(Input(0.001f)).drive == CalibrationDrive::kVoltage, "start voltage action");
  calibration.Cancel();
  Check(calibration.failure() == CalibrationFailure::kCancelled && !calibration.result() &&
        calibration.Step(Input(0.001f)).drive == CalibrationDrive::kOff, "cancel invalidates result and requests off");

  auto input = Input(0.001f);
  Check(calibration.Start(CalibrationKind::kResistance, Settings()), "start invalid sensor check");
  input.encoder_valid = false;
  Check(calibration.Step(input).drive == CalibrationDrive::kOff &&
        calibration.failure() == CalibrationFailure::kInvalidSample, "invalid sensor cancels drive");

  auto settings = Settings();
  settings.timeout_s = 0.005f;
  Check(calibration.Start(CalibrationKind::kCogging, settings), "start timeout check");
  input = Input(0.001f);
  for (int i = 0; i < 6; ++i) { calibration.Step(input); }
  Check(calibration.failure() == CalibrationFailure::kTimeout && !calibration.result(), "stuck hold reaches duration limit");

  Check(calibration.Start(CalibrationKind::kResistance, Settings()), "start overcurrent check");
  input.phase_b_a = 1.9f;
  Check(calibration.Step(input).drive == CalibrationDrive::kOff &&
        calibration.failure() == CalibrationFailure::kOvercurrent, "current vector limit covers all three phases");

  Check(calibration.Start(CalibrationKind::kCommutation, Settings()), "start stalled sweep check");
  input = Input(0.001f);
  for (int i = 0; i < 200 && calibration.state() == CalibrationState::kRunning; ++i) {
    calibration.Step(input);
  }
  Check(calibration.failure() == CalibrationFailure::kMotion && !calibration.result(), "stall fails encoder sweep");

  Check(calibration.Start(CalibrationKind::kInductance, Settings()), "start missing voltage check");
  input.applied_voltage_valid = false;
  for (int i = 0; i < 100 && calibration.state() == CalibrationState::kRunning; ++i) {
    calibration.Step(input);
  }
  Check(calibration.failure() == CalibrationFailure::kInvalidSample && !calibration.result(), "missing voltage rejects L response");

  Check(calibration.Start(CalibrationKind::kResistance, Settings()), "start weak response check");
  input.applied_voltage_valid = true;
  for (int i = 0; i < 500 && calibration.state() == CalibrationState::kRunning; ++i) {
    input.applied_alpha_v = calibration.Step(input).alpha_v;
  }
  Check(calibration.failure() == CalibrationFailure::kInsufficientResponse && !calibration.result(), "weak current response rejected");
}

}  // namespace

int main() {
  TestElectricalIgnoresEncoderQuantization(CalibrationKind::kResistance);
  TestElectricalIgnoresEncoderQuantization(CalibrationKind::kInductance);
  TestElectrical(CalibrationKind::kResistance);
  TestResistanceOptions();
  TestElectrical(CalibrationKind::kInductance);
  for (unsigned window : {20u, 30u, 40u}) {
    TestElectricalMotionDiagnostics(CalibrationKind::kResistance, window);
    TestElectricalMotionDiagnostics(CalibrationKind::kInductance, window);
  }
  TestResistanceTracksMotionAcrossVoltageLevels();
  TestEncoder(CalibrationKind::kCommutation, 1);
  TestEncoder(CalibrationKind::kEncoderCorrection, -1);
  TestRepeatedEncoderCalibration();
  TestEncoderSweepSinCosProvider();
  TestCogging();
  TestPreparedCogging();
  TestFailures();
}
