/** @file serial_test.cpp
 *  @brief 动态库经伪终端与运行真实固件代码的假板对接。
 *
 *  用法：serial_test <fake_board 路径> <用例名>。
 */
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cmath>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <thread>

#include "check.hpp"
#include "phasechord/sdk.hpp"

using namespace phasechord::sdk;
using namespace std::chrono_literals;

namespace {

std::string board_path;

void writeAll(int fd, std::string_view data) {
  while (!data.empty()) {
    const auto size = ::write(fd, data.data(), data.size());
    if (size > 0) {
      data.remove_prefix(static_cast<std::size_t>(size));
    } else if (errno != EAGAIN && errno != EINTR) {
      return;  // 对端已关闭。
    }
  }
}

/** 伪终端与假板之间的转接线：可以丢回复、损坏命令或拔线。 */
class Link {
 public:
  Link() {
    master_ = ::posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    CHECK(master_ >= 0);
    CHECK(::grantpt(master_) == 0 && ::unlockpt(master_) == 0);
    CHECK(::fcntl(master_, F_SETFL, O_NONBLOCK) == 0);
    path_ = ::ptsname(master_);
    int ends[2];
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0,
                       ends) == 0);
    near_ = ends[0];
    board_ = ends[1];
    thread_ = std::thread([this] { run(); });
  }
  ~Link() {
    unplug();
    ::close(near_);
    ::close(board_);
  }
  const std::string& path() const { return path_; }
  int boardEnd() const { return board_; }
  /** 关闭主端，SDK 一侧看到串口挂断。 */
  void unplug() {
    if (master_ < 0) {
      return;
    }
    done_ = true;
    thread_.join();
    ::close(master_);
    master_ = -1;
  }

  std::atomic<unsigned> drop_replies{0};
  std::atomic<unsigned> corrupt_commands{0};

 private:
  void run() {
    std::string replies;
    char buffer[512];
    while (!done_) {
      pollfd entries[2] = {{master_, POLLIN, 0}, {near_, POLLIN, 0}};
      (void)::poll(entries, 2, 10);
      auto size = ::read(master_, buffer, sizeof(buffer));
      if (size > 0) {
        if (corrupt_commands > 0) {
          --corrupt_commands;
          buffer[0] = '\x01';
        }
        writeAll(near_, {buffer, static_cast<std::size_t>(size)});
      } else if (entries[0].revents & POLLHUP) {
        std::this_thread::sleep_for(1ms);  // 从端还没有打开。
      }
      size = ::read(near_, buffer, sizeof(buffer));
      if (size <= 0) {
        continue;
      }
      replies.append(buffer, static_cast<std::size_t>(size));
      for (auto end = replies.find('\n'); end != std::string::npos;
           end = replies.find('\n')) {
        const auto line = std::string_view(replies).substr(0, end + 1);
        if (line.front() == '{' && drop_replies > 0) {
          --drop_replies;
        } else {
          writeAll(master_, line);
        }
        replies.erase(0, end + 1);
      }
    }
  }

  int master_ = -1, near_ = -1, board_ = -1;
  std::string path_;
  std::atomic<bool> done_{false};
  std::thread thread_;
};

class BoardProcess {
 public:
  explicit BoardProcess(int fd) {
    const int inherited = ::dup(fd);  // 去掉 CLOEXEC。
    CHECK(inherited >= 0);
    // 有其他线程时，fork 后的子进程里不能分配内存。
    const auto number = std::to_string(inherited);
    pid_ = ::fork();
    CHECK(pid_ >= 0);
    if (pid_ == 0) {
      ::execl(board_path.c_str(), board_path.c_str(), number.c_str(), "serial",
              nullptr);
      ::_exit(127);
    }
    ::close(inherited);
  }
  ~BoardProcess() {
    ::kill(pid_, SIGKILL);
    ::waitpid(pid_, nullptr, 0);
  }
  void signal(int number) { CHECK(::kill(pid_, number) == 0); }

 private:
  pid_t pid_ = -1;
};

struct Rig {
  Rig() : board(link.boardEnd()), bus(link.path()), axis(bus) {}

  void ready(int timeout_ms = 200) {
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
  /** 以 500 Hz 执行 step 并在每轮开头收回执。 */
  void loop(std::chrono::milliseconds duration, std::function<void()> step) {
    const auto end = Clock::now() + duration;
    for (auto next = Clock::now(); next < end; next += 2ms) {
      std::this_thread::sleep_until(next);
      CHECK(bus.poll() != Status::kLinkDown);
      step();
    }
  }
  /** 实时调用在健康链路上偶尔因调度延迟达到上限，但不应有其他结果。 */
  void stream(Status status) {
    CHECK(status == Status::kOk || status == Status::kBusy);
    ++sent;
    busy += status == Status::kBusy;
  }
  /** 收回执一段时间，让在途命令都有着落。 */
  void settle(std::chrono::milliseconds duration = 20ms) {
    const auto end = Clock::now() + duration;
    while (Clock::now() < end) {
      (void)bus.poll(2ms);
    }
  }
  bool waitUntil(std::function<bool(const Feedback&)> condition) {
    const auto end = Clock::now() + 500ms;
    while (!condition(axis.feedback()) && Clock::now() < end) {
      (void)bus.poll(2ms);
    }
    return condition(axis.feedback());
  }
  bool waitFor(State state) {
    expect(axis.requestFeedback());
    return waitUntil([state](const Feedback& in) { return in.state == state; });
  }

  Link link;
  BoardProcess board;
  SerialBus bus;
  Axis axis;
  unsigned sent = 0, busy = 0;
};

ImpedanceTarget spring(float position_rad) {
  ImpedanceTarget target;
  target.position_rad = position_rad;
  target.stiffness_nm_per_rad = 0.5f;
  target.damping_nm_s_per_rad = 0.02f;
  return target;
}

template <class Function>
int errorOf(Function function) {
  try {
    function();
  } catch (const std::system_error& error) {
    return error.code().value();
  }
  return 0;
}

void connect() {
  Rig rig;
  // 每次连接用一个新的标记键，多连几次把它们都用到。
  for (int i = 0; i < 9; ++i) {
    rig.expect(rig.axis.connect());
  }
  CHECK(rig.axis.feedback().state == State::kIdle);
  CHECK(rig.axis.feedback().velocity_valid);
  CHECK(!rig.axis.feedback().position_valid);  // 还没有机械参考。
  rig.expect(rig.axis.setReference(1.5));
  // 别人留下的推流帧不影响回执。
  rig.expect(rig.axis.command("stream on 500"));
  rig.expect(rig.axis.connect());
  CHECK(std::abs(rig.axis.feedback().position_rad - 1.5f) < 0.01f);
  CHECK(rig.axis.feedback().usable(1s));
  double value = 0;
  rig.expect(rig.axis.getParameter("pole_pairs", value));
  CHECK(value == 4);
  CHECK(rig.axis.setParameter("no_such_key", 1) == Status::kRejected);
  rig.expect(rig.axis.command("status"));
  CHECK(std::string_view(rig.axis.reply()).size() > 900);

  CHECK(errorOf([&] { Axis second(rig.bus); }) == EEXIST);
  CHECK(errorOf([] { SerialBus bus("/dev/null"); }) == ENOTTY);
  phasechord_bus* bus = nullptr;
  phasechord_axis* axis = nullptr;
  Link other;
  CHECK(phasechord_serial_open(other.path().c_str(), &bus) == 0);
  CHECK(phasechord_axis_create(bus, 1, &axis) == EINVAL);
  phasechord_bus_close(bus);
}

void impedance() {
  Rig rig;
  rig.ready();
  rig.expect(rig.axis.start(Mode::kImpedance));
  CHECK(rig.axis.feedback().usable(50ms));
  rig.loop(1500ms, [&] {
    CHECK(!rig.axis.feedback().setpoint_rejected);
    rig.stream(rig.axis.setImpedance(spring(0.5f)));
  });
  CHECK(rig.busy * 10 < rig.sent);
  CHECK(rig.axis.feedback().state == State::kImpedance);
  CHECK(rig.axis.feedback().usable(50ms));
  CHECK(std::abs(rig.axis.feedback().position_rad - 0.5f) < 0.05f);
  ImpedanceTarget negative = spring(0);
  negative.stiffness_nm_per_rad = -1;
  CHECK(rig.axis.setImpedance(negative) == Status::kInvalid);
  CHECK(rig.axis.keepAlive() == Status::kInvalid);
  CHECK(rig.axis.requestFeedback() == Status::kInvalid);
  CHECK(rig.axis.command("status") == Status::kBusy);
  rig.expect(rig.axis.stop(2s));
  CHECK(rig.axis.feedback().state == State::kIdle);
  rig.expect(rig.axis.stop(100ms));
}

void position() {
  Rig rig;
  rig.ready();
  rig.expect(rig.axis.setTorqueFeedforward(10));
  CHECK(rig.waitUntil([](const Feedback& in) { return in.setpoint_rejected; }));
  rig.expect(rig.axis.setTorqueFeedforward(0.001f));
  CHECK(
      rig.waitUntil([](const Feedback& in) { return !in.setpoint_rejected; }));
  rig.expect(rig.axis.start(Mode::kPosition));
  rig.expect(rig.axis.moveBy(1.0f));
  rig.loop(2000ms, [&] {
    CHECK(rig.axis.feedback().usable(50ms));
    // 读取反馈不刷新命令超时。
    rig.stream(rig.axis.keepAlive());
    rig.stream(rig.axis.requestFeedback());
  });
  CHECK(!rig.axis.feedback().setpoint_rejected);
  CHECK(std::abs(rig.axis.feedback().position_rad - 1.0f) < 0.05f);
  rig.expect(rig.axis.setVelocity(3.0f));
  rig.loop(1000ms, [&] {
    rig.stream(rig.axis.keepAlive());
    rig.stream(rig.axis.requestFeedback());
  });
  CHECK(std::abs(rig.axis.feedback().velocity_rad_s - 3.0f) < 0.3f);
  CHECK(rig.busy * 10 < rig.sent);
  rig.expect(rig.axis.stop(2s));
  CHECK(rig.axis.feedback().state == State::kIdle);
}

void current() {
  Rig rig;
  rig.ready();
  rig.expect(rig.axis.start(Mode::kCurrent));
  rig.loop(100ms, [&] {
    rig.stream(rig.axis.setCurrent(0.1f));
    rig.stream(rig.axis.requestFeedback());
  });
  CHECK(rig.axis.feedback().iq_valid);
  CHECK(std::abs(rig.axis.feedback().iq_a - 0.1f) < 0.05f);
  rig.expect(rig.axis.stop(2s));
}

// 控制循环卡住超过命令超时，固件自行关桥。
void watchdog() {
  Rig rig;
  rig.ready(50);
  rig.expect(rig.axis.start(Mode::kImpedance));
  rig.expect(rig.axis.setImpedance(spring(0)));
  std::this_thread::sleep_for(150ms);
  rig.settle();
  rig.expect(rig.axis.setImpedance(spring(0)));
  CHECK(rig.waitUntil(
      [](const Feedback& in) { return in.fault == Fault::kCommandTimeout; }));
  CHECK(rig.axis.stop(1s) == Status::kRejected);
  CHECK(std::string_view(rig.axis.error()).ends_with("command_timeout"));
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
    rig.expect(rig.axis.start(from_signal ? Mode::kImpedance : Mode::kCurrent));
    if (from_signal) {
      signalled_axis = &rig.axis;
      ::signal(SIGUSR1, [](int) { (void)signalled_axis->emergencyStop(); });
      ::raise(SIGUSR1);
    } else {
      std::thread([&] { rig.expect(rig.axis.emergencyStop()); }).join();
    }
    // 不必另外查询，急停后库自己读取故障状态。
    CHECK(rig.waitUntil(
        [](const Feedback& in) { return in.fault == Fault::kEmergencyStop; }));
    CHECK(rig.axis.feedback().state == State::kFault);
    rig.expect(rig.axis.clearFault());
    CHECK(rig.waitFor(State::kIdle));
  }
  // 急停后立即发管理命令，库先收完回执再判断轴是否在运行。
  rig.expect(rig.axis.start(Mode::kCurrent));
  rig.expect(rig.axis.emergencyStop());
  rig.expect(rig.axis.clearFault());
}

void unplug() {
  Rig rig;
  rig.ready();
  rig.expect(rig.axis.start(Mode::kImpedance));
  rig.expect(rig.axis.setImpedance(spring(0)));
  rig.link.unplug();
  CHECK(rig.bus.poll(100ms) == Status::kLinkDown);
  CHECK(rig.bus.poll() == Status::kLinkDown);
  CHECK(rig.axis.setImpedance(spring(0)) == Status::kLinkDown);
  CHECK(rig.axis.emergencyStop() == Status::kLinkDown);
  CHECK(rig.axis.stop(1s) == Status::kLinkDown);
  // 在途命令超时后仍报告断开。
  std::this_thread::sleep_for(150ms);
  CHECK(rig.bus.poll() == Status::kLinkDown);
  CHECK(rig.axis.setImpedance(spring(0)) == Status::kLinkDown);
}

void lostReply() {
  Rig rig;
  rig.expect(rig.axis.connect());
  rig.link.drop_replies = 1;
  CHECK(rig.axis.command("get pole_pairs") == Status::kTimeout);
  rig.expect(rig.axis.command("get bus_voltage_v"));
  CHECK(std::string_view(rig.axis.reply()).find("\"bus_voltage_v\"") !=
        std::string_view::npos);

  // 持续发送时丢一条实时回执。下面有数百毫秒不发命令，放宽命令超时。
  rig.ready(2000);
  rig.expect(rig.axis.start(Mode::kCurrent));
  rig.link.drop_replies = 1;
  rig.loop(500ms, [&] {
    rig.stream(rig.axis.setCurrent(0.1f));
    rig.stream(rig.axis.requestFeedback());
  });
  CHECK(rig.axis.feedback().usable(50ms));
  rig.settle();
  CHECK(!rig.axis.feedback().setpoint_rejected);
  // 对齐后设定值回执仍认到正确的命令上。
  rig.expect(rig.axis.setCurrent(10));
  CHECK(rig.waitUntil([](const Feedback& in) { return in.setpoint_rejected; }));
  rig.expect(rig.axis.setCurrent(0.1f));
  CHECK(
      rig.waitUntil([](const Feedback& in) { return !in.setpoint_rejected; }));

  // 连标记的回复也丢失时重发标记。
  rig.settle();
  rig.link.drop_replies = 2;
  rig.expect(rig.axis.requestFeedback());
  rig.settle(400ms);
  const auto before = Clock::now();
  rig.expect(rig.axis.requestFeedback());
  CHECK(rig.waitUntil(
      [before](const Feedback& in) { return in.motion_at > before; }));
  CHECK(rig.axis.feedback().state == State::kCurrent);
  rig.expect(rig.axis.stop(2s));

  // start 的回执丢失时库立即停机，不靠 2 s 的命令超时。
  rig.settle();
  rig.link.drop_replies = 1;
  CHECK(rig.axis.start(Mode::kCurrent) == Status::kTimeout);
  rig.settle(100ms);
  const auto asked = Clock::now();
  rig.expect(rig.axis.requestFeedback());
  CHECK(rig.waitUntil(
      [asked](const Feedback& in) { return in.motion_at > asked; }));
  CHECK(rig.axis.feedback().state == State::kIdle);
  CHECK(rig.axis.feedback().fault == Fault::kNone);
}

void commandTimeout() {
  Rig rig;
  rig.expect(rig.axis.connect());
  rig.board.signal(SIGSTOP);
  auto begin = Clock::now();
  CHECK(rig.axis.command("status") == Status::kTimeout);
  CHECK(Clock::now() - begin < 1500ms);
  begin = Clock::now();
  CHECK(rig.axis.connect() == Status::kTimeout);
  CHECK(Clock::now() - begin < 1500ms);
  rig.board.signal(SIGCONT);
  rig.expect(rig.axis.connect());
  rig.expect(rig.axis.command("status"));
  // 线上损坏的命令被固件丢弃，按没有确认处理。
  rig.link.corrupt_commands = 1;
  CHECK(rig.axis.command("get pole_pairs") == Status::kTimeout);
  rig.expect(rig.axis.command("get pole_pairs"));
}

void busy() {
  Rig rig;
  rig.ready(500);
  rig.expect(rig.axis.start(Mode::kCurrent));
  rig.settle();
  rig.board.signal(SIGSTOP);
  for (int i = 0; i < 4; ++i) {
    rig.expect(rig.axis.setCurrent(0.1f));
  }
  CHECK(rig.axis.setCurrent(0.1f) == Status::kBusy);
  CHECK(rig.axis.requestFeedback() == Status::kBusy);
  rig.expect(rig.axis.emergencyStop());  // 急停不受上限限制。
  rig.board.signal(SIGCONT);
  CHECK(rig.waitUntil(
      [](const Feedback& in) { return in.fault == Fault::kEmergencyStop; }));
  rig.expect(rig.axis.clearFault());
  CHECK(rig.waitFor(State::kIdle));
}

void destructor() {
  Link link;
  BoardProcess board(link.boardEnd());
  SerialBus bus(link.path());
  {
    Axis axis(bus);
    CHECK(axis.connect() == Status::kOk);
    CHECK(axis.setParameter("command_timeout_ms", 5000) == Status::kOk);
    CHECK(axis.start(Mode::kCurrent) == Status::kOk);
  }
  // 远早于 5 s 的命令超时就已停机，说明停机来自析构函数。
  std::this_thread::sleep_for(200ms);
  Axis axis(bus);
  CHECK(axis.connect() == Status::kOk);
  CHECK(axis.feedback().state == State::kIdle);
}

const std::map<std::string_view, void (*)()> kCases{
    {"connect", connect},
    {"impedance", impedance},
    {"position", position},
    {"current", current},
    {"watchdog", watchdog},
    {"emergency_stop", emergencyStop},
    {"unplug", unplug},
    {"lost_reply", lostReply},
    {"command_timeout", commandTimeout},
    {"busy", busy},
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
