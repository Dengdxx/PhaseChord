/** @file realtime_test.cpp
 *  @brief 证明实时路径不分配内存、不加锁，且每次调用只做约定次数的系统调用。
 *
 *  截获 libc 的分配、互斥锁和收发函数。它们在可执行文件中的定义优先于 libc，
 *  动态库静态链入的 C++ 运行库也会调用到这里。
 */
#include <dlfcn.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <type_traits>
#include <utility>

#include "check.hpp"
#include "fake_socketcan.hpp"
#include "phasechord/sdk.hpp"

using namespace phasechord::sdk;

extern "C" {
void* __libc_malloc(size_t);
void* __libc_calloc(size_t, size_t);
void* __libc_realloc(void*, size_t);
void __libc_free(void*);
}

namespace {
struct Counts {
  unsigned heap = 0;
  unsigned locks = 0;
} counts;
bool out_of_memory = false;
}  // namespace

extern "C" {
void* malloc(size_t size) {
  ++counts.heap;
  return out_of_memory ? nullptr : __libc_malloc(size);
}
void* calloc(size_t count, size_t size) {
  ++counts.heap;
  return __libc_calloc(count, size);
}
void* realloc(void* block, size_t size) {
  ++counts.heap;
  return __libc_realloc(block, size);
}
void free(void* block) {
  ++counts.heap;
  __libc_free(block);
}
int pthread_mutex_lock(pthread_mutex_t* mutex) noexcept {
  ++counts.locks;
  static bool resolving = false;
  static int (*real)(pthread_mutex_t*) = nullptr;
  if (!real) {
    if (resolving) {
      return 0;  // 旧版 glibc 的 dlsym() 自己会加锁；本程序只有一个线程。
    }
    resolving = true;
    real = reinterpret_cast<int (*)(pthread_mutex_t*)>(
        ::dlsym(RTLD_NEXT, "pthread_mutex_lock"));
  }
  return real(mutex);
}
}

namespace {

// 封装层的实时调用全部是 noexcept；动态库以 -fno-exceptions 编译。
template <class T>
constexpr bool kNoThrow =
    noexcept(std::declval<Axis&>().setImpedance(ImpedanceTarget())) &&
    noexcept(std::declval<Axis&>().setCurrent(0)) &&
    noexcept(std::declval<Axis&>().setVelocity(0)) &&
    noexcept(std::declval<Axis&>().moveBy(0)) &&
    noexcept(std::declval<Axis&>().setTorqueFeedforward(0)) &&
    noexcept(std::declval<Axis&>().keepAlive()) &&
    noexcept(std::declval<Axis&>().requestFeedback()) &&
    noexcept(std::declval<Axis&>().emergencyStop()) &&
    noexcept(std::declval<Axis&>().feedback()) &&
    noexcept(std::declval<T&>().poll());
static_assert(kNoThrow<CanBus>);

template <class Call>
void expectClean(const char* what, unsigned sends, unsigned receives,
                 Call call) {
  fake_can::resetCalls();
  const Counts before = counts;
  for (int i = 0; i < 1000; ++i) {
    call();
  }
  const auto calls = fake_can::calls();
  if (counts.heap != before.heap || counts.locks != before.locks ||
      calls.sends != sends * 1000 || calls.receives != receives * 1000) {
    std::fprintf(stderr, "%s: heap %u, locks %u, send %u, recvmmsg %u\n", what,
                 counts.heap - before.heap, counts.locks - before.locks,
                 calls.sends, calls.receives);
    CHECK(!"real-time call is not clean");
  }
}

void outOfMemory() {
  const int peer = fake_can::makeBus();
  phasechord_bus* bus = nullptr;
  phasechord_axis* axis = nullptr;
  out_of_memory = true;
  CHECK(phasechord_bus_open("can0", &bus) == ENOMEM);
  out_of_memory = false;
  char byte;
  CHECK(::recv(peer, &byte, 1, MSG_DONTWAIT) == 0);  // 描述符已关闭。
  ::close(peer);

  const int next_peer = fake_can::makeBus();
  CHECK(phasechord_bus_open("can0", &bus) == 0);
  out_of_memory = true;
  CHECK(phasechord_axis_create(bus, 1, &axis) == ENOMEM);
  out_of_memory = false;
  CHECK(phasechord_axis_create(bus, 1, &axis) == 0);
  phasechord_axis_destroy(axis);
  phasechord_bus_close(bus);
  ::close(next_peer);
}

}  // namespace

int main() {
  outOfMemory();
  // 先确认计数器确实看得到动态库内部的分配，否则后面的零没有意义。
  const int peer = fake_can::makeBus();
  const unsigned heap_before = counts.heap;
  CanBus bus("can0");
  Axis axis(bus, 1);
  CHECK(counts.heap > heap_before);

  const int drain = peer;
  std::array<canfd_frame, 4> sink;
  auto discard = [&] {
    while (::recv(drain, sink.data(), sizeof(canfd_frame), MSG_DONTWAIT) > 0) {
    }
  };
  auto checked = [&](Status status) {
    CHECK(status == Status::kOk);
    discard();
  };
  ImpedanceTarget target;
  target.stiffness_nm_per_rad = 1;
  expectClean("setImpedance", 1, 0,
              [&] { checked(axis.setImpedance(target)); });
  expectClean("setCurrent", 1, 0, [&] { checked(axis.setCurrent(0.1f)); });
  expectClean("setVelocity", 1, 0, [&] { checked(axis.setVelocity(1)); });
  expectClean("moveBy", 1, 0, [&] { checked(axis.moveBy(1)); });
  expectClean("setTorqueFeedforward", 1, 0,
              [&] { checked(axis.setTorqueFeedforward(0.1f)); });
  expectClean("keepAlive", 1, 0, [&] { checked(axis.keepAlive()); });
  expectClean("requestFeedback", 1, 0,
              [&] { checked(axis.requestFeedback()); });
  expectClean("emergencyStop", 1, 0, [&] { checked(axis.emergencyStop()); });
  expectClean("feedback", 0, 0, [&] { (void)axis.feedback(); });

  canfd_frame reply{};
  reply.can_id = 0x181;
  reply.len = 16;
  // 一次系统调用收完同周期内 4 根轴各一帧的回执。
  expectClean("poll", 0, 1, [&] {
    for (int i = 0; i < 4; ++i) {
      CHECK(::sendto(peer, &reply, sizeof(reply), 0, nullptr, 0) > 0);
    }
    CHECK(bus.poll() == Status::kOk);
  });
  expectClean("poll without frames", 0, 1,
              [&] { CHECK(bus.poll() == Status::kOk); });
  ::close(peer);
}
