/** @file axis_request_test.cpp
 *  @brief 在真实命令入口的锁生效前注入下一拍，验证请求时刻与反馈有效性。
 */

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

// 直接编译实际入口，避免用单独的控制器测试漏掉锁前取样窗口。
#include "motor/axis.cpp"
#include "motor/axis_command.cpp"

// 生成的字段表引用 PWM 限值宏，须先包含其定义。
#include "board/pwm_timing.h"
#include "config/config_firmware_fields_generated.hpp"

using namespace phasechord::axis_app;

uint32_t board_basepri;
uint32_t SystemCoreClock = G431_TIM2_HZ;
TIM_TypeDef board_tim2;
struct BoardDwt board_dwt;
struct BoardCoreDebug board_debug;
struct RequestCordic request_cordic;
struct RequestScb request_scb;

namespace {
G431_Snapshot published;
enum class Interrupt { kNone, kSample, kInvalidEncoder, kInvalidCurrent };
Interrupt interrupt;
unsigned full_snapshot_reads;
unsigned acquisition_pauses;
unsigned enable_fail_remaining;
G431_Fault enable_fault = G431_FAULT_NONE;

void Check(bool condition, const char* reason) {
  if (!condition) {
    std::fprintf(stderr, "axis request check failed: %s\n", reason);
    std::exit(1);
  }
}

void AdvanceSample(uint32_t tick = 0) {
  ++published.cycle;
  published.current_tick =
      tick ? tick : published.current_tick + published.pwm_period_ticks;
  published.encoder_tick = published.current_tick + G431_TIM2_HZ / 1000000U;
  published.pwm_tick = published.current_tick + 2U * published.pwm_period_ticks;
  board_tim2.CNT = published.current_tick;
}

void Prepare(bool impedance) {
  config = {};
  config.pwm_hz = 40000;
  config.bus_voltage_v = 12;
  config.phase_resistance_ohm = 1;
  config.phase_inductance_h = 0.001f;
  config.pole_pairs = 2;
  config.commutation_calibrated = 1;
  config.current_limit_a = 1;
  config.trip_current_a = 2;
  config.current_zero_valid_mask = 7;
  config.torque_constant_nm_per_a = 0.04f;
  config.torque_limit_nm = 0.02f;
  config.velocity_limit_turns_s = 10;
  config.command_timeout_ms = 1;
  config.pll_filter_hz = 0;
  Check(axis.Configure(config), "configure");
  started = true;
  config_error = zero_requested = false;
  published = {};
  published.pwm_period_ticks = G431_TIM2_HZ / config.pwm_hz;
  published.pwm_dt = 1.0f / config.pwm_hz;
  published.pwm_hz = static_cast<float>(config.pwm_hz);
  published.running = published.current_tick_valid = published.encoder_valid =
      true;
  published.encoder_spi_ok = published.encoder_parity_ok = true;
  for (auto& phase : published.phase) {
    phase.raw = 2048;
    phase.raw_valid = phase.current_valid = phase.zero_valid = true;
  }
  interrupt = Interrupt::kNone;
  board_basepri = 0;
  AdvanceSample();
  axis.Step(published);
  if (impedance) {
    phasechord::AxisRequest reference{
        phasechord::AxisRequestKind::kSetPositionReference};
    Check(Dispatch(reference), "establish reference");
  }
  phasechord::AxisRequest start{
      impedance ? phasechord::AxisRequestKind::kStartImpedance
                : phasechord::AxisRequestKind::kStartCurrent};
  start.remote = true;
  Check(Dispatch(start), "start");
  published.pwm_enabled = true;
  AdvanceSample();
  axis.Step(published);
  Check(axis.status().current.valid && axis.status().position.valid,
        "publish valid controlled sample");
  full_snapshot_reads = 0;
}

bool Submit(const std::string& entry, CanImpedanceFeedback* feedback = nullptr,
            std::string* serial_reply = nullptr) {
  if (entry == "dispatch") {
    phasechord::AxisRequest request{
        phasechord::AxisRequestKind::kCurrentTarget};
    request.remote = true;
    return Dispatch(request);
  }
  if (entry == "can") {
    const CanImpedanceCommand command{};
    uint8_t reply[CAN_IMPEDANCE_FEEDBACK_SIZE];
    const bool accepted = Axis_CanImpedanceCommand(&command, reply);
    if (feedback) {
      Check(CanImpedance_DecodeFeedback(reply, feedback), "decode feedback");
    }
    return accepted;
  }
  char reply[256];
  Axis_Command("impedance 0 0 0 0 0", reply, sizeof(reply));
  if (serial_reply) {
    *serial_reply = reply;
  }
  return std::strstr(reply, "\"ok\":true") != nullptr;
}

void CheckTimestamp(const std::string& entry) {
  Prepare(entry != "dispatch");
  const uint32_t old_tick = published.current_tick;
  interrupt = Interrupt::kSample;
  Check(Submit(entry), "accept running request");
  Check(interrupt == Interrupt::kNone && board_basepri == 0,
        "inject before lock and restore mask");
  const uint32_t new_tick = published.current_tick;
  AdvanceSample(old_tick + config.command_timeout_ms * (G431_TIM2_HZ / 1000U));
  axis.Step(published);
  Check(axis.status().fault == phasechord::AxisFault::kNone,
        "request must retain its full timeout from the locked sample");
  AdvanceSample(new_tick + config.command_timeout_ms * (G431_TIM2_HZ / 1000U));
  axis.Step(published);
  Check(axis.status().fault == phasechord::AxisFault::kCommandTimeout,
        "request expires at the locked sample deadline");
  Check(full_snapshot_reads == 0,
        "running request must not copy the full board snapshot");
}

void CheckInvalid(const std::string& entry, bool encoder) {
  Prepare(true);
  interrupt = encoder ? Interrupt::kInvalidEncoder : Interrupt::kInvalidCurrent;
  CanImpedanceFeedback feedback{};
  std::string reply;
  Check(Submit(entry, &feedback, &reply),
        "accept target before the next fault-processing step");
  Check(interrupt == Interrupt::kNone && board_basepri == 0,
        "inject and restore mask");
  if (entry == "can") {
    Check(feedback.position_valid == !encoder &&
              feedback.velocity_valid == !encoder && !feedback.iq_valid,
          "CAN feedback must use validity from the locked board sample");
  } else {
    Check(reply.find(encoder ? "\"valid\":[0,0,0]" : "\"valid\":[1,1,0]") !=
              std::string::npos,
          "serial feedback must use validity from the locked board sample");
  }
  Check(full_snapshot_reads == 0,
        "impedance update must not copy the full board snapshot");
}

void CheckEnableRetry() {
  if (axis.status().state == phasechord::AxisState::kFault) {
    published.pwm_enabled = published.pwm_armed = false;
    AdvanceSample();
    axis.Step(published);
    phasechord::AxisRequest clear_prev{phasechord::AxisRequestKind::kClear};
    clear_prev.remote = true;
    Check(Dispatch(clear_prev) && axis.idle(),
          "clear prior timeout fault before enable retry check");
  }
  Prepare(false);
  phasechord::AxisRequest stop{phasechord::AxisRequestKind::kStop};
  stop.remote = true;
  Check(Dispatch(stop), "stop before enable retry check");
  AdvanceSample();
  axis.Step(published);
  published.pwm_enabled = published.pwm_armed = false;
  Check(axis.idle(), "axis returns to idle before enable retry check");

  // 1) 无板层故障时允许最多 2 拍顺延，第 3 拍成功开桥。
  phasechord::AxisRequest start{phasechord::AxisRequestKind::kStartCurrent};
  start.remote = true;
  enable_fail_remaining = 2;
  enable_fault = G431_FAULT_NONE;
  Check(Dispatch(start), "start current for transient enable delay");
  for (int i = 0; i < 2; ++i) {
    AdvanceSample();
    G431_IO_OnSample(&published);
    Check(axis.status().state == phasechord::AxisState::kCurrent &&
              axis.status().fault == phasechord::AxisFault::kNone &&
              !published.pwm_enabled,
          "transient cross-tick enable rejection defers without faulting");
  }
  AdvanceSample();
  G431_IO_OnSample(&published);
  Check(axis.status().state == phasechord::AxisState::kCurrent &&
            axis.status().fault == phasechord::AxisFault::kNone &&
            published.pwm_enabled,
        "enable succeeds on the 3rd sample after deferring");

  // 2) 连续 3 拍无板层故障仍开桥失败时锁存 kControl。
  Check(Dispatch(stop), "stop before consecutive enable failure check");
  AdvanceSample();
  axis.Step(published);
  published.pwm_enabled = published.pwm_armed = false;
  enable_fail_remaining = 3;
  enable_fault = G431_FAULT_NONE;
  Check(Dispatch(start), "start current for persistent enable failure");
  for (int i = 0; i < 2; ++i) {
    AdvanceSample();
    G431_IO_OnSample(&published);
    Check(axis.status().state == phasechord::AxisState::kCurrent,
          "first two consecutive enable failures still defer");
  }
  AdvanceSample();
  G431_IO_OnSample(&published);
  Check(axis.status().state == phasechord::AxisState::kFault &&
            axis.status().fault == phasechord::AxisFault::kControl,
        "3rd consecutive enable failure latches kControl");

  // 3) 伴随板层故障时首拍即锁存 kBoard，不做顺延。
  phasechord::AxisRequest clear{phasechord::AxisRequestKind::kClear};
  clear.remote = true;
  Check(Dispatch(clear) && axis.idle(), "clear kControl fault");
  enable_fail_remaining = 1;
  enable_fault = G431_FAULT_OVERRUN;
  Check(Dispatch(start), "start current for board fault on enable");
  AdvanceSample();
  G431_IO_OnSample(&published);
  Check(axis.status().state == phasechord::AxisState::kFault &&
            axis.status().fault == phasechord::AxisFault::kBoard,
        "enable failure with board fault trips kBoard immediately");
  enable_fail_remaining = 0;
  enable_fault = G431_FAULT_NONE;
  published.fault = G431_FAULT_NONE;
}

void CheckCanErrorsReply() {
  char reply[256];
  Axis_Command("can_errors", reply, sizeof(reply));
  Check(!std::strcmp(reply,
                     "{\"ok\":true,\"total\":21,\"tx_expired\":1,"
                     "\"tx_fifo_full\":2,\"bus_off\":3,\"rx_invalid\":4,"
                     "\"isotp_timeout\":5}\n"),
        "report each CAN error cause");
}

bool Set(const char* key, float value) {
  char command[96], reply[256];
  std::snprintf(command, sizeof(command), "set %s %.9g", key,
                static_cast<double>(value));
  Axis_Command(command, reply, sizeof(reply));
  return std::strstr(reply, "\"ok\":true") != nullptr;
}

unsigned ConfigRevision() {
  char reply[256];
  Axis_Command("cfg snapshot", reply, sizeof(reply));
  const char* field = std::strstr(reply, "\"revision\":");
  Check(field != nullptr, "read the configuration revision");
  return static_cast<unsigned>(
      std::strtoul(field + std::strlen("\"revision\":"), nullptr, 10));
}

void EstablishReference() {
  AdvanceSample();
  axis.Step(published);
  phasechord::AxisRequest reference{
      phasechord::AxisRequestKind::kSetPositionReference};
  reference.value = 0.25f;
  Check(Dispatch(reference), "establish reference");
}

void CheckReferenceAcrossSet() {
  using phasechord::AxisConfig;
  Prepare(false);
  phasechord::AxisRequest stop{phasechord::AxisRequestKind::kStop};
  Check(Dispatch(stop), "stop before configuration writes");
  AdvanceSample();
  axis.Step(published);
  published.pwm_enabled = false;
  Check(axis.idle(), "configuration writes start from idle");

  // 原值写回也走各自的应用路径，因此可穷举全部键而不改变配置。
  unsigned preserved = 0;
  for (const auto& field : phasechord::config_schema::kFields) {
    EstablishReference();
    float value = 0.0f;
    Check(phasechord::ConfigGet(config, field.key, value), "read field");
    (void)Set(field.key, value);
    const bool mechanics =
        field.offset == offsetof(AxisConfig, inertia_kg_m2) ||
        field.offset == offsetof(AxisConfig, friction_positive_nm) ||
        field.offset == offsetof(AxisConfig, friction_negative_nm) ||
        field.offset == offsetof(AxisConfig, friction_blend_turns_s) ||
        field.offset == offsetof(AxisConfig, viscous_nm_s_per_turn);
    Check(axis.status().position_reference_valid == mechanics, field.key);
    preserved += mechanics;
  }
  Check(preserved == 5, "only the mechanics keys preserve the reference");

  EstablishReference();
  const float position = axis.status().referenced_position_turns;
  const unsigned pauses = acquisition_pauses;
  const unsigned revision = ConfigRevision();
  Check(Set("inertia_kg_m2", 2e-5f) && config.inertia_kg_m2 == 2e-5f &&
            ConfigRevision() == revision + 1,
        "accept a mechanics write and advance the revision");
  Check(!Set("inertia_kg_m2", -1.0f) && config.inertia_kg_m2 == 2e-5f,
        "reject an out-of-range mechanics write");
  // 校零可能写入超出 ADC 合法区间的零偏，使整份配置在下次写入时校验失败。
  const float offset = config.current_offset_counts[0];
  config.current_offset_counts[0] = config.adc_max_counts + 1.0f;
  Check(!Set("viscous_nm_s_per_turn", 1e-3f) &&
            config.viscous_nm_s_per_turn == 0.0f,
        "roll back a mechanics write that fails validation");
  config.current_offset_counts[0] = offset;
  Check(ConfigRevision() == revision + 1,
        "rejected mechanics writes leave the revision unchanged");
  AdvanceSample();
  axis.Step(published);
  Check(acquisition_pauses == pauses &&
            axis.status().position_reference_valid &&
            axis.status().referenced_position_turns == position,
        "accepted and rejected mechanics writes keep the reference");

  config_error = true;
  Check(Set("inertia_kg_m2", 3e-5f) && !config_error &&
            acquisition_pauses > pauses,
        "a mechanics write still recovers a failed configuration");
}

// 发送一条命令后取一帧遥测并解码。
StreamSample StreamAfter(const char* command) {
  char reply[256];
  Axis_Command(command, reply, sizeof(reply));
  Check(std::strstr(reply, "\"ok\":true") != nullptr, command);
  board_tim2.CNT += G431_TIM2_HZ / STREAM_MIN_HZ;
  char line[STREAM_TORQUE_LINE_SIZE + 1U];
  const size_t length = Axis_PollStreamFrame(line, sizeof(line));
  StreamSample sample{};
  Check(StreamWire_Decode(line, length, &sample), "decode a stream frame");
  return sample;
}

void CheckStreamTorqueFeedforward() {
  Prepare(false);
  phasechord::AxisRequest stop{phasechord::AxisRequestKind::kStop};
  Check(Dispatch(stop), "stop before presetting the feedforward");
  AdvanceSample();
  axis.Step(published);
  published.pwm_enabled = false;
  Check(!StreamAfter("stream on 500").has_torque_ff,
        "frames omit the feedforward unless requested");
  const auto initial = StreamAfter("stream on 500 torque_ff");
  Check(initial.has_torque_ff && initial.torque_ff == 0.0f,
        "the requested feedforward starts at zero");
  Check(StreamAfter("torque_ff -0.0125").torque_ff == -0.0125f,
        "frames report the accepted feedforward");
  char reply[256];
  Axis_Command("torque_ff 1", reply, sizeof(reply));
  Check(std::strstr(reply, "\"ok\":false") != nullptr,
        "reject a feedforward beyond the torque limit");
  Check(StreamAfter("status").torque_ff == -0.0125f,
        "a rejected feedforward leaves the reported value unchanged");
  Check(!StreamAfter("stream on 200").has_torque_ff,
        "restarting without the option restores the basic frame");
}
}  // namespace

extern "C" void BoardRequestBeforeLock(void) {
  if (board_basepri || interrupt == Interrupt::kNone) {
    return;
  }
  const auto kind = interrupt;
  interrupt = Interrupt::kNone;
  AdvanceSample();
  if (kind == Interrupt::kSample) {
    axis.Step(published);
  } else {
    // 板层提前退出时轴缓存尚未消费坏样本，反馈仍须使用最新板层有效位。
    if (kind == Interrupt::kInvalidEncoder) {
      published.encoder_valid = false;
    } else {
      published.phase[0].current_valid = false;
    }
  }
}

extern "C" {
void G431_IO_GetSnapshot(G431_Snapshot* sample) {
  ++full_snapshot_reads;
  *sample = published;
}
void G431_IO_GetRequestSnapshot(G431_RequestSnapshot* sample) {
  Check(board_basepri == G431_ADC_IRQ_PRIORITY << (8u - __NVIC_PRIO_BITS),
        "request snapshot must be read under the axis lock");
  *sample = {published.current_tick,
             published.pwm_period_ticks,
             published.fault,
             published.current_tick_valid,
             published.encoder_valid,
             published.phase[0].current_valid,
             published.phase[1].current_valid,
             published.running,
             published.pwm_armed,
             published.pwm_enabled,
             published.zero_active};
}
void G431_IO_GetStreamSnapshot(G431_StreamSnapshot* sample) {
  *sample = {published.current_tick,  published.pwm_period_ticks,
             published.fault,         published.current_tick_valid,
             published.encoder_valid, published.running,
             published.pwm_enabled};
}
uint32_t G431_IO_SampleCycle(void) { return published.cycle; }
bool G431_IO_Start(void) { return true; }
bool G431_IO_Pause(void) {
  ++acquisition_pauses;
  return true;
}
bool G431_IO_Resume(void) { return true; }
G431_PollStatus G431_IO_Poll(void) {
  return {published.fault, !published.running, false};
}
bool G431_IO_ConfigurePwm(const G431_PwmConfig*) { return true; }
bool G431_IO_ConfigureBreak(uint16_t, uint16_t) { return true; }
bool G431_IO_SetCurrentAdcRange(uint16_t, uint16_t) { return true; }
bool G431_IO_SetCurrentCalibration(unsigned, float, float, bool) {
  return true;
}
bool G431_IO_RequestZero(void) { return false; }
void G431_IO_ZeroCancel(void) {}
bool G431_IO_InjectFault(G431_FaultInjection) { return false; }
bool G431_IO_EnableOutputs(void) {
  if (enable_fail_remaining > 0U) {
    --enable_fail_remaining;
    if (enable_fault != G431_FAULT_NONE) {
      published.fault = enable_fault;
    }
    return false;
  }
  published.pwm_enabled = true;
  return true;
}
void G431_IO_DisableOutputs(void) {
  published.pwm_enabled = published.pwm_armed = false;
}
bool G431_IO_CommitPwm(uint32_t, float, float, float) { return true; }
G431_Fault G431_IO_GetFault(void) { return published.fault; }
bool G431_IO_ClearFault(void) {
  published.fault = G431_FAULT_NONE;
  return true;
}
const char* G431_IO_OutputBlockerFor(bool) { return nullptr; }
G431_PwmLatchMode G431_IO_GetPwmLatchMode(void) {
  return G431_PWM_LATCH_NEXT_PEAK;
}
uint32_t G431_IO_GetPwmLatchOffsetTicks(void) { return 0; }
uint32_t G431_IO_GetPwmCutoffOffsetTicks(void) { return 0; }
bool Can_Init(unsigned, bool) { return true; }
void Can_Poll(void) {}
uint32_t Can_Errors(void) { return 0; }
CanErrorCounts Can_ErrorCounts(void) { return {21, 1, 2, 3, 4, 5}; }
bool Can_PeriodicFeedbackEnabled(void) { return false; }
void Can_SetPeriodicFeedback(bool) {}
void Console_Init(void) {}
void Console_Poll(void) {}
uint32_t Console_RxErrors(void) { return 0; }
bool ConfigFlash_Read(void*, unsigned, size_t, void*, size_t) { return false; }
bool ConfigFlash_Erase(void*, unsigned) { return false; }
bool ConfigFlash_Program(void*, unsigned, size_t, uint64_t) { return false; }
void CrashRecord_GetSnapshot(CrashSnapshot* snapshot) { *snapshot = {}; }
void CrashRecord_ClearSaved(void) {}
}

int main(int argc, char** argv) {
  Check(argc == 3, "entry and scenario arguments");
  const std::string entry = argv[1], scenario = argv[2];
  if (scenario == "timestamp") {
    CheckTimestamp(entry);
    if (entry == "dispatch") {
      CheckEnableRetry();
    }
  } else if (scenario == "mechanics") {
    CheckReferenceAcrossSet();
  } else if (scenario == "stream") {
    CheckStreamTorqueFeedforward();
  } else if (scenario == "can_errors") {
    CheckCanErrorsReply();
  } else {
    CheckInvalid(entry, scenario == "encoder");
  }
  std::puts("axis request snapshot check passed");
}
