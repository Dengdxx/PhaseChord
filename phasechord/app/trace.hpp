#pragma once
#include "app/axis_controller.hpp"

namespace phasechord {
// 单个录波样本。tick 为 ADC 触发的 TIM2 捕获值，cycle 为 PWM 周期计数。
struct TraceRecord {
  uint32_t tick, cycle;
  // ia/ib 来自板层样本；dq 电流、Iq 目标和占空比取自轴状态缓存，故障清空缓存时取默认值。
  float ia, ib, id, iq, iq_ref, da, db, dc, position, velocity;
  // position 是机械位置的单圈小数部分 [0, 1)，速度和加速度分别以圈/s 和圈/s² 计。
  // position_error 为实测减规划的位置误差，单位为圈。
  float reference_velocity, reference_acceleration, position_error;
  // state/fault 保存 AxisState/AxisFault 的数值，限幅标志同样取自轴状态缓存。
  uint8_t state, fault, voltage_limited, current_limited;
};
// 64 点一次性录波：Arm 后按固定间隔保存样本，装满即停止，可逐条读出。
// Sample 由采样中断调用；前台访问该对象时须持有 G431_ControlLock。
class TraceCapture {
 public:
  static constexpr unsigned kSize = 64;
  // decimation 为每多少个控制周期存一点（1 表示每个周期都存），范围 1–10000。
  // wait_for_command 为 true 时从 Trigger 后的首个控制周期开始，否则从下个控制周期开始。
  // 已有活动采集时返回 false；等待触发期间仍可重新 Arm，并丢弃上一轮未读数据。
  bool Arm(unsigned decimation, bool wait_for_command) {
    if (decimation == 0 || decimation > 10000 || active_) { return false; }
    decimation_ = decimation; skip_ = 0; count_ = 0;
    waiting_ = wait_for_command; active_ = !wait_for_command; return true;
  }
  // 只对等待触发的采集有效；已开始或已结束的采集调用无副作用。
  void Trigger() { if (waiting_) { waiting_ = false; active_ = true; } }
  // 在采样中断按抽点比例写入；缓冲写满后自动停止，避免覆盖未读数据。
  void Sample(const G431_Snapshot& sample, const AxisStatus& axis) {
    if (!active_ || skip_++ % decimation_) { return; }
    const auto& c = axis.current;
    records_[count_++] = {sample.current_tick, sample.cycle, sample.phase[0].amps,
      sample.phase[1].amps, c.id_a, c.iq_a, c.iq_target_a, c.duty_a, c.duty_b, c.duty_c,
      axis.position.fractional_turns, axis.position.velocity_turns_s,
      axis.reference_velocity_turns_s, axis.reference_acceleration_turns_s2, axis.following_position_error_turns,
      static_cast<uint8_t>(axis.state), static_cast<uint8_t>(axis.fault),
      static_cast<uint8_t>(c.voltage_limited), static_cast<uint8_t>(c.current_limited)};
    if (count_ == kSize) { active_ = false; }
  }
  // 仅在采集完成（既不活动也不等待）后按下标读取；否则返回 false，不修改 out。
  bool Read(unsigned index, TraceRecord& out) const {
    if (active_ || waiting_ || index >= count_) { return false; }
    out = records_[index]; return true;
  }
  unsigned count() const { return count_; }
  // true 表示本轮采集已结束且至少有一个样本，可以开始 Read。
  bool ready() const { return !active_ && !waiting_ && count_ != 0; }
 private:
  TraceRecord records_[kSize]{};
  unsigned count_ = 0, decimation_ = 1, skip_ = 0;
  bool active_ = false, waiting_ = false;
};
}  // namespace phasechord
