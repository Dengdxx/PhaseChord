/** @file axis_observation.cpp
 *  @brief 拼装前台只读就绪与构建身份 JSON，不访问板层或修改控制器。
 */

#include "motor/axis_observation.hpp"

#include <cstdio>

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
                    "{\"ok\":true,\"fw\":4,\"trace_stream\":1,\"trace_adc\":1,"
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
}  // namespace phasechord
