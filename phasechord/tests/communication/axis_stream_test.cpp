/** @file axis_stream_test.cpp
 *  @brief 对照完整快照推流，并用实际板层入口核对跨拍重试、故障补读和真实 MOE。
 */

#include <cassert>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

extern "C" {
#include "board/critical.h"
}
#include "board/encoder_spi.h"
#include "board/g431_io.h"
#include "board/pwm_timing.h"
#include "communication/stream_wire.h"
#include "motor/axis_controller.hpp"
void StreamAxisCopy(void* destination, const void* source, size_t size);
// 仅在此翻译单元替换逐字读取，便于在 64 位整圈数的两个字之间注入 ADC。
#define G431_CopyAligned StreamAxisCopy
#include "motor/axis_stream.hpp"
#include "tim.h"

extern "C" {
ADC_TypeDef board_adc1, board_adc2;
uint32_t board_basepri;
COMP_TypeDef board_comp1, board_comp3;
DAC_TypeDef board_dac1, board_dac3;
TIM_TypeDef board_tim1, board_tim2;
struct BoardDwt board_dwt;
struct BoardCoreDebug board_debug;
}

namespace {
struct PublishedAxis {
  phasechord::AxisStatus value;
  const phasechord::AxisStatus& status() const { return value; }
} axis;
phasechord::AxisConfig config;
G431_Snapshot published;
uint32_t next_tick = UINT32_MAX - 2U * (G431_TIM2_HZ / G431_SAMPLE_HZ);
uint32_t irq_mask;
unsigned board_attempts, outer_attempts;
unsigned inject_board, inject_outer, inject_axis;
size_t axis_copied_bytes;
bool inject_break, observing, in_interrupt;
uint32_t requested_cycle, requested_tick;

void Sample() {
  in_interrupt = true;
  const uint32_t period = G431_TIM2_HZ / G431_SAMPLE_HZ;
  board_tim2.SR = TIM_SR_CC1IF;
  board_tim2.CCR1 = next_tick;
  board_tim2.CNT =
      next_tick + G431_ADC_TRIGGER_TICKS + G431_ADC_CONVERSION_TICKS;
  board_adc1.ISR = board_adc2.ISR = ADC_ISR_JEOS;
  board_adc1.JDR1 = 2048;
  board_adc2.JDR1 = 2048;
  assert(G431_IO_HandleAdcIrq());
  next_tick += period;
  in_interrupt = false;
}

// 旧完整快照路径保留为协议行为与软件复制成本的对照，读取入口与生产代码一致。
struct Observation {
  G431_Snapshot sample;
  phasechord::AxisStatus axis;
  bool fresh;
};
// 前台一致性快照：若 ADC 中断在拷贝中更新了采样，重读板层采样和轴状态。
Observation Observe() {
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

int32_t ClampWholeTurns(int64_t whole) {
  if (whole > INT32_MAX) {
    return INT32_MAX;
  }
  if (whole < INT32_MIN) {
    return INT32_MIN;
  }
  return static_cast<int32_t>(whole);
}

StreamSample BuildStreamSample(const Observation& o,
                               const phasechord::AxisConfig& cfg,
                               uint16_t seq) {
  const auto& s = o.sample;
  const auto& a = o.axis;
  uint8_t flags = 0;
  if (s.pwm_enabled) {
    flags |= STREAM_FLAG_PWM;
  }
  if (o.fresh) {
    flags |= STREAM_FLAG_FRESH;
  }
  if (s.encoder_valid && o.fresh) {
    flags |= STREAM_FLAG_ENCODER_VALID;
  }
  if (a.current.current_limited) {
    flags |= STREAM_FLAG_CURRENT_LIMITED;
  }
  if (a.current.voltage_limited) {
    flags |= STREAM_FLAG_VOLTAGE_LIMITED;
  }
  if (cfg.outer_loop_mode == 1U) {
    flags |= STREAM_FLAG_OUTER_CASCADE;
  }
  if (a.position_reference_valid && o.fresh) {
    flags |= STREAM_FLAG_REFERENCE_VALID;
  }
  if (a.position.valid) {
    flags |= STREAM_FLAG_POSITION_VALID;
  }

  StreamSample sample{};
  sample.tick = (o.fresh && s.current_tick_valid) ? s.current_tick : TIM2->CNT;
  sample.state = static_cast<uint8_t>(a.state);
  sample.fault = static_cast<uint8_t>(a.fault);
  sample.board_fault = static_cast<uint8_t>(s.fault);
  sample.flags = flags;
  sample.position_whole = ClampWholeTurns(a.position.whole_turns);
  sample.position_turn = a.position.fractional_turns;
  sample.velocity = a.position.velocity_turns_s;
  sample.reference_velocity = a.reference_velocity_turns_s;
  sample.position_error = a.following_position_error_turns;
  sample.iq = a.current.iq_a;
  sample.iq_ref = a.current.iq_target_a;
  sample.id = a.current.id_a;
  sample.vq = a.current.vq_v;
  sample.seq = seq;
  return sample;
}

StreamSample LegacySample(uint16_t seq) {
  return BuildStreamSample(Observe(), config, seq);
}
#undef G431_CopyAligned

void StartObservation(unsigned board_interrupts = 0,
                      unsigned outer_interrupts = 0,
                      bool priority_fault = false) {
  board_attempts = outer_attempts = 0;
  axis_copied_bytes = 0;
  inject_board = board_interrupts;
  inject_outer = outer_interrupts;
  inject_break = priority_fault;
  irq_mask = 0;
  observing = true;
}

void StopObservation() {
  observing = false;
  assert(irq_mask == 0);
  assert(inject_board == 0 && inject_outer == 0 && inject_axis == 0 &&
         !inject_break);
}

void CheckLegacyBaseline() {
  Sample();
  StartObservation();
  const auto normal = LegacySample(7);
  StopObservation();
  assert(board_attempts == 1 && outer_attempts == 1);
  assert(axis_copied_bytes == sizeof(phasechord::AxisStatus));
  assert(normal.tick == published.current_tick);
  assert(normal.position_whole == static_cast<int32_t>(published.cycle));
  std::printf(
      "baseline no interrupt: board attempts=%u, outer attempts=%u, copied=%zu "
      "B\n",
      board_attempts, outer_attempts,
      board_attempts * sizeof(G431_Snapshot) +
          outer_attempts * sizeof(phasechord::AxisStatus));

  StartObservation(1);
  const auto board_retry = LegacySample(8);
  StopObservation();
  assert(board_attempts == 3 && outer_attempts == 2);
  assert(axis_copied_bytes == 2U * sizeof(phasechord::AxisStatus));
  assert(board_retry.tick == published.current_tick);
  assert(board_retry.position_whole == static_cast<int32_t>(published.cycle));
  std::printf(
      "baseline injected ADC during board copy: board attempts=%u, outer "
      "attempts=%u, copied=%zu B\n",
      board_attempts, outer_attempts,
      board_attempts * sizeof(G431_Snapshot) +
          outer_attempts * sizeof(phasechord::AxisStatus));

  StartObservation(0, 1);
  const auto axis_retry = LegacySample(9);
  StopObservation();
  assert(board_attempts == 2 && outer_attempts == 2);
  assert(axis_copied_bytes == 2U * sizeof(phasechord::AxisStatus));
  assert(axis_retry.tick == published.current_tick);
  assert(axis_retry.position_whole == static_cast<int32_t>(published.cycle));
  std::printf(
      "baseline injected ADC after axis copy: board attempts=%u, outer "
      "attempts=%u, copied=%zu B\n",
      board_attempts, outer_attempts,
      board_attempts * sizeof(G431_Snapshot) +
          outer_attempts * sizeof(phasechord::AxisStatus));
}

volatile uint32_t consumed;
void BenchmarkLegacy() {
  constexpr unsigned iterations = 200000;
  const auto started = std::chrono::steady_clock::now();
  StartObservation();
  for (unsigned i = 0; i < iterations; ++i) {
    const auto sample = LegacySample(static_cast<uint16_t>(i));
    consumed = sample.tick + sample.flags + sample.seq;
  }
  StopObservation();
  const auto elapsed = std::chrono::duration<double, std::milli>(
                           std::chrono::steady_clock::now() - started)
                           .count();
  std::printf(
      "host legacy capture: iterations=%u, elapsed_ms=%.3f, board_attempts=%u, "
      "outer_attempts=%u, copied=%zu B\n",
      iterations, elapsed, board_attempts, outer_attempts,
      board_attempts * sizeof(G431_Snapshot) +
          outer_attempts * sizeof(phasechord::AxisStatus));
}

void CheckEquivalent(uint16_t seq = UINT16_MAX) {
  StartObservation();
  const auto expected = LegacySample(seq);
  StopObservation();
  StartObservation();
  const auto actual = phasechord::ObserveStream(axis.value, config, seq);
  StopObservation();
  char before[STREAM_LINE_SIZE + 1], after[STREAM_LINE_SIZE + 1];
  assert(StreamWire_Encode(&expected, before) == STREAM_LINE_SIZE);
  assert(StreamWire_Encode(&actual, after) == STREAM_LINE_SIZE);
  assert(!std::memcmp(before, after, STREAM_LINE_SIZE));
}

void CheckProjectionBehavior() {
  static_assert(sizeof(G431_Snapshot) == 172 &&
                sizeof(phasechord::AxisStatus) == 136);
  static_assert(sizeof(G431_StreamSnapshot) == 16);
  Sample();
  for (unsigned flags = 0; flags < 32; ++flags) {
    axis.value.current.current_limited = flags & 1U;
    axis.value.current.voltage_limited = flags & 2U;
    axis.value.position_reference_valid = flags & 4U;
    axis.value.position.valid = flags & 8U;
    config.outer_loop_mode = flags & 16U ? 1U : 0U;
    for (unsigned state = 0; state <= 9; ++state) {
      axis.value.state = static_cast<phasechord::AxisState>(state);
      axis.value.fault = static_cast<phasechord::AxisFault>(state % 7U);
      CheckEquivalent();
    }
  }
  // 直接改变 MOE，软件镜像仍为 false；推流必须报告现场寄存器。
  assert(!published.pwm_enabled);
  board_tim1.BDTR |= TIM_BDTR_MOE;
  CheckEquivalent();
  assert(phasechord::ObserveStream(axis.value, config, 0).flags &
         STREAM_FLAG_PWM);
  board_tim1.BDTR &= ~TIM_BDTR_MOE;
  assert(!(phasechord::ObserveStream(axis.value, config, 0).flags &
           STREAM_FLAG_PWM));

  const int64_t whole_values[] = {
      INT64_MIN, int64_t{INT32_MIN} - 1, INT32_MIN, -1, 0,
      INT32_MAX, int64_t{INT32_MAX} + 1, INT64_MAX};
  for (const auto whole : whole_values) {
    axis.value.position.whole_turns = whole;
    CheckEquivalent(123);
  }
  axis.value.current.iq_a = std::numeric_limits<float>::quiet_NaN();
  axis.value.current.id_a = -0.0f;
  axis.value.current.vq_v = std::numeric_limits<float>::infinity();
  CheckEquivalent();

  axis.value.position.valid = axis.value.position_reference_valid = true;
  const uint32_t period = published.pwm_period_ticks;
  board_tim2.CNT = published.current_tick + 3U * period - 1U;
  CheckEquivalent();
  board_tim2.CNT += 1U;
  CheckEquivalent();
  const auto stale = phasechord::ObserveStream(axis.value, config, 0);
  assert(!(stale.flags &
           (STREAM_FLAG_FRESH | STREAM_FLAG_ENCODER_VALID |
            STREAM_FLAG_POSITION_VALID | STREAM_FLAG_REFERENCE_VALID)));
  assert(stale.tick == board_tim2.CNT);
  assert(axis.value.position.valid && axis.value.position_reference_valid);

  Sample();
  board_tim2.CNT = published.current_tick + 1U;
  const auto age_reset = phasechord::ObserveStream(axis.value, config, 0);
  assert(age_reset.flags & STREAM_FLAG_FRESH);
  board_basepri = 32;
  irq_mask = 1;
  G431_StreamSnapshot compact;
  G431_IO_GetStreamSnapshot(&compact);
  assert(irq_mask == 1 && board_basepri == 32);
  irq_mask = 0;
  board_basepri = 0;
}

void CheckProjectionRetries() {
  StartObservation(1);
  const auto board_retry = phasechord::ObserveStream(axis.value, config, 7);
  StopObservation();
  assert(board_attempts == 3 && outer_attempts == 2);
  assert(axis_copied_bytes == 2U * sizeof(int64_t));
  assert(board_retry.tick == published.current_tick);
  assert(board_retry.position_whole == static_cast<int32_t>(published.cycle));
  assert(board_retry.position_turn ==
         static_cast<float>(published.cycle) + 0.125f);
  std::printf(
      "projection injected ADC during board read: board attempts=%u, outer "
      "attempts=%u\n",
      board_attempts, outer_attempts);

  StartObservation(0, 1);
  const auto axis_retry = phasechord::ObserveStream(axis.value, config, 8);
  StopObservation();
  assert(board_attempts == 2 && outer_attempts == 2);
  assert(axis_copied_bytes == 2U * sizeof(int64_t));
  assert(axis_retry.tick == published.current_tick);
  assert(axis_retry.position_whole == static_cast<int32_t>(published.cycle));
  assert(axis_retry.iq == static_cast<float>(published.cycle) + 2.0f);
  std::printf(
      "projection injected ADC after axis read: board attempts=%u, outer "
      "attempts=%u\n",
      board_attempts, outer_attempts);

  StartObservation(2);
  const auto repeated = phasechord::ObserveStream(axis.value, config, 9);
  StopObservation();
  assert(board_attempts == 4 && outer_attempts == 2);
  assert(repeated.position_whole == static_cast<int32_t>(published.cycle));

  axis.value.position.whole_turns = int64_t{1} << 40;
  StartObservation();
  inject_axis = 1;
  const auto split_word = phasechord::ObserveStream(axis.value, config, 10);
  StopObservation();
  assert(board_attempts == 2 && outer_attempts == 2);
  assert(split_word.position_whole == static_cast<int32_t>(published.cycle));
  assert(split_word.tick == published.current_tick);
}

void CheckRequestProjection() {
  static_assert(sizeof(G431_RequestSnapshot) == 20);
  G431_Snapshot full;
  G431_RequestSnapshot compact{};
  const uint32_t mask = G431_AxisLock();
  G431_IO_GetSnapshot(&full);
  G431_IO_GetRequestSnapshot(&compact);
  assert(board_basepri == G431_ADC_IRQ_PRIORITY << (8u - __NVIC_PRIO_BITS));
  G431_ControlUnlock(mask);
  assert(compact.current_tick == full.current_tick);
  assert(compact.pwm_period_ticks == full.pwm_period_ticks);
  assert(compact.fault == full.fault);
  assert(compact.current_tick_valid == full.current_tick_valid);
  assert(compact.encoder_valid == full.encoder_valid);
  assert(compact.current_a_valid == full.phase[0].current_valid);
  assert(compact.current_b_valid == full.phase[1].current_valid);
  assert(compact.running == full.running &&
         compact.zero_active == full.zero_active);
  assert(compact.pwm_armed == full.pwm_armed &&
         compact.pwm_enabled == full.pwm_enabled);
}

void CheckPriorityFault() {
  assert(G431_IO_GetFault() == G431_FAULT_NONE);
  const auto before = G431_IO_SampleCycle();
  board_tim1.BDTR |= TIM_BDTR_MOE;
  StartObservation(0, 0, true);
  const auto fault = phasechord::ObserveStream(axis.value, config, 10);
  StopObservation();
  assert(board_attempts == 1 && outer_attempts == 1);
  assert(G431_IO_SampleCycle() == before);
  assert(fault.board_fault == G431_FAULT_BREAK);
  assert(!(fault.flags & STREAM_FLAG_PWM));
  assert(G431_IO_GetFault() == G431_FAULT_BREAK);
  G431_Snapshot full;
  G431_IO_GetSnapshot(&full);
  assert(full.fault == G431_FAULT_BREAK && full.fault_cycle == before);
  assert(full.fault_raw_a == published.phase[G431_PHASE_A].raw);
  assert(full.fault_raw_b == published.phase[G431_PHASE_B].raw);
  assert(!full.pwm_enabled);
  CheckEquivalent();

  // 即使轴锁屏蔽 ADC，优先级 0 仍能在投影读取中关桥，须在短临界区补读真实 MOE。
  board_tim1.BDTR |= TIM_BDTR_MOE;
  StartObservation(0, 0, true);
  G431_RequestSnapshot compact;
  const uint32_t mask = G431_AxisLock();
  G431_IO_GetRequestSnapshot(&compact);
  G431_ControlUnlock(mask);
  StopObservation();
  assert(compact.fault == G431_FAULT_BREAK && !compact.pwm_enabled);
  assert(G431_IO_SampleCycle() == before);
}

void BenchmarkProjection() {
  constexpr unsigned iterations = 200000;
  const auto started = std::chrono::steady_clock::now();
  StartObservation();
  for (unsigned i = 0; i < iterations; ++i) {
    const auto sample =
        phasechord::ObserveStream(axis.value, config, static_cast<uint16_t>(i));
    consumed = sample.tick + sample.flags + sample.seq;
  }
  StopObservation();
  const auto elapsed = std::chrono::duration<double, std::milli>(
                           std::chrono::steady_clock::now() - started)
                           .count();
  std::printf(
      "host projection capture: iterations=%u, elapsed_ms=%.3f, "
      "board_attempts=%u, outer_attempts=%u\n",
      iterations, elapsed, board_attempts, outer_attempts);
}
}  // namespace

void StreamAxisCopy(void* destination, const void* source, size_t size) {
  if (observing) axis_copied_bytes += size;
  if (inject_axis != 0) {
    --inject_axis;
    G431_CopyAligned(destination, source, sizeof(uint32_t));
    Sample();
    G431_CopyAligned(static_cast<char*>(destination) + sizeof(uint32_t),
                     static_cast<const char*>(source) + sizeof(uint32_t),
                     size - sizeof(uint32_t));
  } else {
    G431_CopyAligned(destination, source, size);
  }
}

extern "C" TIM_TypeDef* BoardAdcTimer2(void) { return &board_tim2; }
extern "C" TIM_TypeDef* BoardStreamTimer2(void) {
  if (observing && !in_interrupt) {
    ++outer_attempts;
    if (inject_outer != 0) {
      --inject_outer;
      Sample();
    }
  }
  return &board_tim2;
}
extern "C" uint32_t BoardSnapshotPrimask(void) {
  if (observing && !in_interrupt) {
    ++board_attempts;
    if (inject_board != 0) {
      --inject_board;
      Sample();
    }
  }
  return irq_mask;
}
extern "C" void BoardSnapshotDisableIrq(void) {
  if (observing && !in_interrupt && inject_break) {
    inject_break = false;
    in_interrupt = true;
    board_tim1.SR |= TIM_SR_BIF;
    G431_IO_HandleBreakIrq();
    in_interrupt = false;
  }
  irq_mask = 1;
}
extern "C" void BoardSnapshotRestoreIrq(uint32_t mask) { irq_mask = mask; }
extern "C" void EncoderSpi_Init(void) {}
extern "C" void EncoderSpi_Cancel(void) {}
extern "C" bool EncoderSpi_Request(uint32_t cycle, uint32_t tick) {
  requested_cycle = cycle;
  requested_tick = tick;
  return true;
}
extern "C" bool EncoderSpi_Take(uint32_t cycle, uint32_t tick, uint32_t period,
                                EncoderSpi_Frame* frame) {
  assert(cycle == requested_cycle && tick == requested_tick);
  *frame = {};
  frame->cycle = cycle;
  frame->tick = tick - period / 2;
  frame->spi_ok = frame->parity_ok = frame->valid = true;
  return true;
}
extern "C" void EncoderSpi_ReadSynchronous(uint32_t cycle,
                                           EncoderSpi_Frame* frame) {
  *frame = {};
  frame->cycle = cycle;
  frame->tick = board_tim2.CNT;
  frame->spi_ok = frame->parity_ok = frame->valid = true;
}
extern "C" void EncoderSpi_GetCounters(EncoderSpi_Counters* counters) {
  *counters = {};
}
extern "C" bool G431_IO_EncoderNeedsSync(void) { return false; }
extern "C" bool G431_IO_RequireEncoder(void) { return true; }
extern "C" bool G431_IO_OnEncoderObservation(uint16_t, uint32_t, bool valid) {
  return valid;
}
extern "C" void G431_IO_OnSample(const G431_Snapshot* sample) {
  published = *sample;
  const float value = static_cast<float>(sample->cycle);
  axis.value.state = phasechord::AxisState::kCurrent;
  axis.value.position.valid = true;
  axis.value.position.whole_turns = sample->cycle;
  axis.value.position.fractional_turns = value + 0.125f;
  axis.value.position.velocity_turns_s = -value;
  axis.value.position_reference_valid = true;
  axis.value.reference_velocity_turns_s = value + 0.25f;
  axis.value.following_position_error_turns = value + 0.5f;
  axis.value.current.id_a = value + 1.0f;
  axis.value.current.iq_a = value + 2.0f;
  axis.value.current.iq_target_a = value + 3.0f;
  axis.value.current.vq_v = value + 4.0f;
}

int main(int argc, char** argv) {
  assert(G431_IO_Start());
  CheckEquivalent();
  CheckLegacyBaseline();
  CheckProjectionBehavior();
  CheckProjectionRetries();
  CheckRequestProjection();
  CheckPriorityFault();
  if (argc > 1 && !std::strcmp(argv[1], "--benchmark")) {
    for (unsigned round = 0; round < 5; ++round) {
      if (round % 2U) {
        BenchmarkProjection();
        BenchmarkLegacy();
      } else {
        BenchmarkLegacy();
        BenchmarkProjection();
      }
    }
  }
  return 0;
}
