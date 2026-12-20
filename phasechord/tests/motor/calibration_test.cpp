/** @file calibration_test.cpp
 *  @brief 标定主机测试：用合成模型覆盖 R/L、换相/编码器校正和齿槽标定，以及各失败路径。
 */

#include "motor/calibration.hpp"

#include <algorithm>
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
  settings.cogging_speed_turns_s = 0.2f;
  settings.cogging_start_speed_turns_s = 0.8f;
  settings.cogging_current_limit_a = 1.5f;
  settings.cogging_ramp_s = 0.1f;
  settings.cogging_coarse_s = 1.5f;
  settings.cogging_fine_s = 5.5f;
  settings.cogging_min_turns = 1.0f;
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
  auto invalid_cogging = Settings();
  invalid_cogging.cogging_speed_turns_s = 0.0f;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_speed") == 0,
        "cogging requires positive sweep speed");
  invalid_cogging = Settings();
  invalid_cogging.cogging_start_speed_turns_s =
      0.5f * invalid_cogging.cogging_speed_turns_s;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_speed") == 0,
        "cogging start speed cannot fall below end speed");
  invalid_cogging = Settings();
  invalid_cogging.cogging_current_limit_a =
      invalid_cogging.max_current_a + 0.1f;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_current") == 0,
        "cogging working current limit cannot exceed trip threshold");

  auto settings = Settings();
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
  auto invalid_cogging = Settings();
  invalid_cogging.cogging_speed_turns_s = 0.0f;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_speed") == 0,
        "cogging requires positive sweep speed");
  invalid_cogging = Settings();
  invalid_cogging.cogging_start_speed_turns_s =
      0.5f * invalid_cogging.cogging_speed_turns_s;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_speed") == 0,
        "cogging start speed cannot fall below end speed");
  invalid_cogging = Settings();
  invalid_cogging.cogging_current_limit_a =
      invalid_cogging.max_current_a + 0.1f;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_current") == 0,
        "cogging working current limit cannot exceed trip threshold");

  auto settings = Settings();
  settings.settle_s = 0.004f;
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
  auto invalid_cogging = Settings();
  invalid_cogging.cogging_speed_turns_s = 0.0f;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_speed") == 0,
        "cogging requires positive sweep speed");
  invalid_cogging = Settings();
  invalid_cogging.cogging_start_speed_turns_s =
      0.5f * invalid_cogging.cogging_speed_turns_s;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_speed") == 0,
        "cogging start speed cannot fall below end speed");
  invalid_cogging = Settings();
  invalid_cogging.cogging_current_limit_a =
      invalid_cogging.max_current_a + 0.1f;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_current") == 0,
        "cogging working current limit cannot exceed trip threshold");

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
  auto invalid_cogging = Settings();
  invalid_cogging.cogging_speed_turns_s = 0.0f;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_speed") == 0,
        "cogging requires positive sweep speed");
  invalid_cogging = Settings();
  invalid_cogging.cogging_start_speed_turns_s =
      0.5f * invalid_cogging.cogging_speed_turns_s;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_speed") == 0,
        "cogging start speed cannot fall below end speed");
  invalid_cogging = Settings();
  invalid_cogging.cogging_current_limit_a =
      invalid_cogging.max_current_a + 0.1f;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_current") == 0,
        "cogging working current limit cannot exceed trip threshold");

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
  auto invalid_cogging = Settings();
  invalid_cogging.cogging_speed_turns_s = 0.0f;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_speed") == 0,
        "cogging requires positive sweep speed");
  invalid_cogging = Settings();
  invalid_cogging.cogging_start_speed_turns_s =
      0.5f * invalid_cogging.cogging_speed_turns_s;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_speed") == 0,
        "cogging start speed cannot fall below end speed");
  invalid_cogging = Settings();
  invalid_cogging.cogging_current_limit_a =
      invalid_cogging.max_current_a + 0.1f;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_current") == 0,
        "cogging working current limit cannot exceed trip threshold");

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
  // 从大整圈坐标原点（0.998 圈）出发，验证空间迭代学习算法能跨零稳定收敛，
  // 并同时抵消多谐波齿槽、方向性库仑/粘滞摩擦、直流偏置负载及测速滞后。
  constexpr std::int64_t origin = std::int64_t{1} << 40;
  Calibration calibration;
  auto invalid_cogging = Settings();
  invalid_cogging.cogging_speed_turns_s = 0.0f;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_speed") == 0,
        "cogging requires positive sweep speed");
  invalid_cogging = Settings();
  invalid_cogging.cogging_start_speed_turns_s =
      0.5f * invalid_cogging.cogging_speed_turns_s;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_speed") == 0,
        "cogging start speed cannot fall below end speed");
  invalid_cogging = Settings();
  invalid_cogging.cogging_current_limit_a =
      invalid_cogging.max_current_a + 0.1f;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_current") == 0,
        "cogging working current limit cannot exceed trip threshold");

  auto settings = Settings();
  settings.settle_s = 0.05f;
  settings.cogging_speed_turns_s = 0.15f;
  settings.cogging_start_speed_turns_s = 0.75f;
  settings.cogging_current_limit_a = 1.2f;
  settings.cogging_ramp_s = 0.2f;
  settings.cogging_coarse_s = 3.5f;
  settings.cogging_fine_s = 13.5f;
  settings.cogging_min_turns = 1.0f;
  settings.timeout_s = 50.0f;
  Check(calibration.Start(CalibrationKind::kCogging, settings),
        "start cogging calibration");

  auto cogging_true = [](double turns) {
    return 0.08 * std::cos(kTwoPi * turns) +
           0.10 * std::sin(kTwoPi * 7.0 * turns) +
           0.05 * std::cos(kTwoPi * 14.0 * turns) +
           0.03 * std::cos(kTwoPi * 28.0 * turns);
  };

  constexpr double kKt = 0.04;
  constexpr double kInertia = 2.0e-5;
  constexpr double kVelKp = 0.08;  // N·m / (turn/s)，对应等效带宽约 100 Hz。
  constexpr float kFastDt =
      0.0005f;  // 2 kHz 快环、1 kHz 外环更新，覆盖多圈累计进度。
  double rotor_turns = 0.998;
  double rotor_vel = 0.0;
  double measured_vel = 0.0;
  float last_progress = 0.0f;
  bool saw_wrap = false;
  double outer_iq = 0.0;
  int outer_div = 0;

  auto input = Input(kFastDt);
  for (int i = 0;
       i < 120000 && calibration.state() == CalibrationState::kRunning; ++i) {
    const double whole = std::floor(rotor_turns);
    const double frac = rotor_turns - whole;
    input.position.whole_turns = origin + static_cast<std::int64_t>(whole);
    input.position.fractional_turns = static_cast<float>(frac);
    input.position.velocity_turns_s = static_cast<float>(measured_vel);
    const auto action = calibration.Step(input);
    Check(calibration.progress() >= last_progress, "cogging progress is monotonic");
    last_progress = calibration.progress();
    if (action.drive == CalibrationDrive::kPosition) {
      saw_wrap = saw_wrap || action.position_whole_turns != origin;
      ++outer_div;
      if (outer_div >= 2) {
        outer_div = 0;
        outer_iq =
            std::clamp(kVelKp * (action.velocity_turns_s - measured_vel) / kKt,
                       -static_cast<double>(settings.cogging_current_limit_a),
                       static_cast<double>(settings.cogging_current_limit_a));
        calibration.StepCoggingLearning(input.position.fractional_turns,
                                        input.position.velocity_turns_s,
                                        static_cast<float>(outer_iq), 0.001f);
      }
      const double iq_cmd =
          std::clamp(outer_iq + static_cast<double>(action.cogging_iq_a),
                     -static_cast<double>(settings.cogging_current_limit_a),
                     static_cast<double>(settings.cogging_current_limit_a));
      const double friction =
          0.07 * std::tanh(rotor_vel / 0.02) + 0.04 * rotor_vel;
      const double accel_turns_s2 =
          (iq_cmd - cogging_true(rotor_turns) - friction - 0.15) * kKt /
          (kInertia * kTwoPi);
      rotor_vel += accel_turns_s2 * kFastDt;
      rotor_turns += rotor_vel * kFastDt;
      // 注入等效于 200 Hz PLL 的一阶测速滞后。
      measured_vel +=
          (rotor_vel - measured_vel) * (kFastDt / (kFastDt + 0.0016));
      input.iq_a = static_cast<float>(iq_cmd);
      input.phase_a_a = input.iq_a;
      input.phase_b_a = -0.5f * input.iq_a;
    }
  }
  const auto* result = calibration.result();
  Check(result && saw_wrap, "cogging completes across a multi-turn boundary");
  Check(result->cogging_scale_a > 0.10f && result->cogging_scale_a < 0.30f,
        "cogging scale excludes DC load and directional friction");
  double mean = 0.0;
  double err_sq = 0.0;
  double sig_sq = 0.0;
  for (int index = 0; index < kCoggingTableSize; ++index) {
    const float fraction = static_cast<float>(index) / kCoggingTableSize;
    const double current = CoggingCurrent(result->cogging_table,
                                          result->cogging_scale_a, fraction);
    const double truth = cogging_true(fraction);
    const double diff = current - truth;
    mean += current / kCoggingTableSize;
    err_sq += diff * diff / kCoggingTableSize;
    sig_sq += truth * truth / kCoggingTableSize;
  }
  const double rms_error = std::sqrt(err_sq);
  const double rms_truth = std::sqrt(sig_sq);
  Near(mean, 0.0, 2e-5, "cogging table mean is removed");
  Check(rms_error < 0.015 && rms_error < 0.15 * rms_truth,
        "spatial ILC recovers multi-harmonic cogging waveform");
  Near(CoggingCurrent(result->cogging_table, result->cogging_scale_a,
                      1.0f - 0.5f / kCoggingTableSize),
       result->cogging_scale_a / 32767.0f *
           (result->cogging_table.front() + result->cogging_table.back()) *
           0.5f,
       1e-7, "cogging interpolates across encoder zero");

  // 堵转（实际行程不足 min_turns）必须以 kMotion 失败并输出 nullptr 结果。
  auto stall = Settings();
  stall.cogging_ramp_s = 0.01f;
  stall.settle_s = 0.01f;
  stall.cogging_coarse_s = 0.02f;
  stall.cogging_fine_s = 0.05f;
  stall.cogging_min_turns = 0.5f;
  stall.timeout_s = 2.0f;
  Check(calibration.Start(CalibrationKind::kCogging, stall),
        "start cogging stall test");
  auto stalled_input = Input(0.001f);
  for (int i = 0; i < 600 && calibration.state() == CalibrationState::kRunning;
       ++i) {
    calibration.Step(stalled_input);
  }
  Check(calibration.failure() == CalibrationFailure::kMotion &&
            !calibration.result(),
        "stalled cogging sweep fails with kMotion");

  // 验证堵转、反转与超调区间冻结学习：在无真实齿槽的电机上短暂硬卡滞时不得堆出虚拟刚度墙。
  auto stall_guard = Settings();
  stall_guard.settle_s = 0.01f;
  stall_guard.cogging_speed_turns_s = 0.2f;
  stall_guard.cogging_start_speed_turns_s = 0.2f;
  stall_guard.cogging_current_limit_a = 0.5f;
  stall_guard.cogging_ramp_s = 0.01f;
  stall_guard.cogging_coarse_s = 0.0f;
  stall_guard.cogging_fine_s = 6.0f;
  stall_guard.cogging_min_turns = 0.5f;
  stall_guard.timeout_s = 25.0f;
  Check(calibration.Start(CalibrationKind::kCogging, stall_guard),
        "start cogging stall-guard test");
  auto guard_in = Input(0.001f);
  double guard_turns = 0.1;
  bool reverse_seen = false;
  for (int i = 0;
       i < 30000 && calibration.state() == CalibrationState::kRunning; ++i) {
    const bool reverse = i > 7000;
    const float dir = reverse ? -1.0f : 1.0f;
    reverse_seen = reverse_seen || reverse;
    // 在正向与反向精调中期各注入 0.5 s 堵转和一次短暂反转回弹。
    const bool frozen = (i >= 1500 && i < 2000) || (i >= 9000 && i < 9500);
    const bool bounced = (i >= 2200 && i < 2250) || (i >= 9700 && i < 9750);
    const double vel = frozen ? 0.0 : (bounced ? -dir * 0.08 : dir * 0.2);
    guard_turns += vel * guard_in.dt_s;
    const double whole = std::floor(guard_turns);
    guard_in.position.whole_turns = static_cast<std::int64_t>(whole);
    guard_in.position.fractional_turns =
        static_cast<float>(guard_turns - whole);
    guard_in.position.velocity_turns_s = static_cast<float>(vel);
    const auto act = calibration.Step(guard_in);
    if (act.drive == CalibrationDrive::kPosition) {
      // 卡滞期间外环积分推满标定限幅，正常匀速转动时无额外外力（outer_iq =
      // 0）。
      const float outer_iq = (frozen || bounced) ? dir * 0.5f : 0.0f;
      calibration.StepCoggingLearning(guard_in.position.fractional_turns,
                                      guard_in.position.velocity_turns_s,
                                      outer_iq, guard_in.dt_s);
      Near(act.cogging_iq_a, 0.0f, 1e-6f,
           "frozen stall and bounce never build fake feedforward");
    }
  }
  const auto* guard_res = calibration.result();
  Check(reverse_seen && guard_res && guard_res->cogging_scale_a == 0.0f,
        "stall-gated ILC leaves table flat across frozen stalls and bounces");

  // 验证反向跨越 0.0f（触发 subnormal
  // 下溢对齐 1.0）后下一拍目标不产生整圈跳变。
  auto wrap_settings = Settings();
  wrap_settings.settle_s = 0.001f;
  wrap_settings.cogging_speed_turns_s = 0.001f;
  wrap_settings.cogging_start_speed_turns_s = 0.001f;
  wrap_settings.cogging_ramp_s = 0.001f;
  wrap_settings.cogging_coarse_s = 0.002f;
  wrap_settings.cogging_fine_s = 0.004f;
  wrap_settings.cogging_min_turns = 0.0001f;
  wrap_settings.timeout_s = 5.0f;
  Check(calibration.Start(CalibrationKind::kCogging, wrap_settings),
        "start zero-wrap check");
  auto wrap_in = Input(0.001f);
  wrap_in.position.whole_turns = 10;
  wrap_in.position.fractional_turns = 0.0f;
  double prev_target = 10.0;
  for (int i = 0; i < 600 && calibration.state() == CalibrationState::kRunning;
       ++i) {
    const auto act = calibration.Step(wrap_in);
    if (act.drive == CalibrationDrive::kPosition) {
      const double target = static_cast<double>(act.position_whole_turns) +
                            static_cast<double>(act.position_fractional_turns);
      Check(std::abs(target - prev_target) < 0.01,
            "cogging target never jumps by a whole turn on boundary wrap");
      prev_target = target;
      wrap_in.position.whole_turns = act.position_whole_turns;
      wrap_in.position.fractional_turns = act.position_fractional_turns;
    }
  }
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

void TestEncoderHarmonicFilter() {
  // 1) 7 极对电机：真实低阶磁偏心（H1/H2/H4，含接近实板的 4°
  // 二次项）叠加开环齿槽高阶扰动
  // （H8/H12/H14/H26/H28/H30），滤波后应只还原低阶磁非线性并大幅压低表内局部斜率。
  const auto true_low_order = [](double x) {
    return 0.0004 * std::sin(kTwoPi * x - 0.3) +
           0.0112 * std::cos(2.0 * kTwoPi * x + 0.5) +
           0.0003 * std::sin(4.0 * kTwoPi * x + 0.8);
  };
  const auto cogging_ripple = [](double x) {
    return 0.0008 * std::sin(8.0 * kTwoPi * x + 0.2) +
           0.0006 * std::cos(12.0 * kTwoPi * x - 0.4) +
           0.0007 * std::sin(14.0 * kTwoPi * x + 1.1) +
           0.0006 * std::cos(26.0 * kTwoPi * x + 0.6) +
           0.0005 * std::sin(28.0 * kTwoPi * x - 0.9) +
           0.0007 * std::cos(30.0 * kTwoPi * x + 0.3);
  };

  auto run_custom_sweep = [&](Calibration& calibration,
                              const CalibrationSettings& settings,
                              int direction, double raw_datum, auto error_fn,
                              float stop_progress = 1.0f,
                              SinCosFunction sincos = SoftwareSinCos) {
    auto input = Input(0.0005f);
    double last_angle = 0.0;
    double electrical_angle = 0.0;
    double hysteresis = 0.0;
    float last_progress = 0.0f;
    for (int i = 0;
         i < 12000 && calibration.state() == CalibrationState::kRunning &&
         last_progress < stop_progress;
         ++i) {
      const double target = electrical_angle / (kTwoPi * settings.pole_pairs) +
                            raw_datum + hysteresis;
      double directed_raw_turns = target;
      for (int iter = 0; iter < 5; ++iter) {
        directed_raw_turns = target - error_fn(directed_raw_turns);
      }
      constexpr auto counts = PositionEstimatorConfig::counts_per_turn;
      input.encoder_raw = static_cast<std::uint16_t>(std::lround(
                              direction * directed_raw_turns * counts)) &
                          (counts - 1);
      const auto action = calibration.Step(input, sincos);
      Check(calibration.progress() >= last_progress,
            "filtered sweep progress stays monotonic");
      last_progress = calibration.progress();
      if (action.drive == CalibrationDrive::kVoltage) {
        const double next_angle = std::atan2(action.beta_v, action.alpha_v);
        const double change = std::remainder(next_angle - last_angle, kTwoPi);
        electrical_angle += change;
        last_angle = next_angle;
        hysteresis =
            std::abs(change) < 1e-7 ? 0.0 : std::copysign(0.0006, change);
      }
    }
  };

  const auto combined_7pp = [&](double x) {
    return true_low_order(x) + cogging_ripple(x);
  };
  Calibration cal;
  const auto settings = Settings();
  constexpr double kDatum = 0.972;
  Check(cal.Start(CalibrationKind::kEncoderCorrection, settings),
        "start 7pp harmonic filter test");
  run_custom_sweep(cal, settings, -1, kDatum, combined_7pp);
  const auto* result = cal.result();
  Check(result && result->direction == -1,
        "7pp filtered encoder calibration completes");
  Near(std::remainder(result->electrical_offset_rad +
                          kDatum * kTwoPi * settings.pole_pairs,
                      kTwoPi),
       0.0, 0.002, "harmonic filter keeps electrical offset unchanged");

  double max_slope = 0.0;
  double table_mean = 0.0;
  for (int i = 0; i < PositionEstimatorConfig::correction_size; ++i) {
    const double x =
        static_cast<double>(i) / PositionEstimatorConfig::correction_size;
    const double decoded =
        result->encoder_table[i] * result->encoder_scale_turns / 127.0;
    Near(decoded, true_low_order(x), 1.5e-4,
         "7pp filter strips cogging ripples and preserves H1-H4");
    const int next = (i + 1) % PositionEstimatorConfig::correction_size;
    const double next_decoded =
        result->encoder_table[next] * result->encoder_scale_turns / 127.0;
    max_slope =
        std::max(max_slope, std::abs((next_decoded - decoded) *
                                     PositionEstimatorConfig::correction_size));
    table_mean += decoded;
  }
  Check(max_slope < 0.22,
        "filtered encoder table keeps local slope bounded below high-order "
        "spikes");
  Near(table_mean / PositionEstimatorConfig::correction_size, 0.0, 5e-6,
       "filtered encoder table keeps zero DC mean");

  PositionEstimator estimator;
  PositionEstimatorConfig pos_cfg;
  pos_cfg.tick_hz = 1000000;
  pos_cfg.direction = result->direction;
  pos_cfg.pole_pairs = settings.pole_pairs;
  pos_cfg.electrical_offset_rad = result->electrical_offset_rad;
  pos_cfg.correction_scale_turns = result->encoder_scale_turns;
  pos_cfg.correction_table = result->encoder_table;
  Check(estimator.configure(pos_cfg),
        "estimator accepts harmonic-filtered encoder table");
  for (std::uint32_t raw : {0u, 2008u, 8192u, 16381u}) {
    estimator.invalidate();
    Check(estimator.update(static_cast<std::uint16_t>(raw), 10, true),
          "estimator updates with filtered encoder table");
    const double directed =
        -static_cast<double>(raw) / PositionEstimatorConfig::counts_per_turn;
    const double expected = kTwoPi * settings.pole_pairs *
                            (directed + true_low_order(directed) - kDatum);
    Near(std::remainder(estimator.predict(10, 10).current_rad - expected,
                        kTwoPi),
         0.0, 0.008,
         "estimator predicts true electrical angle after high-order filtering");
  }

  // 2) 低极对数电机（pole_pairs = 4）：自适应上限收缩到 H1–H2，剔除 4
  // 极对阶次干扰。
  const auto low_order_2 = [](double x) {
    return 0.0005 * std::sin(kTwoPi * x + 0.4) +
           0.0060 * std::cos(2.0 * kTwoPi * x - 0.2);
  };
  const auto pp4_disturbance = [&](double x) {
    return low_order_2(x) + 0.0012 * std::sin(4.0 * kTwoPi * x + 0.7);
  };
  auto pp4_settings = settings;
  pp4_settings.pole_pairs = 4;
  pp4_settings.sweep_electrical_turns_s = 4.0f;
  Calibration pp4_cal;
  Check(pp4_cal.Start(CalibrationKind::kEncoderCorrection, pp4_settings),
        "start 4pp adaptive harmonic cap test");
  run_custom_sweep(pp4_cal, pp4_settings, 1, 0.35, pp4_disturbance);
  const auto* pp4_result = pp4_cal.result();
  Check(pp4_result && pp4_result->direction == 1,
        "4pp encoder calibration completes");
  for (int i = 0; i < PositionEstimatorConfig::correction_size; ++i) {
    const double x =
        static_cast<double>(i) / PositionEstimatorConfig::correction_size;
    const double decoded =
        pp4_result->encoder_table[i] * pp4_result->encoder_scale_turns / 127.0;
    Near(decoded, low_order_2(x), 1.5e-4,
         "4pp cap preserves H1-H2 while rejecting 4th-order pole disturbance");
  }

  // 3) 谐波投影/重构阶段收到非有限 sincos
  // 回调应关输出失败；中途取消后重跑应完全确定性。
  Calibration fail_cal;
  Check(fail_cal.Start(CalibrationKind::kEncoderCorrection, settings),
        "start harmonic sincos failure test");
  run_custom_sweep(fail_cal, settings, 1, kDatum, combined_7pp, 0.91f);
  Check(fail_cal.state() == CalibrationState::kRunning &&
            fail_cal.progress() >= 0.91f,
        "paused inside harmonic filtering stage");
  const auto nan_sincos = [](float) -> ServoSinCos { return {NAN, 1.0f}; };
  Check(fail_cal.Step(Input(0.0005f), nan_sincos).drive ==
                CalibrationDrive::kOff &&
            fail_cal.failure() == CalibrationFailure::kInvalidSample &&
            !fail_cal.result(),
        "non-finite sincos during harmonic stage fails with outputs off");

  Calibration cancel_cal;
  Check(cancel_cal.Start(CalibrationKind::kEncoderCorrection, settings),
        "start harmonic stage cancel test");
  run_custom_sweep(cancel_cal, settings, 1, kDatum, combined_7pp, 0.925f);
  cancel_cal.Cancel();
  Check(cancel_cal.failure() == CalibrationFailure::kCancelled &&
            !cancel_cal.result(),
        "cancelling during harmonic stage publishes no result");
  Check(cancel_cal.Start(CalibrationKind::kEncoderCorrection, settings),
        "restart after harmonic stage cancel");
  run_custom_sweep(cancel_cal, settings, 1, kDatum, combined_7pp);
  Calibration fresh_cal;
  Check(fresh_cal.Start(CalibrationKind::kEncoderCorrection, settings),
        "start fresh encoder calibration for determinism check");
  run_custom_sweep(fresh_cal, settings, 1, kDatum, combined_7pp);
  const auto* reused = cancel_cal.result();
  const auto* fresh = fresh_cal.result();
  Check(reused && fresh &&
            reused->electrical_offset_rad == fresh->electrical_offset_rad &&
            reused->encoder_scale_turns == fresh->encoder_scale_turns &&
            reused->encoder_table == fresh->encoder_table,
        "rerun after harmonic stage cancel matches fresh instance identically");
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
            calibration.failure() == CalibrationFailure::kInvalidSample,
        "invalid sensor cancels drive");

  auto invalid_cogging = Settings();
  invalid_cogging.cogging_speed_turns_s = 0.0f;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_speed") == 0,
        "cogging requires positive sweep speed");
  invalid_cogging = Settings();
  invalid_cogging.cogging_start_speed_turns_s =
      0.5f * invalid_cogging.cogging_speed_turns_s;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_speed") == 0,
        "cogging start speed cannot fall below end speed");
  invalid_cogging = Settings();
  invalid_cogging.cogging_current_limit_a =
      invalid_cogging.max_current_a + 0.1f;
  Check(std::strcmp(Calibration::SettingsBlocker(CalibrationKind::kCogging,
                                                 invalid_cogging),
                    "calibration_current") == 0,
        "cogging working current limit cannot exceed trip threshold");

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

void TestEncoderRefine() {
  // 1) 参数门限检查：PLL 带宽为零、速度低于 4 t/s、重复次数不足应拒绝启动。
  Calibration cal;
  auto bad = Settings();
  bad.pll_filter_hz = 0.0f;
  bad.refine_speed_turns_s = 12.0f;
  Check(std::strcmp(
            Calibration::SettingsBlocker(CalibrationKind::kEncoderRefine, bad),
            "pll_filter_hz") == 0,
        "encoder_refine requires positive pll_filter_hz");
  bad = Settings();
  bad.pll_filter_hz = 600.0f;
  bad.refine_speed_turns_s = 3.5f;
  Check(std::strcmp(
            Calibration::SettingsBlocker(CalibrationKind::kEncoderRefine, bad),
            "calibration_speed") == 0,
        "encoder_refine requires >= 4 turn/s coast launch speed");
  bad = Settings();
  bad.pll_filter_hz = 600.0f;
  bad.refine_speed_turns_s = 12.0f;
  bad.refine_repeats = 1;
  Check(std::strcmp(
            Calibration::SettingsBlocker(CalibrationKind::kEncoderRefine, bad),
            "calibration_timing") == 0,
        "encoder_refine requires at least 2 repeats per direction");

  // 2) 刚体动力学闭环+自由滑行仿真：初始表仅含 2×（3.1°），真实传感器含额外
  //    6×/8×/10×/16× 高阶误差，同时电机含 12×/14× 强齿槽力矩。
  auto settings = Settings();
  settings.pll_filter_hz = 600.0f;
  settings.refine_speed_turns_s = 12.0f;
  settings.refine_ramp_s = 0.15f;
  settings.refine_hold_s = 0.10f;
  settings.refine_max_coast_s = 1.5f;
  settings.refine_repeats = 3;
  settings.cogging_current_limit_a = 1.2f;
  settings.max_current_a = 1.5f;
  settings.timeout_s = 30.0f;

  constexpr double kDt = 1.0 / 20000.0;
  constexpr double kJ = 3.7e-6;
  constexpr double kKt = 0.0351;
  constexpr double kCoulombNm = 0.00085;
  constexpr double kViscousNmSPerRad = 1.2e-5;
  constexpr double kTwoXTurns = 3.1 / 360.0;
  constexpr double kErr6Turns = 0.12 / 360.0;
  constexpr double kErr8Turns = 0.30 / 360.0;
  constexpr double kErr10Turns = 0.07 / 360.0;
  constexpr double kErr16Turns = 0.04 / 360.0;

  // 构造仅含 2× 的初始编码器校正表（与真实 2× 等幅反号）。
  std::array<std::int8_t, PositionEstimatorConfig::correction_size> init_tbl{};
  const float init_scale = static_cast<float>(kTwoXTurns);
  for (int i = 0; i < PositionEstimatorConfig::correction_size; ++i) {
    const double th =
        static_cast<double>(i) / PositionEstimatorConfig::correction_size;
    const double val = -kTwoXTurns * std::cos(2.0 * kTwoPi * th);
    init_tbl[i] =
        static_cast<std::int8_t>(std::round(val / init_scale * 127.0));
  }

  auto high_order_err = [](double th) {
    return kErr6Turns * std::cos(6.0 * kTwoPi * th + 0.8) +
           kErr8Turns * std::cos(8.0 * kTwoPi * th - 1.2) +
           kErr10Turns * std::cos(10.0 * kTwoPi * th + 2.1) +
           kErr16Turns * std::cos(16.0 * kTwoPi * th - 0.5);
  };
  auto sensor_raw_from_true = [&](double th_true) -> std::uint16_t {
    // 传感器读数含 2×（已由初始表抵消）以及未补偿的 6×/8×/10×/16×。
    double meas = th_true + kTwoXTurns * std::cos(2.0 * kTwoPi * th_true) +
                  high_order_err(th_true);
    meas -= std::floor(meas);
    return static_cast<std::uint16_t>(
               std::llround(meas * PositionEstimatorConfig::counts_per_turn)) &
           (PositionEstimatorConfig::counts_per_turn - 1U);
  };

  PositionEstimator estimator;
  PositionEstimatorConfig est_cfg;
  est_cfg.tick_hz = 1000000;
  est_cfg.pll_filter_hz = settings.pll_filter_hz;
  est_cfg.direction = 1;
  est_cfg.pole_pairs = 7;
  est_cfg.correction_scale_turns = init_scale;
  est_cfg.correction_table = init_tbl;
  Check(estimator.configure(est_cfg), "configure refine estimator");

  Check(cal.Start(CalibrationKind::kEncoderRefine, settings, init_tbl.data(),
                  init_scale),
        "start encoder refine calibration");

  double theta_true = 0.0;
  double omega_turns_s = 0.0;
  std::uint32_t tick = 0;
  bool saw_coast_off = false;
  bool saw_reenable = false;
  bool was_off_after_ramp = false;
  bool seen_pos = false;
  for (int i = 0; i < 400000 && cal.state() == CalibrationState::kRunning;
       ++i) {
    tick += 50;
    const auto raw = sensor_raw_from_true(theta_true);
    Check(estimator.update(raw, tick, true), "refine estimator update");
    auto input = Input(static_cast<float>(kDt));
    input.encoder_raw = raw;
    input.position = estimator.estimate();
    const auto action = cal.Step(input);
    double iq_a = 0.0;
    if (action.drive == CalibrationDrive::kPosition) {
      if (was_off_after_ramp) {
        saw_reenable = true;
      }
      seen_pos = true;
      const double v_err = action.velocity_turns_s - omega_turns_s;
      iq_a = std::clamp(0.4 * v_err, -1.2, 1.2);
    } else if (seen_pos) {
      saw_coast_off = true;
      was_off_after_ramp = true;
    }
    const double th_wrap = theta_true - std::floor(theta_true);
    // 与实板同量级的 12×/14× 齿槽力矩（~4 mA
    // 等效），验证自由滑行不会将其吸入编码器表。
    const double t_cog = kKt * 0.004 *
                         (std::sin(12.0 * kTwoPi * th_wrap + 0.3) +
                          std::sin(14.0 * kTwoPi * th_wrap - 0.7));
    const double sgn =
        omega_turns_s > 0.02 ? 1.0 : (omega_turns_s < -0.02 ? -1.0 : 0.0);
    const double t_fric =
        sgn * kCoulombNm + kViscousNmSPerRad * (kTwoPi * omega_turns_s);
    const double acc_turns_s2 = (kKt * iq_a + t_cog - t_fric) / (kJ * kTwoPi);
    omega_turns_s += acc_turns_s2 * kDt;
    if (action.drive == CalibrationDrive::kOff &&
        std::abs(omega_turns_s) < 0.03) {
      omega_turns_s = 0.0;
    }
    theta_true += omega_turns_s * kDt;
  }

  const auto* result = cal.result();
  Check(result != nullptr && cal.state() == CalibrationState::kComplete,
        "encoder refine completes");
  Check(saw_coast_off && saw_reenable,
        "encoder refine transitions through coast-off and re-enable");
  Near(cal.progress(), 1.0, 1e-6, "encoder refine progress reaches 1.0");

  // 计算新增修正量 delta(i) = new_table(i) - init_table(i) 在 θ_corr
  // 坐标的谐波。
  constexpr int kN = PositionEstimatorConfig::correction_size;
  double max_err_6_8_10_16 = 0.0;
  auto eval_delta_harm = [&](int order, double& amp_deg, double& ph_rad) {
    double re = 0.0;
    double im = 0.0;
    for (int i = 0; i < kN; ++i) {
      const double init_v = init_tbl[i] * (init_scale / 127.0);
      const double new_v =
          result->encoder_table[i] * (result->encoder_scale_turns / 127.0);
      const double th_c = static_cast<double>(i) / kN + init_v;
      const double d = new_v - init_v;
      re += d * std::cos(order * kTwoPi * th_c);
      im += d * std::sin(order * kTwoPi * th_c);
    }
    re *= 2.0 / kN;
    im *= 2.0 / kN;
    amp_deg = std::hypot(re, im) * 360.0;
    ph_rad = std::atan2(im, re);
  };
  double a6 = 0, p6 = 0, a8 = 0, p8 = 0, a10 = 0, p10 = 0, a12 = 0, p12 = 0,
         a14 = 0, p14 = 0, a16 = 0, p16 = 0, a2 = 0, p2 = 0;
  eval_delta_harm(2, a2, p2);
  eval_delta_harm(6, a6, p6);
  eval_delta_harm(8, a8, p8);
  eval_delta_harm(10, a10, p10);
  eval_delta_harm(12, a12, p12);
  eval_delta_harm(14, a14, p14);
  eval_delta_harm(16, a16, p16);
  auto vec_err_deg = [](double a_got, double p_got, double a_exp_neg,
                        double p_exp) {
    const double gr = a_got * std::cos(p_got);
    const double gi = a_got * std::sin(p_got);
    const double er = -a_exp_neg * std::cos(p_exp);
    const double ei = -a_exp_neg * std::sin(p_exp);
    return std::hypot(gr - er, gi - ei);
  };
  max_err_6_8_10_16 = std::max({
      vec_err_deg(a6, p6, 0.12, -0.8),
      vec_err_deg(a8, p8, 0.30, 1.2),
      vec_err_deg(a10, p10, 0.07, -2.1),
      vec_err_deg(a16, p16, 0.04, 0.5),
  });
  Check(a2 < 0.03, "encoder refine preserves initial 2x table");
  if (!(max_err_6_8_10_16 < 0.03)) {
    std::fprintf(stderr,
                 "refine got: 2x=%.4f@%.2f 6x=%.4f@%.2f 8x=%.4f@%.2f "
                 "10x=%.4f@%.2f 12x=%.4f 14x=%.4f 16x=%.4f@%.2f (max=%.4f)\n",
                 a2, p2, a6, p6, a8, p8, a10, p10, a12, a14, a16, p16,
                 max_err_6_8_10_16);
  }
  Check(max_err_6_8_10_16 < 0.03,
        "encoder refine cancels 6x/8x/10x/16x within 0.03 deg");
  Check(a12 < 0.03 && a14 < 0.03,
        "encoder refine rejects 12x/14x cogging torque disturbances");

  // 验证严格单调性（含跨零）。
  const double step_scale = result->encoder_scale_turns / 127.0;
  for (int i = 0; i < kN; ++i) {
    const int prev = (i + kN - 1) % kN;
    Check(1.0 / kN + step_scale * (result->encoder_table[i] -
                                   result->encoder_table[prev]) >
              0.0,
          "refined encoder table remains strictly monotonic");
  }

  // 3) 滑行阶段转速不足应以 kInsufficientResponse 失败。
  Calibration stall_cal;
  Check(stall_cal.Start(CalibrationKind::kEncoderRefine, settings,
                        init_tbl.data(), init_scale),
        "start encoder refine immediate-stop coast test");
  bool entered_coast = false;
  for (int i = 0; i < 400000 && stall_cal.state() == CalibrationState::kRunning;
       ++i) {
    auto input = Input(static_cast<float>(kDt));
    input.position.valid = true;
    input.position.fractional_turns = 0.0f;
    // 在 kRefineRamp/kRefineHold 给足起跳转速，一旦进入 kOff 滑行立即归零。
    input.position.velocity_turns_s =
        entered_coast ? 0.0f : (stall_cal.progress() >= 0.45f ? -12.0f : 12.0f);
    const auto action = stall_cal.Step(input);
    if (action.drive == CalibrationDrive::kOff &&
        stall_cal.progress() > 0.05f) {
      entered_coast = true;
    } else if (action.drive == CalibrationDrive::kPosition) {
      entered_coast = false;
    }
  }
  Check(stall_cal.state() == CalibrationState::kFailed &&
            stall_cal.failure() == CalibrationFailure::kInsufficientResponse &&
            !stall_cal.result(),
        "encoder refine rejects coasts with insufficient samples");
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
  TestEncoderHarmonicFilter();
  TestEncoderRefine();
  TestCogging();
  TestPreparedCogging();
  TestFailures();
}
