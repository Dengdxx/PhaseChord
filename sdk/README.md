# PhaseChord Linux SDK

在 Linux 板卡上经 SocketCAN（CAN FD）控制 PhaseChord 驱动板的 C/C++ 库。它只做协议编解码、收发和启停流程，不建线程、不发后台心跳，控制循环由你的程序掌握。

- **成品**：aarch64 和 x86_64 两个压缩包，各含一个动态库、两个头文件和示例。需要 glibc 2.28 或更新（Debian 10、Ubuntu 20.04 起），不依赖板卡上的 C++ 运行库。
- **C++**：`phasechord/sdk.hpp`，全部内联，C++11 到 C++23 都能用。
- **C**：`phasechord/sdk.h`，C99，也是动态库唯一导出的 ABI，可供其他语言绑定。
- **驱动板**：协议版本 `fw: 6`，且运行在默认的 CAN FD 模式（`can_fd=1`）。不支持经典 CAN 和串口。SDK 的版本号独立于固件，是否匹配只看 `fw`；不匹配时 `connect()` 返回 `kProtocol`，错误说明会列出两边的版本。

主机测试对接的是编译成 Linux 进程的真实固件代码，**尚未在实际 CAN 总线和电机上验证**。

## 准备总线

驱动板的仲裁段为 1 Mbit/s、采样点 80%，数据段为 5 Mbit/s、采样点约 76.5%。两端都要有 120 Ω 终端。

```sh
sudo ip link set can0 down
sudo ip link set can0 type can bitrate 1000000 sample-point 0.8 \
  dbitrate 5000000 dsample-point 0.765 fd on restart-ms 100
sudo ip link set can0 txqueuelen 64 up
ip -details link show can0
```

核对最后一条命令显示的实际比特率和采样点。控制器时钟不能整除时，驱动会取最接近的值。

写代码之前先用 can-utils 查询 1 号节点的状态。这一帧不会让电机上电：

```sh
candump can0,281:7FF &
cansend can0 201##10000000000000000
```

收到以 `00 00 00 01` 开头的 8 字节 `281` 帧，说明总线正常，且轴处于空闲、没有故障。没有回帧时，检查终端、比特率、节点号，以及驱动板是否处于 `can_fd=1`。

## 使用

从项目 GitHub Releases 的 `sdk/v*` 版本下载与板卡架构一致的压缩包，解压后在 CMake 中链接 `phasechord::sdk`：

```cmake
find_package(phasechord_sdk 0.1 REQUIRED)
target_link_libraries(my_app PRIVATE phasechord::sdk)
```

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH=/opt/phasechord-sdk-0.1.0-linux-aarch64
```

部署时让程序能找到 `libphasechord_sdk.so.0`，例如把它放进 `/usr/local/lib` 并运行 `ldconfig`。

```cpp
#include <phasechord/sdk.hpp>
using namespace phasechord::sdk;

CanBus bus("can0");
Axis axis(bus, 1);

if (axis.connect() != Status::kOk || axis.setReference(0) != Status::kOk ||
    axis.start(Mode::kImpedance) != Status::kOk) {
  std::fprintf(stderr, "%s\n", axis.error());
  return 1;
}
while (running && bus.poll() == Status::kOk &&
       axis.feedback().usable(std::chrono::milliseconds(20)) &&
       axis.setImpedance(controller(axis.feedback())) == Status::kOk) {
  waitForNextCycle();  // 板子会对每个设定回传位置、速度和 Iq
}
if (axis.stop(std::chrono::seconds(3)) != Status::kOk) {
  (void)axis.emergencyStop();
}
```

完整程序见 [`examples/impedance.cpp`](examples/impedance.cpp) 和 [`examples/gravity.cpp`](examples/gravity.cpp)。两者都会让电机上电。

## 约定

**单位**一律为 SI：rad、rad/s、N·m、A。只有 `getParameter()` 和 `setParameter()` 的配置键沿用[固件单位](https://github.com/dengdxx/phasechord/blob/main/docs/config-format.md#标量顺序与单位)。

**错误**只有一条规则：构造函数失败时抛 `std::system_error`，其余调用都返回 `Status`。

| 返回值 | 含义 | 处理 |
| --- | --- | --- |
| `kOk` | 实时调用：帧已交给内核。管理调用：板子已确认 | |
| `kRejected` | 板子明确拒绝 | 看 `axis.error()` |
| `kTimeout` | 没等到回复，命令可能已执行 | 先 `connect()` 再继续，不要直接重发 |
| `kBusy` | 发送队列已满，或运行中调用了管理命令 | 实时调用等下一周期，管理命令先 `stop()` |
| `kLinkDown` | 接口已 down 或 Bus-Off | 检查接线；配置了 `restart-ms` 时会自动恢复 |
| `kProtocol` | 协议版本不符，或回复无法解析 | 核对固件版本 |
| `kInvalid` | 参数或当前模式不允许，没有发出帧 | 修正调用 |

**两类调用**：

- 管理调用（`connect`、`start`、`stop`、参数读写等）会阻塞，每条命令最多 1 s，只能放在控制循环之外。
- 实时调用（`setImpedance`、`setCurrent`、`poll`、`feedback` 等）不阻塞、不分配内存、不加锁。`kOk` 不代表板子已受理，要看之后反馈中的 `setpoint_rejected`、`state` 和 `fault`。

**线程**：同一个 `CanBus` 及其上的轴只能在一个线程中使用。`emergencyStop()` 例外，可在任意线程或信号处理函数中调用。

各模式的保活和反馈方式：

| 模式 | 刷新命令超时 | 取得位置和速度 |
| --- | --- | --- |
| `kImpedance` | 受理的 `setImpedance()` | 每次 `setImpedance()` 自动回传 |
| `kPosition` | `moveBy()`、`setVelocity()`、`setTorqueFeedforward()` 或 `keepAlive()` | 另调 `requestFeedback()` |
| `kCurrent` | `setCurrent()` 或 `keepAlive()` | 另调 `requestFeedback()` |

## 安全限制

- **断联时轴会自由滑行**。固件在 `command_timeout_ms`（默认 500 ms）内收不到受理的设定值就立即关桥，没有缓降，带重力负载的轴会下落。按机构能承受的时间设置该参数，重力轴需要机械制动或配平。
- 重力轴启动位置模式前，可在空闲时用 `setTorqueFeedforward()` 预置重力矩，启动后立即施加。预置值没有超时，不再启动时须写零取消。
- `emergencyStop()` 同样立即关桥。它走 CAN 总线，不能代替独立的硬件急停。
- `setParameter()`、`save()` 和板子复位都会清除机械参考，之后须重新调用 `setReference()`；只写惯量、摩擦或粘滞参数时保留参考。`usable()` 在没有参考时恒为 `false`。
- 库不会自动清故障或重新启动轴。
- 不要让工作台和 SDK 同时控制同一根轴。协议没有主机仲裁，两边的命令都会被执行。

## 从源码构建

编译库需要 CMake 3.22、Ninja 和支持 `std::expected` 的编译器，例如 GCC 13。

```sh
cmake -S sdk -B build/sdk -G Ninja
cmake --build build/sdk
ctest --test-dir build/sdk --output-on-failure
build/sdk/tests/benchmark
```

`sdk_board_*` 测试会启动假板进程：固件的命令解析、轴状态机、CAN 传输和控制代码原样编译，外设和电机由模型代替。因此测试覆盖协议和启停流程，不覆盖 CAN 驱动、总线时序和实际电机。`benchmark` 用 AF_UNIX 套接字代替 CAN，只反映库自身的开销。

生成两个架构的发布包：

```sh
python3 -m venv build/zig
build/zig/bin/pip install ziglang==0.17.1
PATH="$PWD/build/zig/bin:$PATH" sdk/tools/package.sh
```

压缩包在 `sdk/build/package/`。Zig 只在这里用作编译器：它自带各版本 glibc 的符号表和可静态链接的 libc++，在任意 Linux 主机上都能编出两种架构，并把 glibc 下限定为 2.28。
