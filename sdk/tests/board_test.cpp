/** @file board_test.cpp
 *  @brief 动态库与运行真实固件代码的假板对接，覆盖控制循环和各类异常。
 *
 *  用法：board_test <fake_board 路径> <用例名>。
 */
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

#include "check.hpp"
#include "fake_socketcan.hpp"
#include "phasechord/sdk.hpp"

using namespace phasechord::sdk;
using namespace std::chrono_literals;

namespace {

std::string board_path;

/** 假板进程。析构时结束进程；重新 launch() 模拟板子复位。 */
class BoardProcess {
 public:
  explicit BoardProcess(int fd) : fd_(fd) { launch(); }
  ~BoardProcess() {
    kill();
    ::close(fd_);
  }
  void launch() {
    pid_ = ::fork();
    CHECK(pid_ >= 0);
    if (pid_ == 0) {
      const int inherited = ::dup(fd_);  // 去掉 CLOEXEC。
      ::execl(board_path.c_str(), board_path.c_str(),
              std::to_string(inherited).c_str(), nullptr);
      ::_exit(127);
    }
  }
  void signal(int number) { CHECK(::kill(pid_, number) == 0); }
  void kill() {
    ::kill(pid_, SIGKILL);
    ::waitpid(pid_, nullptr, 0);
  }

 private:
  const int fd_;
  pid_t pid_ = -1;
};

struct Rig {
  Rig() : board(fake_can::makeBus()), bus("can0"), axis(bus, 1) {}

  void ready(int timeout_ms = 100) {
    expect(axis.connect());
    expect(axis.setParameter("command_timeout_ms", timeout_ms));
    expect(axis.setReference(0));
  }
  void expect(Status status) {
    if (status != Status::kOk) {
      std::fprintf(stderr, "%s: %s\n", name(status), axis.error());
      CHECK(status == Status::kOk);
    }
  }
  /** 以 500 Hz 执行 step 并在每轮开头收反馈。 */
  void loop(std::chrono::milliseconds duration, std::function<void()> step) {
    const auto end = Clock::now() + duration;
    for (auto next = Clock::now(); next < end; next += 2ms) {
      std::this_thread::sleep_until(next);
      expect(bus.poll());
      step();
    }
  }
  /** 收帧直到 condition 成立，超过 500 ms 返回 false。 */
  bool waitUntil(std::function<bool(const Feedback&)> condition) {
    const auto end = Clock::now() + 500ms;
    while (!condition(axis.feedback()) && Clock::now() < end) {
      (void)bus.poll(5ms);
    }
    return condition(axis.feedback());
  }
  bool waitFor(State state) {
    expect(axis.requestFeedback());
    return waitUntil([state](const Feedback& in) { return in.state == state; });
  }

  BoardProcess board;
  CanBus bus;
  Axis axis;
};

ImpedanceTarget spring(float position_rad) {
  ImpedanceTarget target;
  target.position_rad = position_rad;
  target.stiffness_nm_per_rad = 0.5f;
  target.damping_nm_s_per_rad = 0.02f;
  return target;
}

void connect() {
  Rig rig;
  rig.expect(rig.axis.connect());
  CHECK(rig.axis.feedback().state == State::kIdle);
  CHECK(rig.axis.feedback().velocity_valid);
  CHECK(!rig.axis.feedback().position_valid);  // 还没有机械参考。
  rig.expect(rig.axis.setReference(1.5));
  rig.expect(rig.axis.connect());
  CHECK(std::abs(rig.axis.feedback().position_rad - 1.5f) < 0.01f);
  CHECK(rig.axis.feedback().usable(1s));
}

void parameters() {
  Rig rig;
  rig.expect(rig.axis.connect());
  double value = 0;
  rig.expect(rig.axis.setParameter("velocity_limit_turns_s", 3.25));
  rig.expect(rig.axis.getParameter("velocity_limit_turns_s", value));
  CHECK(value == 3.25);
  CHECK(rig.axis.setParameter("no_such_key", 1) == Status::kRejected);
  CHECK(rig.axis.setParameter("command_timeout_ms", NAN) == Status::kRejected);
  CHECK(rig.axis.getParameter("no_such_key", value) == Status::kRejected);
  // 只写机械前馈参数时保留机械参考，写其余参数和保存都会清除。
  rig.expect(rig.axis.setReference(0));
  rig.expect(rig.axis.setParameter("inertia_kg_m2", 0.0001));
  rig.expect(rig.axis.connect());
  CHECK(rig.axis.feedback().position_valid);
  rig.expect(rig.axis.setParameter("command_timeout_ms", 80));
  CHECK(rig.axis.start(Mode::kImpedance) == Status::kRejected);
  rig.expect(rig.axis.save());
  rig.expect(rig.axis.setParameter("command_timeout_ms", 90));
  rig.expect(rig.axis.command("load"));
  rig.expect(rig.axis.getParameter("command_timeout_ms", value));
  CHECK(value == 80);
  // 最长的回复跨多个 ISO-TP 帧。
  rig.expect(rig.axis.command("status"));
  CHECK(std::string_view(rig.axis.reply()).size() > 900);
}

void impedance() {
  Rig rig;
  rig.ready();
  rig.expect(rig.axis.start(Mode::kImpedance));
  CHECK(rig.axis.feedback().usable(50ms));
  rig.loop(1500ms, [&] {
    CHECK(!rig.axis.feedback().setpoint_rejected);
    rig.expect(rig.axis.setImpedance(spring(0.5f)));
  });
  CHECK(rig.axis.feedback().state == State::kImpedance);
  CHECK(std::abs(rig.axis.feedback().position_rad - 0.5f) < 0.05f);
  CHECK(rig.axis.keepAlive() == Status::kInvalid);
  CHECK(rig.axis.requestFeedback() == Status::kInvalid);
  rig.expect(rig.axis.stop(2s));
  CHECK(rig.axis.feedback().state == State::kIdle);
  rig.expect(rig.axis.stop(100ms));  // 已停机时可重复调用。
}

void position() {
  Rig rig;
  rig.ready();
  // 空闲时可预置力矩前馈，同样受力矩上限约束。
  rig.expect(rig.axis.setTorqueFeedforward(10));
  CHECK(rig.waitUntil([](const Feedback& in) { return in.setpoint_rejected; }));
  rig.expect(rig.axis.setTorqueFeedforward(0.001f));
  CHECK(
      rig.waitUntil([](const Feedback& in) { return !in.setpoint_rejected; }));
  CHECK(rig.axis.feedback().state == State::kIdle);
  rig.expect(rig.axis.start(Mode::kPosition));
  rig.expect(rig.axis.moveBy(1.0f));
  rig.loop(2000ms, [&] {
    CHECK(rig.axis.feedback().usable(50ms));
    rig.expect(rig.axis.setTorqueFeedforward(0.001f));
    rig.expect(rig.axis.requestFeedback());
  });
  CHECK(!rig.axis.feedback().setpoint_rejected);
  CHECK(std::abs(rig.axis.feedback().position_rad - 1.0f) < 0.05f);
  // 超过力矩上限的前馈由固件拒绝，轴保持运行。
  rig.expect(rig.axis.setTorqueFeedforward(10));
  CHECK(rig.waitUntil([](const Feedback& in) { return in.setpoint_rejected; }));
  CHECK(rig.axis.feedback().state == State::kPosition);
  rig.expect(rig.axis.setVelocity(3.0f));
  rig.loop(1000ms, [&] {
    rig.expect(rig.axis.keepAlive());
    rig.expect(rig.axis.requestFeedback());
  });
  CHECK(std::abs(rig.axis.feedback().velocity_rad_s - 3.0f) < 0.3f);
  rig.expect(rig.axis.stop(2s));
}

void current() {
  Rig rig;
  rig.ready();
  rig.expect(rig.axis.start(Mode::kCurrent));
  rig.loop(100ms, [&] {
    rig.expect(rig.axis.setCurrent(0.1f));
    rig.expect(rig.axis.requestFeedback());
  });
  CHECK(rig.axis.feedback().iq_valid);
  CHECK(std::abs(rig.axis.feedback().iq_a - 0.1f) < 0.05f);
  rig.expect(rig.axis.stop(2s));
}

void startFailed() {
  Rig rig;
  rig.expect(rig.axis.connect());
  CHECK(rig.axis.start(Mode::kImpedance) == Status::kRejected);
  CHECK(std::string_view(rig.axis.error()) == "position_reference");
  rig.expect(rig.axis.setImpedance({}));
  CHECK(rig.waitUntil([](const Feedback& in) { return in.setpoint_rejected; }));
  CHECK(rig.axis.feedback().state == State::kIdle);

  // 命令没有得到回复，撤销启动的 stop 也没发出去，不能当作已停机。
  for (const int error : {ENOBUFS, ENETDOWN}) {
    fake_can::failSend(error);
    CHECK(rig.axis.start(Mode::kCurrent) ==
          (error == ENOBUFS ? Status::kTimeout : Status::kLinkDown));
    fake_can::failSend(0);
    CHECK(rig.axis.command("status") == Status::kBusy);
    rig.expect(rig.axis.stop(1s));
    rig.expect(rig.axis.command("status"));
  }
}

void busy() {
  Rig rig;
  rig.ready(500);
  rig.expect(rig.axis.start(Mode::kCurrent));
  double value;
  CHECK(rig.axis.command("status") == Status::kBusy);
  CHECK(rig.axis.getParameter("pwm_hz", value) == Status::kBusy);
  CHECK(rig.axis.start(Mode::kCurrent) == Status::kBusy);
  CHECK(rig.axis.connect() == Status::kBusy);
  rig.expect(rig.axis.stop(2s));
  rig.expect(rig.axis.command("status"));
}

void watchdog() {
  Rig rig;
  rig.ready(50);
  rig.expect(rig.axis.start(Mode::kImpedance));
  rig.expect(rig.axis.setImpedance(spring(0)));
  std::this_thread::sleep_for(150ms);  // 控制循环卡住，固件须自行关桥。
  rig.expect(rig.axis.setImpedance(spring(0)));
  CHECK(rig.waitUntil(
      [](const Feedback& in) { return in.fault == Fault::kCommandTimeout; }));
  CHECK(rig.axis.stop(1s) == Status::kRejected);
  CHECK(std::string_view(rig.axis.error()).ends_with("command_timeout"));
  CHECK(rig.axis.start(Mode::kImpedance) == Status::kRejected);
  rig.expect(rig.axis.clearFault());
  rig.expect(rig.axis.setReference(0));
  rig.expect(rig.axis.start(Mode::kImpedance));
  rig.expect(rig.axis.stop(1s));
}

const Axis* signalled_axis;

void emergencyStop() {
  Rig rig;
  rig.ready();
  for (const bool from_signal : {false, true}) {
    rig.expect(rig.axis.start(Mode::kCurrent));
    if (from_signal) {
      signalled_axis = &rig.axis;
      ::signal(SIGUSR1, [](int) { (void)signalled_axis->emergencyStop(); });
      ::raise(SIGUSR1);
    } else {
      std::thread([&] { rig.expect(rig.axis.emergencyStop()); }).join();
    }
    CHECK(rig.waitFor(State::kFault));
    CHECK(rig.axis.feedback().fault == Fault::kEmergencyStop);
    rig.expect(rig.axis.clearFault());
    CHECK(rig.waitFor(State::kIdle));
  }
}

void silentBoard() {
  Rig rig;
  rig.ready();
  rig.expect(rig.axis.start(Mode::kImpedance));
  rig.board.signal(SIGSTOP);
  const auto begin = Clock::now();
  while (rig.axis.feedback().usable(20ms) && Clock::now() - begin < 1s) {
    (void)rig.bus.poll();
    (void)rig.axis.setImpedance(spring(0));
    std::this_thread::sleep_for(2ms);
  }
  CHECK(Clock::now() - begin < 200ms);
  CHECK(rig.axis.stop(200ms) == Status::kTimeout);
  CHECK(rig.axis.command("status") == Status::kBusy);  // 是否停机仍未知。
  rig.board.signal(SIGCONT);
  const Status stopped = rig.axis.stop(1s);
  CHECK(stopped == Status::kOk || stopped == Status::kRejected);
  CHECK(rig.axis.command("status") == Status::kOk);
}

void reboot() {
  Rig rig;
  rig.ready();
  rig.expect(rig.axis.start(Mode::kImpedance));
  rig.board.kill();
  rig.board.launch();
  // 复位后的板子空闲且没有参考，设定值被拒，轴不会自行恢复运行。
  const auto end = Clock::now() + 2s;
  while (rig.axis.feedback().state != State::kIdle && Clock::now() < end) {
    (void)rig.axis.setImpedance(spring(0));
    (void)rig.bus.poll(5ms);
  }
  CHECK(rig.axis.feedback().state == State::kIdle);
  CHECK(rig.axis.feedback().setpoint_rejected);
  CHECK(!rig.axis.feedback().usable(1s));
  rig.expect(rig.axis.connect());
}

/** 在动态库和假板之间转发帧，按序号丢帧或重复。 */
class LossyLink {
 public:
  LossyLink(int host, int board) : host_(host), board_(board) {
    thread_ = std::thread([this] {
      while (!done_) {
        pollfd entries[2] = {{host_, POLLIN, 0}, {board_, POLLIN, 0}};
        (void)::poll(entries, 2, 10);
        forward(host_, board_);
        forward(board_, host_);
      }
    });
  }
  ~LossyLink() {
    done_ = true;
    thread_.join();
    ::close(host_);
  }
  std::atomic<unsigned> drop_every{0};
  std::atomic<unsigned> repeat_every{0};

 private:
  void forward(int from, int to) {
    canfd_frame frame;
    while (::recv(from, &frame, sizeof(frame), MSG_DONTWAIT) == CANFD_MTU) {
      ++count_;
      const unsigned drop = drop_every, repeat = repeat_every;
      if (drop && count_ % drop == 0) {
        continue;
      }
      for (unsigned i = 0; i < (repeat && count_ % repeat == 0 ? 2 : 1); ++i) {
        (void)::send(to, &frame, sizeof(frame), MSG_NOSIGNAL);
      }
    }
  }
  const int host_, board_;
  unsigned count_ = 0;
  std::atomic<bool> done_{false};
  std::thread thread_;
};

void lossyLink() {
  const int host = fake_can::makeBus();
  int ends[2];
  CHECK(::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0,
                     ends) == 0);
  BoardProcess board(ends[1]);
  LossyLink link(host, ends[0]);
  CanBus bus("can0");
  Axis axis(bus, 1);
  CHECK(axis.connect() == Status::kOk);
  CHECK(axis.setParameter("command_timeout_ms", 100) == Status::kOk);
  CHECK(axis.setReference(0) == Status::kOk);
  CHECK(axis.start(Mode::kImpedance) == Status::kOk);
  // 丢三分之一、重复五分之一：超时窗口内仍有设定值到达，轴保持运行。
  link.drop_every = 3;
  link.repeat_every = 5;
  for (int i = 0; i < 250; ++i) {
    CHECK(axis.setImpedance(spring(0.2f)) == Status::kOk);
    std::this_thread::sleep_for(2ms);
    CHECK(bus.poll() == Status::kOk);
  }
  CHECK(axis.feedback().state == State::kImpedance);
  CHECK(axis.feedback().usable(100ms));
  // 停机帧会重发，不受丢帧影响；随后的确认查询可能超时，但须如实报告。
  const Status stopped = axis.stop(2s);
  CHECK(stopped == Status::kOk || stopped == Status::kTimeout);
  CHECK(axis.feedback().state == State::kIdle);
  link.drop_every = link.repeat_every = 0;
  CHECK(axis.command("status") == Status::kOk);
  CHECK(std::string_view(axis.reply()).find("\"pwm\":0") !=
        std::string_view::npos);
  // 链路全断时管理命令按时返回，恢复后可继续使用。
  link.drop_every = 1;
  const auto begin = Clock::now();
  CHECK(axis.command("status") == Status::kTimeout);
  CHECK(Clock::now() - begin < 1500ms);
  link.drop_every = 0;
  CHECK(axis.command("status") == Status::kOk);
}

void stopTimeout() {
  Rig rig;
  rig.expect(rig.axis.connect());
  rig.expect(rig.axis.setParameter("stop_ramp_a_s", 0.1));
  rig.expect(rig.axis.setReference(0));
  rig.expect(rig.axis.start(Mode::kCurrent));
  rig.expect(rig.axis.setCurrent(0.2f));
  std::this_thread::sleep_for(50ms);
  // 0.2 A 按 0.1 A/s 缓降需要 2 s。
  CHECK(rig.axis.stop(100ms) == Status::kTimeout);
  CHECK(rig.axis.feedback().state == State::kStopping);
  rig.expect(rig.axis.stop(4s));
}

void destructor() {
  const int peer = fake_can::makeBus();
  BoardProcess board(peer);
  CanBus bus("can0");
  {
    Axis axis(bus, 1);
    CHECK(axis.connect() == Status::kOk);
    CHECK(axis.setParameter("command_timeout_ms", 5000) == Status::kOk);
    CHECK(axis.start(Mode::kCurrent) == Status::kOk);
  }
  // 远早于 5 s 的命令超时就已停机，说明停机来自析构函数。
  std::this_thread::sleep_for(200ms);
  Axis axis(bus, 1);
  CHECK(axis.connect() == Status::kOk);
  CHECK(axis.feedback().state == State::kIdle);
}

const std::map<std::string_view, void (*)()> kCases{
    {"connect", connect},
    {"parameters", parameters},
    {"impedance", impedance},
    {"position", position},
    {"current", current},
    {"start_failed", startFailed},
    {"busy", busy},
    {"watchdog", watchdog},
    {"emergency_stop", emergencyStop},
    {"silent_board", silentBoard},
    {"reboot", reboot},
    {"lossy_link", lossyLink},
    {"stop_timeout", stopTimeout},
    {"destructor", destructor},
};

}  // namespace

int main(int argc, char** argv) {
  CHECK(argc == 3);
  board_path = argv[1];
  const auto found = kCases.find(argv[2]);
  CHECK(found != kCases.end());
  found->second();
}
