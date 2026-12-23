/** @file fake_board.cpp
 *  @brief 假板进程：在主机上运行真实的固件控制和通信代码，驱动一个 PMSM 模型。
 *
 *  用法：fake_board <套接字描述符> [节点号|serial]。serial
 * 表示描述符是串口字节流， 否则每条消息是一个 CAN FD 帧。按墙钟推进 20 kHz
 * 控制周期。
 */
#include "fake_board.h"

#include <poll.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <numbers>

#include "stm32g4xx.h"

// info 命令读取芯片标识，主机上改指普通内存。
static DBGMCU_TypeDef fake_dbgmcu;
static std::uint32_t fake_uid[3] = {0x11111111, 0x22222222, 0x33333333};
#undef DBGMCU
#undef UID_BASE
#define DBGMCU (&fake_dbgmcu)
#define UID_BASE reinterpret_cast<std::uintptr_t>(fake_uid)

// 直接编译实际入口，协议和状态机与上板固件相同。
#include "board/pwm_timing.h"
#include "motor/axis.cpp"
#include "motor/axis_command.cpp"

std::uint32_t board_basepri;
std::uint32_t SystemCoreClock = G431_TIM2_HZ;
TIM_TypeDef board_tim2;
FakeCordic fake_cordic;
FakeScb fake_scb;
int fake_board_fd = -1;

namespace {

constexpr double kTwoPi = 2 * std::numbers::pi;
constexpr double kInertia = 0.0005;  // kg·m²

phasechord::AxisConfig motorConfig() {
  phasechord::AxisConfig config;
  config.outer_loop_mode = phasechord::AxisConfig::kOuterLoopCascade;
  config.cascade_position_kp = 5.0f;
  config.velocity_kp = 0.12f;
  config.velocity_ki = 0.8f;
  config.bus_voltage_v = 12.0f;
  config.pole_pairs = 4;
  config.phase_resistance_ohm = 0.8f;
  config.phase_inductance_h = 0.001f;
  config.current_bandwidth_hz = 160.0f;
  config.torque_constant_nm_per_a = 0.08f;
  config.current_limit_a = 2.0f;
  config.trip_current_a = 3.0f;
  config.current_zero_valid_mask = 7;
  config.commutation_calibrated = 1;
  config.pll_filter_hz = 80.0f;
  config.torque_limit_nm = 0.16f;
  config.velocity_limit_turns_s = 5.0f;
  config.trajectory_velocity_turns_s = 1.0f;
  config.trajectory_accel_turns_s2 = 5.0f;
  config.stop_ramp_a_s = 20.0f;
  return config;
}

/** 平均值 PMSM 与板层采样的替身。只求闭环行为合理，不模拟开关和采样时序。 */
class Board {
 public:
  void configure(const G431_PwmConfig& config) {
    G431_PwmMakeTiming(&config, &timing_);
    min_duty_ = config.min_duty;
    snapshot.pwm_period_ticks = timing_.period;
    snapshot.pwm_dt = timing_.period / static_cast<float>(G431_TIM2_HZ);
    snapshot.pwm_hz = 1.0f / snapshot.pwm_dt;
  }

  void step() {
    if (!snapshot.running) {
      return;
    }
    if (snapshot.pwm_armed) {
      snapshot.pwm_armed = false;
      snapshot.pwm_enabled = true;
    }
    ticks_ += timing_.period;
    ++snapshot.cycle;
    snapshot.current_tick = static_cast<std::uint32_t>(ticks_);
    snapshot.encoder_tick = snapshot.current_tick;
    snapshot.pwm_tick = G431_PwmMidpoint(&timing_, snapshot.current_tick);
    board_tim2.CNT = snapshot.current_tick;
    constexpr unsigned kCounts =
        phasechord::PositionEstimatorConfig::counts_per_turn;
    snapshot.encoder_raw = static_cast<std::uint16_t>(
        std::lround((turns_ - std::floor(turns_)) * kCounts) % kCounts);
    sample(snapshot.phase[G431_PHASE_A], alpha_a_);
    sample(snapshot.phase[G431_PHASE_B],
           (-alpha_a_ + std::numbers::sqrt3 * beta_a_) / 2);
    duty_ = {0.5f, 0.5f, 0.5f};
    G431_IO_OnSample(&snapshot);
    if (fake_scb.ICSR & SCB_ICSR_PENDSVSET_Msk) {
      fake_scb.ICSR = 0;
      Axis_HandleOuterIrq();
    }
    evolve(snapshot.pwm_dt);
  }

  void commit(float a, float b, float c) { duty_ = {a, b, c}; }
  std::uint32_t milliseconds() const {
    return static_cast<std::uint32_t>(ticks_ / (G431_TIM2_HZ / 1000));
  }

  G431_Snapshot snapshot{};

 private:
  static void sample(G431_PhaseSample& phase, double amps) {
    phase.raw = static_cast<std::uint16_t>(
        std::lround(phase.offset_counts + amps / phase.amps_per_count));
    phase.amps = (phase.raw - phase.offset_counts) * phase.amps_per_count;
    phase.raw_valid = phase.current_valid = true;
  }

  void evolve(double dt) {
    const auto& motor = phasechord::axis_app::config;
    const double angle = kTwoPi * motor.pole_pairs * turns_;
    const double back_emf =
        2.0 / 3.0 * motor.torque_constant_nm_per_a * velocity_;
    double alpha_v = 0, beta_v = 0;
    if (snapshot.pwm_enabled) {
      alpha_v = motor.bus_voltage_v * (2 * duty_[0] - duty_[1] - duty_[2]) / 3;
      beta_v =
          motor.bus_voltage_v * (duty_[1] - duty_[2]) / std::numbers::sqrt3;
      const double r = motor.phase_resistance_ohm;
      const double gain = -std::expm1(-r * dt / motor.phase_inductance_h);
      alpha_a_ +=
          gain * ((alpha_v + back_emf * std::sin(angle)) / r - alpha_a_);
      beta_a_ += gain * ((beta_v - back_emf * std::cos(angle)) / r - beta_a_);
    } else {
      alpha_a_ = beta_a_ = 0;
    }
    const double torque =
        motor.torque_constant_nm_per_a *
        (std::cos(angle) * beta_a_ - std::sin(angle) * alpha_a_);
    velocity_ += dt * (torque - 0.0005 * velocity_) / kInertia;
    turns_ += dt * velocity_ / kTwoPi;
  }

  G431_PwmTiming timing_{};
  float min_duty_ = 0;
  std::array<float, 3> duty_{};
  std::uint64_t ticks_ = 0;
  double turns_ = 0.25, velocity_ = 0;
  double alpha_a_ = 0, beta_a_ = 0;
};

Board board;
std::array<std::array<std::uint8_t, 2048>, 2> flash_pages;

}  // namespace

extern "C" {

std::uint32_t FakeBoard_Milliseconds(void) { return board.milliseconds(); }

bool G431_IO_Start(void) {
  auto& s = board.snapshot;
  s.running = s.current_tick_valid = s.encoder_valid = true;
  s.encoder_spi_ok = s.encoder_parity_ok = true;
  return true;
}
bool G431_IO_Pause(void) {
  board.snapshot.running = false;
  return true;
}
bool G431_IO_Resume(void) {
  board.snapshot.running = true;
  return true;
}
G431_PollStatus G431_IO_Poll(void) {
  return {board.snapshot.fault, !board.snapshot.running, false};
}
std::uint32_t G431_IO_SampleCycle(void) { return board.snapshot.cycle; }
void G431_IO_GetSnapshot(G431_Snapshot* out) { *out = board.snapshot; }
void G431_IO_GetStreamSnapshot(G431_StreamSnapshot* out) {
  const auto& s = board.snapshot;
  *out = {s.current_tick,       s.pwm_period_ticks, s.fault,
          s.current_tick_valid, s.encoder_valid,    s.running,
          s.pwm_enabled};
}
void G431_IO_GetRequestSnapshot(G431_RequestSnapshot* out) {
  const auto& s = board.snapshot;
  *out = {s.current_tick,
          s.pwm_period_ticks,
          s.fault,
          s.current_tick_valid,
          s.encoder_valid,
          s.phase[0].current_valid,
          s.phase[1].current_valid,
          s.running,
          s.pwm_armed,
          s.pwm_enabled,
          s.zero_active};
}
bool G431_IO_ConfigurePwm(const G431_PwmConfig* config) {
  board.configure(*config);
  return true;
}
G431_PwmLatchMode G431_IO_GetPwmLatchMode(void) {
  return G431_PWM_LATCH_NEXT_PEAK;
}
std::uint32_t G431_IO_GetPwmLatchOffsetTicks(void) { return 0; }
std::uint32_t G431_IO_GetPwmCutoffOffsetTicks(void) { return 0; }
bool G431_IO_ConfigureBreak(std::uint16_t, std::uint16_t) { return true; }
bool G431_IO_SetCurrentAdcRange(std::uint16_t, std::uint16_t) { return true; }
bool G431_IO_SetCurrentCalibration(unsigned phase, float offset, float gain,
                                   bool valid) {
  auto& target = board.snapshot.phase[phase];
  target.offset_counts = offset;
  target.amps_per_count = gain;
  target.zero_valid = valid;
  return true;
}
bool G431_IO_RequestZero(void) { return false; }
void G431_IO_ZeroCancel(void) {}
bool G431_IO_InjectFault(G431_FaultInjection) { return false; }
bool G431_IO_EnableOutputs(void) {
  board.snapshot.pwm_armed = true;
  return true;
}
void G431_IO_DisableOutputs(void) {
  board.snapshot.pwm_enabled = board.snapshot.pwm_armed = false;
}
const char* G431_IO_OutputBlockerFor(bool) { return nullptr; }
bool G431_IO_CommitPwm(std::uint32_t, float a, float b, float c) {
  board.commit(a, b, c);
  return true;
}
G431_Fault G431_IO_GetFault(void) { return board.snapshot.fault; }
bool G431_IO_ClearFault(void) { return true; }

bool ConfigFlash_Read(void*, unsigned page, size_t offset, void* data,
                      size_t length) {
  std::memcpy(data, &flash_pages[page][offset], length);
  return true;
}
bool ConfigFlash_Erase(void*, unsigned page) {
  flash_pages[page].fill(0xff);
  return true;
}
bool ConfigFlash_Program(void*, unsigned page, size_t offset,
                         std::uint64_t value) {
  std::memcpy(&flash_pages[page][offset], &value, sizeof(value));
  return true;
}
void CrashRecord_GetSnapshot(CrashSnapshot* out) { *out = {}; }
void CrashRecord_ClearSaved(void) {}
}

int main(int argc, char** argv) {
  if (argc < 2) {
    return 2;
  }
  const int fd = std::atoi(argv[1]);
  const bool serial = argc > 2 && std::strcmp(argv[2], "serial") == 0;
  fake_board_fd = serial ? -1 : fd;
  for (auto& page : flash_pages) {
    page.fill(0xff);
  }
  Axis_Init();
  phasechord::axis_app::config = motorConfig();
  if (argc > 2 && !serial) {
    phasechord::axis_app::config.can_node_id =
        static_cast<std::uint32_t>(std::atoi(argv[2]));
  }
  if (!phasechord::axis_app::ApplyConfig() ||
      !Can_Init(phasechord::axis_app::config.can_node_id, true)) {
    return 3;
  }

  using Clock = std::chrono::steady_clock;
  auto next = Clock::now();
  for (;;) {
    const auto period = std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<double>(board.snapshot.pwm_dt));
    const auto now = Clock::now();
    if (now < next) {
      pollfd entry{fd, POLLIN, 0};
      const timespec wait{0, 100'000};
      ::ppoll(&entry, 1, &wait, nullptr);
      if (entry.revents & (POLLHUP | POLLERR)) {
        return 0;  // 测试进程已退出。
      }
      continue;
    }
    if (now - next > std::chrono::milliseconds(100)) {
      next = now;  // 被暂停后不追赶丢失的时间。
    }
    next += period;
    board.step();
    if (serial) {
      FakeBoard_PumpSerial(fd);
    }
    Axis_Poll();
  }
}
