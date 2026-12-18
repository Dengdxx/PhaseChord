/** @file axis_observation.cpp
 *  @brief 拼装前台就绪、构建身份及诊断 JSON。
 */

#include "motor/axis_observation.hpp"

#include <cmath>
#include <cstdarg>
#include <cstdio>

#include "motor/axis_controller.hpp"
#include "motor/calibration.hpp"
#include "phasechord_build_revision.hpp"

namespace phasechord {
namespace {
bool CompleteReply(int length, char* reply, std::size_t capacity) {
  if (length >= 0 && static_cast<std::size_t>(length) < capacity) {
    return true;
  }
  if (capacity) {
    reply[0] = '\0';
  }
  return false;
}

const char* JsonBool(bool value) { return value ? "true" : "false"; }

bool AppendFormat(char* reply, std::size_t capacity, std::size_t& used,
                  const char* fmt, ...) {
  if (!reply || capacity == 0 || used >= capacity) {
    if (reply && capacity > 0) {
      reply[0] = '\0';
    }
    return false;
  }
  std::va_list args;
  va_start(args, fmt);
  const int length = std::vsnprintf(reply + used, capacity - used, fmt, args);
  va_end(args);
  if (length < 0 || static_cast<std::size_t>(length) >= capacity - used) {
    reply[0] = '\0';
    return false;
  }
  used += static_cast<std::size_t>(length);
  return true;
}

bool AppendJsonFloat(char* reply, std::size_t capacity, std::size_t& used,
                     float value) {
  if (!std::isfinite(value)) {
    return AppendFormat(reply, capacity, used, "null");
  }
  // 把 -0.0f 规范为 0，避免输出 "-0"。
  const double clean = (value == 0.0f) ? 0.0 : static_cast<double>(value);
  return AppendFormat(reply, capacity, used, "%.6g", clean);
}
}  // namespace

CanImpedanceFeedback MakeCanImpedanceFeedback(const AxisStatus& status,
                                              const G431_Snapshot& sample,
                                              bool accepted) {
  constexpr float kTwoPi = 6.2831853072f;
  static_assert(static_cast<unsigned>(AxisState::kTone) < 256);
  static_assert(static_cast<unsigned>(AxisFault::kFollowingError) < 256);
  CanImpedanceFeedback feedback{};
  feedback.state = static_cast<uint8_t>(status.state);
  feedback.fault = static_cast<uint8_t>(status.fault);
  feedback.accepted = accepted;
  feedback.position_rad = status.referenced_position_turns * kTwoPi;
  feedback.velocity_rad_s = status.position.velocity_turns_s * kTwoPi;
  feedback.iq_a = status.current.iq_a;
  feedback.velocity_valid = sample.running && sample.current_tick_valid &&
                            sample.encoder_valid && status.position.valid;
  feedback.position_valid =
      feedback.velocity_valid && status.position_reference_valid;
  feedback.iq_valid = feedback.velocity_valid && status.current.valid &&
                      sample.phase[0].current_valid &&
                      sample.phase[1].current_valid;
  return feedback;
}

bool FormatImpedanceCommandReply(const CanImpedanceFeedback& feedback,
                                 const char* blocker, char* reply,
                                 std::size_t capacity) {
  const auto state =
      feedback.state <= static_cast<std::uint8_t>(AxisState::kTone)
          ? AxisStateName(static_cast<AxisState>(feedback.state))
          : "unknown";
  const bool q_valid =
      feedback.position_valid && std::isfinite(feedback.position_rad);
  const bool w_valid =
      feedback.velocity_valid && std::isfinite(feedback.velocity_rad_s);
  const bool iq_valid = feedback.iq_valid && std::isfinite(feedback.iq_a);
  const double q = q_valid ? static_cast<double>(feedback.position_rad) : 0.0;
  const double w = w_valid ? static_cast<double>(feedback.velocity_rad_s) : 0.0;
  const double iq = iq_valid ? static_cast<double>(feedback.iq_a) : 0.0;
  const int length =
      feedback.accepted
          ? std::snprintf(
                reply, capacity,
                "{\"ok\":true,\"state\":\"%s\",\"fault\":%u,"
                "\"q\":%.6g,\"omega\":%.6g,\"iq\":%.6g,\"valid\":[%u,%u,%u]}\n",
                state, static_cast<unsigned>(feedback.fault), q, w, iq,
                static_cast<unsigned>(q_valid), static_cast<unsigned>(w_valid),
                static_cast<unsigned>(iq_valid))
          : std::snprintf(
                reply, capacity,
                "{\"ok\":false,\"error\":\"%s\","
                "\"state\":\"%s\",\"fault\":%u,"
                "\"q\":%.6g,\"omega\":%.6g,\"iq\":%.6g,\"valid\":[%u,%u,%u]}\n",
                blocker ? blocker
                        : "invalid command, state, sample or parameter; "
                          "inspect status",
                state, static_cast<unsigned>(feedback.fault), q, w, iq,
                static_cast<unsigned>(q_valid), static_cast<unsigned>(w_valid),
                static_cast<unsigned>(iq_valid));
  return CompleteReply(length, reply, capacity);
}

bool FormatAxisInfoReply(const AxisInfo& info, char* reply,
                         std::size_t capacity) {
  const int length = std::snprintf(
      reply, capacity,
      "{\"ok\":true,\"fw\":6,"
      "\"device_id\":%lu,\"sysclk_hz\":%lu,\"tick_hz\":%lu,"
      "\"board_uid\":\"%08lx%08lx%08lx\",\"build_revision\":\"%"
      "s\",\"build_type\":\"%s\",\"pwm_latch_mode\":\"%s\","
      "\"pwm_latch_offset_ticks\":%lu,\"pwm_cutoff_offset_ticks\":%lu,"
      "\"defer_position_outer\":%s,\"cache_modulation\":%s,"
      "\"cordic_blocking_read\":%s,\"cordic_precision_cycles\":%lu,"
      "\"control_profile\":%s,\"control_history\":%s,"
      "\"encoder_async\":%s,\"audio\":%s}\n",
      static_cast<unsigned long>(info.device_id),
      static_cast<unsigned long>(info.sysclk_hz),
      static_cast<unsigned long>(info.tick_hz),
      static_cast<unsigned long>(info.board_uid[0]),
      static_cast<unsigned long>(info.board_uid[1]),
      static_cast<unsigned long>(info.board_uid[2]), PHASECHORD_BUILD_REVISION,
      PHASECHORD_BUILD_TYPE,
      info.pwm_latch_next_peak ? "next_peak" : "same_valley",
      static_cast<unsigned long>(info.pwm_latch_offset_ticks),
      static_cast<unsigned long>(info.pwm_cutoff_offset_ticks),
      JsonBool(info.defer_position_outer), JsonBool(info.cache_modulation),
      JsonBool(info.cordic_blocking_read),
      static_cast<unsigned long>(info.cordic_precision_cycles),
      JsonBool(info.control_profile), JsonBool(info.control_history),
      JsonBool(info.encoder_async), JsonBool(info.audio));
  return CompleteReply(length, reply, capacity);
}

bool FormatAxisReadyReply(const AxisReadyObservation& observation, char* reply,
                          std::size_t capacity) {
  const char* blocker = observation.config_blocker;
  if (!blocker) {
    blocker = observation.controller_blocker;
  }
  if (!blocker) {
    blocker = observation.output_blocker;
  }
  const int length = std::snprintf(
      reply, capacity, "{\"ok\":true,\"ready\":%s,\"reason\":\"%s\"}\n",
      blocker ? "false" : "true", blocker ? blocker : "ready");
  return CompleteReply(length, reply, capacity);
}

bool FormatCalibrationStatusReply(const ResistanceDiagnostics& diagnostics,
                                  const CalibrationMotionDiagnostics& motion,
                                  char* reply, std::size_t capacity) {
  const auto& low = diagnostics.low;
  const auto& high = diagnostics.high;
  const int length = std::snprintf(
      reply, capacity,
      "{\"ok\":true,\"low\":{\"valid\":%u,\"alpha_a\":%.7g,\"beta_a\":%.7g,"
      "\"alpha_v\":%.7g},"
      "\"high\":{\"valid\":%u,\"alpha_a\":%.7g,\"beta_a\":%.7g,\"alpha_v\":%."
      "7g},"
      "\"motion\":{\"samples\":%lu,\"first_raw\":%u,\"last_raw\":%u,\"delta_"
      "counts\":%ld,"
      "\"min_delta_counts\":%ld,\"max_delta_counts\":%ld,\"last_velocity_turns_"
      "s\":%.7g,"
      "\"peak_abs_velocity_turns_s\":%.7g,\"position_span_counts\":%lu,"
      "\"position_limit_counts\":%lu}}\n",
      static_cast<unsigned>(low.valid), static_cast<double>(low.mean_alpha_a),
      static_cast<double>(low.mean_beta_a),
      static_cast<double>(low.mean_alpha_v), static_cast<unsigned>(high.valid),
      static_cast<double>(high.mean_alpha_a),
      static_cast<double>(high.mean_beta_a),
      static_cast<double>(high.mean_alpha_v),
      static_cast<unsigned long>(motion.samples),
      static_cast<unsigned>(motion.first_raw),
      static_cast<unsigned>(motion.last_raw),
      static_cast<long>(motion.delta_counts),
      static_cast<long>(motion.min_delta_counts),
      static_cast<long>(motion.max_delta_counts),
      static_cast<double>(motion.last_velocity_turns_s),
      static_cast<double>(motion.peak_abs_velocity_turns_s),
      static_cast<unsigned long>(motion.position_span_counts),
      static_cast<unsigned long>(motion.position_limit_counts));
  return CompleteReply(length, reply, capacity);
}

bool FormatTimingStatusReply(const ControlProfile_Snapshot* stats, char* reply,
                             std::size_t capacity) {
  if (!stats) {
    const int length =
        std::snprintf(reply, capacity, "{\"ok\":true,\"enabled\":false}\n");
    return CompleteReply(length, reply, capacity);
  }
  static_assert(CONTROL_PROFILE_STAGE_COUNT == 7);
  const auto& segments = stats->max_segment_cycles;
  const int length = std::snprintf(
      reply, capacity,
      "{\"ok\":true,\"enabled\":true,\"frames\":%lu,\"current_frames\":%lu,"
      "\"discarded_frames\":%lu,\"last_cycle\":%lu,\"last_valid_mask\":%lu,"
      "\"max_segment_cycles\":[%lu,%lu,%lu,%lu,%lu,%lu,%lu],"
      "\"max_to_pwm_cycles\":%lu,\"max_irq_cycles\":%lu}\n",
      static_cast<unsigned long>(stats->frames),
      static_cast<unsigned long>(stats->current_frames),
      static_cast<unsigned long>(stats->discarded_frames),
      static_cast<unsigned long>(stats->last_cycle),
      static_cast<unsigned long>(stats->last_valid_mask),
      static_cast<unsigned long>(segments[0]),
      static_cast<unsigned long>(segments[1]),
      static_cast<unsigned long>(segments[2]),
      static_cast<unsigned long>(segments[3]),
      static_cast<unsigned long>(segments[4]),
      static_cast<unsigned long>(segments[5]),
      static_cast<unsigned long>(segments[6]),
      static_cast<unsigned long>(stats->max_to_pwm_cycles),
      static_cast<unsigned long>(stats->max_irq_cycles));
  return CompleteReply(length, reply, capacity);
}

bool FormatCrashStatusReply(const CrashSnapshot& snapshot, char* reply,
                            std::size_t capacity) {
  const char* reset_reason =
      CrashRecord_PrimaryResetName(snapshot.boot_reset_flags);
  if (!snapshot.valid) {
    const int length = std::snprintf(
        reply, capacity,
        "{\"ok\":true,\"valid\":false,\"reset_reason\":\"%s\","
        "\"reset_flags\":%lu,\"ram_preserved\":%s,\"ram_only\":true}\n",
        reset_reason, static_cast<unsigned long>(snapshot.boot_reset_flags),
        JsonBool(snapshot.ram_preserved));
    return CompleteReply(length, reply, capacity);
  }
  const auto& rec = snapshot.record;
  const int length = std::snprintf(
      reply, capacity,
      "{\"ok\":true,\"valid\":true,\"reset_reason\":\"%s\","
      "\"reset_flags\":%lu,\"ram_preserved\":%s,\"ram_only\":true,"
      "\"kind\":\"%s\",\"frame_valid\":%s,"
      "\"pc\":\"0x%08lx\",\"lr\":\"0x%08lx\",\"xpsr\":\"0x%08lx\","
      "\"sp\":\"0x%08lx\",\"exc_return\":\"0x%08lx\","
      "\"cfsr\":\"0x%08lx\",\"hfsr\":\"0x%08lx\",\"dfsr\":\"0x%08lx\","
      "\"mmfar\":\"0x%08lx\",\"bfar\":\"0x%08lx\",\"afsr\":\"0x%08lx\","
      "\"shcsr\":\"0x%08lx\",\"outputs_disabled\":%s,"
      "\"bdtr_before\":\"0x%08lx\",\"bdtr_after\":\"0x%08lx\","
      "\"crash_reset_flags\":%lu,\"build_revision\":\"%s\","
      "\"build_type\":\"%s\"}\n",
      reset_reason, static_cast<unsigned long>(snapshot.boot_reset_flags),
      JsonBool(snapshot.ram_preserved),
      CrashRecord_KindName(static_cast<CrashKind>(rec.kind)),
      JsonBool(rec.frame_valid != 0u), static_cast<unsigned long>(rec.pc),
      static_cast<unsigned long>(rec.lr), static_cast<unsigned long>(rec.xpsr),
      static_cast<unsigned long>(rec.sp),
      static_cast<unsigned long>(rec.exc_return),
      static_cast<unsigned long>(rec.regs.cfsr),
      static_cast<unsigned long>(rec.regs.hfsr),
      static_cast<unsigned long>(rec.regs.dfsr),
      static_cast<unsigned long>(rec.regs.mmfar),
      static_cast<unsigned long>(rec.regs.bfar),
      static_cast<unsigned long>(rec.regs.afsr),
      static_cast<unsigned long>(rec.regs.shcsr),
      JsonBool(rec.outputs_disabled != 0u),
      static_cast<unsigned long>(rec.bdtr_before),
      static_cast<unsigned long>(rec.bdtr_after),
      static_cast<unsigned long>(rec.reset_flags_at_crash), rec.build_revision,
      rec.build_type);
  return CompleteReply(length, reply, capacity);
}

bool FormatHistoryStatusReply(const ControlHistory_Status* status, char* reply,
                              std::size_t capacity) {
  if (!status) {
    const int length =
        std::snprintf(reply, capacity, "{\"ok\":true,\"enabled\":false}\n");
    return CompleteReply(length, reply, capacity);
  }
  const int length = std::snprintf(
      reply, capacity,
      "{\"ok\":true,\"enabled\":true,\"capacity\":%lu,\"tick_hz\":%lu,"
      "\"count\":%lu,\"total_written\":%lu,\"dropped\":%lu,\"frozen\":%s,"
      "\"freeze_axis_fault\":%u,\"freeze_board_fault\":%u,"
      "\"freeze_cycle\":%lu,\"freeze_tick\":%lu,\"generation\":%lu,"
      "\"min_deadline_margin\":%u,\"crc32\":\"0x%08lx\","
      "\"fields\":[\"cycle\",\"tick\",\"encoder\",\"deadline_margin\","
      "\"state\",\"axis_fault\",\"board_fault\",\"flags\","
      "\"ia\",\"ib\",\"id\",\"iq\",\"iq_ref\",\"vd\",\"vq\",\"vel\"]}\n",
      static_cast<unsigned long>(status->capacity),
      static_cast<unsigned long>(status->tick_hz),
      static_cast<unsigned long>(status->count),
      static_cast<unsigned long>(status->total_written),
      static_cast<unsigned long>(status->dropped), JsonBool(status->frozen),
      static_cast<unsigned>(status->freeze_axis_fault),
      static_cast<unsigned>(status->freeze_board_fault),
      static_cast<unsigned long>(status->freeze_cycle),
      static_cast<unsigned long>(status->freeze_tick),
      static_cast<unsigned long>(status->generation),
      static_cast<unsigned>(status->min_deadline_margin_ticks),
      static_cast<unsigned long>(status->crc32));
  return CompleteReply(length, reply, capacity);
}

bool FormatHistoryReadReply(const ControlHistory_Page* page, char* reply,
                            std::size_t capacity) {
  if (!reply || capacity == 0) {
    return false;
  }
  if (!page || page->count > CONTROL_HISTORY_MAX_READ_COUNT) {
    reply[0] = '\0';
    return false;
  }
  std::size_t used = 0;
  if (!AppendFormat(
          reply, capacity, used,
          "{\"ok\":true,\"enabled\":true,\"offset\":%lu,\"count\":%lu,"
          "\"total\":%lu,\"total_written\":%lu,\"frozen\":%s,"
          "\"generation\":%lu,\"samples\":[",
          static_cast<unsigned long>(page->offset),
          static_cast<unsigned long>(page->count),
          static_cast<unsigned long>(page->total),
          static_cast<unsigned long>(page->total_written),
          JsonBool(page->frozen),
          static_cast<unsigned long>(page->generation))) {
    return false;
  }
  for (std::uint32_t i = 0; i < page->count; ++i) {
    const auto& s = page->samples[i];
    if (!AppendFormat(reply, capacity, used, "%s[%lu,%lu,%u,%u,%u,%u,%u,%u",
                      i == 0 ? "" : ",", static_cast<unsigned long>(s.cycle),
                      static_cast<unsigned long>(s.tick),
                      static_cast<unsigned>(s.encoder_raw),
                      static_cast<unsigned>(s.deadline_margin_ticks),
                      static_cast<unsigned>(s.state),
                      static_cast<unsigned>(s.axis_fault),
                      static_cast<unsigned>(s.board_fault),
                      static_cast<unsigned>(s.flags))) {
      return false;
    }
    const float floats[] = {s.ia_a,        s.ib_a, s.id_a, s.iq_a,
                            s.iq_target_a, s.vd_v, s.vq_v, s.velocity_turns_s};
    for (float value : floats) {
      if (!AppendFormat(reply, capacity, used, ",") ||
          !AppendJsonFloat(reply, capacity, used, value)) {
        return false;
      }
    }
    if (!AppendFormat(reply, capacity, used, "]")) {
      return false;
    }
  }
  return AppendFormat(reply, capacity, used, "]}\n");
}
}  // namespace phasechord

extern "C" const char* Axis_BuildRevision(void) {
  return PHASECHORD_BUILD_REVISION;
}

extern "C" const char* Axis_BuildType(void) { return PHASECHORD_BUILD_TYPE; }
