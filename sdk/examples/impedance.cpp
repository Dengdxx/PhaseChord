/** @file impedance.cpp
 *  @brief 以 500 Hz 送阻抗设定，把轴保持在启动时的位置。Ctrl+C 退出。
 *
 *  电机会上电。刚度和阻尼只是示意，须按实际电机和负载选取，首次运行请限流。
 */
#include <chrono>
#include <csignal>
#include <cstdio>
#include <phasechord/sdk.hpp>
#include <thread>

using namespace phasechord::sdk;
using std::chrono::milliseconds;

static volatile std::sig_atomic_t running = 1;

int main(int argc, char** argv) {
  std::signal(SIGINT, [](int) { running = 0; });

  CanBus bus(argc > 1 ? argv[1] : "can0");
  Axis axis(bus, 1);

  // 写参数会清除机械参考，所以顺序固定：参数、参考、启动。
  if (axis.connect() != Status::kOk ||
      axis.setParameter("command_timeout_ms", 50) != Status::kOk ||
      axis.setReference(0) != Status::kOk ||
      axis.start(Mode::kImpedance) != Status::kOk) {
    std::fprintf(stderr, "%s\n", axis.error());
    return 1;
  }

  ImpedanceTarget target;
  target.position_rad = axis.feedback().position_rad;
  target.stiffness_nm_per_rad = 0.5f;
  target.damping_nm_s_per_rad = 0.01f;

  auto next = Clock::now();
  while (running && bus.poll() == Status::kOk &&
         axis.feedback().usable(milliseconds(20))) {
    // 在这里更新 target。
    if (axis.setImpedance(target) != Status::kOk) {
      break;
    }
    next += milliseconds(2);
    std::this_thread::sleep_until(next);
  }

  const Status stopped = axis.stop(std::chrono::seconds(3));
  if (stopped != Status::kOk) {
    std::fprintf(stderr, "%s: %s\n", name(stopped), axis.error());
    return axis.emergencyStop() == Status::kOk ? 1 : 2;
  }
}
