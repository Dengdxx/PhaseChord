/** @file gravity.cpp
 *  @brief 位置模式保持角度，同时以 200 Hz 按实测角度补偿重力矩。Ctrl+C 退出。
 *
 *  电机会上电。先把俯仰轴放平再运行，该位置登记为 0 rad。
 *  用法：gravity <接口> <水平时的重力矩，N·m>
 */
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <phasechord/sdk.hpp>
#include <thread>

using namespace phasechord::sdk;
using std::chrono::milliseconds;

static volatile std::sig_atomic_t running = 1;

int main(int argc, char** argv) {
  if (argc != 3) {
    std::fprintf(stderr, "usage: %s <interface> <gravity_nm>\n", argv[0]);
    return 2;
  }
  std::signal(SIGINT, [](int) { running = 0; });
  const float gravity_nm = std::strtof(argv[2], nullptr);

  CanBus bus(argv[1]);
  Axis pitch(bus, 1);
  if (pitch.connect() != Status::kOk || pitch.setReference(0) != Status::kOk ||
      pitch.start(Mode::kPosition) != Status::kOk) {
    std::fprintf(stderr, "%s\n", pitch.error());
    return 1;
  }

  auto next = Clock::now();
  while (running && bus.poll() == Status::kOk) {
    const Feedback now = pitch.feedback();
    if (!now.usable(milliseconds(30)) || now.setpoint_rejected) {
      break;
    }
    // 受理的力矩前馈会刷新命令超时，不需要另送 keepAlive()。
    if (pitch.setTorqueFeedforward(gravity_nm * std::cos(now.position_rad)) !=
            Status::kOk ||
        pitch.requestFeedback() != Status::kOk) {
      break;
    }
    next += milliseconds(5);
    std::this_thread::sleep_until(next);
  }

  const Status stopped = pitch.stop(std::chrono::seconds(3));
  if (stopped != Status::kOk) {
    std::fprintf(stderr, "%s: %s\n", name(stopped), pitch.error());
    return pitch.emergencyStop() == Status::kOk ? 1 : 2;
  }
}
