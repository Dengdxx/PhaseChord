# 构建、测试和调试 PhaseChord

从仓库根目录运行下列命令。Windows 上构建工作台或运行固件主机测试时，使用装有 MSVC Build Tools 和 Windows SDK 的 x64 开发者 PowerShell。

## 固件

### 构建固件

将 CMake 3.22 或更高版本、Ninja 和 STArmClang 加入 `PATH`。CI 使用 STArmClang 21.1.1。Linux 下的工具链安装和构建命令见 [CI 工作流](../.github/workflows/ci.yml)。

上板运行和性能验证使用 Release。Debug 用于断点与故障定位，带电运行前需核对该构建的实际时序余量。

```powershell
Push-Location phasechord
cmake --preset Release
cmake --build --preset Release
Pop-Location
```

需要调试构建时，将上述预设改为 `Debug`。两个预设分别在 `phasechord/build/Debug/` 和 `phasechord/build/Release/` 生成 `phasechord.elf`、`phasechord.map` 和 `compile_commands.json`。Debug 构建还会生成 `.su` 栈用量报告。Release 使用 Full LTO，默认优化级别为 `-Oz`。两种构建的板层采集、轴控制、位置估计和校准状态机使用 `-O2`，Release 的伺服数值模块也使用 `-O2`。[固件构建配置](../phasechord/CMakeLists.txt)、[STArmClang 工具链](../phasechord/cmake/starm-clang.cmake)

Release 的 LTO 将电角预测与电流 PI 合并到 SRAM 采样钩子，减少浮点寄存器和中间结构的搬运；位置外环保留独立调用边界。修改编译选项后，应从链接图确认快环放置，并在实板核对首次提交、最小截止余量和超期计数。[采样钩子](../phasechord/src/motor/axis.cpp)、[快环调度](../phasechord/src/motor/axis_controller.cpp)

前台 `info.build_revision` 在每次构建时查询当前 Git 提交，不依赖重新执行配置命令；身份未变化时不改写生成头文件。无 Git 元数据的源码包报告 `unknown`，不能拿它作为不同固件版本相同的证据。[身份生成](../phasechord/cmake/build_revision.cmake)

### 检查 Release 快环产物

构建完成后检查未经 strip 的实际 ELF，使用同一工具链的 objdump：

```powershell
python phasechord/tools/check_fast_loop.py phasechord/build/Release/phasechord.elf --objdump starm-objdump --out phasechord/build/Release/analysis
```

检查要求 `G431_IO_HandleAdcIrq`、`G431_IO_OnSample` 和 `G431_IO_CommitPwm` 的完整函数位于可执行 SRAM section，且采集→采样→提交调用链存在。电角预测、电流 PI、轴采样调度及硬件 sin/cos 不得留下指定的独立热调用；检查会追踪链接器的远跳 thunk，不能用 thunk 自身位于 SRAM 证明其目标也在 SRAM。Release 对前三项施加内联约束，外环仍保留现有调用形态。[检查实现](../phasechord/tools/check_fast_loop.py)、[Release 编译约束](../phasechord/src/CMakeLists.txt)

输出 `fast-loop.json`（ELF SHA256、驻留、调用约束与结论）、`fast-loop.disassembly.txt`（关键函数相对偏移）和 `firmware.disassembly.txt`（完整反汇编）。CI 在 Release 构建后执行，并在失败时也归档分析目录。测试通过实际 ARM 链接反例覆盖 Flash 远跳、位于 SRAM 却未内联、调用链缺失和不可执行 section。[产物回归](../phasechord/tests/tools/fast_loop_test.py)

需要加入本地计时探针时，在 Release 配置命令加 `-DPHASECHORD_DIAGNOSTIC_BUILD=ON`，板端身份会报告 `Release-diagnostic`，优化级别仍为 Release。定位检查须显式加 `--allow-diagnostic`；正式 CI 拒绝诊断身份和约定的探针符号。该身份选项本身不加入探针，也不能识别任意手工插入的诊断指令。常规上板产物应关闭该选项并移除临时探针。

这些规则证明指定的链接形态，不能证明最坏执行时间、首次 PWM 提交、最小余量或超期计数。它们仍须用同一 ELF SHA、板卡和配置复测；峰值、纹波与超调需要独立示波器证据。[参数化复测](hardware-validation.md#按候选固件复测电流环)

### 烧录和调试板卡

快环的外环后置、分段计时、下一峰值锁存及 CORDIC 对照使用独立 CMake 选项和构建目录，见[快环实验构建](fast-loop-experiments.md#构建对照)。默认保留 Full LTO、同一谷底锁存和 CORDIC 轮询超时。

准备 OpenOCD 和 ST-LINK 探针，使用 SWD 连接目标板。烧录和调试前切断功率级供电，按台架接线要求给逻辑部分供电。烧录脚本和 VS Code 共用同一份 [OpenOCD 配置](../phasechord/tools/openocd.cfg)。

常规上板烧录 Release ELF 并校验、复位板卡。省略路径时，脚本先使用显式设置的 `ELF` 环境变量，否则选择 `phasechord/build/Release/phasechord.elf`；OpenOCD 从 `OPENOCD` 或 `PATH` 查找。

```powershell
./phasechord/tools/ocd.ps1 flash
```

故障定位时仍可显式指定 Debug：

```powershell
./phasechord/tools/ocd.ps1 flash phasechord/build/Debug/phasechord.elf
```

脚本成功退出后，通过串口查询固件版本和采样状态。[连接板卡并查询固件](bringup.md)

需保留锁存现场时，用同一 ELF 符号表确定四字节对齐的 SRAM/CCM 地址，再通过 `probe -Address 地址 -Words 数量` 读取。入口复用现有 OpenOCD 配置，仅连接、读内存和断开，不暂停、复位、恢复执行或清故障；外设地址被拒绝，以免读取具有清除副作用的寄存器。运行中的多字读取不保证原子快照，连接失败后可重读并保留每次输出。

> [!CAUTION]
> `./phasechord/tools/ocd.ps1 erase` 会擦除整个主 Flash，包括存放持久化参数的末尾两页。需要保留配置时先备份。[备份与换机](developer-workflow.md#备份与换机)

在 VS Code 安装 Cortex-Debug 扩展，在 **运行和调试** 面板选择 **STM32G431CB Debug (ST-LINK)**，按 F5。启动任务会先配置并构建 Debug 固件，再加载 Debug ELF。连接成功后，调试器会运行到 `main`。

### 运行固件主机测试

将本机 Clang 的 `clang` 和 `clang++` 加入 `PATH`。

```powershell
cmake -S phasechord/tests -B phasechord/build/host-tests -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Debug
cmake --build phasechord/build/host-tests
ctest --test-dir phasechord/build/host-tests --output-on-failure --no-tests=error
```

CTest 应报告所有测试通过。按改动选择测试时，查阅[软件验证](software-validation.md)。

<a name="构建和部署上位机"></a>

## 构建和部署工作台

### 运行发布版

从项目的 GitHub Releases 下载对应平台的文件：

| 平台 | 文件 | 运行方法 |
| --- | --- | --- |
| Windows x64 | `phasechord-windows-x64.exe` | 双击打开；不需要安装 Qt 或 VC++ Redistributable。 |
| Linux x86-64 | `phasechord-linux-x86_64.AppImage` | 执行 `chmod +x phasechord-linux-x86_64.AppImage`，再运行文件。以 Ubuntu 24.04 为验证环境，需要系统图形运行库和 X11 或 XWayland。没有 FUSE 时，可用 `--appimage-extract-and-run` 启动。 |

Windows 将用户设置保存在 `HKEY_CURRENT_USER\Software\PhaseChord\Workbench`，Linux 保存在 `$XDG_CONFIG_HOME/PhaseChord/Workbench.conf`（默认 `~/.config/PhaseChord/Workbench.conf`）。录波和调试证据保存在用户指定的目录，移动发布文件不会移动这些数据。PCAN 实板通信仍需厂商驱动和 PCAN-Basic；离线页面不需要。

### 构建开发版

日常迭代用动态链接的 `Desktop Debug`。分支提交、PR 和手动运行 CI 构建并测试 Debug；Windows 还用动态 Qt 构建 Release 的 CLI 对象、检查头文件增量重编译，这项检查不生成发布包。

工作台使用 CMake 3.25 或更高版本、Ninja 和 Python 3。Linux x86-64 还需要 C++ 编译器、`make` 和 Qt 所需的系统开发库。Ubuntu 24.04 的依赖安装命令见 [CI 工作流](../.github/workflows/ci.yml)。

配置时，CMake 查找 Qt 6.12.0。Windows x64 MSVC 和 Linux x86-64 缺少该版本时，CMake 会下载并校验动态 Qt SDK。默认在首次构建时下载并校验 Qwt 6.3.0 源码，再用 Qt SDK 中的 `qmake` 构建同配置的动态库。下载的依赖缓存在 `desktop/build/desktop/_deps/`。[Qt SDK 配置](../desktop/cmake/QtSdk.cmake)、[Qwt 构建配置](../desktop/cmake/BuildQwt.cmake)

Qt SDK 下载遇到传输超时时最多重试两次，下载成功并通过 SHA256 校验后才解包。其他下载错误、重试耗尽或校验不符会立即终止配置，不写入 SDK 完成标记。若旧版本的失败配置留下不完整缓存，清理所用构建目录内的 `_deps/qt-6.12.0/` 自动下载缓存，再用 `--fresh` 重新配置；不要删除自行指定的 Qt 安装目录。

在 Windows 的 x64 开发者 PowerShell 中运行以下命令。MSVC 的 `/utf-8` 控制源码字符集，不能保证诊断输出编码；仅安装中文语言资源时，`VSLANG=1033` 也不能保证英文输出。CMake 现在经同一 Python 入口重探测 `/showIncludes` 前缀，并把该入口写入 Ninja 编译规则。该入口统一编译子进程的控制台编码，直接运行 Ninja 也会使用相同编码；静态 Qt 子构建沿用同一入口。[MSVC 环境](../desktop/cmake/MsvcEnvironment.cmake)、[执行入口](../desktop/tools/msvc-env.py)

Windows 无控制台的 CI 或后台配置还须由该入口启动 CMake，例如在 `desktop/` 中运行 `python tools/msvc-env.py cmake --preset "Desktop Debug"`。CMake 按自身控制台编码写入 Ninja 的依赖前缀，仅包装后续编译不能修正配置时的编码。已有控制台的 x64 开发者 PowerShell 按以下命令运行即可。

曾漏记依赖的 Debug 或 Release 目录须在对应配置命令加 `--fresh` 并完整构建，不能沿用零依赖对象。Linux 可以使用相同的 preset，在 shell 中用 `cd desktop` 和 `cd ..` 切换目录。

```powershell
Push-Location desktop
cmake --preset "Desktop Debug"
cmake --build --preset "Desktop Debug"
Pop-Location
ctest --test-dir desktop/build/desktop --output-on-failure --no-tests=error
```

要使用本机的 Qt SDK，在配置命令中指定 `-DCMAKE_PREFIX_PATH=QT_SDK_DIR` 或 `-DQt6_DIR=QT_CONFIG_DIR`。将 `QT_SDK_DIR` 替换为 SDK 根目录，`QT_CONFIG_DIR` 替换为 `Qt6Config.cmake` 所在目录。SDK 需包含 `OpenGLWidgets` 模块以构建波形画布。更换 SDK 时可加 `--fresh` 重新配置。已有用同一 Qt SDK 和编译器构建的 Qwt 6.3.0 时，可传入 `-DQwt_ROOT=QWT_INSTALL_DIR`。Windows 上的 Qwt 安装目录应包含头文件、导入库和 DLL。[工作台依赖](../desktop/CMakeLists.txt)

Windows 开发版不必生成 `workbench/`。在当前 PowerShell 将构建所用 SDK 的 `bin` 加入 `PATH` 后，即可从构建目录启动。以下路径适用于 CMake 自动下载的 SDK：

```powershell
$qtSdk = (Resolve-Path 'desktop/build/desktop/_deps/qt-6.12.0/win64_msvc2022_64/sdk').Path
$env:Path = "$qtSdk/bin;$env:Path"
./desktop/build/desktop/phasechord.exe --gui wave
```

程序应打开 **波形分析** 页并加载模型录波。也可用 `--cli list` 查看台架阶段。[工作台操作](../desktop/README.md)

### 构建发布版

发布构建使用 `desktop/build/release/`。Windows 在 VS Code 中选择 `Desktop Release` 后直接配置和构建。首次配置会用 Git 获取 Qt 源码，构建并安装静态 SDK 到 `desktop/build/qt-static/install`。后续配置复用该 SDK。如果已有静态 SDK，可以用 `CMAKE_PREFIX_PATH` 指定安装目录。

从命令行构建时，在仓库根目录的 x64 Visual Studio 开发者 PowerShell 中运行：

```powershell
Push-Location desktop
cmake --preset "Desktop Release"
cmake --build --preset "Desktop Release"
pwsh -NoProfile -File packaging/check-windows-release.ps1 -Executable build/release/phasechord.exe -Output build/release/phasechord-windows-x64.exe
Pop-Location
```

验证 Release 的增量依赖，从仓库根目录运行：

```powershell
python desktop/tools/check-incremental-build.py --build-dir desktop/build/release
```

检查指定的真实 `bench_cli/cli.cpp` 对象是否依赖 `cli.hpp`，确认基线已最新，再仅临时修改该自有头文件，要求 Ninja 自动重编译并继续记录正确依赖。成功或失败都会恢复头文件字节和 mtime；执行时不要同时编译或编辑该头文件。完整编译输出保存在构建目录的 `logs/incremental-build.log`。没有头文件依赖的生成源允许通过，检查不要求所有对象的依赖数非零。[检查实现](../desktop/tools/check-incremental-build.py)、[实际编译反例](../desktop/tests/cmake/incremental_build_test.py)

Linux 发布版使用 LLVM 23（Clang、LLD 和 LLVM 归档工具），工作台及随构建编译的 Qwt 使用 Full LTO，预编译 Qt SDK 保持动态链接。安装[发布工作流使用的工具链和系统依赖](../.github/workflows/release.yml)后，从仓库根目录运行。若 `build/release/` 曾使用其他编译器配置，首次配置时加 `--fresh`。

```sh
cd desktop
cmake --preset 'Desktop Release'
cmake --build --preset 'Desktop Release'
```

取用 `desktop/build/release/phasechord-linux-x86_64.AppImage`，不要单独分发构建目录中的 ELF。Linux 发布版使用预编译 Qt SDK；若指定 `Qwt_ROOT`，还需在该目录放置 Qwt 的 `COPYING` 文件。

只需要上位机发布产物时，在私有仓库手动运行 GitHub Actions 的 `Release` 工作流，从运行记录下载 Windows EXE 和 Linux AppImage。手动运行不创建 GitHub Release。

确认目标提交的 CI 通过后，推送 `desktop/v*` 标签。发布工作流为该提交构建并检查 Windows EXE 和 Linux AppImage，再发布这两个文件。对外分发 Windows 静态版前，维护者必须确认 Qt 静态链接许可及相应义务，按所选许可提供必要材料，并在推送标签前将仓库 Actions 变量 `PHASECHORD_STATIC_QT_DISTRIBUTION_APPROVED` 设为 `true`。[发布工作流](../.github/workflows/release.yml)

<a name="在同一窗口索引固件和上位机"></a>

## 在同一窗口索引固件和工作台

在 VS Code 安装 clangd 扩展，从仓库根目录打开窗口。先按上文配置固件 Debug、固件主机测试和工作台，生成三个构建目录的编译数据库。各源码目录的 `.clangd` 指定相应的 `compile_commands.json`，让 clangd 按各工程的实际编译参数分析代码。

移动仓库或更换工具链后，重新配置受影响的工程。如果 clangd 仍在使用旧的编译数据库，在命令面板运行 **clangd: Restart language server**。

## 格式化和静态分析 C/C++

将 LLVM 21 或更新版本的 `clang-format` 和 `clang-tidy` 加入 `PATH`。从仓库根目录检查单个文件，`--dry-run --Werror` 会报告格式差异并在有差异时返回非零状态。要应用格式，将这两个选项换为 `-i`。[格式规则](../.clang-format)、[格式化排除路径](../.clang-format-ignore)

```powershell
clang-format --dry-run --Werror phasechord/src/trace/trace_stream_wire.h
```

检查当前提交相对基线的新增文件与改动行时，运行：

```powershell
python tools/check_format.py --base origin/main
```

检查使用仓库的格式和排除规则，只将触及改动行的格式替换计为违规；新增文件检查全文。基线是 Git 提交或引用，待检查版本须已提交并检出。CI 固定 clang-format 23，违规返回非零；已有未改行不要求在同一 PR 整理。[改动范围检查](../tools/check_format.py)

运行 `clang-tidy` 时，用 `-p` 指定该文件对应的构建目录。先配置相应工程。分析工作台代码时，先构建工作台以生成所需的 Qt 头文件。[静态分析规则](../.clang-tidy)

```powershell
clang-tidy -p phasechord/build/host-tests phasechord/tests/communication/command_test.c
clang-tidy -p desktop/build/desktop desktop/src/wave/wave_data.cpp
```

分析裸机固件时，需要将编译目标和 STArmClang 的运行库路径传给 `clang-tidy`。

```powershell
$stArmBin = Split-Path -Parent (Get-Command starm-clang).Source
$stArmRuntime = Join-Path $stArmBin '../lib/clang-runtimes/arm-none-eabi'
clang-tidy -p phasechord/build/Debug --extra-arg-before=--target=arm-st-none-eabi "--extra-arg=--sysroot=$stArmRuntime" phasechord/src/board/g431_io.c
```

## 保存构建和测试日志

从仓库根目录，用共享入口执行需要保留完整输出的命令：

```powershell
python tools/run_logged.py --log build/logs/firmware-tests.log -- ctest --test-dir phasechord/build/host-tests --output-on-failure --no-tests=error
```

入口保存完整 stdout/stderr，成功只显示状态、耗时、日志路径和 CTest 摘要；失败返回原命令退出状态并显示末尾 25 行。CI 对配置、构建和测试使用这一入口，并在成功或失败时归档日志。MSVC include 列表和完整源码诊断按需从日志读取，不默认回传到会话。[日志入口](../tools/run_logged.py)
