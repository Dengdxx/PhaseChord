/** @file axis_observation_test.cpp
 *  @brief 验证前台只读回复的公开拼装接口、标定诊断、旧字段及容量。
 */

#include "motor/axis_observation.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <string>

#include "motor/axis_controller.hpp"

namespace {
using namespace phasechord;
constexpr std::size_t kConsoleReplyCapacity = 1536;

void Check(bool condition) {
  if (!condition) {
    std::fprintf(stderr, "axis observation public interface check failed\n");
    std::exit(EXIT_FAILURE);
  }
}

void TestReady(const char* name) {
  AxisController controller;
  AxisConfig config;
  config.trip_current_a = 5.0f;
  Check(controller.Configure(config));
  G431_Snapshot sample{};
  sample.running = sample.current_tick_valid = sample.encoder_valid = true;
  sample.pwm_period_ticks = G431_TIM2_HZ / 20000;
  sample.phase[0].current_valid = sample.phase[1].current_valid = true;
  AxisRequest pwm{AxisRequestKind::kPwmTest};
  AxisReadyObservation o;
  o.controller_blocker = controller.ReadyBlocker(pwm, sample);
  const char* expected = "ready";
  if (!std::strcmp(name, "ready_board")) {
    // Controller 可以受理
    // PWM，但只读前台仍须报告实际开桥阻塞，不能据此称为安全批准。
    for (const char* reason : {"outputs_active", "break_not_configured",
                               "break_active", "board_sample", "board_fault",
                               "board_not_running", "zero_in_progress"}) {
      o.output_blocker = reason;
      char reply[kConsoleReplyCapacity];
      Check(FormatAxisReadyReply(o, reply, sizeof(reply)));
      Check(std::string(reply) ==
            std::string("{\"ok\":true,\"ready\":false,\"reason\":\"") + reason +
                "\"}\n");
    }
    pwm.duration_ms = 1;
    Check(controller.Request(pwm, sample));
    return;
  }
  if (!std::strcmp(name, "ready_controller")) {
    sample.encoder_valid = false;
    o.controller_blocker = controller.ReadyBlocker(pwm, sample);
    o.output_blocker = "break_not_configured";
    expected = "encoder_sample";
  }
  if (!std::strcmp(name, "ready_config")) {
    o.config_blocker = "config_error";
    o.controller_blocker = "sample_stale";
    o.output_blocker = "board_not_running";
    expected = "config_error";
  }
  char reply[kConsoleReplyCapacity];
  const auto before = controller.status();
  Check(FormatAxisReadyReply(o, reply, sizeof(reply)));
  Check(std::string(reply) ==
        std::string("{\"ok\":true,\"ready\":") +
            (!std::strcmp(expected, "ready") ? "true" : "false") +
            ",\"reason\":\"" + expected + "\"}\n");
  Check(std::memcmp(&before, &controller.status(), sizeof(before)) == 0);
}

AxisInfo MaxInfo() {
  AxisInfo info;
  info.device_id = info.sysclk_hz = info.tick_hz =
      std::numeric_limits<std::uint32_t>::max();
  for (auto& uid : info.board_uid) {
    uid = std::numeric_limits<std::uint32_t>::max();
  }
  return info;
}

void TestCanImpedanceObservation() {
  AxisStatus status;
  status.state = AxisState::kImpedance;
  status.position.valid = status.position_reference_valid = true;
  status.referenced_position_turns = 0.25f;
  status.position.velocity_turns_s = -0.5f;
  status.current.valid = true;
  status.current.iq_a = -0.125f;
  G431_Snapshot sample{};
  sample.running = sample.current_tick_valid = sample.encoder_valid = true;
  sample.phase[0].current_valid = sample.phase[1].current_valid = true;
  auto feedback = MakeCanImpedanceFeedback(status, sample, true);
  Check(feedback.state == 8 && feedback.accepted && feedback.position_valid &&
        feedback.velocity_valid && feedback.iq_valid);
  Check(std::abs(feedback.position_rad - 1.5707963268f) < 1e-6f &&
        std::abs(feedback.velocity_rad_s + 3.1415926536f) < 1e-6f &&
        feedback.iq_a == -0.125f);
  status.position_reference_valid = false;
  feedback = MakeCanImpedanceFeedback(status, sample, false);
  Check(!feedback.position_valid && feedback.velocity_valid &&
        feedback.iq_valid && !feedback.accepted);
  sample.phase[1].current_valid = false;
  feedback = MakeCanImpedanceFeedback(status, sample, false);
  Check(feedback.velocity_valid && !feedback.iq_valid);
  sample.current_tick_valid = false;
  feedback = MakeCanImpedanceFeedback(status, sample, false);
  Check(!feedback.position_valid && !feedback.velocity_valid &&
        !feedback.iq_valid);
}

void TestInfo() {
  char reply[kConsoleReplyCapacity];
  Check(FormatAxisInfoReply(MaxInfo(), reply, sizeof(reply)));
  const std::string json(reply);
  // fw=6 将基线能力合入协议版本，去掉固定常量能力开关。
  Check(json.find("{\"ok\":true,\"fw\":6,\"device_id\":4294967295,") == 0);
  for (const char* removed :
       {"\"trace_stream\":", "\"trace_adc\":", "\"ready_pwm\":",
        "\"can_isotp\":", "\"open_loop\":", "\"uart_stream\":", "\"tone\":",
        "\"can_impedance\":", "\"can_impedance_version\":",
        "\"serial_impedance\":", "\"ref_curve\":"}) {
    Check(json.find(removed) == std::string::npos);
  }
  Check(json.find("\"device_id\":4294967295,\"sysclk_hz\":4294967295,\"tick_"
                  "hz\":4294967295,") != std::string::npos);
  Check(json.find("\"board_uid\":\"ffffffffffffffffffffffff\"") !=
        std::string::npos);
#if PHASECHORD_CONTROL_PROFILE || PHASECHORD_CONTROL_HISTORY
  Check(json.find("\"build_type\":\"Debug-diagnostic\"") != std::string::npos);
#else
  Check(json.find("\"build_type\":\"Debug\"") != std::string::npos);
#endif
  Check(json.find(
            "\"pwm_latch_mode\":\"same_valley\",\"pwm_latch_offset_ticks\":0,"
            "\"pwm_cutoff_offset_ticks\":0,") != std::string::npos);
  Check(json.find("\"control_profile\":false,\"control_history\":false,"
                  "\"encoder_async\":false,\"audio\":false}\n") !=
        std::string::npos);
  Check(static_cast<unsigned>(AxisState::kOpenLoop) == 7 &&
        static_cast<unsigned>(AxisState::kImpedance) == 8 &&
        static_cast<unsigned>(AxisState::kTone) == 9);
  Check(std::strcmp(AxisStateName(AxisState::kImpedance), "impedance") == 0);
  Check(std::strcmp(AxisStateName(AxisState::kTone), "tone") == 0);
  const std::string key = "\"build_revision\":\"";
  const auto begin = json.find(key);
  Check(begin != std::string::npos);
  const auto end = json.find('"', begin + key.size());
  const auto revision =
      json.substr(begin + key.size(), end - begin - key.size());
  Check(revision == "unknown" ||
        (revision.size() == 12 &&
         revision.find_first_not_of("0123456789abcdef") == std::string::npos));
  AxisInfo distinct{0x12345678,
                    170000000,
                    G431_TIM2_HZ,
                    {0x01234567, 0x89abcdef, 0x00000001}};
  distinct.pwm_latch_next_peak = true;
  distinct.pwm_latch_offset_ticks = 8075;
  distinct.pwm_cutoff_offset_ticks = 7719;
  distinct.defer_position_outer = true;
  distinct.cordic_blocking_read = true;
  distinct.cordic_precision_cycles = 5;
  distinct.control_profile = true;
  distinct.control_history = true;
  distinct.encoder_async = true;
  distinct.audio = true;
  Check(FormatAxisInfoReply(distinct, reply, sizeof(reply)));
  Check(std::strstr(reply, "\"board_uid\":\"0123456789abcdef00000001\"") !=
        nullptr);
  Check(std::strstr(
            reply,
            "\"pwm_latch_mode\":\"next_peak\",\"pwm_latch_offset_ticks\":8075,"
            "\"pwm_cutoff_offset_ticks\":7719,") != nullptr);
  Check(
      std::strstr(reply,
                  "\"defer_position_outer\":true,\"cache_modulation\":false,"
                  "\"cordic_blocking_read\":true,\"cordic_precision_cycles\":5,"
                  "\"control_profile\":true,\"control_history\":true,"
                  "\"encoder_async\":true,\"audio\":true}\n") != nullptr);
  std::printf("info max reply bytes=%zu (including newline, excluding NUL)\n",
              json.size());
}

void TestCapacity() {
  char full[kConsoleReplyCapacity];
  const AxisReadyObservation ready{nullptr, "calibration_resistance_beta_ratio",
                                   "break_not_configured"};
  for (bool info : {false, true}) {
    Check(info ? FormatAxisInfoReply(MaxInfo(), full, sizeof(full))
               : FormatAxisReadyReply(ready, full, sizeof(full)));
    const auto length = std::strlen(full);
    for (std::size_t capacity = 0; capacity <= length + 1; ++capacity) {
      char guarded[kConsoleReplyCapacity + 2];
      std::memset(guarded, '#', sizeof(guarded));
      char* reply = guarded + 1;
      const bool complete =
          info ? FormatAxisInfoReply(MaxInfo(), reply, capacity)
               : FormatAxisReadyReply(ready, reply, capacity);
      Check(complete == (capacity == length + 1));
      Check(guarded[0] == '#' && reply[capacity] == '#');
      if (complete) {
        Check(std::strcmp(reply, full) == 0);
      } else if (capacity) {
        Check(reply[0] == '\0');
      }
    }
    std::printf("%s capacity boundary=%zu bytes including NUL\n",
                info ? "info" : "ready", length + 1);
  }
}

void TestCalibrationStatus() {
  ResistanceDiagnostics resistance;
  resistance.low = {0.1f, -0.002f, 0.3f, true};
  CalibrationMotionDiagnostics motion;
  motion.samples = 160;
  motion.first_raw = 16380;
  motion.last_raw = 5;
  motion.delta_counts = 9;
  motion.min_delta_counts = -3;
  motion.max_delta_counts = 9;
  motion.last_velocity_turns_s = -0.011f;
  motion.peak_abs_velocity_turns_s = 0.013f;
  motion.position_span_counts = 6;
  motion.position_limit_counts = 4;
  char full[kConsoleReplyCapacity];
  Check(FormatCalibrationStatusReply(resistance, motion, full, sizeof(full)));
  const std::string json(full);
  Check(json.find("\"low\":{\"valid\":1,\"alpha_a\":0.1,\"beta_a\":-0.002,"
                  "\"alpha_v\":0.3}") != std::string::npos);
  Check(
      json.find(
          "\"high\":{\"valid\":0,\"alpha_a\":0,\"beta_a\":0,\"alpha_v\":0}") !=
      std::string::npos);
  Check(json.find("\"motion\":{\"samples\":160,\"first_raw\":16380,\"last_"
                  "raw\":5,\"delta_counts\":9,") != std::string::npos);
  Check(json.find("\"min_delta_counts\":-3,\"max_delta_counts\":9,\"last_"
                  "velocity_turns_s\":-0.011,") != std::string::npos);
  Check(json.find(
            "\"peak_abs_velocity_turns_s\":0.013,\"position_span_counts\":6,"
            "\"position_limit_counts\":4}}\n") != std::string::npos);
  resistance.high = {std::numeric_limits<float>::max(),
                     -std::numeric_limits<float>::max(),
                     std::numeric_limits<float>::max(), true};
  motion.samples = std::numeric_limits<std::uint32_t>::max();
  motion.min_delta_counts = std::numeric_limits<std::int32_t>::min();
  motion.max_delta_counts = std::numeric_limits<std::int32_t>::max();
  motion.position_span_counts = std::numeric_limits<std::uint32_t>::max();
  Check(FormatCalibrationStatusReply(resistance, motion, full, sizeof(full)));
  const auto length = std::strlen(full);
  for (std::size_t capacity = 0; capacity <= length + 1; ++capacity) {
    char guarded[kConsoleReplyCapacity + 2];
    std::memset(guarded, '#', sizeof(guarded));
    const bool complete =
        FormatCalibrationStatusReply(resistance, motion, guarded + 1, capacity);
    Check(complete == (capacity == length + 1));
    Check(guarded[0] == '#' && guarded[capacity + 1] == '#');
    if (complete) {
      Check(std::strcmp(guarded + 1, full) == 0);
    } else if (capacity) {
      Check(guarded[1] == '\0');
    }
  }
}

void TestTimingStatus() {
  char reply[kConsoleReplyCapacity];
  Check(FormatTimingStatusReply(nullptr, reply, sizeof(reply)));
  Check(std::string(reply) == "{\"ok\":true,\"enabled\":false}\n");

  const ControlProfile_Snapshot stats{
      4294967295u, 13, 7, 72, 127, {0, 25, 11, 22, 12, 43, 6}, 70, 119};
  Check(FormatTimingStatusReply(&stats, reply, sizeof(reply)));
  const std::string json(reply);
  Check(json ==
        "{\"ok\":true,\"enabled\":true,\"frames\":4294967295,\"current_"
        "frames\":13,"
        "\"discarded_frames\":7,\"last_cycle\":72,\"last_valid_mask\":127,"
        "\"max_segment_cycles\":[0,25,11,22,12,43,6],"
        "\"max_to_pwm_cycles\":70,\"max_irq_cycles\":119}\n");
  std::memset(reply, '#', sizeof(reply));
  Check(!FormatTimingStatusReply(&stats, reply, json.size()));
  Check(reply[0] == '\0' && reply[json.size()] == '#');
  Check(FormatTimingStatusReply(&stats, reply, json.size() + 1));
  Check(std::string(reply) == json);
}

void TestImpedanceCommandReply() {
  char reply[kConsoleReplyCapacity];
  CanImpedanceFeedback fb{};
  fb.state = static_cast<std::uint8_t>(AxisState::kImpedance);
  fb.fault = 0;
  fb.accepted = true;
  fb.position_valid = fb.velocity_valid = fb.iq_valid = true;
  fb.position_rad = 0.5f;
  fb.velocity_rad_s = -1.25f;
  fb.iq_a = 0.25f;
  Check(FormatImpedanceCommandReply(fb, nullptr, reply, sizeof(reply)));
  Check(std::string(reply) ==
        "{\"ok\":true,\"state\":\"impedance\",\"fault\":0,"
        "\"q\":0.5,\"omega\":-1.25,\"iq\":0.25,\"valid\":[1,1,1]}\n");

  CanImpedanceFeedback masked = fb;
  masked.position_rad = std::numeric_limits<float>::quiet_NaN();
  masked.velocity_valid = false;
  masked.velocity_rad_s = 3.5f;
  masked.iq_a = std::numeric_limits<float>::infinity();
  Check(FormatImpedanceCommandReply(masked, nullptr, reply, sizeof(reply)));
  Check(std::string(reply) ==
        "{\"ok\":true,\"state\":\"impedance\",\"fault\":0,"
        "\"q\":0,\"omega\":0,\"iq\":0,\"valid\":[0,0,0]}\n");

  CanImpedanceFeedback rejected = fb;
  rejected.accepted = false;
  rejected.fault = static_cast<std::uint8_t>(AxisFault::kOvercurrent);
  Check(FormatImpedanceCommandReply(rejected, "torque_limit", reply,
                                    sizeof(reply)));
  Check(std::string(reply) ==
        "{\"ok\":false,\"error\":\"torque_limit\","
        "\"state\":\"impedance\",\"fault\":4,"
        "\"q\":0.5,\"omega\":-1.25,\"iq\":0.25,\"valid\":[1,1,1]}\n");

  rejected.state = 99;
  Check(FormatImpedanceCommandReply(rejected, nullptr, reply, sizeof(reply)));
  const std::string fallback(reply);
  Check(fallback.find("{\"ok\":false,\"error\":\"invalid command, state, "
                      "sample or parameter; inspect status\",") == 0);
  Check(fallback.find("\"state\":\"unknown\",\"fault\":4,") !=
        std::string::npos);

  const auto length = std::strlen(reply);
  char guarded[kConsoleReplyCapacity + 2];
  std::memset(guarded, '#', sizeof(guarded));
  Check(!FormatImpedanceCommandReply(rejected, nullptr, guarded + 1, length));
  Check(guarded[0] == '#' && guarded[1] == '\0' && guarded[length + 1] == '#');
  Check(
      FormatImpedanceCommandReply(rejected, nullptr, guarded + 1, length + 1));
  Check(std::strcmp(guarded + 1, fallback.c_str()) == 0);
}

void TestCrashStatus() {
  char reply[kConsoleReplyCapacity];
  CrashSnapshot empty{};
  empty.boot_reset_flags = CRASH_RESET_BOR | CRASH_RESET_PIN;
  empty.ram_preserved = false;
  empty.valid = false;
  Check(FormatCrashStatusReply(empty, reply, sizeof(reply)));
  Check(std::string(reply) ==
        "{\"ok\":true,\"valid\":false,\"reset_reason\":\"bor\","
        "\"reset_flags\":6,\"ram_preserved\":false,\"ram_only\":true}\n");

  CrashSnapshot snapshot{};
  snapshot.boot_reset_flags = CRASH_RESET_SOFT | CRASH_RESET_PIN;
  snapshot.ram_preserved = true;
  snapshot.valid = true;
  const uint32_t frame[8] = {1u, 2u,          3u,          4u,
                             5u, 0x08001235u, 0x08004568u, 0x61000000u};
  const CrashFaultRegs regs = {0x00020000u, 0x40000000u, 0x00000001u,
                               0x20007f00u, 0xe000ed38u, 0x00000008u,
                               0x00070008u};
  CrashRecord_Store(&snapshot.record, CRASH_KIND_HARD_FAULT, frame, 0x20005700u,
                    0xfffffff9u, 0u, &regs, CRASH_RESET_PIN, 0x0000c222u,
                    0x00000222u, true, "abcdef012345", "Release");
  Check(FormatCrashStatusReply(snapshot, reply, sizeof(reply)));
  const std::string json(reply);
  Check(
      json ==
      "{\"ok\":true,\"valid\":true,\"reset_reason\":\"soft\","
      "\"reset_flags\":10,\"ram_preserved\":true,\"ram_only\":true,"
      "\"kind\":\"hard_fault\",\"frame_valid\":true,"
      "\"pc\":\"0x08004568\",\"lr\":\"0x08001235\",\"xpsr\":\"0x61000000\","
      "\"sp\":\"0x20005700\",\"exc_return\":\"0xfffffff9\","
      "\"cfsr\":\"0x00020000\",\"hfsr\":\"0x40000000\",\"dfsr\":\"0x00000001\","
      "\"mmfar\":\"0x20007f00\",\"bfar\":\"0xe000ed38\",\"afsr\":"
      "\"0x00000008\","
      "\"shcsr\":\"0x00070008\",\"outputs_disabled\":true,"
      "\"bdtr_before\":\"0x0000c222\",\"bdtr_after\":\"0x00000222\","
      "\"crash_reset_flags\":2,\"build_revision\":\"abcdef012345\","
      "\"build_type\":\"Release\"}\n");

  std::memset(reply, '#', sizeof(reply));
  Check(!FormatCrashStatusReply(snapshot, reply, json.size()));
  Check(reply[0] == '\0' && reply[json.size()] == '#');
  Check(FormatCrashStatusReply(snapshot, reply, json.size() + 1));
  Check(std::string(reply) == json);

  Check(Axis_BuildRevision() != nullptr && Axis_BuildRevision()[0] != '\0');
  Check(Axis_BuildType() != nullptr && Axis_BuildType()[0] != '\0');
}

void TestHistoryReplies() {
  char reply[kConsoleReplyCapacity];
  Check(FormatHistoryStatusReply(nullptr, reply, sizeof(reply)));
  Check(std::string(reply) == "{\"ok\":true,\"enabled\":false}\n");

  ControlHistory_Status status{};
  status.capacity = CONTROL_HISTORY_CAPACITY;
  status.tick_hz = 170000000u;
  status.count = 24u;
  status.total_written = 60u;
  status.dropped = 36u;
  status.generation = 3u;
  status.freeze_cycle = 99u;
  status.freeze_tick = std::numeric_limits<std::uint32_t>::max();
  status.crc32 = 0x1234abcdu;
  status.min_deadline_margin_ticks = 312u;
  status.freeze_axis_fault = 4u;
  status.freeze_board_fault = 2u;
  status.frozen = true;
  status.has_committed_margin = true;
  Check(FormatHistoryStatusReply(&status, reply, sizeof(reply)));
  const std::string status_json(reply);
  Check(
      status_json ==
      "{\"ok\":true,\"enabled\":true,\"capacity\":24,\"tick_hz\":170000000,"
      "\"count\":24,\"total_written\":60,\"dropped\":36,\"frozen\":true,"
      "\"freeze_axis_fault\":4,\"freeze_board_fault\":2,\"freeze_cycle\":99,"
      "\"freeze_tick\":4294967295,\"generation\":3,\"min_deadline_margin\":312,"
      "\"crc32\":\"0x1234abcd\","
      "\"fields\":[\"cycle\",\"tick\",\"encoder\",\"deadline_margin\","
      "\"state\",\"axis_fault\",\"board_fault\",\"flags\","
      "\"ia\",\"ib\",\"id\",\"iq\",\"iq_ref\",\"vd\",\"vq\",\"vel\"]}\n");

  char guarded[kConsoleReplyCapacity + 2];
  for (std::size_t cap = 0; cap <= status_json.size() + 1; ++cap) {
    std::memset(guarded, '#', sizeof(guarded));
    const bool ok = FormatHistoryStatusReply(&status, guarded + 1, cap);
    Check(ok == (cap == status_json.size() + 1));
    Check(guarded[0] == '#' && guarded[cap + 1] == '#');
    if (ok) {
      Check(std::strcmp(guarded + 1, status_json.c_str()) == 0);
    } else if (cap) {
      Check(guarded[1] == '\0');
    }
  }

  /* 最坏 6 条满字段页回复须严密控制在 1536 字节缓冲以内并验证容量边界。 */
  ControlHistory_Page worst{};
  worst.offset = 18u;
  worst.count = CONTROL_HISTORY_MAX_READ_COUNT;
  worst.total = CONTROL_HISTORY_CAPACITY;
  worst.total_written = std::numeric_limits<std::uint32_t>::max();
  worst.generation = std::numeric_limits<std::uint32_t>::max();
  worst.frozen = true;
  for (auto& s : worst.samples) {
    s.cycle = std::numeric_limits<std::uint32_t>::max();
    s.tick = std::numeric_limits<std::uint32_t>::max();
    s.encoder_raw = std::numeric_limits<std::uint16_t>::max();
    s.deadline_margin_ticks = std::numeric_limits<std::uint16_t>::max();
    s.state = 255u;
    s.axis_fault = 255u;
    s.board_fault = 255u;
    s.flags = 255u;
    s.ia_a = s.ib_a = s.id_a = s.iq_a = -1.234567e-10f;
    s.iq_target_a = s.vd_v = s.vq_v = s.velocity_turns_s = -1.234567e-10f;
  }
  Check(FormatHistoryReadReply(&worst, reply, sizeof(reply)));
  const std::string worst_json(reply);
  Check(worst_json.size() < kConsoleReplyCapacity);
  std::printf("history worst page bytes=%zu (limit=%zu)\n", worst_json.size(),
              kConsoleReplyCapacity);
  std::memset(guarded, '#', sizeof(guarded));
  Check(!FormatHistoryReadReply(&worst, guarded + 1, worst_json.size()));
  Check(guarded[0] == '#' && guarded[1] == '\0' &&
        guarded[worst_json.size() + 1] == '#');
  Check(FormatHistoryReadReply(&worst, guarded + 1, worst_json.size() + 1));
  Check(std::strcmp(guarded + 1, worst_json.c_str()) == 0);

  /* 验证非有限浮点与负零不会破坏合法 JSON 格式。 */
  ControlHistory_Page nonfinite{};
  nonfinite.count = 1u;
  nonfinite.total = 1u;
  nonfinite.total_written = 1u;
  auto& nf = nonfinite.samples[0];
  nf.cycle = 7u;
  nf.tick = 8500u;
  nf.ia_a = std::numeric_limits<float>::quiet_NaN();
  nf.ib_a = std::numeric_limits<float>::infinity();
  nf.id_a = -std::numeric_limits<float>::infinity();
  nf.iq_a = -0.0f;
  nf.iq_target_a = 1.5f;
  nf.vd_v = std::numeric_limits<float>::quiet_NaN();
  nf.vq_v = -0.0f;
  nf.velocity_turns_s = 0.0f;
  Check(FormatHistoryReadReply(&nonfinite, reply, sizeof(reply)));
  const std::string nf_json(reply);
  Check(nf_json.find("nan") == std::string::npos &&
        nf_json.find("NaN") == std::string::npos &&
        nf_json.find("inf") == std::string::npos &&
        nf_json.find("Inf") == std::string::npos &&
        nf_json.find("-0") == std::string::npos);
  Check(nf_json.find("[7,8500,0,0,0,0,0,0,null,null,null,0,1.5,null,0,0]") !=
        std::string::npos);

  /* 验证空指针与越界 count 被拒绝且清空输出。 */
  std::memset(reply, '#', sizeof(reply));
  Check(!FormatHistoryReadReply(nullptr, reply, sizeof(reply)));
  Check(reply[0] == '\0');
  nonfinite.count = CONTROL_HISTORY_MAX_READ_COUNT + 1u;
  std::memset(reply, '#', sizeof(reply));
  Check(!FormatHistoryReadReply(&nonfinite, reply, sizeof(reply)));
  Check(reply[0] == '\0');
}
}  // namespace

int main(int argc, char** argv) {
  const char* name = argc == 2 ? argv[1] : "all";
  if (!std::strcmp(name, "all")) {
    for (const char* ready :
         {"ready_success", "ready_board", "ready_controller", "ready_config"}) {
      TestReady(ready);
    }
    TestInfo();
    TestCanImpedanceObservation();
    TestImpedanceCommandReply();
    TestCapacity();
    TestCalibrationStatus();
    TestTimingStatus();
    TestCrashStatus();
    TestHistoryReplies();
  } else if (!std::strcmp(name, "info")) {
    TestInfo();
  } else if (!std::strcmp(name, "capacity")) {
    TestCapacity();
  } else {
    TestReady(name);
  }
}
