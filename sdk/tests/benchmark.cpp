/** @file benchmark.cpp
 *  @brief 测量实时调用的耗时，并与同样系统调用的裸代价对照。
 *
 *  CAN 套接字由 AF_UNIX 套接字代替，因此含系统调用的行不代表真实 CAN 驱动的
 *  耗时，只用来看库增加了多少。请在 Release 构建、机器空闲时运行。
 */
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <vector>

#include "check.hpp"
#include "fake_socketcan.hpp"
#include "phasechord/sdk.hpp"

using namespace phasechord::sdk;

namespace {

/** 分批计时取分位数，单批足够长，计时本身的开销可以忽略。 */
template <class Prepare, class Call>
void measure(const char* name, int batch, Prepare prepare, Call call) {
  std::vector<double> samples(20'000);
  for (double& sample : samples) {
    prepare();
    const auto begin = Clock::now();
    for (int i = 0; i < batch; ++i) {
      call();
    }
    sample =
        std::chrono::duration<double, std::nano>(Clock::now() - begin).count() /
        batch;
  }
  std::sort(samples.begin(), samples.end());
  std::printf("%-44s %9.1f %9.1f\n", name, samples[samples.size() / 2],
              samples[samples.size() * 99 / 100]);
}

}  // namespace

int main() {
  const int peer = fake_can::makeBus();
  CanBus bus("can0");
  Axis axis(bus, 1);
  ImpedanceTarget target;
  target.stiffness_nm_per_rad = 1;
  volatile int sink = 0;

  canfd_frame reply{};
  reply.can_id = 0x181;
  reply.len = 16;
  auto nothing = [] {};
  auto drain = [&] {
    canfd_frame frame;
    while (::recv(peer, &frame, sizeof(frame), MSG_DONTWAIT) > 0) {
    }
  };
  auto fill = [&](int frames) {
    for (int i = 0; i < frames; ++i) {
      CHECK(::sendto(peer, &reply, sizeof(reply), 0, nullptr, 0) > 0);
    }
  };

  std::printf("%-44s %9s %9s\n", "ns per call", "median", "p99");
  measure("C boundary only (bus.fd)", 256, nothing, [&] { sink = bus.fd(); });
  measure("feedback", 256, nothing,
          [&] { sink = axis.feedback().setpoint_rejected; });

  fake_can::discardSend(true);
  measure("setImpedance, send() stubbed", 256, nothing,
          [&] { (void)axis.setImpedance(target); });
  measure("setCurrent, send() stubbed", 256, nothing,
          [&] { (void)axis.setCurrent(0.1f); });
  fake_can::discardSend(false);

  canfd_frame raw{};
  raw.can_id = 0x101;
  raw.len = 20;
  measure("raw send(), unix socket", 4, drain, [&] {
    CHECK(::send(bus.fd(), &raw, sizeof(raw), MSG_DONTWAIT | MSG_NOSIGNAL) > 0);
  });
  measure("setImpedance, unix socket", 4, drain,
          [&] { CHECK(axis.setImpedance(target) == Status::kOk); });
  drain();

  // 每组依次给出空轮询、1 帧和 4 帧，两行之差即每帧的接收加解码代价。
  std::array<canfd_frame, 8> frames;
  std::array<iovec, 8> buffers;
  std::array<mmsghdr, 8> messages{};
  for (std::size_t i = 0; i < frames.size(); ++i) {
    buffers[i] = {&frames[i], sizeof(frames[i])};
    messages[i].msg_hdr.msg_iov = &buffers[i];
    messages[i].msg_hdr.msg_iovlen = 1;
  }
  for (const int count : {0, 1, 4}) {
    char name[64];
    std::snprintf(name, sizeof(name), "raw recvmmsg(), %d frames", count);
    measure(
        name, 1, [&] { fill(count); },
        [&] {
          sink = ::recvmmsg(bus.fd(), messages.data(), messages.size(),
                            MSG_DONTWAIT, nullptr);
        });
    std::snprintf(name, sizeof(name), "poll with decode, %d frames", count);
    measure(
        name, 1, [&] { fill(count); },
        [&] { CHECK(bus.poll() == Status::kOk); });
  }
  ::close(peer);
}
