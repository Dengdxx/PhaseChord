/** @file axis.cpp
 *  @brief 轴控制、快环采样钩子、板层交互与 CAN/音频流入口。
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
#include "cordic.h"
#include "motor/axis_internal.hpp"
#include "motor/axis_stream.hpp"
#if PHASECHORD_AUDIO
#include "communication/audio_stream_wire.h"
#endif
#include "tim.h"

namespace phasechord::axis_app {

phasechord::AxisConfig config;
phasechord::ConfigTransfer config_transfer;
phasechord::AxisController axis;
#if PHASECHORD_AUDIO
phasechord::ToneSequencer melody;
#endif
bool started, config_loaded, config_error, zero_requested;
bool stream_enabled, stream_has_sent, stream_torque_ff;
uint32_t stream_hz, stream_period_ticks, stream_last_tick;
uint16_t stream_seq;
#if PHASECHORD_AUDIO
bool audio_feedback_active;
uint32_t audio_last_packet_tick, audio_feedback_last_tick;
#endif
const phasechord::ConfigFlashIo flash{nullptr, ConfigFlash_Read,
                                      ConfigFlash_Erase, ConfigFlash_Program};

}  // namespace phasechord::axis_app

namespace {

using namespace phasechord::axis_app;

#if PHASECHORD_AUDIO
constexpr uint32_t kAudioStreamTimeoutTicks = 500U * (G431_TIM2_HZ / 1000U);
constexpr uint32_t kAudioFeedbackPeriodTicks = G431_TIM2_HZ / 100U;
#endif

// CORDIC 接收 angle/π 的 Q1.31 编码，先读 cos 再读 sin。
// 按 RM0440 §17.3.6，结果未就绪时读 RDATA 会插入总线等待直至结果就绪；CORDIC
// 只由快环使用且启动时固定为 6 cycles 精度，等待仅数个时钟，故不设软件超时，
// 返回值总是有限值。快环连续换算两个时刻，内联后可复用寄存器地址和缩放常量。
[[gnu::always_inline]] inline phasechord::ServoSinCos HardwareSinCos(
    float radians) {
  constexpr float pi = 3.14159265358979323846f;
  // 估计器的电角度已归一化到 [0, 2π)，减一次 2π 即可折回 [-π, π)。
  if (radians >= pi) {
    radians -= 2.0f * pi;
  }
  CORDIC->WDATA = static_cast<uint32_t>(
      static_cast<int32_t>(radians * (2147483648.0f / pi)));
  const int32_t cosine = static_cast<int32_t>(CORDIC->RDATA);
  const int32_t sine = static_cast<int32_t>(CORDIC->RDATA);
  return {sine * (1.0f / 2147483648.0f), cosine * (1.0f / 2147483648.0f)};
}

// 按 ADC 码上升方向设置 A/B 比较器阈值；负增益时对应负电流侧。
// 未设过流阈值或任一相零偏无效时跳过设置并返回 true，不撤销已有断桥阈值。
PHASECHORD_FG_OPT bool ConfigureBreak() {
  if (!(config.trip_current_a > 0.0f) ||
      (config.current_zero_valid_mask & 3U) != 3U) {
    return true;
  }
  const float a =
      config.current_offset_counts[0] +
      config.trip_current_a / std::abs(config.current_gain_a_per_count[0]);
  const float b =
      config.current_offset_counts[1] +
      config.trip_current_a / std::abs(config.current_gain_a_per_count[1]);
  return a > 0.0f && b > 0.0f && a < 4095.0f && b < 4095.0f &&
         G431_IO_ConfigureBreak(static_cast<uint16_t>(a),
                                static_cast<uint16_t>(b));
}

// 采集完成、超时或取消后，只采纳板层已确认的零偏；增益沿用板层当前设置。
PHASECHORD_FG_OPT void CopyOffsets(const G431_Snapshot& s) {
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
  if (config_error) {
    return "config_error";
  }
  return started ? nullptr : "board_not_running";
}

// 在控制锁内取得请求用快照，触发超期时同步清除快照中的 running 标记。
void GetRequestSample(G431_Snapshot& s) {
  G431_IO_GetSnapshot(&s);
  if (TIM2->CNT - s.current_tick >= 3U * s.pwm_period_ticks) {
    s.running = false;
  }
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

namespace phasechord::axis_app {

// 前台一致性快照：若 ADC 中断在拷贝中更新了采样，重读板层采样和轴状态。
PHASECHORD_FG_OPT Observation Observe() {
  Observation o{};
  static_assert(sizeof(phasechord::AxisStatus) % 4 == 0 &&
                alignof(phasechord::AxisStatus) >= 4);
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
  if (!o.fresh) {
    o.axis.position.valid = false;
  }
  return o;
}

// 暂停采集后重配板层和控制器；一旦暂停成功，即使重配失败也尝试恢复采集。
PHASECHORD_FG_OPT bool ApplyConfig(bool invalidate_transfer) {
  // cfg apply 已更新 revision，重配时沿用该次变更。
  if (invalidate_transfer) {
    config_transfer.Changed();
  }
  if (!axis.idle() || !phasechord::ConfigValid(config) || !G431_IO_Pause()) {
    return false;
  }
  const G431_PwmConfig pwm{config.pwm_hz, config.deadtime_ns,
                           config.deadline_margin_ns, config.sample_fraction,
                           config.min_duty};
  bool ok =
      G431_IO_ConfigurePwm(&pwm) &&
      G431_IO_SetCurrentAdcRange(static_cast<uint16_t>(config.adc_min_counts),
                                 static_cast<uint16_t>(config.adc_max_counts));
  for (unsigned i = 0; ok && i < 3; ++i) {
    ok = G431_IO_SetCurrentCalibration(
        i, config.current_offset_counts[i], config.current_gain_a_per_count[i],
        (config.current_zero_valid_mask & (1U << i)) != 0);
  }
  if (ok) {
    ok = ConfigureBreak() && axis.Configure(config);
  }
  const bool resumed = G431_IO_Resume();
  config_error = !ok || !resumed;
  return !config_error;
}

// 只应用惯量、摩擦和粘滞前馈。不暂停采集，位置估计和机械参考因此保持有效；
// 失败时控制器仍使用原参数。
PHASECHORD_FG_OPT bool ApplyMechanics() {
  if (!phasechord::ConfigValid(config) || !axis.UpdateMechanics(config)) {
    return false;
  }
  config_transfer.Changed();
  return true;
}

// 校零收尾前仍可读取 RAM 快照；cfg begin 和 cfg apply 须等零偏同步后再执行。
bool ConfigTransferReady() {
  return started && axis.idle() && !axis.calibration_pending() &&
         !zero_requested;
}

bool ApplyTransferredConfig() {
  return ApplyConfig(false) && Can_Init(config.can_node_id, config.can_fd != 0);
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
                                const char** blocker) {
  const bool drive_start = IsDriveStart(request);
  // 单音与流音频在空闲时会开桥，运行中则配置必然已生效，统一检查不会误拒。
  if (drive_start || request.kind == phasechord::AxisRequestKind::kPwmTest ||
      request.kind == phasechord::AxisRequestKind::kTone ||
      request.kind == phasechord::AxisRequestKind::kAudioStart) {
    if (const char* reason = DriveConfigBlocker()) {
      if (blocker) {
        *blocker = reason;
      }
      return false;
    }
  }
  // 急停先直接关输出，再走状态机锁存故障。
  if (request.kind == phasechord::AxisRequestKind::kEmergencyStop) {
    G431_IO_DisableOutputs();
  }
  // 启动、清障、PWM 测试与急停需要完整测量；运行期在同一轴锁内只读 20 B 投影。
  const bool sample_under_lock =
      drive_start || request.kind == phasechord::AxisRequestKind::kClear ||
      request.kind == phasechord::AxisRequestKind::kPwmTest ||
      request.kind == phasechord::AxisRequestKind::kEmergencyStop;
  G431_Snapshot s{};
  phasechord::AxisRequest effective_request = request;
  phasechord::CalibrationSettings prepared_cal{};
  if (request.kind == phasechord::AxisRequestKind::kCalibrate &&
      request.prepared_calibration == nullptr) {
    // 锁外完成标定参数浮点除法预计算，缩短启动时屏蔽快环中断的窗口。
    G431_IO_GetSnapshot(&s);
    if (axis.PrepareCalibration(request.calibration, s.pwm_dt, prepared_cal) ==
        nullptr) {
      effective_request.prepared_calibration = &prepared_cal;
    }
  }
  AxisLockGuard lock;
  const bool tone_or_audio =
      request.kind == phasechord::AxisRequestKind::kTone ||
      request.kind == phasechord::AxisRequestKind::kAudioStart;
  if (sample_under_lock || (tone_or_audio && axis.idle())) {
    ::GetRequestSample(s);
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
    if (s.fault != G431_FAULT_NONE) {
      axis.Trip(phasechord::AxisFault::kBoard, s);
    }
    if (!axis.CanClear(s, true) || !G431_IO_ClearFault()) {
      G431_IO_DisableOutputs();
      FreezeHistoryIfFaulted(axis.status(), G431_IO_GetFault());
      return false;
    }
    ::GetRequestSample(s);
  }
  const bool require_encoder =
      request.kind != phasechord::AxisRequestKind::kStartOpenLoop;
  const char* board_blocker = (drive_start || (tone_or_audio && axis.idle()))
                                  ? G431_IO_OutputBlockerFor(require_encoder)
                                  : nullptr;
  if (board_blocker && blocker) {
    *blocker = axis.ReadyBlocker(request, s);
    if (!*blocker) {
      *blocker = board_blocker;
    }
  }
  const bool accepted =
      !board_blocker && axis.Request(effective_request, s, blocker);
  if (axis.idle() || axis.status().state == phasechord::AxisState::kFault) {
    G431_IO_DisableOutputs();
    FreezeHistoryIfFaulted(axis.status(), G431_IO_GetFault());
  }
  return accepted;
}

// 只查询不执行；PWM 也报告实际开桥阻塞，但不改变原 PWM 请求的受理或板层保护。
PHASECHORD_FG_OPT phasechord::AxisReadyObservation QueryReady(
    const phasechord::AxisRequest& request) {
  phasechord::AxisReadyObservation o;
  o.config_blocker = DriveConfigBlocker();
  if (o.config_blocker) {
    return o;
  }
  AxisLockGuard lock;
  G431_Snapshot s;
  ::GetRequestSample(s);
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
  return o;
}

#if PHASECHORD_AUDIO
// 锁外完成单音预算开方预检与步进预计算，避免阻塞 40 kHz 快环；
// 非叠加状态预检失败时回退 Dispatch，保持配置/板层/状态优先的报错顺序。
PHASECHORD_FG_OPT bool DispatchTone(phasechord::AxisRequest& request,
                                    const char** blocker) {
  phasechord::AxisController::TonePreflightSnapshot snap{};
  {
    AxisLockGuard lock;
    snap = axis.ToneSnapshot();
  }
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
PHASECHORD_FG_OPT bool AdvanceMelody(const char** blocker) {
  if (!melody.playing()) {
    return true;
  }
  phasechord::ToneSequencer::Request note;
  bool tone_active = false;
  {
    AxisLockGuard lock;
    tone_active = axis.status().tone_active;
  }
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

}  // namespace phasechord::axis_app

extern "C" PHASECHORD_FG_OPT void Axis_Init(void) {
  using namespace phasechord::axis_app;
  HAL_NVIC_SetPriority(PendSV_IRQn, G431_OUTER_IRQ_PRIORITY, 0);
  config_loaded = phasechord::ConfigLoad(flash, config);
  started = G431_IO_Start();
  if (started) {
    config_error = !ApplyConfig();
  }
  (void)Can_Init(config.can_node_id, config.can_fd != 0);
  Console_Init();
}

extern "C" PHASECHORD_FG_OPT void Axis_Poll(void) {
  using namespace phasechord::axis_app;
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
  if (axis.idle() && axis.ConsumeCalibration(config)) {
    config_error = !ApplyConfig();
  }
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
  return phasechord::axis_app::axis.ObserveEncoder(raw, encoder_tick, valid);
}

extern "C" bool G431_IO_EncoderNeedsSync(void) {
  return phasechord::axis_app::axis.calibration_needs_sync_encoder();
}

extern "C" bool G431_IO_RequireEncoder(void) {
  return phasechord::axis_app::axis.status().state !=
         phasechord::AxisState::kOpenLoop;
}

// 开桥首拍若恰逢异步切同步 SPI
// 排空或前台锁尾延迟导致样本跨拍（板层未锁存故障）， 按 G431_IO_EnableOutputs
// 契约顺延至多 2 拍等待新鲜周期样本，避免误判 kControl。
PHASECHORD_COLD_FLASH void HandleEnableOutputs(const G431_Snapshot& sample) {
  static uint32_t last_enable_cycle = 0;
  static uint8_t enable_retries = 0;
  if (G431_IO_EnableOutputs()) {
    enable_retries = 0;
    return;
  }
  const G431_Fault board_fault = G431_IO_GetFault();
  const bool consecutive =
      enable_retries > 0U && sample.cycle - last_enable_cycle <= 2U;
  enable_retries = consecutive ? static_cast<uint8_t>(enable_retries + 1U) : 1U;
  last_enable_cycle = sample.cycle;
  if (board_fault != G431_FAULT_NONE || enable_retries > 2U) {
    enable_retries = 0;
    axis.Trip(board_fault == G431_FAULT_NONE ? phasechord::AxisFault::kControl
                                             : phasechord::AxisFault::kBoard,
              sample);
    G431_IO_DisableOutputs();
  }
}

// 采样钩子在原生 CCM SRAM
// 推进估计、控制与保护。前台按需查询状态，波形由外部示波器测量。
// 板层保护拒绝开桥或提交时，锁存故障并关桥。
extern "C" PHASECHORD_FAST_LOOP_FUNC void G431_IO_OnSample(
    const G431_Snapshot* sample) {
  using namespace phasechord::axis_app;
  const bool calibrating =
      axis.status().state == phasechord::AxisState::kCalibration;
#if PHASECHORD_CONTROL_HISTORY
  bool committed = false;
#endif
  const auto output = axis.Step(*sample, HardwareSinCos);
  if (output.disable) {
    G431_IO_DisableOutputs();
  } else if (output.enable) {
    HandleEnableOutputs(*sample);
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
  using namespace phasechord::axis_app;
  phasechord::AxisController::OuterLoopResult result{};
  if (!axis.ComputeScheduledOuter(result)) {
    return;
  }
  AxisLockGuard lock;
  const bool ok = axis.CommitScheduledOuter(result);
  if (!ok) {
    G431_IO_DisableOutputs();
#if PHASECHORD_CONTROL_HISTORY
    FreezeHistoryIfFaulted(axis.status(), G431_IO_GetFault());
#endif
  }
#endif
}

// STATUS 由 CAN 层回报状态，不进入控制器，因此不会刷新远程命令时限。
extern "C" PHASECHORD_FG_OPT bool Axis_CanCommand(uint8_t opcode, float value,
                                                  const uint8_t args[3]) {
  using namespace phasechord::axis_app;
  phasechord::AxisRequest r{phasechord::AxisRequestKind::kHeartbeat};
  r.value = value;
  r.remote = true;
  switch (opcode) {
    case CAN_STATUS:
      return true;
    case CAN_STOP:
      r.kind = phasechord::AxisRequestKind::kStop;
      break;
    case CAN_ESTOP:
      r.kind = phasechord::AxisRequestKind::kEmergencyStop;
      break;
    case CAN_IQ:
      r.kind = phasechord::AxisRequestKind::kCurrentTarget;
      break;
    case CAN_MOVE:
      r.kind = phasechord::AxisRequestKind::kMove;
      break;
    case CAN_START_CURRENT:
      r.kind = phasechord::AxisRequestKind::kStartCurrent;
      break;
    case CAN_START_POSITION:
      r.kind = phasechord::AxisRequestKind::kStartPosition;
      break;
    case CAN_START_IMPEDANCE:
      r.kind = phasechord::AxisRequestKind::kStartImpedance;
      break;
    case CAN_CLEAR:
      r.kind = phasechord::AxisRequestKind::kClear;
      break;
    case CAN_HEARTBEAT:
      break;
    case CAN_REFERENCE:
      r.kind = phasechord::AxisRequestKind::kSetPositionReference;
      break;
    case CAN_TORQUE_FF:
      r.kind = phasechord::AxisRequestKind::kFeedforwardTorque;
      break;
    case CAN_VELOCITY:
      r.kind = phasechord::AxisRequestKind::kVelocity;
      break;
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
    default:
      return false;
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
extern "C" PHASECHORD_FG_OPT bool Axis_CanImpedanceCommand(
    const CanImpedanceCommand* command,
    uint8_t reply[CAN_IMPEDANCE_FEEDBACK_SIZE]) {
  using namespace phasechord::axis_app;
  phasechord::AxisRequest request{
      phasechord::AxisRequestKind::kImpedanceTarget};
  request.impedance = {command->position_rad, command->velocity_rad_s,
                       command->stiffness_nm_per_rad,
                       command->damping_nm_s_per_rad,
                       command->feedforward_torque_nm};
  request.remote = true;
  G431_Snapshot sample{};
  bool accepted = false;
  CanImpedanceFeedback feedback{};
  {
    AxisLockGuard lock;
    const auto request_sample = GetRequestSample();
    // 阻抗请求只使用捕获时刻更新时限，反馈直接使用完整的轻量投影。
    sample.current_tick = request_sample.current_tick;
    accepted = axis.Request(request, sample);
    const auto& status = axis.status();
    if (axis.idle() || status.state == phasechord::AxisState::kFault) {
      G431_IO_DisableOutputs();
      FreezeHistoryIfFaulted(status, G431_IO_GetFault());
    }
    feedback =
        phasechord::MakeCanImpedanceFeedback(status, request_sample, accepted);
  }
  CanImpedance_EncodeFeedback(&feedback, reply);
  return accepted;
}

// Iq 取状态缓存中的电流环读数；字节 2、3 留给 CAN 层填命令回执。
extern "C" PHASECHORD_FG_OPT void Axis_CanFeedback(uint8_t data[8]) {
  using namespace phasechord::axis_app;
  const auto o = Observe();
  data[0] = static_cast<uint8_t>(o.axis.state);
  data[1] = static_cast<uint8_t>(o.axis.fault);
  data[2] = data[3] = 0;
  const float iq = o.axis.current.iq_a;
  uint32_t bits;
  std::memcpy(&bits, &iq, sizeof(bits));
  for (unsigned i = 0; i < 4; ++i) {
    data[i + 4] = static_cast<uint8_t>(bits >> (8 * i));
  }
}

#if PHASECHORD_AUDIO
extern "C" PHASECHORD_FG_OPT void Axis_AudioFrame(const char* line,
                                                  size_t length) {
  using namespace phasechord::axis_app;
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
  using namespace phasechord::axis_app;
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
  phasechord::AxisController::AudioStatusSnapshot snap{};
  {
    AxisLockGuard lock;
    snap = axis.AudioSnapshot();
  }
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
  using namespace phasechord::axis_app;
  if (!stream_enabled || !frame || capacity <= STREAM_TORQUE_LINE_SIZE ||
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
  StreamSample sample =
      phasechord::ObserveStream(axis.status(), config, stream_seq++);
  sample.has_torque_ff = stream_torque_ff;
  sample.torque_ff = axis.feedforward_torque_nm();
  return StreamWire_Encode(&sample, frame);
}
