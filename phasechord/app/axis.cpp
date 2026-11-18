#include "app/axis.h"
#include "app/axis_controller.hpp"
#include "app/config_transfer.hpp"
#include "app/trace.hpp"
#include "board/config_flash.h"
#include "board/critical.h"
#include "communication/can.h"
#include "communication/can_protocol.h"
#include "communication/command.h"
#include "communication/console.h"
#include "tim.h"
#include "cordic.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace {
phasechord::AxisConfig config;
phasechord::ConfigTransfer config_transfer;
phasechord::AxisController axis;
phasechord::TraceCapture trace;
bool started, config_loaded, config_error, zero_requested;
const phasechord::ConfigFlashIo flash{nullptr, ConfigFlash_Read, ConfigFlash_Erase, ConfigFlash_Program};

phasechord::ServoSinCos HardwareSinCos(float radians) {
  constexpr float pi = 3.14159265358979323846f;
  if (radians >= pi) { radians -= 2.0f * pi; }
  CORDIC->WDATA = static_cast<uint32_t>(static_cast<int32_t>(radians * (2147483648.0f / pi)));
  const uint32_t start = TIM2->CNT;
  while ((CORDIC->CSR & CORDIC_CSR_RRDY) == 0) {
    if (TIM2->CNT - start > 100) { return {NAN,NAN}; }
  }
  const int32_t cosine = static_cast<int32_t>(CORDIC->RDATA);
  const int32_t sine = static_cast<int32_t>(CORDIC->RDATA);
  return {sine * (1.0f / 2147483648.0f), cosine * (1.0f / 2147483648.0f)};
}

struct Observation {
  G431_Snapshot sample;
  phasechord::AxisStatus axis;
  unsigned trace_count;
  bool fresh, trace_ready;
};
Observation Observe() {
  Observation o{};
  const uint32_t mask = G431_ControlLock();
  G431_IO_GetSnapshot(&o.sample);
  static_assert(sizeof(phasechord::AxisStatus) % 4 == 0 && alignof(phasechord::AxisStatus) >= 4);
  G431_CopyAligned(&o.axis, &axis.status(), sizeof(o.axis));
  o.trace_count = trace.count(); o.trace_ready = trace.ready();
  const uint32_t now = TIM2->CNT;
  G431_ControlUnlock(mask);
  o.fresh = o.sample.running && o.sample.current_tick_valid &&
    now - o.sample.current_tick < 3U * o.sample.pwm_period_ticks;
  if (!o.fresh) { o.axis.position.valid = false; }
  return o;
}

bool ConfigureBreak() {
  if (!(config.trip_current_a > 0.0f) || (config.current_zero_valid_mask & 3U) != 3U) { return true; }
  const float a = config.current_offset_counts[0] + config.trip_current_a / std::abs(config.current_gain_a_per_count[0]);
  const float b = config.current_offset_counts[1] + config.trip_current_a / std::abs(config.current_gain_a_per_count[1]);
  return a > 0.0f && b > 0.0f && a < 4095.0f && b < 4095.0f &&
    G431_IO_ConfigureBreak(static_cast<uint16_t>(a), static_cast<uint16_t>(b));
}

bool ApplyConfig(bool invalidate_transfer = true) {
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

bool ConfigTransferReady() {
  return started && axis.idle() && !axis.calibration_pending() && !zero_requested;
}

bool ApplyTransferredConfig() {
  return ApplyConfig(false) && Can_Init(config.can_node_id);
}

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

bool IsDriveStart(const phasechord::AxisRequest& request) {
  return request.kind == phasechord::AxisRequestKind::kStartCurrent ||
    request.kind == phasechord::AxisRequestKind::kStartPosition ||
    request.kind == phasechord::AxisRequestKind::kCalibrate;
}

const char* DriveConfigBlocker() {
  if (config_error) { return "config_error"; }
  return started ? nullptr : "board_not_running";
}

void GetRequestSample(G431_Snapshot& s) {
  G431_IO_GetSnapshot(&s);
  if (TIM2->CNT - s.current_tick >= 3U * s.pwm_period_ticks) { s.running = false; }
}

bool Dispatch(const phasechord::AxisRequest& request, const char** blocker = nullptr) {
  const bool drive_start = IsDriveStart(request);
  if (drive_start || request.kind == phasechord::AxisRequestKind::kPwmTest) {
    if (const char* reason = DriveConfigBlocker()) {
      if (blocker) { *blocker = reason; }
      return false;
    }
  }
  if (request.kind == phasechord::AxisRequestKind::kEmergencyStop) { G431_IO_DisableOutputs(); }
  const uint32_t mask = G431_ControlLock();
  G431_Snapshot s;
  GetRequestSample(s);
  if (request.kind == phasechord::AxisRequestKind::kClear) {
    if (s.fault != G431_FAULT_NONE) { axis.Trip(phasechord::AxisFault::kBoard,s); }
    if (!G431_IO_ClearFault()) { G431_ControlUnlock(mask); return false; }
    GetRequestSample(s);
  }
  const char* board_blocker = drive_start ? G431_IO_OutputBlocker() : nullptr;
  if (board_blocker && blocker) {
    *blocker = axis.ReadyBlocker(request, s);
    if (!*blocker) { *blocker = board_blocker; }
  }
  const bool accepted = !board_blocker && axis.Request(request, s, blocker);
  if (accepted && (request.kind == phasechord::AxisRequestKind::kCurrentTarget ||
      request.kind == phasechord::AxisRequestKind::kFeedforwardTorque ||
      request.kind == phasechord::AxisRequestKind::kMove || request.kind == phasechord::AxisRequestKind::kVelocity ||
      request.kind == phasechord::AxisRequestKind::kStop || request.kind == phasechord::AxisRequestKind::kEmergencyStop ||
      request.kind == phasechord::AxisRequestKind::kPwmTest || request.kind == phasechord::AxisRequestKind::kCalibrate)) {
    trace.Trigger();
  }
  if (axis.idle() || axis.status().state == phasechord::AxisState::kFault) { G431_IO_DisableOutputs(); }
  G431_ControlUnlock(mask);
  return accepted;
}

const char* QueryReady(const phasechord::AxisRequest& request) {
  if (const char* reason = DriveConfigBlocker()) { return reason; }
  const uint32_t mask = G431_ControlLock();
  G431_Snapshot s;
  GetRequestSample(s);
  const char* blocker = axis.ReadyBlocker(request, s);
  if (!blocker) { blocker = G431_IO_OutputBlocker(); }
  G431_ControlUnlock(mask);
  return blocker;
}

void Ack(char* reply, size_t capacity, bool ok) {
  std::snprintf(reply, capacity, ok ? "{\"ok\":true}\n" :
    "{\"ok\":false,\"error\":\"invalid command, state, sample or parameter; inspect status\"}\n");
}
bool Integer(float value, unsigned maximum) {
  return value >= 0.0f && value <= maximum && value == std::floor(value);
}
phasechord::CalibrationKind CalibrationName(const char* name) {
  if (!std::strcmp(name,"r")) return phasechord::CalibrationKind::kResistance;
  if (!std::strcmp(name,"l")) return phasechord::CalibrationKind::kInductance;
  if (!std::strcmp(name,"commutation")) return phasechord::CalibrationKind::kCommutation;
  if (!std::strcmp(name,"encoder")) return phasechord::CalibrationKind::kEncoderCorrection;
  if (!std::strcmp(name,"cogging")) return phasechord::CalibrationKind::kCogging;
  return phasechord::CalibrationKind::kNone;
}
bool StartName(const char* name, phasechord::AxisRequest& request) {
  if (!std::strcmp(name,"current")) request.kind = phasechord::AxisRequestKind::kStartCurrent;
  else if (!std::strcmp(name,"position")) request.kind = phasechord::AxisRequestKind::kStartPosition;
  else return false;
  return true;
}
}  // namespace

extern "C" void Axis_Init(void) {
  config_loaded = phasechord::ConfigLoad(flash, config);
  started = G431_IO_Start();
  if (started) { config_error = !ApplyConfig(); }
  (void)Can_Init(config.can_node_id);
  Console_Init();
}

extern "C" void Axis_Poll(void) {
  G431_IO_Poll();
  const auto observation = Observe();
  if (!observation.fresh || observation.sample.fault != G431_FAULT_NONE) {
    const uint32_t mask = G431_ControlLock();
    G431_Snapshot current;
    G431_IO_GetSnapshot(&current);
    if (current.fault != G431_FAULT_NONE) { axis.Trip(phasechord::AxisFault::kBoard,current); }
    if (!current.running || !current.current_tick_valid ||
        TIM2->CNT - current.current_tick >= 3U * current.pwm_period_ticks) { axis.InvalidateSample(current); }
    if (axis.status().state == phasechord::AxisState::kFault) { G431_IO_DisableOutputs(); }
    G431_ControlUnlock(mask);
  }
  if (zero_requested && !observation.sample.zero_active) {
    CopyOffsets(observation.sample);
    config_error = !ConfigureBreak();
    zero_requested = false;
  }
  if (axis.idle() && axis.ConsumeCalibration(config)) { config_error = !ApplyConfig(); }
  Can_Poll();
  Console_Poll();
}

extern "C" void G431_IO_OnSample(const G431_Snapshot* sample) {
  const auto output = axis.Step(*sample, HardwareSinCos);
  if (output.disable) { G431_IO_DisableOutputs(); }
  else if (output.enable) {
    if (!G431_IO_EnableOutputs()) {
      axis.Trip(G431_IO_GetFault() == G431_FAULT_NONE ? phasechord::AxisFault::kControl : phasechord::AxisFault::kBoard, *sample);
      G431_IO_DisableOutputs();
    }
  } else if (output.commit && !G431_IO_CommitPwm(sample->cycle, output.duty_a, output.duty_b, output.duty_c)) {
    axis.Trip(G431_IO_GetFault() == G431_FAULT_NONE ? phasechord::AxisFault::kControl : phasechord::AxisFault::kBoard, *sample);
    G431_IO_DisableOutputs();
  }
  trace.Sample(*sample, axis.status());
}

extern "C" bool Axis_CanCommand(uint8_t opcode, float value) {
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
    case CAN_CLEAR: r.kind = phasechord::AxisRequestKind::kClear; break;
    case CAN_HEARTBEAT: break;
    case CAN_REFERENCE: r.kind = phasechord::AxisRequestKind::kSetPositionReference; break;
    case CAN_TORQUE_FF: r.kind = phasechord::AxisRequestKind::kFeedforwardTorque; break;
    case CAN_VELOCITY: r.kind = phasechord::AxisRequestKind::kVelocity; break;
    default: return false;
  }
  return Dispatch(r);
}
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

extern "C" void Axis_Command(const char* line, char* reply, size_t capacity) {
  if (config_transfer.Handle(line, reply, capacity, config, ConfigTransferReady, ApplyTransferredConfig)) { return; }
  const Command c = Command_Parse(line);
  phasechord::AxisRequest request{phasechord::AxisRequestKind::kHeartbeat};
  request.remote = true;
  request.value = c.values[0];
  bool ok = false;
  const char* blocker = nullptr;
  switch (c.kind) {
    case COMMAND_HELP:
      std::snprintf(reply, capacity,
        "{\"ok\":true,\"commands\":\"info status zero gain get set save load defaults start current|position ready current|position|r|l|commutation|encoder|cogging reference turns motion torque_ff Nm iq move velocity stop estop clear ping pwm a b c ms cal status|r|l|commutation|encoder|cogging inject adc|spi|overrun|break trace arm|start|get n table encoder|cogging n\"}\n");
      return;
    case COMMAND_INFO: {
      const auto* uid = reinterpret_cast<volatile const uint32_t*>(UID_BASE);
      std::snprintf(reply, capacity,
        "{\"ok\":true,\"fw\":3,\"device_id\":%lu,\"sysclk_hz\":%lu,\"tick_hz\":%u,\"board_uid\":\"%08lx%08lx%08lx\"}\n",
        (unsigned long)DBGMCU->IDCODE,(unsigned long)SystemCoreClock,G431_TIM2_HZ,
        (unsigned long)uid[0],(unsigned long)uid[1],(unsigned long)uid[2]);
      return;
    }
    case COMMAND_READY:
      if (!StartName(c.name, request)) {
        request.kind = phasechord::AxisRequestKind::kCalibrate;
        request.calibration = CalibrationName(c.name);
        if (request.calibration == phasechord::CalibrationKind::kNone) { blocker = "unknown_action"; break; }
      }
      blocker = QueryReady(request);
      std::snprintf(reply, capacity, "{\"ok\":true,\"ready\":%s,\"reason\":\"%s\"}\n",
        blocker ? "false" : "true", blocker ? blocker : "ready");
      return;
    case COMMAND_STATUS: {
      const auto o = Observe(); const auto& s = o.sample; const auto& a = o.axis;
      std::snprintf(reply, capacity,
        "{\"ok\":true,\"state\":\"%s\",\"fault\":%u,\"board_fault\":%u,\"started\":%u,\"config_loaded\":%u,\"config_error\":%u,"
        "\"cycle\":%lu,\"tick\":%lu,\"pwm\":%u,\"armed\":%u,\"fresh\":%u,\"pwm_hz\":%.3f,\"pwm_dt\":%.9f,"
        "\"raw\":[%u,%u,%u],\"raw_valid\":[%u,%u,%u],\"current_valid\":[%u,%u,%u],\"adc_range\":[%lu,%lu],\"zero\":[%u,%u,%u],\"zero_active\":%u,\"amps\":[%.5f,%.5f,%.5f],"
        "\"encoder\":%u,\"encoder_valid\":%u,\"position_whole\":%lld,\"position_turn\":%.7f,\"position_valid\":%u,\"velocity\":%.5f,"
        "\"id\":%.5f,\"iq\":%.5f,\"iq_ref\":%.5f,\"vd\":%.5f,\"vq\":%.5f,\"voltage_limited\":%u,\"current_limited\":%u,"
        "\"cal_progress\":%.4f,\"cal_failure\":%u,\"adc_errors\":%lu,\"spi_errors\":%lu,\"timing_errors\":%lu,\"parity_errors\":%lu,\"magnet_errors\":%lu,"
        "\"isr_cycles\":%lu,\"max_isr_cycles\":%lu,\"deadline_margin\":%lu,\"min_deadline_margin\":%lu,\"overruns\":%lu,"
        "\"uart_errors\":%lu,\"can_errors\":%lu,\"continuity_losses\":%lu,\"trace_count\":%u,\"trace_ready\":%u,"
        "\"fault_cycle\":%lu,\"fault_tick\":%lu,\"fault_ia\":%.5f,\"fault_ib\":%.5f,\"fault_encoder\":%u}\n",
        phasechord::AxisStateName(a.state),(unsigned)a.fault,(unsigned)s.fault,started,config_loaded,config_error,
        (unsigned long)s.cycle,(unsigned long)s.current_tick,s.pwm_enabled,s.pwm_armed,o.fresh,
        (double)s.pwm_hz,(double)s.pwm_dt,s.phase[0].raw,s.phase[1].raw,s.phase[2].raw,
        s.phase[0].raw_valid,s.phase[1].raw_valid,s.phase[2].raw_valid,
        s.phase[0].current_valid,s.phase[1].current_valid,s.phase[2].current_valid,
        (unsigned long)config.adc_min_counts,(unsigned long)config.adc_max_counts,
        s.phase[0].zero_valid,s.phase[1].zero_valid,s.phase[2].zero_valid,s.zero_active,
        (double)s.phase[0].amps,(double)s.phase[1].amps,(double)s.phase[2].amps,
        s.encoder_raw,s.encoder_valid && o.fresh,(long long)a.position.whole_turns,
        (double)a.position.fractional_turns,a.position.valid,(double)a.position.velocity_turns_s,
        (double)a.current.id_a,(double)a.current.iq_a,(double)a.current.iq_target_a,
        (double)a.current.vd_v,(double)a.current.vq_v,a.current.voltage_limited,a.current.current_limited,
        (double)a.calibration_progress,(unsigned)a.calibration_failure,
        (unsigned long)s.adc_errors,(unsigned long)s.spi_errors,(unsigned long)s.timing_errors,
        (unsigned long)s.parity_errors,(unsigned long)s.magnet_errors,(unsigned long)s.isr_cycles,
        (unsigned long)s.max_isr_cycles,(unsigned long)s.deadline_margin_ticks,
        (unsigned long)s.min_deadline_margin_ticks,(unsigned long)s.overruns,
        (unsigned long)Console_RxErrors(),(unsigned long)Can_Errors(),(unsigned long)a.continuity_losses,
        o.trace_count,o.trace_ready,(unsigned long)a.fault_cycle,(unsigned long)a.fault_tick,
        (double)a.fault_ia,(double)a.fault_ib,a.fault_encoder);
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
    case COMMAND_SET:
    case COMMAND_GAIN: {
      if (!axis.idle() || axis.calibration_pending() || zero_requested) { break; }
      const auto previous = config;
      char gain_key[] = "gain_a";
      if (c.kind == COMMAND_GAIN) { gain_key[5] = static_cast<char>('a' + c.phase); }
      ok = phasechord::ConfigSet(config,c.kind == COMMAND_GAIN ? gain_key : c.name,c.values[0]) && ApplyConfig();
      if (!ok) { config = previous; (void)ApplyConfig(); }
      else if (!std::strcmp(c.name,"can_node_id")) { ok = Can_Init(config.can_node_id); }
      break;
    }
    case COMMAND_ZERO:
      ok = axis.idle() && !axis.calibration_pending() && G431_IO_RequestZero(); zero_requested |= ok; break;
    case COMMAND_SAVE:
      if (axis.idle() && !axis.calibration_pending() && !zero_requested && G431_IO_Pause()) {
        // Flash operations interrupt encoder tracking; a single-turn sensor cannot recover lost turns.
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
        (void)Can_Init(config.can_node_id);
      }
      break;
    case COMMAND_START:
      if (!StartName(c.name, request)) { blocker = "unknown_action"; break; }
      ok = Dispatch(request, &blocker); break;
    case COMMAND_IQ: request.kind = phasechord::AxisRequestKind::kCurrentTarget; ok=Dispatch(request); break;
    case COMMAND_REFERENCE: request.kind = phasechord::AxisRequestKind::kSetPositionReference; ok=Dispatch(request); break;
    case COMMAND_FEEDFORWARD: request.kind = phasechord::AxisRequestKind::kFeedforwardTorque; ok=Dispatch(request); break;
    case COMMAND_MOVE: request.kind = phasechord::AxisRequestKind::kMove; ok=Dispatch(request); break;
    case COMMAND_VELOCITY: request.kind = phasechord::AxisRequestKind::kVelocity; ok=Dispatch(request); break;
    case COMMAND_STOP:
      G431_IO_ZeroCancel(); request.kind=phasechord::AxisRequestKind::kStop; ok=Dispatch(request); break;
    case COMMAND_ESTOP: request.kind=phasechord::AxisRequestKind::kEmergencyStop; ok=Dispatch(request); break;
    case COMMAND_CLEAR: request.kind=phasechord::AxisRequestKind::kClear; ok=Dispatch(request); break;
    case COMMAND_PING: ok=Dispatch(request); break;
    case COMMAND_PWM:
      if (!Integer(c.values[3],10000) || !(config.trip_current_a > 0.0f)) break;
      request.kind=phasechord::AxisRequestKind::kPwmTest; request.duration_ms=(uint32_t)c.values[3];
      for(unsigned i=0;i<3;++i) request.duty[i]=c.values[i];
      ok=Dispatch(request); break;
    case COMMAND_CALIBRATE:
      if (!std::strcmp(c.name,"status")) {
        phasechord::ResistanceDiagnostics d;
        const uint32_t mask = G431_ControlLock();
        G431_CopyAligned(&d, &axis.resistance_diagnostics(), sizeof(d));
        G431_ControlUnlock(mask);
        std::snprintf(reply,capacity,
          "{\"ok\":true,\"low\":{\"valid\":%u,\"alpha_a\":%.7g,\"beta_a\":%.7g,\"alpha_v\":%.7g},"
          "\"high\":{\"valid\":%u,\"alpha_a\":%.7g,\"beta_a\":%.7g,\"alpha_v\":%.7g}}\n",
          (unsigned)d.low.valid,(double)d.low.mean_alpha_a,(double)d.low.mean_beta_a,(double)d.low.mean_alpha_v,
          (unsigned)d.high.valid,(double)d.high.mean_alpha_a,(double)d.high.mean_beta_a,(double)d.high.mean_alpha_v);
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
    case COMMAND_TRACE: {
      if(!Integer(c.values[0],10000)) break;
      const unsigned n=(unsigned)c.values[0];
      phasechord::TraceRecord record;
      if(!std::strcmp(c.name,"arm") || !std::strcmp(c.name,"start")) {
        const uint32_t mask=G431_ControlLock();
        ok=trace.Arm(n,!std::strcmp(c.name,"arm"));
        G431_ControlUnlock(mask);
      } else if(!std::strcmp(c.name,"get")) { ok=trace.Read(n,record); }
      if(ok && !std::strcmp(c.name,"get")) {
        std::snprintf(reply,capacity,
          "{\"ok\":true,\"tick\":%lu,\"cycle\":%lu,\"ia\":%.6f,\"ib\":%.6f,\"id\":%.6f,\"iq\":%.6f,\"iq_ref\":%.6f,\"da\":%.6f,\"db\":%.6f,\"dc\":%.6f,\"position\":%.7f,\"velocity\":%.6f,\"velocity_ref\":%.6f,\"acceleration_ref\":%.6f,\"position_error\":%.7f,\"state\":%u,\"fault\":%u,\"voltage_limited\":%u,\"current_limited\":%u}\n",
          (unsigned long)record.tick,(unsigned long)record.cycle,(double)record.ia,(double)record.ib,
          (double)record.id,(double)record.iq,(double)record.iq_ref,(double)record.da,(double)record.db,
          (double)record.dc,(double)record.position,(double)record.velocity,
          (double)record.reference_velocity,(double)record.reference_acceleration,(double)record.position_error,
          record.state,record.fault,record.voltage_limited,record.current_limited); return;
      }
      break;
    }
    case COMMAND_TABLE: {
      if(!Integer(c.values[0],255)) break;
      const unsigned n=(unsigned)c.values[0]; int value; float scale;
      if(!std::strcmp(c.name,"encoder")) {value=config.encoder_correction[n];scale=config.encoder_correction_scale_turns;}
      else if(!std::strcmp(c.name,"cogging")) {value=config.cogging[n];scale=config.cogging_scale_a;}
      else break;
      std::snprintf(reply,capacity,"{\"ok\":true,\"table\":\"%s\",\"index\":%u,\"value\":%d,\"scale\":%.9g}\n",c.name,n,value,(double)scale);return;
    }
    default: break;
  }
  if (!ok && blocker) {
    std::snprintf(reply, capacity, "{\"ok\":false,\"error\":\"%s\",\"reason\":\"%s\"}\n", blocker, blocker);
  } else {
    Ack(reply,capacity,ok);
  }
}
