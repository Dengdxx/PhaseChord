# 构建、测试和调试 PhaseChord

从仓库根目录运行下列命令。Windows 上构建工作台或运行固件主机测试时，使用装有 MSVC Build Tools 和 Windows SDK 的 x64 开发者 PowerShell。

## 固件

### 构建固件

将 CMake 3.22 或更高版本、Ninja 和 STArmClang 加入 `PATH`。CI 使用 STArmClang 21.1.1。Linux 下的工具链安装和构建命令见 [CI 工作流](../.github/workflows/ci.yml)。

```powershell
Push-Location phasechord
cmake --preset Debug
cmake --build --preset Debug
cmake --preset Release
cmake --build --preset Release
Pop-Location
```

两个预设分别在 `phasechord/build/Debug/` 和 `phasechord/build/Release/` 生成 `phasechord.elf`、`phasechord.map` 和 `compile_commands.json`。Debug 构建还会生成 `.su` 栈用量报告。Release 使用 Full LTO，默认优化级别为 `-Oz`。两种构建的板层采集、轴控制和位置估计使用 `-O2`，Release 的伺服数值模块也使用 `-O2`。[固件构建配置](../phasechord/CMakeLists.txt)、[STArmClang 工具链](../phasechord/cmake/starm-clang.cmake)

### 烧录和调试板卡

准备 OpenOCD 和 ST-LINK 探针，使用 SWD 连接目标板。烧录和调试前切断功率级供电，按台架接线要求给逻辑部分供电。烧录脚本和 VS Code 共用同一份 [OpenOCD 配置](../phasechord/openocd.cfg)。

烧录 Debug ELF 并校验、复位板卡时，运行以下命令。脚本默认从 `PATH` 查找 OpenOCD，也可以设置 `OPENOCD` 指定其路径。

```powershell
./phasechord/ocd.ps1 flash phasechord/build/Debug/phasechord.elf
```

脚本成功退出后，通过串口查询固件版本和采样状态。[连接板卡并查询固件](bringup.md)

> [!CAUTION]
> `./phasechord/ocd.ps1 erase` 会擦除整个主 Flash，包括存放持久化参数的末尾两页。需要保留配置时先备份。[备份与换机](developer-workflow.md#备份与换机)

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

### 安装发布包

从目标版本的 CI 构建产物获取 `phasechord-windows-x64`，运行其中的 `phasechord-windows-x64.exe` 安装工作台。运行工作台需要 Microsoft Visual C++ x64 Redistributable。[CI 打包步骤](../.github/workflows/ci.yml)、[Microsoft 下载页](https://learn.microsoft.com/cpp/windows/latest-supported-vc-redist)

### 从源码构建

工作台使用 CMake 3.25 或更高版本和 Ninja。Linux x86-64 还需要 C++ 编译器、`make` 和 Qt 所需的系统开发库。Ubuntu 24.04 的依赖安装命令见 [CI 工作流](../.github/workflows/ci.yml)。

配置时，CMake 查找 Qt 6.12.0。Windows x64 MSVC 和 Linux x86-64 缺少该版本时，CMake 会下载并校验 Qt SDK。默认在首次构建时下载并校验 Qwt 6.3.0 源码，再用 Qt SDK 中的 `qmake` 构建 Release 动态库。下载的依赖缓存在 `desktop/build/desktop/_deps/`。[Qt SDK 配置](../desktop/cmake/QtSdk.cmake)、[Qwt 构建配置](../desktop/cmake/BuildQwt.cmake)

在 Windows 的 x64 开发者 PowerShell 中运行以下命令。Linux 可以使用相同的 preset，在 shell 中用 `cd desktop` 和 `cd ..` 切换目录。

```powershell
Push-Location desktop
cmake --preset "Desktop Release"
cmake --build --preset "Desktop Release"
Pop-Location
ctest --test-dir desktop/build/desktop --output-on-failure --no-tests=error
```

要使用本机的 Qt SDK，在配置命令中指定 `-DCMAKE_PREFIX_PATH=QT_SDK_DIR` 或 `-DQt6_DIR=QT_CONFIG_DIR`。将 `QT_SDK_DIR` 替换为 SDK 根目录，`QT_CONFIG_DIR` 替换为 `Qt6Config.cmake` 所在目录。SDK 需包含 `OpenGLWidgets` 模块以构建波形画布。更换 SDK 时可加 `--fresh` 重新配置。已有用同一 Qt SDK 和编译器构建的 Qwt 6.3.0 时，可传入 `-DQwt_ROOT=QWT_INSTALL_DIR`。Windows 上的 Qwt 安装目录应包含头文件、导入库和 DLL。[工作台依赖](../desktop/CMakeLists.txt)

### 部署 Windows 构建

Windows 构建会将 `qwt.dll` 复制到 `desktop/build/desktop/`。将 EXE 和 Qwt DLL 复制到 `desktop/build/workbench/`，再用构建所用 SDK 的 `windeployqt` 部署 Qt DLL 和平台插件。使用单独的运行目录可以避免部署的 DLL 和平台插件影响构建目录中的 CTest。以下 SDK 路径适用于 CMake 自动下载的版本。

```powershell
$qtSdk = 'desktop/build/desktop/_deps/qt-6.12.0/win64_msvc2022_64/sdk'
New-Item -ItemType Directory -Force -Path desktop/build/workbench | Out-Null
Copy-Item -Path desktop/build/desktop/phasechord.exe, desktop/build/desktop/qwt.dll -Destination desktop/build/workbench
& "$qtSdk/bin/windeployqt.exe" --release --no-compiler-runtime --no-translations desktop/build/workbench/phasechord.exe
./desktop/build/workbench/phasechord.exe --gui wave
```

程序应打开 **波形分析** 页并加载模型录波。也可运行 `./desktop/build/workbench/phasechord.exe --cli list`，在终端查看台架阶段。[工作台操作](../desktop/README.md)

若通过 PCAN 做 Windows 实板测试，确认程序旁的 `canbus/` 目录包含 `qtpeakcanbus.dll`。缺少时，从同一 SDK 的 `plugins/canbus/` 复制。[CI 打包步骤](../.github/workflows/ci.yml)

<a name="在同一窗口索引固件和上位机"></a>

## 在同一窗口索引固件和工作台

在 VS Code 安装 clangd 扩展，从仓库根目录打开窗口。先按上文配置固件 Debug、固件主机测试和工作台，生成三个构建目录的编译数据库。各源码目录的 `.clangd` 指定相应的 `compile_commands.json`，让 clangd 按各工程的实际编译参数分析代码。

移动仓库或更换工具链后，重新配置受影响的工程。如果 clangd 仍在使用旧的编译数据库，在命令面板运行 **clangd: Restart language server**。

## 格式化和静态分析 C/C++

将 LLVM 21 或更新版本的 `clang-format` 和 `clang-tidy` 加入 `PATH`。从仓库根目录检查单个文件，`--dry-run --Werror` 会报告格式差异并在有差异时返回非零状态。要应用格式，将这两个选项换为 `-i`。[格式规则](../.clang-format)、[格式化排除路径](../.clang-format-ignore)

```powershell
clang-format --dry-run --Werror phasechord/communication/trace_stream_wire.h
```

运行 `clang-tidy` 时，用 `-p` 指定该文件对应的构建目录。先配置相应工程。分析工作台代码时，先构建工作台以生成所需的 Qt 头文件。[静态分析规则](../.clang-tidy)

```powershell
clang-tidy -p phasechord/build/host-tests phasechord/tests/command_test.c
clang-tidy -p desktop/build/desktop desktop/wave_data.cpp
```

分析裸机固件时，需要将编译目标和 STArmClang 的运行库路径传给 `clang-tidy`。

```powershell
$stArmBin = Split-Path -Parent (Get-Command starm-clang).Source
$stArmRuntime = Join-Path $stArmBin '../lib/clang-runtimes/arm-none-eabi'
clang-tidy -p phasechord/build/Debug --extra-arg-before=--target=arm-st-none-eabi "--extra-arg=--sysroot=$stArmRuntime" phasechord/board/g431_io.c
```
