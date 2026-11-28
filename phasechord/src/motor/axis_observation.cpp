/** @file axis_observation.cpp
 *  @brief 拼装前台就绪、构建身份和标定诊断 JSON。
 */

#include "motor/axis_observation.hpp"

#include <cstdio>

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
}  // namespace

bool FormatAxisInfoReply(const AxisInfo& info, char* reply,
                         std::size_t capacity) {
  const int length =
      std::snprintf(reply, capacity,
                    "{\"ok\":true,\"fw\":4,\"trace_stream\":0,\"trace_adc\":0,"
                    "\"device_id\":%lu,\"sysclk_hz\":%lu,\"tick_hz\":%lu,"
                    "\"board_uid\":\"%08lx%08lx%08lx\",\"build_revision\":\"%"
                    "s\",\"build_type\":\"%s\",\"ready_pwm\":1}\n",
                    static_cast<unsigned long>(info.device_id),
                    static_cast<unsigned long>(info.sysclk_hz),
                    static_cast<unsigned long>(info.tick_hz),
                    static_cast<unsigned long>(info.board_uid[0]),
                    static_cast<unsigned long>(info.board_uid[1]),
                    static_cast<unsigned long>(info.board_uid[2]),
                    PHASECHORD_BUILD_REVISION, PHASECHORD_BUILD_TYPE);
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
      "\"peak_abs_velocity_turns_s\":%.7g}}\n",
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
      static_cast<double>(motion.peak_abs_velocity_turns_s));
  return CompleteReply(length, reply, capacity);
}
}  // namespace phasechord
