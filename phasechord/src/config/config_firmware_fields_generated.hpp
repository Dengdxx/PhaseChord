/** @file config_firmware_fields_generated.hpp
 *  @brief 由 tools/generate_config_tables.py 自动生成，请勿手工修改。
 */

#pragma once

namespace phasechord::config_schema {

static_assert(5929 == G431_PWM_MAX_DEADTIME_NS,
              "config_schema deadtime_ns max mismatch");
static_assert(500 == G431_PWM_MIN_MARGIN_NS,
              "config_schema deadline_margin_ns min mismatch");

inline constexpr FirmwareField kFields[kFieldCount] = {
    {
        "pwm_hz",
        20000.0f,
        40000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, pwm_hz)),
        FieldKind::kRate,
    },
    {
        "deadtime_ns",
        1.0f,
        5929.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, deadtime_ns)),
        FieldKind::kUnsigned,
    },
    {
        "deadline_margin_ns",
        500.0f,
        24999.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, deadline_margin_ns)),
        FieldKind::kUnsigned,
    },
    {
        "sample_fraction",
        0.5f,
        0.99f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, sample_fraction)),
        FieldKind::kFloat,
    },
    {
        "min_duty",
        0.0001f,
        0.4999f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, min_duty)),
        FieldKind::kFloat,
    },
    {
        "pll_filter_hz",
        0.0f,
        3000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, pll_filter_hz)),
        FieldKind::kFloat,
    },
    {
        "angle_delay_us",
        0.0f,
        25.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, angle_delay_us)),
        FieldKind::kFloat,
    },
    {
        "pole_pairs",
        0.0f,
        256.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, pole_pairs)),
        FieldKind::kUnsigned,
    },
    {
        "direction",
        -1.0f,
        1.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, direction)),
        FieldKind::kDirection,
    },
    {
        "electrical_offset_rad",
        -6.2831855f,
        6.2831855f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, electrical_offset_rad)),
        FieldKind::kFloat,
    },
    {
        "phase_resistance_ohm",
        0.0f,
        10000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, phase_resistance_ohm)),
        FieldKind::kFloat,
    },
    {
        "phase_inductance_h",
        0.0f,
        10.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, phase_inductance_h)),
        FieldKind::kFloat,
    },
    {
        "current_bandwidth_hz",
        1.0f,
        5000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, current_bandwidth_hz)),
        FieldKind::kFloat,
    },
    {
        "torque_constant_nm_per_a",
        0.0f,
        100.0f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, torque_constant_nm_per_a)),
        FieldKind::kFloat,
    },
    {
        "current_limit_a",
        0.0f,
        100.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, current_limit_a)),
        FieldKind::kFloat,
    },
    {
        "trip_current_a",
        0.0f,
        100.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, trip_current_a)),
        FieldKind::kFloat,
    },
    {
        "bus_voltage_v",
        0.0f,
        100.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, bus_voltage_v)),
        FieldKind::kFloat,
    },
    {
        "position_kp",
        0.0f,
        100000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, position_kp)),
        FieldKind::kFloat,
    },
    {
        "position_ki",
        0.0f,
        100000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, position_ki)),
        FieldKind::kFloat,
    },
    {
        "position_kd",
        0.0f,
        100000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, position_kd)),
        FieldKind::kFloat,
    },
    {
        "position_integral_limit_nm",
        0.0f,
        1000.0f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, position_integral_limit_nm)),
        FieldKind::kFloat,
    },
    {
        "torque_limit_nm",
        0.0f,
        1000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, torque_limit_nm)),
        FieldKind::kFloat,
    },
    {
        "velocity_limit_turns_s",
        0.0f,
        1000.0f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, velocity_limit_turns_s)),
        FieldKind::kFloat,
    },
    {
        "stop_ramp_a_s",
        0.001f,
        10000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, stop_ramp_a_s)),
        FieldKind::kFloat,
    },
    {
        "command_timeout_ms",
        1.0f,
        10000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, command_timeout_ms)),
        FieldKind::kUnsigned,
    },
    {
        "commutation_calibrated",
        0.0f,
        1.0f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, commutation_calibrated)),
        FieldKind::kUnsigned,
    },
    {
        "offset_a",
        1.0f,
        4094.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, current_offset_counts) +
                                   0u * sizeof(float)),
        FieldKind::kFloat,
    },
    {
        "offset_b",
        1.0f,
        4094.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, current_offset_counts) +
                                   1u * sizeof(float)),
        FieldKind::kFloat,
    },
    {
        "offset_c",
        1.0f,
        4094.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, current_offset_counts) +
                                   2u * sizeof(float)),
        FieldKind::kFloat,
    },
    {
        "gain_a",
        -0.1f,
        0.1f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, current_gain_a_per_count) +
            0u * sizeof(float)),
        FieldKind::kGain,
    },
    {
        "gain_b",
        -0.1f,
        0.1f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, current_gain_a_per_count) +
            1u * sizeof(float)),
        FieldKind::kGain,
    },
    {
        "gain_c",
        -0.1f,
        0.1f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, current_gain_a_per_count) +
            2u * sizeof(float)),
        FieldKind::kGain,
    },
    {
        "current_zero_valid_mask",
        0.0f,
        7.0f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, current_zero_valid_mask)),
        FieldKind::kZeroMask,
    },
    {
        "calibration_voltage_v",
        0.0f,
        100.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, calibration_voltage_v)),
        FieldKind::kFloat,
    },
    {
        "calibration_current_a",
        0.0f,
        100.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, calibration_current_a)),
        FieldKind::kFloat,
    },
    {
        "calibration_speed_turns_s",
        0.0f,
        100.0f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, calibration_speed_turns_s)),
        FieldKind::kFloat,
    },
    {
        "calibration_settle_s",
        0.0f,
        60.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, calibration_settle_s)),
        FieldKind::kFloat,
    },
    {
        "deadtime_comp_v",
        0.0f,
        100.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, deadtime_comp_v)),
        FieldKind::kFloat,
    },
    {
        "deadtime_blend_a",
        0.0001f,
        100.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, deadtime_blend_a)),
        FieldKind::kFloat,
    },
    {
        "encoder_correction_enabled",
        0.0f,
        1.0f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, encoder_correction_enabled)),
        FieldKind::kUnsigned,
    },
    {
        "cogging_enabled",
        0.0f,
        1.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, cogging_enabled)),
        FieldKind::kUnsigned,
    },
    {
        "encoder_correction_scale_turns",
        0.0f,
        0.25f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, encoder_correction_scale_turns)),
        FieldKind::kFloat,
    },
    {
        "cogging_scale_a",
        0.0f,
        100.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, cogging_scale_a)),
        FieldKind::kFloat,
    },
    {
        "can_node_id",
        1.0f,
        127.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, can_node_id)),
        FieldKind::kUnsigned,
    },
    {
        "adc_min_counts",
        1.0f,
        4094.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, adc_min_counts)),
        FieldKind::kUnsigned,
    },
    {
        "adc_max_counts",
        1.0f,
        4094.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, adc_max_counts)),
        FieldKind::kUnsigned,
    },
    {
        "calibration_resistance_max_beta_ratio",
        0.0f,
        10.0f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, calibration_resistance_max_beta_ratio)),
        FieldKind::kFloat,
    },
    {
        "calibration_resistance_target_a",
        0.0f,
        100.0f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, calibration_resistance_target_a)),
        FieldKind::kFloat,
    },
    {
        "trajectory_velocity_turns_s",
        0.0f,
        1000.0f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, trajectory_velocity_turns_s)),
        FieldKind::kFloat,
    },
    {
        "trajectory_accel_turns_s2",
        0.0f,
        100000.0f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, trajectory_accel_turns_s2)),
        FieldKind::kFloat,
    },
    {
        "following_position_turns",
        0.0f,
        1000.0f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, following_position_turns)),
        FieldKind::kFloat,
    },
    {
        "following_velocity_turns_s",
        0.0f,
        1000.0f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, following_velocity_turns_s)),
        FieldKind::kFloat,
    },
    {
        "following_timeout_ms",
        0.0f,
        10000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, following_timeout_ms)),
        FieldKind::kUnsigned,
    },
    {
        "soft_min_turns",
        -1000.0f,
        1000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, soft_min_turns)),
        FieldKind::kFloat,
    },
    {
        "soft_max_turns",
        -1000.0f,
        1000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, soft_max_turns)),
        FieldKind::kFloat,
    },
    {
        "soft_velocity_turns_s",
        0.0f,
        1000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, soft_velocity_turns_s)),
        FieldKind::kFloat,
    },
    {
        "iq_slew_a_s",
        0.0f,
        10000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, iq_slew_a_s)),
        FieldKind::kFloat,
    },
    {
        "resistance_feedforward_enabled",
        0.0f,
        1.0f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, resistance_feedforward_enabled)),
        FieldKind::kUnsigned,
    },
    {
        "inductance_feedforward_enabled",
        0.0f,
        1.0f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, inductance_feedforward_enabled)),
        FieldKind::kUnsigned,
    },
    {
        "back_emf_feedforward_enabled",
        0.0f,
        1.0f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, back_emf_feedforward_enabled)),
        FieldKind::kUnsigned,
    },
    {
        "inertia_kg_m2",
        0.0f,
        1000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, inertia_kg_m2)),
        FieldKind::kFloat,
    },
    {
        "friction_positive_nm",
        0.0f,
        1000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, friction_positive_nm)),
        FieldKind::kFloat,
    },
    {
        "friction_negative_nm",
        0.0f,
        1000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, friction_negative_nm)),
        FieldKind::kFloat,
    },
    {
        "friction_blend_turns_s",
        1e-06f,
        1000.0f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, friction_blend_turns_s)),
        FieldKind::kFloat,
    },
    {
        "outer_loop_mode",
        0.0f,
        1.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, outer_loop_mode)),
        FieldKind::kUnsigned,
    },
    {
        "cascade_position_kp",
        0.0f,
        100000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, cascade_position_kp)),
        FieldKind::kFloat,
    },
    {
        "velocity_kp",
        0.0f,
        100000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, velocity_kp)),
        FieldKind::kFloat,
    },
    {
        "velocity_ki",
        0.0f,
        100000.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, velocity_ki)),
        FieldKind::kFloat,
    },
    {
        "velocity_integral_limit_nm",
        0.0f,
        1000.0f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, velocity_integral_limit_nm)),
        FieldKind::kFloat,
    },
    {
        "can_fd",
        0.0f,
        1.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, can_fd)),
        FieldKind::kUnsigned,
    },
    {
        "position_filter_hz",
        0.0f,
        200.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, position_filter_hz)),
        FieldKind::kFloat,
    },
    {
        "trajectory_decel_turns_s2",
        0.0f,
        100000.0f,
        static_cast<std::uint16_t>(
            offsetof(AxisConfig, trajectory_decel_turns_s2)),
        FieldKind::kFloat,
    },
    {
        "viscous_nm_s_per_turn",
        0.0f,
        10.0f,
        static_cast<std::uint16_t>(offsetof(AxisConfig, viscous_nm_s_per_turn)),
        FieldKind::kFloat,
    },
};

}  // namespace phasechord::config_schema
