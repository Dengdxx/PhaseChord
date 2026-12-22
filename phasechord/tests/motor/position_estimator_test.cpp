/** @file position_estimator_test.cpp
 *  @brief 位置估计测试：覆盖计数回绕/方向、多圈累积、校正表插值、无效样本、moteus PLL 与双时刻预测。
 */

#include "motor/position_estimator.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {

constexpr double two_pi = 6.28318530717958647692;
constexpr std::uint16_t counts = phasechord::PositionEstimatorConfig::counts_per_turn;

void check(bool result, const char* description) {
    if (!result) {
        std::fprintf(stderr, "%s\n", description);
        std::exit(EXIT_FAILURE);
    }
}

void near(double actual, double expected, double tolerance, const char* description) {
    if (!(std::abs(actual - expected) <= tolerance)) {
        std::fprintf(stderr, "%s (expected %.9f, got %.9f)\n", description, expected, actual);
        std::exit(EXIT_FAILURE);
    }
}

phasechord::PositionEstimatorConfig config_without_pll() {
    phasechord::PositionEstimatorConfig config;
    config.tick_hz = 1000000;
    config.pll_filter_hz = 0.0f;
    return config;
}

void check_position(const phasechord::PositionEstimator& estimator, std::int64_t whole_turns,
                    double fractional_counts) {
    const auto& estimate = estimator.estimate();
    check(estimate.valid && estimate.whole_turns == whole_turns, "mechanical turn count");
    near(estimate.fractional_turns, fractional_counts / counts, 1e-7, "mechanical fractional turn");
}

void test_wrap_and_direction() {
    phasechord::PositionEstimator estimator;
    auto config = config_without_pll();
    check(estimator.configure(config), "configure positive encoder direction");
    check(estimator.update(counts - 1, 1, true), "position before forward wrap");
    check_position(estimator, 0, counts - 1);
    check(estimator.update(2, 2, true), "position after forward wrap");
    check_position(estimator, 1, 2);
    check(estimator.update(counts - 2, 3, true), "reverse across wrap");
    check_position(estimator, 0, counts - 2);

    config.direction = -1;
    check(estimator.configure(config), "configure negative encoder direction");
    // 反向配置把同一原始计数解释为反向机械坐标。
    check(estimator.update(counts - 1, 1, true), "negative direction before wrap");
    check_position(estimator, 0, 1);
    check(estimator.update(2, 2, true), "negative direction after wrap");
    check_position(estimator, -1, counts - 2);
    check(estimator.update(counts - 2, 3, true), "negative direction reverses across wrap");
    check_position(estimator, 0, 2);
}

void test_multi_turn_precision() {
    phasechord::PositionEstimator estimator;
    check(estimator.configure(config_without_pll()), "configure multi-turn encoder");
    // 每圈采四个等分点，连续 8192 圈后应无累积误差。
    for (std::uint32_t sample = 0; sample <= 8192 * 4; ++sample) {
        const auto raw = static_cast<std::uint16_t>((sample % 4) * (counts / 4));
        check(estimator.update(raw, sample, true), "accumulate mechanical turns");
    }
    check(estimator.update(1, 8192 * 4 + 1, true), "one count after 8192 turns");
    check_position(estimator, 8192, 1);
}

void test_correction_wrap() {
    phasechord::PositionEstimator estimator;
    auto config = config_without_pll();
    config.correction_scale_turns = 32767.0f / (8.0f * counts);
    config.correction_table.back() = -256;
    config.correction_table[0] = 256;
    config.correction_table[1] = 512;
    check(estimator.configure(config), "configure periodic correction");
    // 校正表按有向坐标周期插值，表尾与表首之间跨越编码器零位。
    check(estimator.update(counts - 64, 1, true), "last correction point");
    check_position(estimator, 0, counts - 96);
    check(estimator.update(counts - 1, 2, true), "interpolate last and first correction points");
    check_position(estimator, 1, 30);
    check(estimator.update(0, 3, true), "first correction point");
    check_position(estimator, 1, 32);
    check(estimator.update(1, 4, true), "interpolate first and second correction points");
    check_position(estimator, 1, 33.5);
}

void test_invalid_input() {
    phasechord::PositionEstimator estimator;
    check(!estimator.update(50, 1, true), "tick clock must be configured");
    auto config = config_without_pll();
    // 方向只接受 +1 或 -1。
    config.direction = 0;
    check(!estimator.configure(config), "direction must be +1 or -1");
    config.direction = 1;
    check(estimator.configure(config), "configure without electrical parameters");
    check(estimator.update(50, 1, true), "unknown pole count permits mechanical estimate");
    check(!estimator.predict(1, 2).valid, "unknown pole count keeps electrical angles invalid");

    config.pole_pairs = 3;
    check(estimator.configure(config), "configure electrical parameters");
    check(estimator.update(50, 1, true), "start sample stream");
    check(estimator.predict(1, 2).valid, "electrical predictions available");
    check(!estimator.update(50, 2, false), "reject invalid sensor status");
    check(!estimator.estimate().valid && !estimator.predict(2, 3).valid, "invalidate both outputs");
    check(!estimator.update(counts, 3, true), "reject out-of-range MT6816 sample");
    check(estimator.update(0, 4, true), "reacquire after invalid sample");
    check_position(estimator, 0, 0);
    // 半圈位移无法判定方向，按无效样本丢弃。
    check(!estimator.update(counts / 2, 5, true), "reject ambiguous half-turn movement");
    check(estimator.update(123, 6, true), "reacquire after ambiguous motion");
    // 采样时间必须严格递增；重复或倒退的样本被丢弃后重新捕获。
    check(!estimator.update(123, 6, true), "reject duplicate sample time");
    check(estimator.update(123, 7, true), "reacquire after duplicate sample time");
    check(!estimator.update(123, 6, true), "reject backward sample time");
    check(estimator.update(123, 8, true), "reacquire after backward sample time");
    check(!estimator.predict(8, 0x80000008u).valid, "reject ambiguous half-range prediction time");
    estimator.invalidate();
    check(!estimator.predict(8, 9).valid, "manual invalidation clears predictions");

    config.pll_filter_hz = 400.0f;
    check(estimator.configure(config), "configure PLL before a long sample gap");
    // PLL 无法解释过长的采样间隔，必须使估计失效。
    check(estimator.update(123, 10, true), "start PLL before a long gap");
    check(!estimator.update(124, 1010, true), "invalidate a sample interval too large for the PLL");
}

void test_moteus_pll_and_prediction() {
    phasechord::PositionEstimator estimator;
    auto config = config_without_pll();
    config.pll_filter_hz = 400.0f;
    config.pole_pairs = 5;
    config.electrical_offset_rad = -0.35f;
    check(estimator.configure(config), "configure numerical PLL comparison");

    constexpr std::uint32_t step_ticks = 50;
    constexpr double dt = step_ticks / 1e6;
    constexpr std::uint16_t samples[] = {16360, 16365, 16380, 7, 15, 19, 13, 11, 16381, 16362, 16362};
    // 从 TIM2 回绕前开始，样本时间跨过 0xffffffff。
    std::uint32_t tick = 0xffffffb8u;
    check(estimator.update(samples[0], tick, true), "initialize moteus PLL comparison");

    // 在编码器计数域复现 moteus 的恒周期递推；先记录当前滤波位置再推进到下一时刻，使两边共享同一 tick。
    double filtered_counts = samples[0];
    double integral = 0.0;
    const double w_n = (400.0 / 2.48) * two_pi;
    for (unsigned i = 1; i < sizeof(samples) / sizeof(samples[0]); ++i) {
        const double error = std::remainder(samples[i] - filtered_counts, counts);
        integral += dt * w_n * w_n * error;
        const double limit = counts / (8.0 * dt);
        const double instantaneous = std::clamp(integral + 2.0 * w_n * error, -limit, limit);
        integral = std::clamp(integral, -limit, limit);

        tick += step_ticks;
        check(estimator.update(samples[i], tick, true), "PLL accepts sample across TIM2 rollover");
        const auto& estimate = estimator.estimate();
        check(estimate.angle_tick == tick, "estimate is anchored to the encoder sample tick");
        near(estimate.whole_turns + static_cast<double>(estimate.fractional_turns),
             filtered_counts / counts, 3e-7, "moteus PLL position");
        near(estimate.velocity_turns_s, integral / counts, 3e-5, "moteus PLL integrator velocity");

        // 双预测分别给出当前采样时刻和 PWM 中点的电角度。
        const auto angles = estimator.predict(tick - 40, tick + 80);
        check(angles.valid, "dual prediction across TIM2 rollover");
        const double phase = two_pi * config.pole_pairs * filtered_counts / counts + config.electrical_offset_rad;
        const double speed = two_pi * config.pole_pairs * instantaneous / counts;
        near(std::remainder(angles.current_rad - (phase - speed * 40e-6), two_pi),
             0.0, 2e-5, "ODrive current sample angle");
        near(std::remainder(angles.pwm_rad - (phase + speed * 80e-6), two_pi),
             0.0, 2e-5, "ODrive PWM midpoint angle");
        near(angles.velocity_rad_s, speed, 0.02, "moteus instantaneous electrical velocity");
        // 前一拍完成的帧携带原采样时间。本拍电流和 PWM 都晚于该观测。
        constexpr std::uint32_t encoder_age_ticks = 3 * step_ticks / 5;
        const auto delayed = estimator.predict(tick + encoder_age_ticks,
                                               tick + encoder_age_ticks + 75);
        check(delayed.valid,
              "previous-cycle frame supports dual forward prediction");
        near(std::remainder(delayed.current_rad -
                                (phase + speed * (encoder_age_ticks * 1e-6)),
                            two_pi),
             0.0, 2e-5,
             "delayed sample angle advances from the encoder timestamp");
        near(std::remainder(
                 delayed.pwm_rad -
                     (phase + speed * ((encoder_age_ticks + 75) * 1e-6)),
                 two_pi),
             0.0, 2e-5, "delayed PWM angle advances to a different timestamp");
        check(angles.current_rad >= 0.0f && angles.current_rad < two_pi &&
              angles.pwm_rad >= 0.0f && angles.pwm_rad < two_pi, "wrapped electrical phase range");
        filtered_counts += dt * instantaneous;
    }
}

void test_base_phase_matches_floor() {
  constexpr float two_pi_f = static_cast<float>(two_pi);
  constexpr std::uint16_t pole_counts[] = {1, 7, 65535};
  constexpr std::uint16_t raw_counts[] = {0, 1, 8191, counts - 1};
  const float just_below_turn = std::nextafter(two_pi_f, 0.0f);
  const float just_above_turn = std::nextafter(two_pi_f, 2.0f * two_pi_f);
  const float offsets[] = {0.0f,
                           -0.0f,
                           0.35f,
                           -0.35f,
                           -1e-8f,
                           just_below_turn,
                           -just_below_turn,
                           just_above_turn,
                           -just_above_turn};
  constexpr std::uint32_t tick = 0xfffffff0u;
  for (const auto poles : pole_counts) {
    for (const auto direction : {-1, 1}) {
      for (const auto offset : offsets) {
        auto config = config_without_pll();
        config.pole_pairs = poles;
        config.direction = static_cast<std::int8_t>(direction);
        config.electrical_offset_rad = offset;
        const float offset_turns = std::fmod(offset, two_pi_f) / two_pi_f;
        for (const auto raw : raw_counts) {
          phasechord::PositionEstimator estimator;
          check(
              estimator.configure(config) && estimator.update(raw, tick, true),
              "configure bounded base phase and initialize raw angle");
          // 用原先的 floor 归一化口径保留 float32 整圈边界的舍入行为。
          const float base =
              estimator.estimate().fractional_turns * poles + offset_turns;
          const float fraction = base - std::floor(base);
          const float expected = two_pi_f * (fraction < 1.0f ? fraction : 0.0f);
          const auto angles = estimator.predict(tick, tick);
          check(angles.valid && angles.current_rad == expected &&
                    angles.pwm_rad == expected,
                "both electrical phases match the floor reference at the "
                "sample tick");
          check(!std::signbit(angles.current_rad) &&
                    !std::signbit(angles.pwm_rad),
                "electrical phases normalize negative zero");
        }
      }
    }
  }
}

void test_pll_velocity_limit() {
    phasechord::PositionEstimator estimator;
    auto config = config_without_pll();
    config.pll_filter_hz = 1800.0f;
    config.pole_pairs = 1;
    check(estimator.configure(config), "configure high-bandwidth PLL");
    check(estimator.update(0, 0, true), "initialize velocity limit comparison");
    // 0.1 ms 内变化 8000 计数，用于检验 moteus 的传播速率上限。
    check(estimator.update(8000, 100, true), "large valid phase step");
    near(estimator.predict(0, 200).velocity_rad_s, two_pi * 0.125 / 0.0001,
         0.002, "moteus propagation rate bound");
}

}  // namespace

void test_all_directed_raw_counts() {
  for (const auto direction : {-1, 1}) {
    phasechord::PositionEstimator estimator;
    auto config = config_without_pll();
    config.direction = static_cast<std::int8_t>(direction);
    check(estimator.configure(config), "configure exhaustive raw direction");
    for (std::uint32_t raw = 0; raw < counts; ++raw) {
      estimator.invalidate();
      check(estimator.update(static_cast<std::uint16_t>(raw), raw + 1, true),
            "all 14-bit raw samples remain accepted");
      const float directed =
          static_cast<float>(static_cast<int>(raw) * direction) / counts;
      const float expected = directed - std::floor(directed);
      check(estimator.estimate().fractional_turns == expected &&
                !std::signbit(estimator.estimate().fractional_turns),
            "integer raw wrap matches normalized directed observation");
    }
  }
}

int main() {
  test_all_directed_raw_counts();
  test_wrap_and_direction();
  test_multi_turn_precision();
  test_correction_wrap();
  test_invalid_input();
  test_moteus_pll_and_prediction();
  test_base_phase_matches_floor();
  test_pll_velocity_limit();
}
