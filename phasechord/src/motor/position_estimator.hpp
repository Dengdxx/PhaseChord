/** @file position_estimator.hpp
 *  @brief 用单圈绝对编码器展开多圈位置，以 moteus 式 PLL 估计速度，并预测两个时刻的电角度。
 *
 *  接口的时间戳均使用同一 TIM2 计数基准。算法来源和时序推导见 docs/position-estimator-source.md。
 */

#pragma once

#include <array>
#include <cstdint>

namespace phasechord {

struct PositionEstimatorConfig {
    static constexpr std::uint16_t counts_per_turn = 16384;
    static constexpr std::uint16_t correction_size = 256;

    std::uint32_t tick_hz = 0;  // TIM2 计数频率，Hz；为 0 表示未配置。
    float pll_filter_hz = 400.0f;  // PLL 带宽 Hz；0 时位置直接跟随测量且速度保持为零。
    std::int8_t direction = 1;  // 传感器方向，只接受 +1 或 -1。
    std::uint16_t pole_pairs = 0;  // 极对数；0 时机械位置仍有效，但 predict() 不产生电角度。
    float electrical_offset_rad = 0.0f;  // 电角度零偏 rad；装载时对 2π 取模。

    // 校正表的 i / correction_size 节点位于应用 direction
    // 后、校正前的单圈坐标。 表项乘以 correction_scale_turns / 32767
    // 后加到观测上；调用方须保证校正后节点跨零仍递增。
    std::array<std::int16_t, correction_size> correction_table{};
    float correction_scale_turns = 0.0f;  // 校正满幅，turn；有效范围 [0, 0.5]。
};

struct PositionEstimate {
    bool valid = false;
    std::int64_t whole_turns = 0;  // 与 fractional_turns 相加得到以机械圈为单位的位置。
    float fractional_turns = 0.0f;  // [0, 1)，负位置也归一化到该区间。
    float velocity_turns_s = 0.0f;  // PLL 积分项给出的机械速度，turn/s。
    std::uint32_t angle_tick = 0;  // 最近一次有效编码器观测的 TIM2 计数。
};

struct ElectricalAngles {
    bool valid = false;
    float current_rad = 0.0f;  // 采样时刻电角度，[0, 2π)。
    float pwm_rad = 0.0f;  // PWM 生效区间中点电角度，[0, 2π)。
    float velocity_rad_s = 0.0f;  // 预测电角度用的有符号电角速度，含 PLL 比例修正，rad/s。
};

class PositionEstimator {
public:
    // 校验并装载配置，同时清除旧估计。若返回 false，须重新配置成功后再提交样本。
    bool configure(const PositionEstimatorConfig& config);
    // 清除估计并保留配置；下个有效样本将从整圈数 0 重新累计。
    void invalidate();
    // 用本次编码器观测更新估计。先配置，再按时间顺序提交 [0, counts_per_turn) 内的原始计数；
    // 相邻校正后观测的实际位移须小于半圈。
    // 首次有效样本保留测得的单圈位置，整圈数和速度从零开始。
    // 配置或样本无效、间隔为零或达到半量程、dt × kp ≥ 1 或观测恰差半圈时，清除估计并返回 false。
    bool update(std::uint16_t raw_count, std::uint32_t angle_tick, bool sample_valid);
    // 返回当前机械位置和速度。先检查 valid；引用随估计更新，需保留快照时应复制。
    const PositionEstimate& estimate() const { return estimate_; }

    // 以最后一个有效编码器样本为时间基准，分别预测电流采样时刻和 PWM 区间中点的电角度。
    // 两个时间戳须属于当前控制周期，与 angle_tick 的实际时差绝对值须小于半个计数范围。
    // 无有效位置、极对数为零或时间戳恰好相差半个计数范围时返回 valid=false。
    ElectricalAngles predict(std::uint32_t current_tick, std::uint32_t pwm_tick) const;

private:
    PositionEstimatorConfig config_{};
    PositionEstimate estimate_{};
    bool configured_ = false;
    float seconds_per_tick_ = 0.0f;  // tick_hz 的倒数，s。
    float pll_kp_ = 0.0f;  // PLL 比例增益，1/s。
    float pll_ki_ = 0.0f;  // PLL 积分增益，1/s²。
    float correction_per_entry_turns_ = 0.0f;  // 校正表每项的 turn 当量。
    float electrical_offset_turns_ = 0.0f;  // 零偏换算为 turn，已按 2π 取模，范围 (-1, 1)。
    std::int64_t measured_whole_turns_ = 0;  // 测量值按最短路径展开后的整圈数。
    float measured_fractional_turns_ = 0.0f;  // 上次校正后的单圈测量，[0, 1)。
    float propagation_velocity_turns_s_ = 0.0f;  // 位置传播用速度（积分加比例修正），turn/s。
};

}  // namespace phasechord
