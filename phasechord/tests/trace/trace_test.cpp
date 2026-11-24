/** @file trace_test.cpp
 *  @brief 实时录波分频、触发及编码测试。
 */

// 录波流测试：覆盖触发、分频、最新样本覆盖、停止以及帧字节序和校验。
#include "trace/trace.hpp"
#include <cassert>
#include <string_view>

int main() {
  static_assert(sizeof(phasechord::TraceStream) < 2 * sizeof(phasechord::TraceRecord));
  phasechord::TraceStream trace;
  G431_Snapshot sample{};
  phasechord::AxisStatus state;
  phasechord::TraceRecord r{};
  assert(!trace.Start(0, true));
  assert(!trace.Start(10001, true));
  assert(trace.Start(1, true));
  assert(trace.decimation() == phasechord::TraceStream::kMinDecimation);
  trace.Sample(sample, state);
  assert(!trace.Take(r));

  trace.Trigger();
  trace.Sample(sample, state);
  assert(trace.Take(r) && r.cycle == 0 && r.fault == 0);
  const unsigned decimation = trace.decimation();
  for (unsigned i = 1; i < decimation; ++i) { trace.Sample(sample, state); }
  assert(!trace.Take(r));

  // 模拟串口正忙，跨过两个样本周期再读，只能取到最新一条。
  for (unsigned i = decimation; i <= 2 * decimation; ++i) {
    sample.cycle = i;
    sample.current_tick = 0xfffffff0U + i * 8500U;
    state.current.iq_a = float(i);
    state.current.duty_a = .6f;
    if (i >= 2 * decimation) { state.fault = phasechord::AxisFault::kOvercurrent; }
    trace.Sample(sample, state);
  }
  assert(trace.Take(r) && r.cycle == 2 * decimation && r.tick == sample.current_tick &&
         r.iq == float(2 * decimation) && r.da == .6f && r.fault != 0);
  assert(!trace.Take(r));

  assert(trace.Start(500, false));
  assert(trace.decimation() == 500);
  trace.Sample(sample, state);
  trace.Stop();
  trace.Stop();
  trace.Trigger();
  trace.Sample(sample, state);
  assert(!trace.Take(r));

  const uint8_t check[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  assert(TraceStream_Crc16(check, sizeof(check)) == 0x29b1);
  const phasechord::TraceRecord fixture{0x01234567, 0xabcdef01, 1, -2, 3, -4, 5, 6, 7, 8,
                                        9, 10, 11, 12, 13, 4, 5, 1, 0};
  char frame[TRACE_STREAM_FRAME_SIZE]{};
  assert(phasechord::EncodeTraceStreamFrame(fixture, frame, sizeof(frame) - 1) == 0 && frame[0] == 0);
  assert(phasechord::EncodeTraceStreamFrame(fixture, frame, sizeof(frame)) == sizeof(frame));
  assert(std::string_view(frame, sizeof(frame)) ==
    "@Z0UjAQHvzasAAIA/AAAAwAAAQEAAAIDAAACgQAAAwEAAAOBAAAAAQQAAEEEAACBBAAAwQQAAQEEAAFBBBAUBAK71\n");

  // 原始码无需电流校零；无效转换与开桥期间不更新的 C 相都记为缺测。
  sample.phase[G431_PHASE_A].raw = 4095;
  sample.phase[G431_PHASE_A].raw_valid = true;
  sample.phase[G431_PHASE_C].raw = 2048;
  sample.phase[G431_PHASE_C].raw_valid = true;
  assert(trace.Start(400, false, true) && trace.includes_adc());
  trace.Sample(sample, state);
  assert(trace.Take(r) && r.adc[0] == 4095 && r.adc[1] == TRACE_STREAM_ADC_MISSING && r.adc[2] == 2048);
  sample.pwm_enabled = true;
  assert(phasechord::MakeTraceRecord(sample, state).adc[2] == TRACE_STREAM_ADC_MISSING);
  assert(trace.Start(400, false) && !trace.includes_adc());

  auto extended_fixture = fixture;
  extended_fixture.adc[0] = 0;
  extended_fixture.adc[1] = 4095;
  char extended_frame[TRACE_STREAM_ADC_FRAME_SIZE]{};
  assert(phasechord::EncodeTraceStreamFrame(extended_fixture, extended_frame, sizeof(extended_frame) - 1, true) == 0 &&
         extended_frame[0] == 0);
  assert(phasechord::EncodeTraceStreamFrame(extended_fixture, extended_frame, sizeof(extended_frame), true) ==
         sizeof(extended_frame));
  assert(std::string_view(extended_frame, sizeof(extended_frame)) ==
    "@Z0UjAQHvzasAAIA/AAAAwAAAQEAAAIDAAACgQAAAwEAAAOBAAAAAQQAAEEEAACBBAAAwQQAAQEEAAFBBBAUBAAAA/w///+xN\n");
}
