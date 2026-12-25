# 仓库目录与文件归属

仓库按可独立维护的固件、工作台、Linux SDK 和板卡工程组织。固件、工作台与 SDK 各自保留 CMake 入口、构建预设、源码、测试和构建目录；目录表示文件归属，不改变模块间的调用关系或构建目标。

## 仓库根目录

| 路径 | 职责 |
| --- | --- |
| [`phasechord/`](../phasechord/) | STM32G431 固件、CubeMX 工程及固件主机测试 |
| [`desktop/`](../desktop/) | Qt 工作台、同一程序的 CLI、运行资源和测试 |
| [`sdk/`](../sdk/) | Linux 板卡经 SocketCAN 或串口控制驱动板的 C/C++ 库、示例和测试 |
| [`hardware/`](../hardware/) | 板卡工程源文件 `brushless.epro` |
| [`docs/`](./) | 跨子项目的操作、实现参考、构建与验证文档 |
| [`docs/artifacts/`](artifacts/) | 文档配图和项目标志；`schematics/` 保存原理图 PDF 和 PNG 阅读版 |
| `context/` | 本地设计草稿和实验记录，已在 `.gitignore` 中排除 |
| [`tools/`](../tools/) | 跨子项目的改动行格式检查、配置编码表生成与日志入口；`tests/` 保存对应工具回归 |
| `build/`、各子项目的 `build/` | 本地构建产物、依赖下载和试验输出，不提交 Git |

仓库级配置留在根目录。工作台的 `README.md`、`PRODUCT.md`、`DESIGN.md` 和 `.impeccable/` 保留现有入口约定；固件与工作台不合并到根目录的 `src/`。

## 固件

自有源码在 [`phasechord/src/`](../phasechord/src/)，头文件与实现放在同一功能目录。跨模块头文件从该源码根引用，例如 `motor/axis_controller.hpp`，不另建一套转发头。

| 源码目录 | 职责 | 对应主机测试 |
| --- | --- | --- |
| `motor/` | 轴入口与状态机、伺服、位置估计、参考滤波与曲线、校准、前台回复/推流投影与音频注入 | `tests/motor/`（`axis_observation`、`axis_stream` 位于 `tests/communication/`） |
| `config/` | 单一描述文件 `config_schema.json`、自动生成配置表、传输暂存及板上 Flash 访问 | `tests/config/` |
| `board/` | STM32G431 采集、PWM 时序、临界区、分段计时、跨复位异常与短时控制历史 | `tests/board/` |
| `communication/` | UART 命令、串口收发、CAN 协议与传输、`stream_wire.h` 历史录波与精简推流帧格式定义，以及主机侧串口行解析器 `serial_line.hpp` | `tests/communication/`（历史录波解析见工作台 `desktop/tests/wave/`） |

`tests/stubs/` 是通信主机测试使用的外设替身；`tests/toolchains/` 保存工具链选择的原生编译器替身和 CMake 用例。测试仍在 [`tests/CMakeLists.txt`](../phasechord/tests/CMakeLists.txt) 注册；控制与轴库仍由 [`src/CMakeLists.txt`](../phasechord/src/CMakeLists.txt) 定义，目标名和依赖不因目录迁移而变化。

以下目录和文件保留工具链约定：

- `Core/` 是 CubeMX 生成代码及其 `USER CODE` 扩展区；维护源是 `phasechord.ioc`。重新生成时保留用户代码，再核对外设配置、入口与中断。[CubeMX 再生成](hardware-reference.md#cubemx-再生成)
- `Drivers/` 是 CubeMX 带入的 STM32 HAL 和 CMSIS 第三方代码，与 `src/` 分开保存，保留上游目录及许可证，不把第三方文件当作自有实现维护。
- `cmake/` 保存构建配置。`cmake/toolchains/` 保存默认自动选择入口、显式 STArmClang/ATfE 入口及共用 LLVM 裸机设置；CubeMX 生成的工具链文件与 `cmake/stm32cubemx/` 保留原位置，不作为双工具链的维护入口。启动汇编、链接脚本与 `.ioc` 留在固件工程根目录。[工具链选择](build.md#构建固件)
- `tools/` 保存烧录/只读诊断脚本、配套 OpenOCD 配置与 Release ELF 快环检查。省略 ELF 时先使用显式设置的 `ELF` 环境变量，否则选择 `phasechord/build/Release/phasechord.elf`；Debug 须显式指定。工具回归和 ARM 链接反例位于 `tests/tools/`。[烧录和调试](build.md#烧录和调试板卡)

## 工作台

自有源码在 [`desktop/src/`](../desktop/src/)，Qt Quick 视图层在 [`desktop/qml/`](../desktop/qml/)（`Main.qml`、`components/` 与 `pages/`，通过 `qt_add_qml_module` 编译为 `PhaseChord` 静态 QML 模块 `workbench_qml`）。`main.cpp` 是程序入口，其余 C++ 源码按功能归组：

| 源码目录 | 职责 | 对应测试 |
| --- | --- | --- |
| `appearance/` | 配色、对比度检查、`ThemeManager` 与 HSB 色轮图元（`color_wheel_item`） | `tests/appearance/` |
| `wave/` | 录波解析、导出、分块极值抽取（`wave_math`）、视图模型（`WaveViewModel`）及 Qt RHI / 软件回退图元（`gpu_*_item`、`gpu_plot_utils`） | `tests/wave/` |
| `device/` | GUI 的串口 / CAN 会话、ISO-TP 与本机代理服务器 | `tests/device/` |
| `commissioning/` | 校零与测阻任务及向导逻辑 | `tests/commissioning/` |
| `hardware_guide/` | 任务目录、ARGB32RLE 板图/表曲线场景图图元（`guide_pcb_item`、`guide_table_curve_item`）、标定/试转/排查视图模型及执行桥接 | `tests/hardware_guide/` |
| `motor_profile/` | 电机手册档案库的数据模型与 `MotorProfileViewModel` | `tests/motor_profile/` |
| `tone/` | 电机音频注入控制器与 `ToneViewModel` | `tests/tone/` |
| `audio/` | 音频解码（WAV/`.m4a`）、重采样与预加重/限幅处理器（编入 `bench_cli`） | `tests/audio/` |
| `cli/` | 命令入口、自动生成配置 schema 表、配置工作流、台架阶段和机械辨识 | `tests/cli/` |
| `shell/` | `WorkbenchApp` 主视图模型、Windows 无边框辅助（`WinFramelessHelper`）与布局/性能回归 | `tests/shell/` |

配置记录样本只服务 CLI 测试，放在 `tests/cli/fixtures/`。测试在 [`desktop/CMakeLists.txt`](../desktop/CMakeLists.txt) 注册；`workbench_qml_qmllint` 由该文件中的 `qt_add_qml_module(workbench_qml ...)` 自动生成并由 CI 执行。

运行资源与源码、文档配图分开：

- `qml/`：`PhaseChord` QML 页面、公共组件（`PcButton`、`PcSpinField`、`PcWavePlot`、`PcDialog` 等）与全局主题入口。
- `assets/workbench.manifest`：Windows 程序清单（DPI 感知与公共控件清单）。
- `assets/wave/`：程序内置的模型录波 CSV。
- `assets/hardware_guide/`：任务目录、症状导航配置、原测点配置、元件对应表和板图 PNG。
- `assets/bench/`：程序内置的中文诊断提示。
- `assets/motor_profiles/`：内置电机手册原始档案 JSON。
- `examples/`：可复制修改的台架配置示例；程序也嵌入同一份示例。

磁盘目录不决定 Qt 资源 URI。CMake 的资源别名保留 `:/wave-demo.csv`、`:/hardware-guide/assets/…`、`:/ready-hints.zh.json`、`:/bench-profile.example.json` 以及 `qt_add_qml_module` 嵌入的 QML 资源路径。调整素材位置时同步资源清单，不改这些运行时引用。

`cmake/` 保留 MSVC 环境探测与 Qt 6.12.0 SDK 获取/静态编译配置，`packaging/` 集中维护发布打包脚本与发行元数据（Linux AppImage 与 Windows 静态包校验）。`tools/` 保存 MSVC 编码入口、头文件增量检查及候选固件复测；真实构建夹具位于 `tests/cmake/`，复测模拟位于 `tests/tools/`。动态 Qt SDK 由构建配置下载到构建目录 `_deps/`，静态 Qt SDK 安装到 `build/qt-static/`，不复制进源码目录。[构建和部署工作台](build.md#构建和部署工作台)

## Linux SDK

使用方法和构建命令见 [`sdk/README.md`](../sdk/README.md)。成品是预编译动态库，只导出 `sdk.h` 声明的 C 接口；库内部使用 C++23，公开头文件保持 C99 和 C++11。

| 路径 | 职责 |
| --- | --- |
| `include/phasechord/` | 公开接口：`sdk.h` 是 C ABI 及各调用约定的维护源，`sdk.hpp` 是它的内联 C++ 封装 |
| `src/` | 动态库实现：`axis.*` 是与传输无关的反馈缓存、管理命令和启停流程；`bus.*`、`can_axis.*` 经 SocketCAN 收发并按节点分派；`serial.*` 经串口收发并认领回执；`c_api.cpp` 转发导出函数，`exports.map` 限定导出符号 |
| `cmake/`、`tools/` | 发布工具链、CMake 包配置和打包脚本 `package.sh` |
| `examples/` | 可单独对成品构建的示例 |
| `tests/` | 主机测试和性能测量；`fake_socketcan.*` 代替内核 CAN，`fake_board*` 把固件源码编译成假板进程，串口测试经伪终端与它对接 |

SDK 直接使用固件的 `can_impedance.c`、`isotp.c`、`can_protocol.h` 和 `serial_line.hpp`，不另存副本。串口侧还依赖固件的文本命令和回复格式。线协议、状态或故障枚举变更时，须同步 `sdk.h` 并运行 SDK 测试。

串口文本命令没有校验和，每个串口只接一块板。

## 生成素材的维护源

设备配置编码表的维护源为 [`phasechord/src/config/config_schema.json`](../phasechord/src/config/config_schema.json)，运行 `python tools/generate_config_tables.py` 生成 3 个禁止手改的头文件：[`phasechord/src/config/config_schema_generated.hpp`](../phasechord/src/config/config_schema_generated.hpp)、[`phasechord/src/config/config_firmware_fields_generated.hpp`](../phasechord/src/config/config_firmware_fields_generated.hpp) 与 [`desktop/src/cli/config_schema_generated.hpp`](../desktop/src/cli/config_schema_generated.hpp)。漂移校验与非法 schema 回归位于 [`tools/tests/config_schema_test.py`](../tools/tests/config_schema_test.py)。[单轴参数与 Flash 格式](config-format.md#标量顺序与单位)

模型录波由固件主机测试的 `servo_plant_test --wave-demo` 生成，更新后重新构建工作台并验证，不手工维护第二套数据生成实现。[维护录波演示](software-validation.md#维护录波演示)

硬件引导板图与元件、焊盘映射来自 `hardware/brushless.epro` 的对应工程版本。仓库未保存版本化的重建入口，原生成工具、版本与完整步骤也未记录，无法从干净仓库完整复现现有 PNG 和元件映射。[板图生成记录与限制](../desktop/README.md#板图生成记录与限制)列出可核对的输入实体与投影规则。重建图片时一起更新投影、触点和测点配置，并运行现有图像与映射测试；不能只换 PNG。

原理图 PDF/PNG 是阅读产物，不是电路设计源。更新时核对对应工程版本，从原理图导出阅读版，再同步文档引用。[板卡与固件参考](hardware-reference.md)
