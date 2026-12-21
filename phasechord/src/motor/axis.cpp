/** @file axis.cpp
 *  @brief 轴控制、板层交互及对外命令。
 */

#include "motor/axis.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#include "board/control_history.h"
#include "board/control_profile.h"
#include "board/crash_record.h"
#include "board/critical.h"
#include "communication/can.h"
#include "communication/can_protocol.h"
#include "communication/command.h"
#include "communication/console.h"
#include "communication/stream_wire.h"
#include "config/config_flash.h"
#include "config/config_transfer.hpp"
#include "cordic.h"
#include "motor/axis_controller.hpp"
#include "motor/axis_observation.hpp"
#include "motor/axis_stream.hpp"
#if PHASECHORD_AUDIO
#include "communication/audio_stream_wire.h"
#include "motor/tone_sequence.hpp"
#endif
#include "tim.h"

#ifndef PHASECHORD_CORDIC_PRECISION_CYCLES
#define PHASECHORD_CORDIC_PRECISION_CYCLES 6
#endif

// 仅用于非快环前台入口：axis.cpp 为快环启用了 -O2，用 minsize 避免冷路径膨胀。
#if defined(__clang__) && defined(__arm__)
#define PHASECHORD_FG_OPT __attribute__((minsize, noinline))
#else
#define PHASECHORD_FG_OPT
#endif

namespace {
phasechord::AxisConfig config;
phasechord::ConfigTransfer config_transfer;
phasechord::AxisController axis;
#if PHASECHORD_AUDIO
phasechord::ToneSequencer melody;
#endif
bool started, config_loaded, config_error, zero_requested;
bool stream_enabled, stream_has_sent;
uint32_t stream_hz, stream_period_ticks, stream_last_tick;
uint16_t stream_seq;
#if PHASECHORD_AUDIO
bool audio_feedback_active;
uint32_t audio_last_packet_tick, audio_feedback_last_tick;
constexpr uint32_t kAudioStreamTimeoutTicks = 500U * (G431_TIM2_HZ / 1000U);
constexpr uint32_t kAudioFeedbackPeriodTicks = G431_TIM2_HZ / 100U;
#endif
const phasechord::ConfigFlashIo flash{nullptr, ConfigFlash_Read, ConfigFlash_Erase, ConfigFlash_Program};

// CORDIC 接收 angle/π 的 Q1.31 编码，先读 cos 再读 sin。
// 按 RM0440 §17.3.6，结果未就绪时读 RDATA 会插入总线等待直至结果就绪；CORDIC
// 只由快环使用且启动时固定为 6 cycles 精度，等待仅数个时钟，故不设软件超时，
// 返回值总是有限值。快环连续换算两个时刻，内联后可复用寄存器地址和缩放常量。
[[gnu::always_inline]] inline phasechord::ServoSinCos HardwareSinCos(float radians) {
  constexpr float pi = 3.14159265358979323846f;
  // 估计器的电角度已归一化到 [0, 2π)，减一次 2π 即可折回 [-π, π)。
  if (radians >= pi) { radians -= 2.0f * pi; }
  CORDIC->WDATA = static_cast<uint32_t>(static_cast<int32_t>(radians * (2147483648.0f / pi)));
  const int32_t cosine = static_cast<int32_t>(CORDIC->RDATA);
  const int32_t sine = static_cast<int32_t>(CORDIC->RDATA);
  return {sine * (1.0f / 2147483648.0f), cosine * (1.0f / 2147483648.0f)};
}

struct Observation {
  G431_Snapshot sample;
  phasechord::AxisStatus axis;
  bool fresh;
};
// 前台一致性快照：若 ADC 中断在拷贝中更新了采样，重读板层采样和轴状态。
Observation Observe() {
  Observation o{};
  static_assert(sizeof(phasechord::AxisStatus) % 4 == 0 && alignof(phasechord::AxisStatus) >= 4);
  uint32_t now;
  uint32_t cycle;
  do {
    cycle = G431_IO_SampleCycle();
    G431_IO_GetSnapshot(&o.sample);
    G431_CopyAligned(&o.axis, &axis.status(), sizeof(o.axis));
    now = TIM2->CNT;
  } while (cycle != G431_IO_SampleCycle());
  // 距最近一次触发达到 3 个 PWM 周期即视为采集中断。
  o.fresh = o.sample.running && o.sample.current_tick_valid &&
    now - o.sample.current_tick < 3U * o.sample.pwm_period_ticks;
  // 采集中断后旧位置不能作为前台判断依据。
  if (!o.fresh) { o.axis.position.valid = false; }
  return o;
}

// 按 ADC 码上升方向设置 A/B 比较器阈值；负增益时对应负电流侧。
// 未设过流阈值或任一相零偏无效时跳过设置并返回 true，不撤销已有断桥阈值。
bool ConfigureBreak() {
  if (!(config.trip_current_a > 0.0f) || (config.current_zero_valid_mask & 3U) != 3U) { return true; }
  const float a = config.current_offset_counts[0] + config.trip_current_a / std::abs(config.current_gain_a_per_count[0]);
  const float b = config.current_offset_counts[1] + config.trip_current_a / std::abs(config.current_gain_a_per_count[1]);
  return a > 0.0f && b > 0.0f && a < 4095.0f && b < 4095.0f &&
    G431_IO_ConfigureBreak(static_cast<uint16_t>(a), static_cast<uint16_t>(b));
}

// 暂停采集后重配板层和控制器；一旦暂停成功，即使重配失败也尝试恢复采集。
bool ApplyConfig(bool invalidate_transfer = true) {
  // cfg apply 已更新 revision，重配时沿用该次变更。
  if (invalidate_transfer) { config_transfer.Changed(); }
  if (!axis.idle() || !phasechord::ConfigValid(config) || !G431_IO_Pause()) { return false; }
  const G431_PwmConfig pwm{config.pwm_hz, config.deadtime_ns, config.deadline_margin_ns,
                            config.sample_fraction, config.min_duty};
  bool ok = G431_IO_ConfigurePwm(&pwm) && G431_IO_SetCurrentAdcRange(
      static_cast<uint16_t>(config.adc_min_counts), static_cast<uint16_t>(config.adc_max_counts));
  for (unsigned i = 0; ok && i < 3; ++i) {
    ok = G431_IO_SetCurrentCalibration(i, config.current_offset_counts[i],
      config.current_gain_a_per_count[i], (config.current_zero_valid_mask & (1U << i)) != 0);
  }
  if (ok) { ok = ConfigureBreak() && axis.Configure(config); }
  const bool resumed = G431_IO_Resume();
  config_error = !ok || !resumed;
  return !config_error;
}

// 校零收尾前仍可读取 RAM 快照；cfg begin 和 cfg apply 须等零偏同步后再执行。
bool ConfigTransferReady() {
  return started && axis.idle() && !axis.calibration_pending() && !zero_requested;
}

bool ApplyTransferredConfig() {
  return ApplyConfig(false) && Can_Init(config.can_node_id, config.can_fd != 0);
}

// 采集完成、超时或取消后，只采纳板层已确认的零偏；增益沿用板层当前设置。
void CopyOffsets(const G431_Snapshot& s) {
  config_transfer.Changed();
  config.current_zero_valid_mask = 0;
  for (unsigned i = 0; i < 3; ++i) {
    config.current_gain_a_per_count[i] = s.phase[i].amps_per_count;
    if (s.phase[i].zero_valid) {
      config.current_offset_counts[i] = s.phase[i].offset_counts;
      config.current_zero_valid_mask |= 1U << i;
    }
  }
}

// 这些请求共用启动检查；直接 PWM 测试另有独立的前置条件。
bool IsDriveStart(const phasechord::AxisRequest& request) {
  return request.kind == phasechord::AxisRequestKind::kStartCurrent ||
         request.kind == phasechord::AxisRequestKind::kStartPosition ||
         request.kind == phasechord::AxisRequestKind::kStartImpedance ||
         request.kind == phasechord::AxisRequestKind::kStartOpenLoop ||
         request.kind == phasechord::AxisRequestKind::kCalibrate;
}

// 启动前的全局配置障碍：配置错误或板层尚未运行。
const char* DriveConfigBlocker() {
  if (config_error) { return "config_error"; }
  return started ? nullptr : "board_not_running";
}

// 在控制锁内取得请求用快照，触发超期时同步清除快照中的 running 标记。
void GetRequestSample(G431_Snapshot& s) {
  G431_IO_GetSnapshot(&s);
  if (TIM2->CNT - s.current_tick >= 3U * s.pwm_period_ticks) { s.running = false; }
}

// 运行期在轴锁内只取请求字段，避免完整 volatile 快照拷贝。
G431_RequestSnapshot GetRequestSample() {
  G431_RequestSnapshot request;
  G431_IO_GetRequestSnapshot(&request);
  if (TIM2->CNT - request.current_tick >= 3U * request.pwm_period_ticks) {
    request.running = false;
  }
  return request;
}

void FreezeHistoryIfFaulted(const phasechord::AxisStatus& status,
                            G431_Fault board_fault) {
#if PHASECHORD_CONTROL_HISTORY
  if (status.state == phasechord::AxisState::kFault) {
    CONTROL_HISTORY_FREEZE(static_cast<uint8_t>(status.fault),
                           static_cast<uint8_t>(board_fault),
                           status.fault_cycle, status.fault_tick);
  }
#else
  (void)status;
  (void)board_fault;
#endif
}

// 前台命令入口，在控制锁内读取快照并提交请求。启动或校准时优先报告控制器的拒绝原因。
PHASECHORD_FG_OPT bool Dispatch(const phasechord::AxisRequest& request,
                                const char** blocker = nullptr) {
  const bool drive_start = IsDriveStart(request);
  // 单音与流音频在空闲时会开桥，运行中则配置必然已生效，统一检查不会误拒。
  if (drive_start || request.kind == phasechord::AxisRequestKind::kPwmTest ||
      request.kind == phasechord::AxisRequestKind::kTone ||
      request.kind == phasechord::AxisRequestKind::kAudioStart) {
    if (const char* reason = DriveConfigBlocker()) {
      if (blocker) { *blocker = reason; }
      return false;
    }
  }
  // 急停先直接关输出，再走状态机锁存故障。
  if (request.kind == phasechord::AxisRequestKind::kEmergencyStop) { G431_IO_DisableOutputs(); }
  // 启动、清障、PWM 测试与急停需要完整测量；运行期在同一轴锁内只读 20 B 投影。
  const bool sample_under_lock =
      drive_start || request.kind == phasechord::AxisRequestKind::kClear ||
      request.kind == phasechord::AxisRequestKind::kPwmTest ||
      request.kind == phasechord::AxisRequestKind::kEmergencyStop;
  G431_Snapshot s{};
  const uint32_t mask = G431_AxisLock();
  const bool tone_or_audio =
      request.kind == phasechord::AxisRequestKind::kTone ||
      request.kind == phasechord::AxisRequestKind::kAudioStart;
  if (sample_under_lock || (tone_or_audio && axis.idle())) {
    GetRequestSample(s);
  } else {
    const auto sample = GetRequestSample();
    // 控制器请求沿用完整类型；运行期只消费投影字段，零初始化已在锁外完成。
    s.current_tick = sample.current_tick;
    s.pwm_period_ticks = sample.pwm_period_ticks;
    s.fault = sample.fault;
    s.current_tick_valid = sample.current_tick_valid;
    s.encoder_valid = sample.encoder_valid;
    s.phase[0].current_valid = sample.current_a_valid;
    s.phase[1].current_valid = sample.current_b_valid;
    s.running = sample.running;
    s.pwm_armed = sample.pwm_armed;
    s.pwm_enabled = sample.pwm_enabled;
    s.zero_active = sample.zero_active;
  }
  if (request.kind == phasechord::AxisRequestKind::kClear) {
    // 先锁存板层故障，避免清除板层后轴漏记故障；先预检轴侧条件，防止板层已清而轴仍故障的分裂态。
    if (s.fault != G431_FAULT_NONE) { axis.Trip(phasechord::AxisFault::kBoard,s); }
    if (!axis.CanClear(s, true) || !G431_IO_ClearFault()) {
      G431_IO_DisableOutputs();
      FreezeHistoryIfFaulted(axis.status(), G431_IO_GetFault());
      G431_ControlUnlock(mask);
      return false;
    }
    GetRequestSample(s);
  }
  const bool require_encoder =
      request.kind != phasechord::AxisRequestKind::kStartOpenLoop;
  const char* board_blocker = (drive_start || (tone_or_audio && axis.idle()))
                                  ? G431_IO_OutputBlockerFor(require_encoder)
                                  : nullptr;
  if (board_blocker && blocker) {
    *blocker = axis.ReadyBlocker(request, s);
    if (!*blocker) { *blocker = board_blocker; }
  }
  const bool accepted = !board_blocker && axis.Request(request, s, blocker);
  if (axis.idle() || axis.status().state == phasechord::AxisState::kFault) {
    G431_IO_DisableOutputs();
    FreezeHistoryIfFaulted(axis.status(), G431_IO_GetFault());
  }
  G431_ControlUnlock(mask);
  return accepted;
}

// 只查询不执行；PWM 也报告实际开桥阻塞，但不改变原 PWM 请求的受理或板层保护。
phasechord::AxisReadyObservation QueryReady(
    const phasechord::AxisRequest& request) {
  phasechord::AxisReadyObservation o;
  o.config_blocker = DriveConfigBlocker();
  if (o.config_blocker) {
    return o;
  }
  const uint32_t mask = G431_AxisLock();
  G431_Snapshot s;
  GetRequestSample(s);
  o.controller_blocker = axis.ReadyBlocker(request, s);
  // 运行中叠加单音或音频流不再开桥，此时板层的 outputs_active 不是阻塞。
  const bool overlay =
      (request.kind == phasechord::AxisRequestKind::kTone ||
       request.kind == phasechord::AxisRequestKind::kAudioStart) &&
      !axis.idle();
  if (!o.controller_blocker && !overlay) {
    const bool require_encoder =
        request.kind != phasechord::AxisRequestKind::kStartOpenLoop;
    o.output_blocker = G431_IO_OutputBlockerFor(require_encoder);
  }
  G431_ControlUnlock(mask);
  return o;
}

void Ack(char* reply, size_t capacity, bool ok) {
  std::snprintf(reply, capacity, ok ? "{\"ok\":true}\n" :
    "{\"ok\":false,\"error\":\"invalid command, state, sample or parameter; inspect status\"}\n");
}
// 命令参数使用的计数/索引：必须是非负整数且不超过上限。
bool Integer(float value, unsigned maximum) {
  return value >= 0.0f && value <= maximum && value == std::floor(value);
}
phasechord::CalibrationKind CalibrationName(const char* name) {
  if (!std::strcmp(name,"r")) return phasechord::CalibrationKind::kResistance;
  if (!std::strcmp(name,"l")) return phasechord::CalibrationKind::kInductance;
  if (!std::strcmp(name,"commutation")) return phasechord::CalibrationKind::kCommutation;
  if (!std::strcmp(name,"encoder")) return phasechord::CalibrationKind::kEncoderCorrection;
  if (!std::strcmp(name, "encoder_refine"))
    return phasechord::CalibrationKind::kEncoderRefine;
  if (!std::strcmp(name,"cogging")) return phasechord::CalibrationKind::kCogging;
  return phasechord::CalibrationKind::kNone;
}
#if PHASECHORD_AUDIO
// 锁外完成单音预算开方预检与步进预计算，避免阻塞 40 kHz 快环；
// 非叠加状态预检失败时回退 Dispatch，保持配置/板层/状态优先的报错顺序。
bool DispatchTone(phasechord::AxisRequest& request,
                  const char** blocker = nullptr) {
  const uint32_t mask = G431_AxisLock();
  const auto snap = axis.ToneSnapshot();
  G431_ControlUnlock(mask);
  phasechord::PreparedTone prepared{};
  if (const char* reason = axis.PrepareTone(request, snap, prepared)) {
    if (snap.state_allows_overlay) {
      if (blocker) {
        *blocker = reason;
      }
      return false;
    }
    request.prepared_tone = nullptr;
    return Dispatch(request, blocker);
  }
  request.prepared_tone = &prepared;
  return Dispatch(request, blocker);
}

// 到点时提交序列的下一个音；被拒即取消序列并返回 false。
// 没有到点的音时返回 true。
bool AdvanceMelody(const char** blocker = nullptr) {
  if (!melody.playing()) {
    return true;
  }
  phasechord::ToneSequencer::Request note;
  const uint32_t mask = G431_AxisLock();
  const bool tone_active = axis.status().tone_active;
  G431_ControlUnlock(mask);
  if (!melody.Poll(TIM2->CNT, G431_TIM2_HZ, tone_active, note)) {
    return true;
  }
  phasechord::AxisRequest request{phasechord::AxisRequestKind::kTone};
  request.tone_channel = phasechord::ToneSequencer::kChannel;
  request.tone_hz = note.hz;
  request.tone_v = note.volts;
  request.duration_ms = note.duration_ms;
  if (DispatchTone(request, blocker)) {
    return true;
  }
  melody.Cancel();
  return false;
}
#endif
bool StartName(const char* name, phasechord::AxisRequest& request) {
  if (!std::strcmp(name,"current")) request.kind = phasechord::AxisRequestKind::kStartCurrent;
  else if (!std::strcmp(name,"position")) request.kind = phasechord::AxisRequestKind::kStartPosition;
  else if (!std::strcmp(name, "impedance"))
    request.kind = phasechord::AxisRequestKind::kStartImpedance;
  else if (!std::strcmp(name, "open_loop"))
    request.kind = phasechord::AxisRequestKind::kStartOpenLoop;
  else return false;
  return true;
}
#if PHASECHORD_CONTROL_HISTORY
// 显式留在 Flash 且不内联进 .ccmfunc，避免诊断构建超出 10 KiB CCMRAM。
PHASECHORD_COLD_FLASH void RecordControlHistory(
    const G431_Snapshot& sample, const phasechord::AxisStatus& status,
    bool committed) {
  ControlHistory_Sample entry{};
  entry.cycle = sample.cycle;
  entry.tick = sample.current_tick_valid ? sample.current_tick : TIM2->CNT;
  entry.encoder_raw = sample.encoder_raw;
  entry.deadline_margin_ticks =
      committed ? static_cast<uint16_t>(sample.deadline_margin_ticks > 0xffffu
                                            ? 0xffffu
                                            : sample.deadline_margin_ticks)
                : 0u;
  entry.state = static_cast<uint8_t>(status.state);
  entry.axis_fault = static_cast<uint8_t>(status.fault);
  entry.board_fault = static_cast<uint8_t>(G431_IO_GetFault());
  const bool current_valid = sample.phase[G431_PHASE_A].current_valid &&
                             sample.phase[G431_PHASE_B].current_valid;
  entry.flags = static_cast<uint8_t>(
      (sample.pwm_enabled ? CONTROL_HISTORY_FLAG_PWM_ENABLED : 0u) |
      (sample.encoder_valid ? CONTROL_HISTORY_FLAG_ENCODER_VALID : 0u) |
      (current_valid ? CONTROL_HISTORY_FLAG_CURRENT_VALID : 0u) |
      (status.current.voltage_limited ? CONTROL_HISTORY_FLAG_VOLTAGE_LIMITED
                                      : 0u) |
      (status.current.current_limited ? CONTROL_HISTORY_FLAG_CURRENT_LIMITED
                                      : 0u) |
      (committed ? CONTROL_HISTORY_FLAG_COMMITTED : 0u) |
      (sample.current_tick_valid ? CONTROL_HISTORY_FLAG_TICK_VALID : 0u) |
      (sample.encoder_prefetched ? CONTROL_HISTORY_FLAG_PREFETCHED : 0u));
  entry.ia_a = sample.phase[G431_PHASE_A].amps;
  entry.ib_a = sample.phase[G431_PHASE_B].amps;
  entry.id_a = status.current.id_a;
  entry.iq_a = status.current.iq_a;
  entry.iq_target_a = status.current.iq_target_a;
  entry.vd_v = status.current.vd_v;
  entry.vq_v = status.current.vq_v;
  entry.velocity_turns_s = status.position.velocity_turns_s;
  CONTROL_HISTORY_RECORD(&entry);
}
#endif
}  // namespace

extern "C" PHASECHORD_FG_OPT void Axis_Init(void) {
  HAL_NVIC_SetPriority(PendSV_IRQn, G431_OUTER_IRQ_PRIORITY, 0);
  config_loaded = phasechord::ConfigLoad(flash, config);
  started = G431_IO_Start();
  if (started) { config_error = !ApplyConfig(); }
  (void)Can_Init(config.can_node_id, config.can_fd != 0);
  Console_Init();
}

extern "C" PHASECHORD_FG_OPT void Axis_Poll(void) {
  const uint32_t mask = G431_ControlLock();
  const auto board = G431_IO_Poll();
  const bool faulted = axis.status().state == phasechord::AxisState::kFault;
  const bool lost_sample = board.stale && (axis.status().position.valid ||
                                           (!axis.idle() && !faulted));
  const bool zero_finished = zero_requested && !board.zero_active;
  G431_Snapshot current;
  if ((!faulted && board.fault != G431_FAULT_NONE) || lost_sample ||
      zero_finished) {
    G431_IO_GetSnapshot(&current);
    if (!faulted && current.fault != G431_FAULT_NONE) {
      axis.Trip(phasechord::AxisFault::kBoard, current);
    }
    if (lost_sample) {
      axis.InvalidateSample(current);
    }
    if (!faulted && axis.status().state == phasechord::AxisState::kFault) {
      G431_IO_DisableOutputs();
      FreezeHistoryIfFaulted(axis.status(), current.fault);
    }
  }
  G431_ControlUnlock(mask);
  if (zero_finished) {
    CopyOffsets(current);
    config_error = !ConfigureBreak();
    zero_requested = false;
  }
  // 校准完成且空闲时应用结果并重配板层。
  if (axis.idle() && axis.ConsumeCalibration(config)) { config_error = !ApplyConfig(); }
#if PHASECHORD_AUDIO
  if (axis.audio_active() &&
      TIM2->CNT - audio_last_packet_tick >= kAudioStreamTimeoutTicks) {
    phasechord::AxisRequest stop_audio{phasechord::AxisRequestKind::kAudioStop};
    (void)Dispatch(stop_audio);
  }
  (void)AdvanceMelody();
#endif
  Can_Poll();
  Console_Poll();
}

extern "C" bool G431_IO_OnEncoderObservation(uint16_t raw,
                                             uint32_t encoder_tick,
                                             bool valid) {
  return axis.ObserveEncoder(raw, encoder_tick, valid);
}

extern "C" bool G431_IO_EncoderNeedsSync(void) {
  return axis.calibration_needs_sync_encoder();
}

extern "C" bool G431_IO_RequireEncoder(void) {
  return axis.status().state != phasechord::AxisState::kOpenLoop;
}

// 采样钩子在原生 CCM SRAM
// 推进估计、控制与保护。前台按需查询状态，波形由外部示波器测量。
// 板层保护拒绝开桥或提交时，锁存故障并关桥。
extern "C" PHASECHORD_FAST_LOOP_FUNC void G431_IO_OnSample(
    const G431_Snapshot* sample) {
  const bool calibrating =
      axis.status().state == phasechord::AxisState::kCalibration;
#if PHASECHORD_CONTROL_HISTORY
  bool committed = false;
#endif
  const auto output = axis.Step(*sample, HardwareSinCos);
  if (output.disable) { G431_IO_DisableOutputs(); }
  else if (output.enable) {
    if (!G431_IO_EnableOutputs()) {
      axis.Trip(G431_IO_GetFault() == G431_FAULT_NONE ? phasechord::AxisFault::kControl : phasechord::AxisFault::kBoard, *sample);
      G431_IO_DisableOutputs();
    }
  } else if (output.commit) {
    if (!G431_IO_CommitPwm(sample->cycle, output.duty_a, output.duty_b,
                           output.duty_c)) {
      axis.Trip(G431_IO_GetFault() == G431_FAULT_NONE
                    ? phasechord::AxisFault::kControl
                    : phasechord::AxisFault::kBoard,
                *sample);
      G431_IO_DisableOutputs();
    } else {
#if PHASECHORD_CONTROL_HISTORY
      committed = true;
#endif
#if PHASECHORD_DEFER_POSITION_OUTER
      if (output.advance_position_outer) {
        const auto dispatch =
            axis.ScheduleOuterAfterPwmCommit(*sample, G431_IO_GetFault());
        if (dispatch == phasechord::AxisController::OuterDispatch::kFault) {
          G431_IO_DisableOutputs();
        } else if (dispatch ==
                   phasechord::AxisController::OuterDispatch::kScheduled) {
          SCB->ICSR = SCB_ICSR_PENDSVSET_Msk;
        }
      }
#endif
    }
  }
  if (calibrating) {
    axis.UpdateCalibrationProgress();
  }
#if PHASECHORD_CONTROL_HISTORY
  RecordControlHistory(*sample, axis.status(), committed);
#endif
}

extern "C" void Axis_HandleOuterIrq(void) {
#if PHASECHORD_DEFER_POSITION_OUTER
  phasechord::AxisController::OuterLoopResult result{};
  if (!axis.ComputeScheduledOuter(result)) {
    return;
  }
  const uint32_t mask = G431_AxisLock();
  const bool ok = axis.CommitScheduledOuter(result);
  if (!ok) {
    G431_IO_DisableOutputs();
#if PHASECHORD_CONTROL_HISTORY
    FreezeHistoryIfFaulted(axis.status(), G431_IO_GetFault());
#endif
  }
  G431_ControlUnlock(mask);
#endif
}

// STATUS 由 CAN 层回报状态，不进入控制器，因此不会刷新远程命令时限。
extern "C" bool Axis_CanCommand(uint8_t opcode, float value,
                                const uint8_t args[3]) {
  phasechord::AxisRequest r{phasechord::AxisRequestKind::kHeartbeat};
  r.value = value; r.remote = true;
  switch (opcode) {
    case CAN_STATUS: return true;
    case CAN_STOP: r.kind = phasechord::AxisRequestKind::kStop; break;
    case CAN_ESTOP: r.kind = phasechord::AxisRequestKind::kEmergencyStop; break;
    case CAN_IQ: r.kind = phasechord::AxisRequestKind::kCurrentTarget; break;
    case CAN_MOVE: r.kind = phasechord::AxisRequestKind::kMove; break;
    case CAN_START_CURRENT: r.kind = phasechord::AxisRequestKind::kStartCurrent; break;
    case CAN_START_POSITION: r.kind = phasechord::AxisRequestKind::kStartPosition; break;
    case CAN_START_IMPEDANCE:
      r.kind = phasechord::AxisRequestKind::kStartImpedance;
      break;
    case CAN_CLEAR: r.kind = phasechord::AxisRequestKind::kClear; break;
    case CAN_HEARTBEAT: break;
    case CAN_REFERENCE: r.kind = phasechord::AxisRequestKind::kSetPositionReference; break;
    case CAN_TORQUE_FF: r.kind = phasechord::AxisRequestKind::kFeedforwardTorque; break;
    case CAN_VELOCITY: r.kind = phasechord::AxisRequestKind::kVelocity; break;
    case CAN_TONE:
#if PHASECHORD_AUDIO
      // 字节依次为通道、10 mV 一格的幅值、10 ms 一格的时长；
      // 幅值为 0
      // 表示停止全部通道；有效单音仅在控制器受理后才取代正在进行的序列。
      if (args[1] == 0U) {
        melody.Cancel();
        r.kind = phasechord::AxisRequestKind::kToneStop;
      } else {
        r.kind = phasechord::AxisRequestKind::kTone;
        r.tone_channel = args[0];
        r.tone_hz = value;
        r.tone_v = args[1] * 0.01f;
        r.duration_ms = args[2] * 10U;
      }
      break;
#else
      return false;
#endif
    default: return false;
  }
  const bool accepted = Dispatch(r);
#if PHASECHORD_AUDIO
  if (accepted && r.kind == phasechord::AxisRequestKind::kTone) {
    melody.Cancel();
  }
#endif
  return accepted;
}
// 五字段更新与反馈采样在同一控制锁内，编码放到锁外，避免阻塞采样中断。
extern "C" bool Axis_CanImpedanceCommand(
    const CanImpedanceCommand* command,
    uint8_t reply[CAN_IMPEDANCE_FEEDBACK_SIZE]) {
  phasechord::AxisRequest request{
      phasechord::AxisRequestKind::kImpedanceTarget};
  request.impedance = {command->position_rad, command->velocity_rad_s,
                       command->stiffness_nm_per_rad,
                       command->damping_nm_s_per_rad,
                       command->feedforward_torque_nm};
  request.remote = true;
  G431_Snapshot sample{};
  const uint32_t mask = G431_AxisLock();
  const auto request_sample = GetRequestSample();
  // 阻抗请求只使用捕获时刻更新时限，反馈直接使用完整的轻量投影。
  sample.current_tick = request_sample.current_tick;
  const bool accepted = axis.Request(request, sample);
  const auto& status = axis.status();
  if (axis.idle() || status.state == phasechord::AxisState::kFault) {
    G431_IO_DisableOutputs();
    FreezeHistoryIfFaulted(status, G431_IO_GetFault());
  }
  const auto feedback =
      phasechord::MakeCanImpedanceFeedback(status, request_sample, accepted);
  G431_ControlUnlock(mask);
  CanImpedance_EncodeFeedback(&feedback, reply);
  return accepted;
}

// Iq 取状态缓存中的电流环读数；字节 2、3 留给 CAN 层填命令回执。
extern "C" void Axis_CanFeedback(uint8_t data[8]) {
  const auto o = Observe();
  data[0] = static_cast<uint8_t>(o.axis.state);
  data[1] = static_cast<uint8_t>(o.axis.fault);
  data[2] = data[3] = 0;
  const float iq = o.axis.current.iq_a;
  uint32_t bits;
  std::memcpy(&bits, &iq, sizeof(bits));
  for (unsigned i = 0; i < 4; ++i) { data[i+4] = static_cast<uint8_t>(bits >> (8*i)); }
}

extern "C" PHASECHORD_FG_OPT void Axis_Command(const char* line, char* reply,
                                               size_t capacity) {
  // 先交给配置传输通道；它不处理时才按普通命令解析。
  if (config_transfer.Handle(line, reply, capacity, config, ConfigTransferReady, ApplyTransferredConfig)) { return; }
  const Command c = Command_Parse(line);
  phasechord::AxisRequest request{phasechord::AxisRequestKind::kHeartbeat};
  request.remote = true;
  request.value = c.values[0];
  bool ok = false;
  const char* blocker = nullptr;
  switch (c.kind) {
    case COMMAND_HELP:
#if PHASECHORD_AUDIO
      std::snprintf(
          reply, capacity,
          "{\"ok\":true,\"commands\":\"info status zero get set save load "
          "defaults start current|position|open_loop|impedance ready "
          "current|position|open_loop|impedance|pwm|tone|audio|r|l|commutation|"
          "encoder|cogging "
          "reference turns motion torque_ff Nm iq open_loop V Hz impedance q w "
          "Kp Kd ff move velocity ref sine|tri|chirp pos|vel ...|ff 0|1|stop "
          "stop estop clear ping "
          "pwm a b c ms cal status|r|l|commutation|encoder|cogging inject "
          "adc|spi|overrun|break "
          "timing status|reset history status|read|reset telemetry "
          "status|on|off stream status|on|off "
          "crash status|clear "
          "tone ch Hz V ms|stop|play startup|done|alert V "
          "audio start sample_hz V [q|d] [min_hz]|stop|status\"}\n");
#else
      std::snprintf(
          reply, capacity,
          "{\"ok\":true,\"commands\":\"info status zero get set save load "
          "defaults start current|position|open_loop|impedance ready "
          "current|position|open_loop|impedance|pwm|r|l|commutation|"
          "encoder|cogging "
          "reference turns motion torque_ff Nm iq open_loop V Hz impedance q w "
          "Kp Kd ff move velocity ref sine|tri|chirp pos|vel ...|ff 0|1|stop "
          "stop estop clear ping "
          "pwm a b c ms cal status|r|l|commutation|encoder|cogging inject "
          "adc|spi|overrun|break "
          "timing status|reset history status|read|reset telemetry "
          "status|on|off stream status|on|off "
          "crash status|clear\"}\n");
#endif
      return;
    case COMMAND_INFO: {
      const auto* uid = reinterpret_cast<volatile const uint32_t*>(UID_BASE);
      phasechord::AxisInfo info{DBGMCU->IDCODE,
                                SystemCoreClock,
                                G431_TIM2_HZ,
                                {uid[0], uid[1], uid[2]}};
      info.pwm_latch_next_peak =
          G431_IO_GetPwmLatchMode() == G431_PWM_LATCH_NEXT_PEAK;
      info.defer_position_outer = PHASECHORD_DEFER_POSITION_OUTER;
      info.cache_modulation = PHASECHORD_CACHE_MODULATION;
      // 保留该字段，用于和仍使用 RRDY 轮询的旧固件区分。
      info.cordic_blocking_read = true;
      info.cordic_precision_cycles = PHASECHORD_CORDIC_PRECISION_CYCLES;
      info.control_profile = PHASECHORD_CONTROL_PROFILE;
      info.control_history = PHASECHORD_CONTROL_HISTORY;
      info.encoder_async = PHASECHORD_ENCODER_ASYNC;
      info.audio = PHASECHORD_AUDIO != 0;
      // 应用配置失败时不把 RAM 中待应用的参数当作运行时序。
      if (started && !config_error) {
        info.pwm_latch_offset_ticks = G431_IO_GetPwmLatchOffsetTicks();
        info.pwm_cutoff_offset_ticks = G431_IO_GetPwmCutoffOffsetTicks();
      }
      (void)phasechord::FormatAxisInfoReply(info, reply, capacity);
      return;
    }
    case COMMAND_CRASH:
      if (!std::strcmp(c.name, "status")) {
        CrashSnapshot crash;
        CrashRecord_GetSnapshot(&crash);
        (void)phasechord::FormatCrashStatusReply(crash, reply, capacity);
        return;
      }
      CrashRecord_ClearSaved();
      ok = true;
      break;
    case COMMAND_HISTORY:
      if (!std::strcmp(c.name, "status")) {
#if PHASECHORD_CONTROL_HISTORY
        {
          ControlHistory_Status history_status;
          const uint32_t mask = G431_AxisLock();
          ControlHistory_GlobalGetStatus(G431_TIM2_HZ, &history_status);
          G431_ControlUnlock(mask);
          (void)phasechord::FormatHistoryStatusReply(&history_status, reply,
                                                     capacity);
        }
#else
        (void)phasechord::FormatHistoryStatusReply(nullptr, reply, capacity);
#endif
        return;
      }
      if (!std::strcmp(c.name, "read")) {
#if PHASECHORD_CONTROL_HISTORY
        {
          ControlHistory_Page page;
          const auto offset = static_cast<size_t>(c.values[0]);
          const auto read_count = static_cast<size_t>(c.values[1]);
          const uint32_t mask = G431_AxisLock();
          ControlHistory_GlobalCopyPage(offset, read_count, &page);
          G431_ControlUnlock(mask);
          if (phasechord::FormatHistoryReadReply(&page, reply, capacity)) {
            return;
          }
          blocker = "history_format";
        }
#else
        blocker = "history_disabled";
#endif
        break;
      }
#if PHASECHORD_CONTROL_HISTORY
      {
        const uint32_t mask = G431_AxisLock();
        if (axis.idle()) {
          G431_Snapshot sample;
          G431_IO_GetSnapshot(&sample);
          if (!sample.pwm_enabled && !sample.pwm_armed) {
            ControlHistory_GlobalReset();
            ok = true;
          }
        }
        G431_ControlUnlock(mask);
        if (!ok) {
          blocker = "requires_idle_pwm_off";
        }
      }
#else
      blocker = "history_disabled";
#endif
      break;
    case COMMAND_TIMING:
      if (!std::strcmp(c.name, "status")) {
#if PHASECHORD_CONTROL_PROFILE
        ControlProfile_Snapshot stats;
        const uint32_t mask = G431_AxisLock();
        ControlProfile_GetSnapshot(&stats);
        G431_ControlUnlock(mask);
        (void)phasechord::FormatTimingStatusReply(&stats, reply, capacity);
#else
        (void)phasechord::FormatTimingStatusReply(nullptr, reply, capacity);
#endif
        return;
      }
#if PHASECHORD_CONTROL_PROFILE
      {
        const uint32_t mask = G431_AxisLock();
        if (axis.idle()) {
          G431_Snapshot sample;
          G431_IO_GetSnapshot(&sample);
          if (!sample.pwm_enabled && !sample.pwm_armed) {
            ControlProfile_Reset();
            ok = true;
          }
        }
        G431_ControlUnlock(mask);
        if (!ok) {
          blocker = "requires_idle_pwm_off";
        }
      }
#else
      blocker = "timing_disabled";
#endif
      break;
    case COMMAND_TELEMETRY:
      if (!std::strcmp(c.name, "on")) {
        Can_SetPeriodicFeedback(true);
      } else if (!std::strcmp(c.name, "off")) {
        Can_SetPeriodicFeedback(false);
      }
      std::snprintf(reply, capacity,
                    "{\"ok\":true,\"can_periodic\":%s,\"period_ms\":100}\n",
                    Can_PeriodicFeedbackEnabled() ? "true" : "false");
      return;
    case COMMAND_STREAM: {
      if (!std::strcmp(c.name, "on")) {
        const uint32_t hz = c.values[0] >= 1.0f
                                ? static_cast<uint32_t>(c.values[0])
                                : static_cast<uint32_t>(STREAM_DEFAULT_HZ);
        stream_enabled = true;
        stream_hz = hz;
        stream_period_ticks = G431_TIM2_HZ / hz;
        stream_has_sent = false;
        stream_seq = 0;
      } else if (!std::strcmp(c.name, "off")) {
        stream_enabled = false;
        stream_hz = 0;
        stream_period_ticks = 0;
        stream_has_sent = false;
      }
      std::snprintf(reply, capacity,
                    "{\"ok\":true,\"enabled\":%s,\"hz\":%lu}\n",
                    stream_enabled ? "true" : "false",
                    static_cast<unsigned long>(stream_hz));
      return;
    }
    case COMMAND_READY:
      // 查询前置条件，不检查具体 PWM 参数，也不是台架或实板安全批准。
      if (!std::strcmp(c.name, "pwm")) {
        request.kind = phasechord::AxisRequestKind::kPwmTest;
      } else if (!std::strcmp(c.name, "tone")) {
        request.kind = phasechord::AxisRequestKind::kTone;
      } else if (!std::strcmp(c.name, "audio")) {
        request.kind = phasechord::AxisRequestKind::kAudioStart;
      } else if (!StartName(c.name, request)) {
        request.kind = phasechord::AxisRequestKind::kCalibrate;
        request.calibration = CalibrationName(c.name);
        if (request.calibration == phasechord::CalibrationKind::kNone) { blocker = "unknown_action"; break; }
      }
      (void)phasechord::FormatAxisReadyReply(QueryReady(request), reply,
                                             capacity);
      return;
    case COMMAND_STATUS: {
      const auto o = Observe(); const auto& s = o.sample; const auto& a = o.axis;
      std::snprintf(
          reply, capacity,
          "{\"ok\":true,\"state\":\"%s\",\"fault\":%u,\"board_fault\":%u,"
          "\"started\":%u,\"config_loaded\":%u,\"config_error\":%u,"
          "\"outer_loop_mode\":%lu,"
          "\"cycle\":%lu,\"tick\":%lu,\"pwm\":%u,\"armed\":%u,\"fresh\":%u,"
          "\"pwm_hz\":%.3f,\"pwm_dt\":%.9f,"
          "\"raw\":[%u,%u,%u],\"raw_valid\":[%u,%u,%u],\"current_valid\":[%u,%"
          "u,%u],\"adc_range\":[%lu,%lu],\"zero\":[%u,%u,%u],\"zero_active\":%"
          "u,\"amps\":[%.5f,%.5f,%.5f],"
          "\"encoder\":%u,\"encoder_valid\":%u,\"position_whole\":%lld,"
          "\"position_turn\":%.7f,\"position_valid\":%u,\"velocity\":%.5f,"
          "\"id\":%.5f,\"iq\":%.5f,\"iq_ref\":%.5f,\"vd\":%.5f,\"vq\":%.5f,"
          "\"voltage_limited\":%u,\"current_limited\":%u,"
          "\"cal_progress\":%.4f,\"cal_failure\":%u,\"adc_errors\":%lu,\"spi_"
          "errors\":%lu,\"timing_errors\":%lu,\"parity_errors\":%lu,\"magnet_"
          "errors\":%lu,"
          "\"isr_cycles\":%lu,\"max_isr_cycles\":%lu,\"deadline_margin\":%lu,"
          "\"min_deadline_margin\":%lu,\"overruns\":%lu,"
          "\"uart_errors\":%lu,\"can_errors\":%lu,\"can_telemetry\":%u,"
          "\"continuity_losses\":%lu,"
          "\"fault_cycle\":%lu,\"fault_tick\":%lu,\"fault_ia\":%.5f,\"fault_"
          "ib\":%.5f,\"fault_encoder\":%u,"
          "\"encoder_prefetched\":%u,\"tone\":%u}\n",
          phasechord::AxisStateName(a.state), (unsigned)a.fault,
          (unsigned)s.fault, started, config_loaded, config_error,
          (unsigned long)config.outer_loop_mode, (unsigned long)s.cycle,
          (unsigned long)s.current_tick, s.pwm_enabled, s.pwm_armed, o.fresh,
          (double)s.pwm_hz, (double)s.pwm_dt, s.phase[0].raw, s.phase[1].raw,
          s.phase[2].raw, s.phase[0].raw_valid, s.phase[1].raw_valid,
          s.phase[2].raw_valid, s.phase[0].current_valid,
          s.phase[1].current_valid, s.phase[2].current_valid,
          (unsigned long)config.adc_min_counts,
          (unsigned long)config.adc_max_counts, s.phase[0].zero_valid,
          s.phase[1].zero_valid, s.phase[2].zero_valid, s.zero_active,
          (double)s.phase[0].amps, (double)s.phase[1].amps,
          (double)s.phase[2].amps, s.encoder_raw, s.encoder_valid && o.fresh,
          (long long)a.position.whole_turns,
          (double)a.position.fractional_turns, a.position.valid,
          (double)a.position.velocity_turns_s, (double)a.current.id_a,
          (double)a.current.iq_a, (double)a.current.iq_target_a,
          (double)a.current.vd_v, (double)a.current.vq_v,
          a.current.voltage_limited, a.current.current_limited,
          (double)a.calibration_progress, (unsigned)a.calibration_failure,
          (unsigned long)s.adc_errors, (unsigned long)s.spi_errors,
          (unsigned long)s.timing_errors, (unsigned long)s.parity_errors,
          (unsigned long)s.magnet_errors, (unsigned long)s.isr_cycles,
          (unsigned long)s.max_isr_cycles,
          (unsigned long)s.deadline_margin_ticks,
          (unsigned long)s.min_deadline_margin_ticks, (unsigned long)s.overruns,
          (unsigned long)Console_RxErrors(), (unsigned long)Can_Errors(),
          Can_PeriodicFeedbackEnabled() ? 1U : 0U,
          (unsigned long)a.continuity_losses, (unsigned long)a.fault_cycle,
          (unsigned long)a.fault_tick, (double)a.fault_ia, (double)a.fault_ib,
          a.fault_encoder, static_cast<unsigned>(s.encoder_prefetched),
          (a.tone_active || a.audio_active) ? 1U : 0U);
      return;
    }
    case COMMAND_MOTION: {
      const auto o = Observe();
      const auto& a = o.axis;
      std::snprintf(reply, capacity,
        "{\"ok\":true,\"reference_valid\":%u,\"referenced_position_turns\":%.9g,"
        "\"reference_velocity_turns_s\":%.9g,\"reference_acceleration_turns_s2\":%.9g,"
        "\"position_error_turns\":%.9g,\"velocity_error_turns_s\":%.9g}\n",
        a.position_reference_valid && o.fresh, (double)a.referenced_position_turns,
        (double)a.reference_velocity_turns_s, (double)a.reference_acceleration_turns_s2,
        (double)a.following_position_error_turns, (double)a.following_velocity_error_turns_s);
      return;
    }
    case COMMAND_GET: {
      float value;
      if (phasechord::ConfigGet(config,c.name,value)) {
        std::snprintf(reply,capacity,"{\"ok\":true,\"key\":\"%s\",\"value\":%.9g}\n",c.name,(double)value); return;
      }
      break;
    }
    case COMMAND_SET: {
      // 配置校验或应用失败时尝试恢复旧配置；后续 CAN 初始化失败不回滚。
      if (!axis.idle() || axis.calibration_pending() || zero_requested) { break; }
      const auto previous = config;
      ok = phasechord::ConfigSet(config, c.name, c.values[0]) && ApplyConfig();
      if (!ok) {
        config = previous;
        (void)ApplyConfig();
      } else if (!std::strcmp(c.name, "can_node_id") ||
                 !std::strcmp(c.name, "can_fd")) {
        ok = Can_Init(config.can_node_id, config.can_fd != 0);
      }
      break;
    }
    case COMMAND_ZERO:
      // 关桥不保证实际电流为零，发出 zero 前应先确认；结果由 Axis_Poll 收尾。
      ok = axis.idle() && !axis.calibration_pending() && G431_IO_RequestZero(); zero_requested |= ok; break;
    case COMMAND_SAVE:
      if (axis.idle() && !axis.calibration_pending() && !zero_requested && G431_IO_Pause()) {
        // Flash 操作会中断编码器跟踪；单圈传感器无法恢复丢失的圈数。
        G431_Snapshot paused_sample;
        G431_IO_GetSnapshot(&paused_sample);
        axis.InvalidateSample(paused_sample);
        ok = phasechord::ConfigSave(flash,config); ok = G431_IO_Resume() && ok;
      }
      break;
    case COMMAND_LOAD:
    case COMMAND_DEFAULTS:
      if (axis.idle() && !axis.calibration_pending() && !zero_requested && G431_IO_Pause()) {
        config_loaded = c.kind == COMMAND_LOAD && phasechord::ConfigLoad(flash,config);
        if (c.kind == COMMAND_DEFAULTS) { config = {}; }
        ok = ApplyConfig() && (c.kind == COMMAND_DEFAULTS || config_loaded);
        (void)Can_Init(config.can_node_id, config.can_fd != 0);
      }
      break;
    case COMMAND_START:
      if (!StartName(c.name, request)) { blocker = "unknown_action"; break; }
      ok = Dispatch(request, &blocker); break;
    case COMMAND_IQ: request.kind = phasechord::AxisRequestKind::kCurrentTarget; ok=Dispatch(request); break;
    case COMMAND_OPEN_LOOP:
      request.kind = phasechord::AxisRequestKind::kOpenLoopTarget;
      request.value = c.values[0];
      request.elec_hz = c.values[1];
      ok = Dispatch(request);
      break;
    case COMMAND_IMPEDANCE: {
      request.kind = phasechord::AxisRequestKind::kImpedanceTarget;
      request.impedance = {c.values[0], c.values[1], c.values[2], c.values[3],
                           c.values[4]};
      G431_Snapshot sample{};
      const uint32_t mask = G431_AxisLock();
      const auto request_sample = GetRequestSample();
      sample.current_tick = request_sample.current_tick;
      const bool accepted = axis.Request(request, sample, &blocker);
      const auto& status = axis.status();
      if (axis.idle() || status.state == phasechord::AxisState::kFault) {
        G431_IO_DisableOutputs();
        FreezeHistoryIfFaulted(status, G431_IO_GetFault());
      }
      const auto feedback = phasechord::MakeCanImpedanceFeedback(
          status, request_sample, accepted);
      G431_ControlUnlock(mask);
      if (!phasechord::FormatImpedanceCommandReply(feedback, blocker, reply,
                                                   capacity)) {
        Ack(reply, capacity, accepted);
      }
      return;
    }
    case COMMAND_REFERENCE: request.kind = phasechord::AxisRequestKind::kSetPositionReference; ok=Dispatch(request); break;
    case COMMAND_FEEDFORWARD: request.kind = phasechord::AxisRequestKind::kFeedforwardTorque; ok=Dispatch(request); break;
    case COMMAND_MOVE:
      request.kind = phasechord::AxisRequestKind::kMove;
      ok = Dispatch(request, &blocker);
      break;
    case COMMAND_VELOCITY:
      request.kind = phasechord::AxisRequestKind::kVelocity;
      ok = Dispatch(request, &blocker);
      break;
    case COMMAND_REF: {
      request.kind = phasechord::AxisRequestKind::kReferenceCurve;
      auto& cfg = request.ref_curve.config;
      cfg.kind = static_cast<phasechord::ReferenceCurveKind>(c.ref_kind);
      cfg.mode = static_cast<phasechord::ReferenceCurveMode>(c.ref_mode);
      cfg.amplitude = c.values[0];
      if (cfg.kind == phasechord::ReferenceCurveKind::kChirp) {
        cfg.start_hz = c.values[1];
        cfg.end_hz = c.values[2];
        cfg.duration_s = c.values[3];
        cfg.bias = (cfg.mode == phasechord::ReferenceCurveMode::kVelocity)
                       ? c.values[4]
                       : 0.0f;
      } else {
        cfg.freq_hz = c.values[1];
        cfg.bias = (cfg.mode == phasechord::ReferenceCurveMode::kVelocity)
                       ? c.values[2]
                       : 0.0f;
      }
      request.ref_curve.feedforward = c.ref_ff != 0U;
      // 校验与派生常量计算放在轴锁外，避免浮点除法阻塞 40 kHz 快环。
      phasechord::ReferenceCurveGenerator::Prepared prepared{};
      if (const char* reason =
              phasechord::ReferenceCurveGenerator::Prepare(cfg, prepared)) {
        blocker = reason;
        break;
      }
      request.ref_curve.prepared = &prepared;
      ok = Dispatch(request, &blocker);
      break;
    }
    case COMMAND_REF_FF:
      request.kind = phasechord::AxisRequestKind::kReferenceFeedforward;
      request.ref_curve.feedforward = c.ref_ff != 0U;
      ok = Dispatch(request, &blocker);
      break;
    case COMMAND_REF_STOP:
      request.kind = phasechord::AxisRequestKind::kReferenceStop;
      ok = Dispatch(request, &blocker);
      break;
    case COMMAND_STOP:
      G431_IO_ZeroCancel(); request.kind=phasechord::AxisRequestKind::kStop; ok=Dispatch(request); break;
    case COMMAND_ESTOP: request.kind=phasechord::AxisRequestKind::kEmergencyStop; ok=Dispatch(request); break;
    case COMMAND_CLEAR: request.kind=phasechord::AxisRequestKind::kClear; ok=Dispatch(request); break;
    case COMMAND_PING: ok=Dispatch(request); break;
    case COMMAND_PWM:
      // 转成整数毫秒前拒绝小数；非零时长与占空比由控制器检查。
      if (!Integer(c.values[3],10000) || !(config.trip_current_a > 0.0f)) break;
      request.kind=phasechord::AxisRequestKind::kPwmTest; request.duration_ms=(uint32_t)c.values[3];
      for(unsigned i=0;i<3;++i) request.duty[i]=c.values[i];
      ok=Dispatch(request); break;
    case COMMAND_CALIBRATE:
      if (!std::strcmp(c.name,"status")) {
        phasechord::ResistanceDiagnostics d;
        phasechord::CalibrationMotionDiagnostics motion;
        static_assert(sizeof(motion) % sizeof(uint32_t) == 0);
        // 在控制锁内拷贝，避免与快环并发读写。
        const uint32_t mask = G431_AxisLock();
        G431_CopyAligned(&d, &axis.resistance_diagnostics(), sizeof(d));
        G431_CopyAligned(&motion, &axis.calibration_motion_diagnostics(),
                         sizeof(motion));
        G431_ControlUnlock(mask);
        (void)phasechord::FormatCalibrationStatusReply(d, motion, reply,
                                                       capacity);
        return;
      }
      request.kind=phasechord::AxisRequestKind::kCalibrate; request.calibration=CalibrationName(c.name);
      if (request.calibration == phasechord::CalibrationKind::kNone) { blocker = "unknown_action"; break; }
      ok=Dispatch(request, &blocker); break;
    case COMMAND_INJECT:
      if(!std::strcmp(c.name,"adc")) ok=G431_IO_InjectFault(G431_INJECT_MISSING_ADC);
      else if(!std::strcmp(c.name,"spi")) ok=G431_IO_InjectFault(G431_INJECT_MISSING_SPI);
      else if(!std::strcmp(c.name,"overrun")) ok=G431_IO_InjectFault(G431_INJECT_OVERRUN);
      else if(!std::strcmp(c.name,"break")) ok=G431_IO_InjectFault(G431_INJECT_BREAK);
      break;
#if PHASECHORD_AUDIO
    case COMMAND_TONE: {
      // 转成整数前拒绝小数通道和毫秒；量程由控制器检查并给出拒绝原因。
      if (!Integer(c.values[0], 255) || !Integer(c.values[3], 1000000)) break;
      request.kind = phasechord::AxisRequestKind::kTone;
      request.tone_channel = (unsigned)c.values[0];
      request.tone_hz = c.values[1];
      request.tone_v = c.values[2];
      request.duration_ms = (uint32_t)c.values[3];
      ok = DispatchTone(request, &blocker);
      if (ok) {
        // 确认新单音已被控制器受理后再取消进行中的提示音序列，防止非法请求误打断序列。
        melody.Cancel();
        const uint32_t mask = G431_AxisLock();
        const float elec_hz = axis.CurrentElecFrequencyHz();
        G431_ControlUnlock(mask);
        std::snprintf(
            reply, capacity,
            "{\"ok\":true,\"tone\":{\"channel\":%u,\"hz\":%.9g,\"v\":%.9g,"
            "\"ms\":%lu,\"ripple_a\":%.6g}}\n",
            request.tone_channel, (double)request.tone_hz,
            (double)request.tone_v, (unsigned long)request.duration_ms,
            (double)axis.ToneRippleA(request.tone_hz, request.tone_v, elec_hz));
        return;
      }
      break;
    }
    case COMMAND_TONE_PLAY: {
      const auto* found = phasechord::FindToneMelody(c.name);
      if (!found) {
        blocker = "tone_melody";
        break;
      }
      // 锁内只拷贝通道/速度快照；耗时的全部音符开方预检放到控制锁外完成。
      const uint32_t mask = G431_AxisLock();
      const auto snap = axis.ToneSnapshot();
      G431_ControlUnlock(mask);
      blocker = axis.ToneMelodyBlocker(*found, c.values[0], snap);
      if (blocker) break;
      melody.Start(*found, c.values[0]);
      ok = AdvanceMelody(&blocker);
      break;
    }
    case COMMAND_TONE_STOP:
      melody.Cancel();
      request.kind = phasechord::AxisRequestKind::kToneStop;
      ok = Dispatch(request);
      break;
    case COMMAND_AUDIO_START: {
      request.kind = phasechord::AxisRequestKind::kAudioStart;
      request.audio_sample_hz = c.values[0];
      request.tone_v = c.values[1];
      request.audio_d_axis = (c.name[0] == 'd');
      request.tone_hz = c.values[2];
      ok = Dispatch(request, &blocker);
      if (ok) {
        audio_last_packet_tick = TIM2->CNT;
        audio_feedback_last_tick = audio_last_packet_tick;
        audio_feedback_active = true;
        const uint32_t mask = G431_AxisLock();
        const float elec_hz = axis.CurrentElecFrequencyHz();
        G431_ControlUnlock(mask);
        std::snprintf(
            reply, capacity,
            "{\"ok\":true,\"audio\":{\"sample_hz\":%.9g,\"v\":%.9g,"
            "\"axis\":\"%s\",\"min_hz\":%.9g,\"capacity\":%u,\"prime\":%u,"
            "\"ripple_a\":%.6g}}\n",
            (double)request.audio_sample_hz, (double)request.tone_v,
            request.audio_d_axis ? "d" : "q", (double)request.tone_hz,
            (unsigned)phasechord::AudioStreamPlayer::kCapacity,
            (unsigned)phasechord::AudioStreamPlayer::kPrimeSamples,
            (double)axis.ToneRippleA(request.tone_hz, request.tone_v, elec_hz));
        return;
      }
      break;
    }
    case COMMAND_AUDIO_STOP:
      request.kind = phasechord::AxisRequestKind::kAudioStop;
      ok = Dispatch(request, &blocker);
      break;
    case COMMAND_AUDIO_STATUS: {
      const uint32_t mask = G431_AxisLock();
      const auto audio = axis.AudioSnapshot();
      G431_ControlUnlock(mask);
      const char* state_name =
          audio.state == phasechord::AudioStreamPlayer::State::kPriming
              ? "priming"
          : audio.state == phasechord::AudioStreamPlayer::State::kPlaying
              ? "playing"
          : audio.state == phasechord::AudioStreamPlayer::State::kReleasing
              ? "releasing"
              : "idle";
      std::snprintf(
          reply, capacity,
          "{\"ok\":true,\"active\":%u,\"state\":\"%s\",\"axis\":\"%s\","
          "\"buffered\":%u,\"capacity\":%u,\"last_seq\":%u,\"rx_packets\":%u,"
          "\"underruns\":%u,\"drops\":%u,\"thermal_scale\":%.4f}\n",
          audio.active ? 1U : 0U, state_name, audio.d_axis ? "d" : "q",
          (unsigned)audio.buffered_samples, (unsigned)audio.capacity_samples,
          (unsigned)audio.last_seq, (unsigned)audio.rx_packets,
          (unsigned)audio.underruns, (unsigned)audio.drops,
          (double)audio.thermal_scale);
      return;
    }
#else
    case COMMAND_TONE:
    case COMMAND_TONE_PLAY:
    case COMMAND_TONE_STOP:
    case COMMAND_AUDIO_START:
    case COMMAND_AUDIO_STOP:
    case COMMAND_AUDIO_STATUS:
      blocker = "audio_disabled";
      break;
#endif
    default: break;
  }
  if (!ok && blocker) {
    std::snprintf(reply, capacity, "{\"ok\":false,\"error\":\"%s\"}\n",
                  blocker);
  } else {
    Ack(reply,capacity,ok);
  }
}

#if PHASECHORD_AUDIO
extern "C" PHASECHORD_FG_OPT void Axis_AudioFrame(const char* line,
                                                  size_t length) {
  AudioStreamFrame frame;
  if (!AudioFrame_Decode(line, length, &frame)) {
    if (axis.audio_active()) {
      axis.RecordAudioDrop();
    }
    return;
  }
  int16_t decoded[AUDIO_ADPCM_MAX_SAMPLES];
  const size_t count =
      AudioFrame_DecodeSamples(&frame, decoded, AUDIO_ADPCM_MAX_SAMPLES);
  if (count == 0U) {
    if (axis.audio_active()) {
      axis.RecordAudioDrop();
    }
    return;
  }
  const bool eof = (frame.flags & AUDIO_FRAME_FLAG_EOF) != 0U;
  if (axis.PushAudioSamples(decoded, count, frame.seq, eof)) {
    audio_last_packet_tick = TIM2->CNT;
  }
}

extern "C" PHASECHORD_FG_OPT size_t
Axis_PollAudioFeedbackFrame(char* frame, size_t capacity) {
  if (!frame || capacity <= AUDIO_FEEDBACK_LINE_SIZE) {
    return 0;
  }
  const bool active = axis.audio_active();
  if (!active && !audio_feedback_active) {
    return 0;
  }
  const uint32_t now = TIM2->CNT;
  if (active && now - audio_feedback_last_tick < kAudioFeedbackPeriodTicks) {
    return 0;
  }
  audio_feedback_last_tick = now;
  const uint32_t mask = G431_AxisLock();
  const auto snap = axis.AudioSnapshot();
  G431_ControlUnlock(mask);
  if (!snap.active) {
    audio_feedback_active = false;
  }
  AudioFeedback fb{};
  fb.buffered_samples = snap.buffered_samples;
  fb.capacity_samples = snap.capacity_samples;
  fb.last_seq = snap.last_seq;
  fb.rx_packets = snap.rx_packets;
  fb.underruns = snap.underruns;
  fb.drops = snap.drops;
  fb.state = static_cast<uint8_t>(snap.state);
  fb.flags = (snap.active ? AUDIO_FB_FLAG_ACTIVE : 0U) |
             (snap.d_axis ? AUDIO_FB_FLAG_D_AXIS : 0U) |
             (snap.thermal_limited ? AUDIO_FB_FLAG_THERMAL_LIMITED : 0U) |
             (snap.voltage_limited ? AUDIO_FB_FLAG_VOLTAGE_LIMITED : 0U);
  const float scaled_q12 = snap.thermal_scale * 4096.0f + 0.5f;
  fb.rms_gain_q12 = static_cast<uint16_t>(
      scaled_q12 >= 4096.0f ? 4096.0f
                            : (scaled_q12 < 0.0f ? 0.0f : scaled_q12));
  return AudioFeedback_Encode(&fb, frame);
}
#endif

extern "C" PHASECHORD_FG_OPT size_t Axis_PollStreamFrame(char* frame,
                                                         size_t capacity) {
  if (!stream_enabled || !frame || capacity <= STREAM_LINE_SIZE ||
      stream_period_ticks == 0U) {
    return 0;
  }
  const uint32_t now = TIM2->CNT;
  if (stream_has_sent) {
    const uint32_t elapsed = now - stream_last_tick;
    if (elapsed < stream_period_ticks) {
      return 0;
    }
    if (elapsed < 2U * stream_period_ticks) {
      stream_last_tick += stream_period_ticks;
    } else {
      stream_last_tick = now;
    }
  } else {
    stream_last_tick = now;
    stream_has_sent = true;
  }
  const StreamSample sample =
      phasechord::ObserveStream(axis.status(), config, stream_seq++);
  return StreamWire_Encode(&sample, frame);
}
