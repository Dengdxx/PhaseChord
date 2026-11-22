/** @file trace.hpp
 *  @brief 实时录波的抽点、待发样本和帧编码。
 */

#pragma once
#include "app/axis_controller.hpp"
#include "communication/trace_stream_wire.h"

#include <cstring>
#include <limits>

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
  // 三相原始 ADC 码。无有效转换时记为 TRACE_STREAM_ADC_MISSING。
  uint16_t adc[3] = {TRACE_STREAM_ADC_MISSING, TRACE_STREAM_ADC_MISSING, TRACE_STREAM_ADC_MISSING};
};

// 按本拍的板层采样和轴缓存生成同一时刻的样本。
inline TraceRecord MakeTraceRecord(const G431_Snapshot& sample, const AxisStatus& axis) {
  const auto& c = axis.current;
  const auto adc = [&sample](unsigned phase) -> uint16_t {
    return sample.phase[phase].raw_valid ? sample.phase[phase].raw : TRACE_STREAM_ADC_MISSING;
  };
  // 开桥后 C 相不再独立更新，避免把上一次关桥的读数当成本拍样本。
  const uint16_t adc_c = sample.pwm_enabled || sample.pwm_armed ? TRACE_STREAM_ADC_MISSING : adc(G431_PHASE_C);
  return {sample.current_tick, sample.cycle, sample.phase[0].amps,
    sample.phase[1].amps, c.id_a, c.iq_a, c.iq_target_a, c.duty_a, c.duty_b, c.duty_c,
    axis.position.fractional_turns, axis.position.velocity_turns_s,
    axis.reference_velocity_turns_s, axis.reference_acceleration_turns_s2, axis.following_position_error_turns,
    static_cast<uint8_t>(axis.state), static_cast<uint8_t>(axis.fault),
    static_cast<uint8_t>(c.voltage_limited), static_cast<uint8_t>(c.current_limited),
    {adc(G431_PHASE_A), adc(G431_PHASE_B), adc_c}};
}

// 串口发送忙时只保留最新一条待发送样本。Sample 由采样中断调用，
// 前台修改配置、触发和取样须持有 G431_ControlLock。
class TraceStream {
 public:
  // 40 kHz 下最多 100 帧/s，扩展帧按 98 字节 8N1 计算占 98 kbit/s，命令应答优先。
  static constexpr unsigned kMinDecimation = 400;
  static constexpr unsigned kMaxDecimation = 10000;

  // decimation 为每多少个控制周期发布一点，范围 1–10000；小于链路允许值时上调。
  // wait_for_command 为 true 时等待 Trigger，否则从下一拍开始。include_adc 选择扩展帧。
  // 有效请求替换旧发送状态。
  bool Start(unsigned decimation, bool wait_for_command, bool include_adc = false) {
    if (decimation == 0 || decimation > kMaxDecimation) { return false; }
    decimation_ = decimation < kMinDecimation ? kMinDecimation : decimation;
    skip_ = 0;
    pending_ = false;
    waiting_ = wait_for_command;
    active_ = !wait_for_command;
    include_adc_ = include_adc;
    return true;
  }
  // 只唤醒等待触发的发送，首样本取随后第一个控制周期。
  void Trigger() { if (waiting_) { waiting_ = false; active_ = true; } }
  // 取消继续采样和未交给发送层的样本，已开始的 DMA 帧由发送层发完。
  void Stop() { active_ = waiting_ = false; pending_ = false; }

  void Sample(const G431_Snapshot& sample, const AxisStatus& axis) {
    if (!active_) { return; }
    if (skip_ != 0) { --skip_; return; }
    skip_ = decimation_ - 1;
    latest_ = MakeTraceRecord(sample, axis);
    pending_ = true;
  }

  // 取出后清除待发送标记；无新样本时返回 false，不修改 out。
  bool Take(TraceRecord& out) {
    if (!pending_) { return false; }
    out = latest_;
    pending_ = false;
    return true;
  }
  unsigned decimation() const { return decimation_; }
  bool includes_adc() const { return include_adc_; }
  // 前台可在锁外窥视此标记，实际取样仍须加锁。
  bool pending() const { return pending_; }

 private:
  TraceRecord latest_{};
  unsigned decimation_ = kMinDecimation, skip_ = 0;
  bool active_ = false, waiting_ = false, include_adc_ = false;
  volatile bool pending_ = false;
};

// 编码一个可直接交给 DMA 的帧，不附加 NUL。缓冲不足时返回 0，不修改缓冲。
inline size_t EncodeTraceStreamFrame(const TraceRecord& record, char* frame, size_t capacity,
                                    bool include_adc = false) {
  static_assert(sizeof(float) == sizeof(uint32_t) && std::numeric_limits<float>::is_iec559);
  const size_t frame_size = include_adc ? TRACE_STREAM_ADC_FRAME_SIZE : TRACE_STREAM_FRAME_SIZE;
  if (capacity < frame_size) { return 0; }

  uint8_t payload[TRACE_STREAM_ADC_PAYLOAD_SIZE + 2];
  const auto put_word = [&payload](size_t offset, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) { payload[offset + i] = static_cast<uint8_t>(value >> (8 * i)); }
  };
  put_word(0, record.tick);
  put_word(4, record.cycle);
  constexpr float TraceRecord::* fields[] = {
    &TraceRecord::ia, &TraceRecord::ib, &TraceRecord::id, &TraceRecord::iq, &TraceRecord::iq_ref,
    &TraceRecord::da, &TraceRecord::db, &TraceRecord::dc, &TraceRecord::position, &TraceRecord::velocity,
    &TraceRecord::reference_velocity, &TraceRecord::reference_acceleration, &TraceRecord::position_error};
  size_t offset = 8;
  for (const auto member : fields) {
    uint32_t bits;
    std::memcpy(&bits, &(record.*member), sizeof(bits));
    put_word(offset, bits);
    offset += 4;
  }
  payload[60] = record.state;
  payload[61] = record.fault;
  payload[62] = record.voltage_limited;
  payload[63] = record.current_limited;
  offset = TRACE_STREAM_PAYLOAD_SIZE;
  if (include_adc) {
    for (const uint16_t code : record.adc) {
      payload[offset++] = static_cast<uint8_t>(code);
      payload[offset++] = static_cast<uint8_t>(code >> 8);
    }
  }
  const uint16_t crc = TraceStream_Crc16(payload, offset);
  payload[offset++] = static_cast<uint8_t>(crc);
  payload[offset++] = static_cast<uint8_t>(crc >> 8);

  static_assert((TRACE_STREAM_PAYLOAD_SIZE + 2) * 4 == TRACE_STREAM_ENCODED_SIZE * 3 &&
                sizeof(payload) * 4 == TRACE_STREAM_ADC_ENCODED_SIZE * 3);
  constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  char* out = frame;
  *out++ = '@';
  for (size_t i = 0; i < offset; i += 3) {
    const uint32_t group = (static_cast<uint32_t>(payload[i]) << 16) |
      (static_cast<uint32_t>(payload[i + 1]) << 8) | payload[i + 2];
    *out++ = alphabet[group >> 18];
    *out++ = alphabet[(group >> 12) & 63];
    *out++ = alphabet[(group >> 6) & 63];
    *out++ = alphabet[group & 63];
  }
  *out = '\n';
  return frame_size;
}
}  // namespace phasechord
