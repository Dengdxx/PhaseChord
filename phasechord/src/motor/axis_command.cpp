/** @file axis_command.cpp
 *  @brief 实现前台 ASCII 命令分派（Axis_Command），按默认 -Oz 编译以控制
 *  Flash 体积。
 */

#include <cmath>
#include <cstdio>
#include <cstring>

#include "board/control_history.h"
#include "board/control_profile.h"
#include "board/crash_record.h"
#include "communication/can.h"
#include "communication/command.h"
#include "communication/console.h"
#include "communication/stream_wire.h"
#include "motor/axis.h"
#include "motor/axis_internal.hpp"
#include "tim.h"

namespace {

void Ack(char* reply, size_t capacity, bool ok) {
  std::snprintf(
      reply, capacity,
      ok ? "{\"ok\":true}\n"
         : "{\"ok\":false,\"error\":\"invalid command, state, sample or "
           "parameter; inspect status\"}\n");
}

// 命令参数使用的计数/索引：必须是非负整数且不超过上限。
bool Integer(float value, unsigned maximum) {
  return value >= 0.0f && value <= maximum && value == std::floor(value);
}

phasechord::CalibrationKind CalibrationName(const char* name) {
  if (!std::strcmp(name, "r")) return phasechord::CalibrationKind::kResistance;
  if (!std::strcmp(name, "l")) return phasechord::CalibrationKind::kInductance;
  if (!std::strcmp(name, "commutation"))
    return phasechord::CalibrationKind::kCommutation;
  if (!std::strcmp(name, "encoder"))
    return phasechord::CalibrationKind::kEncoderCorrection;
  if (!std::strcmp(name, "encoder_refine"))
    return phasechord::CalibrationKind::kEncoderRefine;
  if (!std::strcmp(name, "cogging"))
    return phasechord::CalibrationKind::kCogging;
  return phasechord::CalibrationKind::kNone;
}

bool StartName(const char* name, phasechord::AxisRequest& request) {
  if (!std::strcmp(name, "current"))
    request.kind = phasechord::AxisRequestKind::kStartCurrent;
  else if (!std::strcmp(name, "position"))
    request.kind = phasechord::AxisRequestKind::kStartPosition;
  else if (!std::strcmp(name, "impedance"))
    request.kind = phasechord::AxisRequestKind::kStartImpedance;
  else if (!std::strcmp(name, "open_loop"))
    request.kind = phasechord::AxisRequestKind::kStartOpenLoop;
  else
    return false;
  return true;
}

}  // namespace

extern "C" PHASECHORD_FG_OPT void Axis_Command(const char* line, char* reply,
                                               size_t capacity) {
  using namespace phasechord::axis_app;
  // 先交给配置传输通道；它不处理时才按普通命令解析。
  if (config_transfer.Handle(line, reply, capacity, config, ConfigTransferReady,
                             ApplyTransferredConfig)) {
    return;
  }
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
          "crash status|clear can_errors "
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
          "crash status|clear can_errors\"}\n");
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
          {
            AxisLockGuard lock;
            ControlHistory_GlobalGetStatus(G431_TIM2_HZ, &history_status);
          }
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
          {
            AxisLockGuard lock;
            ControlHistory_GlobalCopyPage(offset, read_count, &page);
          }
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
        {
          AxisLockGuard lock;
          if (axis.idle()) {
            G431_Snapshot sample;
            G431_IO_GetSnapshot(&sample);
            if (!sample.pwm_enabled && !sample.pwm_armed) {
              ControlHistory_GlobalReset();
              ok = true;
            }
          }
        }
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
        {
          AxisLockGuard lock;
          ControlProfile_GetSnapshot(&stats);
        }
        (void)phasechord::FormatTimingStatusReply(&stats, reply, capacity);
#else
        (void)phasechord::FormatTimingStatusReply(nullptr, reply, capacity);
#endif
        return;
      }
#if PHASECHORD_CONTROL_PROFILE
      {
        {
          AxisLockGuard lock;
          if (axis.idle()) {
            G431_Snapshot sample;
            G431_IO_GetSnapshot(&sample);
            if (!sample.pwm_enabled && !sample.pwm_armed) {
              ControlProfile_Reset();
              ok = true;
            }
          }
        }
        if (!ok) {
          blocker = "requires_idle_pwm_off";
        }
      }
#else
      blocker = "timing_disabled";
#endif
      break;
    case COMMAND_CAN_ERRORS: {
      const CanErrorCounts n = Can_ErrorCounts();
      std::snprintf(reply, capacity,
                    "{\"ok\":true,\"total\":%lu,\"tx_expired\":%lu,"
                    "\"tx_fifo_full\":%lu,\"bus_off\":%lu,"
                    "\"rx_invalid\":%lu,\"isotp_timeout\":%lu}\n",
                    static_cast<unsigned long>(n.total),
                    static_cast<unsigned long>(n.tx_expired),
                    static_cast<unsigned long>(n.tx_fifo_full),
                    static_cast<unsigned long>(n.bus_off),
                    static_cast<unsigned long>(n.rx_invalid),
                    static_cast<unsigned long>(n.isotp_timeout));
      return;
    }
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
        stream_torque_ff = c.stream_torque_ff != 0U;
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
        if (request.calibration == phasechord::CalibrationKind::kNone) {
          blocker = "unknown_action";
          break;
        }
      }
      (void)phasechord::FormatAxisReadyReply(QueryReady(request), reply,
                                             capacity);
      return;
    case COMMAND_STATUS: {
      const auto o = Observe();
      const auto& s = o.sample;
      const auto& a = o.axis;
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
      std::snprintf(
          reply, capacity,
          "{\"ok\":true,\"reference_valid\":%u,\"referenced_position_turns\":%."
          "9g,"
          "\"reference_velocity_turns_s\":%.9g,\"reference_acceleration_turns_"
          "s2\":%.9g,"
          "\"position_error_turns\":%.9g,\"velocity_error_turns_s\":%.9g}\n",
          a.position_reference_valid && o.fresh,
          (double)a.referenced_position_turns,
          (double)a.reference_velocity_turns_s,
          (double)a.reference_acceleration_turns_s2,
          (double)a.following_position_error_turns,
          (double)a.following_velocity_error_turns_s);
      return;
    }
    case COMMAND_GET: {
      float value;
      if (phasechord::ConfigGet(config, c.name, value)) {
        std::snprintf(reply, capacity,
                      "{\"ok\":true,\"key\":\"%s\",\"value\":%.9g}\n", c.name,
                      (double)value);
        return;
      }
      break;
    }
    case COMMAND_SET: {
      // 配置校验或应用失败时尝试恢复旧配置；后续 CAN 初始化失败不回滚。
      if (!axis.idle() || axis.calibration_pending() || zero_requested) {
        break;
      }
      const auto previous = config;
      // 上次应用失败后板层与控制器可能未同步，此时机械参数也走整份重配。
      const bool mechanics =
          !config_error && phasechord::ConfigIsMechanics(c.name);
      ok = phasechord::ConfigSet(config, c.name, c.values[0]) &&
           (mechanics ? ApplyMechanics() : ApplyConfig());
      if (!ok) {
        config = previous;
        if (!mechanics) {
          (void)ApplyConfig();
        }
      } else if (!std::strcmp(c.name, "can_node_id") ||
                 !std::strcmp(c.name, "can_fd")) {
        ok = Can_Init(config.can_node_id, config.can_fd != 0);
      }
      break;
    }
    case COMMAND_ZERO:
      // 关桥不保证实际电流为零，发出 zero 前应先确认；结果由 Axis_Poll 收尾。
      ok = axis.idle() && !axis.calibration_pending() && G431_IO_RequestZero();
      zero_requested |= ok;
      break;
    case COMMAND_SAVE:
      if (axis.idle() && !axis.calibration_pending() && !zero_requested &&
          G431_IO_Pause()) {
        // Flash 操作会中断编码器跟踪；单圈传感器无法恢复丢失的圈数。
        G431_Snapshot paused_sample;
        G431_IO_GetSnapshot(&paused_sample);
        axis.InvalidateSample(paused_sample);
        ok = phasechord::ConfigSave(flash, config);
        ok = G431_IO_Resume() && ok;
      }
      break;
    case COMMAND_LOAD:
    case COMMAND_DEFAULTS:
      if (axis.idle() && !axis.calibration_pending() && !zero_requested &&
          G431_IO_Pause()) {
        config_loaded =
            c.kind == COMMAND_LOAD && phasechord::ConfigLoad(flash, config);
        if (c.kind == COMMAND_DEFAULTS) {
          config = {};
        }
        ok = ApplyConfig() && (c.kind == COMMAND_DEFAULTS || config_loaded);
        (void)Can_Init(config.can_node_id, config.can_fd != 0);
      }
      break;
    case COMMAND_START:
      if (!StartName(c.name, request)) {
        blocker = "unknown_action";
        break;
      }
      ok = Dispatch(request, &blocker);
      break;
    case COMMAND_IQ:
      request.kind = phasechord::AxisRequestKind::kCurrentTarget;
      ok = Dispatch(request);
      break;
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
      bool accepted = false;
      CanImpedanceFeedback feedback{};
      {
        AxisLockGuard lock;
        const auto request_sample = GetRequestSample();
        sample.current_tick = request_sample.current_tick;
        accepted = axis.Request(request, sample, &blocker);
        const auto& status = axis.status();
        if (axis.idle() || status.state == phasechord::AxisState::kFault) {
          G431_IO_DisableOutputs();
          FreezeHistoryIfFaulted(status, G431_IO_GetFault());
        }
        feedback = phasechord::MakeCanImpedanceFeedback(status, request_sample,
                                                        accepted);
      }
      if (!phasechord::FormatImpedanceCommandReply(feedback, blocker, reply,
                                                   capacity)) {
        Ack(reply, capacity, accepted);
      }
      return;
    }
    case COMMAND_REFERENCE:
      request.kind = phasechord::AxisRequestKind::kSetPositionReference;
      ok = Dispatch(request);
      break;
    case COMMAND_FEEDFORWARD:
      request.kind = phasechord::AxisRequestKind::kFeedforwardTorque;
      ok = Dispatch(request);
      break;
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
      G431_IO_ZeroCancel();
      request.kind = phasechord::AxisRequestKind::kStop;
      ok = Dispatch(request);
      break;
    case COMMAND_ESTOP:
      request.kind = phasechord::AxisRequestKind::kEmergencyStop;
      ok = Dispatch(request);
      break;
    case COMMAND_CLEAR:
      request.kind = phasechord::AxisRequestKind::kClear;
      ok = Dispatch(request);
      break;
    case COMMAND_PING:
      ok = Dispatch(request);
      break;
    case COMMAND_PWM:
      // 转成整数毫秒前拒绝小数；非零时长与占空比由控制器检查。
      if (!Integer(c.values[3], 10000) || !(config.trip_current_a > 0.0f))
        break;
      request.kind = phasechord::AxisRequestKind::kPwmTest;
      request.duration_ms = (uint32_t)c.values[3];
      for (unsigned i = 0; i < 3; ++i) request.duty[i] = c.values[i];
      ok = Dispatch(request);
      break;
    case COMMAND_CALIBRATE:
      if (!std::strcmp(c.name, "status")) {
        phasechord::ResistanceDiagnostics d;
        phasechord::CalibrationMotionDiagnostics motion;
        static_assert(sizeof(motion) % sizeof(uint32_t) == 0);
        // 在控制锁内拷贝，避免与快环并发读写。
        {
          AxisLockGuard lock;
          G431_CopyAligned(&d, &axis.resistance_diagnostics(), sizeof(d));
          G431_CopyAligned(&motion, &axis.calibration_motion_diagnostics(),
                           sizeof(motion));
        }
        (void)phasechord::FormatCalibrationStatusReply(d, motion, reply,
                                                       capacity);
        return;
      }
      request.kind = phasechord::AxisRequestKind::kCalibrate;
      request.calibration = CalibrationName(c.name);
      if (request.calibration == phasechord::CalibrationKind::kNone) {
        blocker = "unknown_action";
        break;
      }
      ok = Dispatch(request, &blocker);
      break;
    case COMMAND_INJECT:
      if (!std::strcmp(c.name, "adc"))
        ok = G431_IO_InjectFault(G431_INJECT_MISSING_ADC);
      else if (!std::strcmp(c.name, "spi"))
        ok = G431_IO_InjectFault(G431_INJECT_MISSING_SPI);
      else if (!std::strcmp(c.name, "overrun"))
        ok = G431_IO_InjectFault(G431_INJECT_OVERRUN);
      else if (!std::strcmp(c.name, "break"))
        ok = G431_IO_InjectFault(G431_INJECT_BREAK);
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
        float elec_hz = 0.0f;
        {
          AxisLockGuard lock;
          elec_hz = axis.CurrentElecFrequencyHz();
        }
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
      phasechord::AxisController::TonePreflightSnapshot snap{};
      {
        AxisLockGuard lock;
        snap = axis.ToneSnapshot();
      }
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
        float elec_hz = 0.0f;
        {
          AxisLockGuard lock;
          elec_hz = axis.CurrentElecFrequencyHz();
        }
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
      phasechord::AxisController::AudioStatusSnapshot audio{};
      {
        AxisLockGuard lock;
        audio = axis.AudioSnapshot();
      }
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
    default:
      break;
  }
  if (!ok && blocker) {
    std::snprintf(reply, capacity, "{\"ok\":false,\"error\":\"%s\"}\n",
                  blocker);
  } else {
    Ack(reply, capacity, ok);
  }
}
