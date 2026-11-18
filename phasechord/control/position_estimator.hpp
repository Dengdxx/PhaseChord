#pragma once

#include <array>
#include <cstdint>

namespace phasechord {

struct PositionEstimatorConfig {
    static constexpr std::uint16_t counts_per_turn = 16384;
    static constexpr std::uint16_t correction_size = 256;

    std::uint32_t tick_hz = 0;
    float pll_filter_hz = 400.0f;  // Zero follows each measurement with zero velocity.
    std::int8_t direction = 1;
    std::uint16_t pole_pairs = 0;
    float electrical_offset_rad = 0.0f;

    // Entries are sampled at i / correction_size in the directed sensor coordinate.
    // Corrections are added in turns after scaling each entry by correction_scale_turns / 127.
    std::array<std::int8_t, correction_size> correction_table{};
    float correction_scale_turns = 0.0f;
};

struct PositionEstimate {
    bool valid = false;
    std::int64_t whole_turns = 0;
    float fractional_turns = 0.0f;  // [0, 1), even for negative positions.
    float velocity_turns_s = 0.0f;
    std::uint32_t angle_tick = 0;
};

struct ElectricalAngles {
    bool valid = false;
    float current_rad = 0.0f;
    float pwm_rad = 0.0f;
    float velocity_rad_s = 0.0f;
};

class PositionEstimator {
public:
    bool configure(const PositionEstimatorConfig& config);
    // The first good sample after invalidation establishes a new multi-turn origin.
    void invalidate();
    bool update(std::uint16_t raw_count, std::uint32_t angle_tick, bool sample_valid);
    const PositionEstimate& estimate() const { return estimate_; }

    // Both predictions are relative to the last accepted encoder measurement.
    // Request only the sample and PWM times of the current control cycle.
    ElectricalAngles predict(std::uint32_t current_tick, std::uint32_t pwm_tick) const;

private:
    PositionEstimatorConfig config_{};
    PositionEstimate estimate_{};
    bool configured_ = false;
    float seconds_per_tick_ = 0.0f;
    float pll_kp_ = 0.0f;
    float pll_ki_ = 0.0f;
    float correction_per_entry_turns_ = 0.0f;
    float electrical_offset_turns_ = 0.0f;
    std::int64_t measured_whole_turns_ = 0;
    float measured_fractional_turns_ = 0.0f;
    float propagation_velocity_turns_s_ = 0.0f;
};

}  // namespace phasechord
