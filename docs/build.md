# 构建、测试和调试 PhaseChord

从仓库根目录运行下列命令。Windows 上构建工作台或运行固件主机测试时，使用装有 MSVC Build Tools 和 Windows SDK 的 x64 开发者 PowerShell。

## 固件

### 构建固件

将 CMake 3.22 或更高版本和 Ninja 加入 `PATH`。固件默认使用 STArmClang，将它加入 `PATH` 后运行下面的命令。ARM64 主机可显式选择 ATfE，不会按主机架构自动切换编译器。CI 分别使用 STArmClang 21.1.1 和 ATfE 23.1.0；安装与构建命令见 [CI 工作流](../.github/workflows/ci.yml)。

```powershell
Push-Location phasechord
cmake --preset Debug
cmake --build --preset Debug
cmake --preset Release
cmake --build --preset Release
Pop-Location
```

两个预设分别在 `phasechord/build/Debug/` 和 `phasechord/build/Release/` 生成 `phasechord.elf`、`phasechord.bin`、`phasechord.map` 和 `compile_commands.json`。Debug 构建还会生成 `.su` 栈用量报告。Release 使用 Full LTO，默认优化级别为 `-Oz`。两种构建的板层采集、轴控制和位置估计使用 `-O2`，Release 的伺服数值模块也使用 `-O2`。[固件构建配置](../phasechord/CMakeLists.txt)、[STArmClang 入口](../phasechord/cmake/toolchains/starm-clang.cmake)

#### 在 ARM64 主机上使用 ATfE

从 [ATfE 23.1.0 发布页](https://github.com/arm/arm-toolchain/releases/tag/release-23.1.0-ATfE)下载并解压 `ATfE-23.1.0-Linux-AArch64.tar.xz`。这是运行在 Linux ARM64 主机上的编译器，固件目标仍为 STM32G431。将 `ATFE_ROOT` 设为解压后的安装根目录，无须将它的 `bin` 加入 `PATH`，以免覆盖主机测试使用的 Clang。以下以安装在 `~/toolchains/` 为例，从仓库根目录运行：

```sh
export ATFE_ROOT="$HOME/toolchains/ATfE-23.1.0-Linux-AArch64"
cd phasechord
cmake --preset 'ATfE Debug'
cmake --build --preset 'ATfE Debug'
cmake --preset 'ATfE Release'
cmake --build --preset 'ATfE Release'
cd ..
```

产物分别位于 `phasechord/build/atfe/Debug/` 和 `phasechord/build/atfe/Release/`。也可在首次配置时传入 `-DATFE_ROOT=安装目录`，后续配置沿用缓存。两套工具链必须使用各自的构建目录。更换安装路径或迁移旧工具链入口时，先清理对应构建缓存再配置；CMake 3.24 或更新版本可用 `--fresh`。

两套入口共用 [LLVM 裸机设置](../phasechord/cmake/toolchains/llvm-arm.cmake)、Picolibc、启动代码、链接脚本和优化策略，编译器与归档、链接、导出工具均从同一发行包定位。不提供 Newlib 或 LLVM libc 预设。自维护入口在 `cmake/toolchains/`，不修改 CubeMX 生成的工具链文件。工作台仍使用本机 C++ 工具链，不受该选择影响。

不同编译器生成的代码大小与快环用时可能不同，构建通过后仍须核对内存占用、启动状态和实板截止余量。[内存与启动约定](hardware-reference.md#内存布局)、[实板验证](hardware-validation.md)

### 烧录和调试板卡

准备 OpenOCD 和 ST-LINK 探针，使用 SWD 连接目标板。烧录和调试前切断功率级供电，按台架接线要求给逻辑部分供电。烧录脚本和 VS Code 共用同一份 [OpenOCD 配置](../phasechord/tools/openocd.cfg)。

烧录 Debug ELF 并校验、复位板卡时，运行以下命令。脚本默认从 `PATH` 查找 OpenOCD，也可以设置 `OPENOCD` 指定其路径。

```powershell
./phasechord/tools/ocd.ps1 flash phasechord/build/Debug/phasechord.elf
```

烧录 ATfE 产物时，将 ELF 参数换成 `phasechord/build/atfe/Debug/phasechord.elf`。省略 ELF 参数仍会使用默认的 STArmClang Debug 路径。

脚本成功退出后，通过串口查询固件版本和采样状态。[连接板卡并查询固件](bringup.md)

> [!CAUTION]
> `./phasechord/tools/ocd.ps1 erase` 会擦除整个主 Flash，包括存放持久化参数的末尾两页。需要保留配置时先备份。[备份与换机](developer-workflow.md#备份与换机)

在 VS Code 安装 Cortex-Debug 扩展，在 **运行和调试** 面板选择 **STM32G431CB Debug (ST-LINK)**，按 F5。使用 ATfE 时，先按上文设置安装目录，再选择 **STM32G431CB ATfE Debug (ST-LINK)**。启动任务会先配置并构建对应的 Debug 固件，再加载 ELF。连接成功后，调试器会运行到 `main`。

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

日常迭代用动态链接的 `Desktop Debug`。分支提交、PR 和手动运行 CI 都只构建并测试工作台 Debug，不生成发布包。

工作台使用 CMake 3.25 或更高版本和 Ninja。Linux x86-64 还需要 C++ 编译器、`make` 和 Qt 所需的系统开发库。Ubuntu 24.04 的依赖安装命令见 [CI 工作流](../.github/workflows/ci.yml)。

配置时，CMake 查找 Qt 6.12.0。Windows x64 MSVC 和 Linux x86-64 缺少该版本时，CMake 会下载并校验动态 Qt SDK。默认在首次构建时下载并校验 Qwt 6.3.0 源码，再用 Qt SDK 中的 `qmake` 构建同配置的动态库。下载的依赖缓存在 `desktop/build/desktop/_deps/`。[Qt SDK 配置](../desktop/cmake/QtSdk.cmake)、[Qwt 构建配置](../desktop/cmake/BuildQwt.cmake)

Qt SDK 下载遇到传输超时时最多重试两次，下载成功并通过 SHA256 校验后才解包。其他下载错误、重试耗尽或校验不符会立即终止配置，不写入 SDK 完成标记。若旧版本的失败配置留下不完整缓存，清理所用构建目录内的 `_deps/qt-6.12.0/` 自动下载缓存，再用 `--fresh` 重新配置；不要删除自行指定的 Qt 安装目录。

在 Windows 的 x64 开发者 PowerShell 中运行以下命令。Linux 可以使用相同的 preset，在 shell 中用 `cd desktop` 和 `cd ..` 切换目录。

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

发布构建使用 `desktop/build/release/`。Windows 在 x64 Visual Studio 开发者 PowerShell 中构建静态 Qt SDK，再用它构建工作台：

```powershell
pwsh -NoProfile -File desktop/packaging/build-static-qt.ps1 -Directory desktop/build/qt-static
$qtSdk = (Resolve-Path 'desktop/build/qt-static/install').Path
Push-Location desktop
cmake --preset "Desktop Release" "-DCMAKE_PREFIX_PATH=$qtSdk"
cmake --build --preset "Desktop Release"
pwsh -NoProfile -File packaging/check-windows-release.ps1 -Executable build/release/phasechord.exe -Output build/release/phasechord-windows-x64.exe
Pop-Location
```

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

在 VS Code 安装 clangd 扩展，从仓库根目录打开窗口。先按上文构建所选的固件预设，并配置固件主机测试和工作台，生成各工程的编译数据库。固件预设构建成功后，将本次数据库更新到 `phasechord/build/clangd/compile_commands.json`；即使 ELF 无需重链也会更新，编译失败时保留上次成功的配置。固件 `.clangd` 使用这个入口，不再强制指定 STArmClang，其他模块仍使用各自的数据库。

VS Code 允许 clangd 查询 STArmClang 和 ATfE 驱动，以取得目标与运行库头文件路径。移动仓库或更换工具链后，重新配置并构建受影响的工程。如果 clangd 仍在使用旧的编译数据库，在命令面板运行 **clangd: Restart language server**。

## 格式化和静态分析 C/C++

将 LLVM 21 或更新版本的 `clang-format` 和 `clang-tidy` 加入 `PATH`。从仓库根目录检查单个文件，`--dry-run --Werror` 会报告格式差异并在有差异时返回非零状态。要应用格式，将这两个选项换为 `-i`。[格式规则](../.clang-format)、[格式化排除路径](../.clang-format-ignore)

```powershell
clang-format --dry-run --Werror phasechord/src/trace/trace_stream_wire.h
```

运行 `clang-tidy` 时，用 `-p` 指定该文件对应的构建目录。先配置相应工程。分析工作台代码时，先构建工作台以生成所需的 Qt 头文件。[静态分析规则](../.clang-tidy)

```powershell
clang-tidy -p phasechord/build/host-tests phasechord/tests/communication/command_test.c
clang-tidy -p desktop/build/desktop desktop/src/wave/wave_data.cpp
```

分析裸机固件时，使用与工具链相同 LLVM 主版本的 `clang-tidy`，并补充运行库路径。STArmClang 的编译数据库还需显式补充目标：

```powershell
$stArmBin = Split-Path -Parent (Get-Command starm-clang).Source
$stArmRuntime = Join-Path $stArmBin '../lib/clang-runtimes/arm-none-eabi'
clang-tidy -p phasechord/build/Debug --extra-arg-before=--target=arm-st-none-eabi "--extra-arg=--sysroot=$stArmRuntime" phasechord/src/board/g431_io.c
```

ATfE 的数据库已包含裸机目标，使用对应构建目录和运行库根目录。下例在设置 `ATFE_ROOT` 的 PowerShell 中运行：

```powershell
$atfeRuntime = Join-Path $env:ATFE_ROOT 'lib/clang-runtimes/arm-none-eabi'
clang-tidy -p phasechord/build/atfe/Debug "--extra-arg=--sysroot=$atfeRuntime" phasechord/src/board/g431_io.c
```
