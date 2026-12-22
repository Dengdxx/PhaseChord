# 构建、测试和调试 PhaseChord

从仓库根目录运行下列命令。Windows 上构建工作台或运行固件主机测试时，使用装有 MSVC Build Tools 和 Windows SDK 的 x64 开发者 PowerShell。

## 固件

### 构建固件

将 CMake 3.22 或更高版本和 Ninja 加入 `PATH`，安装 STArmClang 或 ATfE。默认 `Debug`、`Release` 首次配置时优先选择可运行的 STArmClang，不可用时选择 ATfE。在 VS Code 选择这两个预设并点击 **Configure**，与下面的终端命令使用同一条选择链，无须额外指定编译器参数。CI 使用显式预设固定 STArmClang 21.1.1 和 ATfE 23.1.0。[CI 工作流](../.github/workflows/ci.yml)

上板运行和性能验证使用 Release。Debug 用于断点与故障定位，带电运行前需核对该构建的实际时序余量。

```powershell
Push-Location phasechord
cmake --preset Release
cmake --build --preset Release
Pop-Location
```

需要调试构建时，将上述预设改为 `Debug`。两个预设分别在 `phasechord/build/Debug/` 和 `phasechord/build/Release/` 生成 `phasechord.elf`、`phasechord.bin`、`phasechord.map` 和 `compile_commands.json`。两种构建都使用 Full LTO，默认优化级别为 `-Oz`，否则 Debug 会超出 124 KiB Flash。Debug 另外保留 `-g3` 调试符号，各函数的栈用量用 `llvm-readelf --stack-sizes phasechord.elf` 查看；函数跨文件内联后，单步和局部变量查看会受限。两种构建的板层采集、编码器解码、轴控制和位置估计使用 `-O2`，Release 的伺服数值模块与校准状态机也使用 `-O2`。[固件构建配置](../phasechord/CMakeLists.txt)、[自动选择入口](../phasechord/cmake/toolchains/auto.cmake)

选择依据是整套工具和 ARM 运行库是否存在，以及编译器能否在本机执行 `--version`，不只看文件名或主机架构。找到但无法运行的 x86-64 STArmClang 会被跳过，普通系统 Clang 不会被当作 ATfE。配置日志记录选择结果和跳过原因。请提前安装工具链。

选定编译器路径后写入缓存，后续 **Configure** 不因 PATH 顺序变化而换用另一套。已选工具链缺失、修改编译器路径、编译或链接失败时，配置或构建会直接报错。要更换工具链，清理对应缓存再配置；CMake 3.24 或更新版本可用 `--fresh`。

#### 在 ARM64 主机上使用 ATfE

从 [ATfE 23.1.0 发布页](https://github.com/arm/arm-toolchain/releases/tag/release-23.1.0-ATfE)下载并解压 `ATfE-23.1.0-Linux-AArch64.tar.xz`。这是运行在 Linux ARM64 主机上的编译器，固件目标仍为 STM32G431。自动入口先检查 `ATFE_ROOT` 指定的安装目录，再检查 PATH 中的完整发行包。推荐设置 `ATFE_ROOT`，避免覆盖主机测试使用的 Clang；也可将 SDK 的 `bin` 放在主机 Clang 之后，自动入口仍能找到它。

VS Code 的 Configure 进程需要继承该环境。只在已打开的集成终端中 `export` 不一定会影响 Configure；在启动 VS Code 的环境中设置后重新打开窗口。以下以安装在 `~/toolchains/` 为例，从仓库根目录运行：

```sh
export ATFE_ROOT="$HOME/toolchains/ATfE-23.1.0-Linux-AArch64"
cd phasechord
cmake --preset Debug
cmake --build --preset Debug
cmake --preset Release
cmake --build --preset Release
cd ..
```

这些命令仍将产物放在 `phasechord/build/Debug/` 和 `phasechord/build/Release/`。也可在首次配置时传入 `-DATFE_ROOT=安装目录`，后续配置沿用缓存。它是安装提示，不会强制跳过可用的 STArmClang。

CI 或对照试验需固定工具链时，使用下列显式预设。两套工具链分别构建并各用一套运行库和 LTO 产物。

| 预设 | 工具链 | 构建目录 |
| --- | --- | --- |
| `Debug`、`Release` | STArmClang 优先的自动选择 | `phasechord/build/Debug/`、`Release/` |
| `STArmClang Debug`、`STArmClang Release` | 固定 STArmClang | `phasechord/build/starm/Debug/`、`Release/` |
| `ATfE Debug`、`ATfE Release` | 固定 ATfE，需设置 `ATFE_ROOT` | `phasechord/build/atfe/Debug/`、`Release/` |

迁移旧工具链入口、更换安装路径或工具链文件中的编译选项变化时，先清理对应构建缓存再配置，否则会沿用缓存中的旧选项。VS Code 可运行 **CMake: Delete Cache and Reconfigure**；之后仍使用默认 `Debug/Release`。

两套工具链共用 Picolibc、启动代码、链接脚本和优化策略。编译器与归档、链接、导出工具均从同一发行包定位。固件的自维护入口在 `cmake/toolchains/`，工作台使用本机 C++ 工具链。[LLVM 裸机设置](../phasechord/cmake/toolchains/llvm-arm.cmake)

Release 将电角预测和电流 PI 融合到 SRAM 采样钩子，位置外环保留独立调用边界。对照固件时，固定工具链发行版、功能开关、热点优化和 LTO 后端参数，即使两份产物都来自 Release 也要核对实际构建参数。不同工具链生成的代码大小和快环耗时可能不同，需分别检查内存占用和实板余量。[内存与启动约定](hardware-reference.md#内存布局) · [实验构建](fast-loop-experiments.md#构建对照)

前台 `info.build_revision` 在每次构建时查询当前 Git 提交，不依赖重新执行配置命令；身份未变化时不改写生成头文件。无 Git 元数据的源码包报告 `unknown`，不能拿它作为不同固件版本相同的证据。[身份生成](../phasechord/cmake/build_revision.cmake)

### 检查 Release 快环产物

在仓库根目录用所选 SDK 的 objdump 检查未经 strip 的 ELF。显式 STArmClang 预设使用下列命令。

```powershell
python phasechord/tools/check_fast_loop.py phasechord/build/starm/Release/phasechord.elf --objdump starm-objdump --out phasechord/build/starm/Release/analysis
```

显式 ATfE 预设在已设置 `ATFE_ROOT` 的 ARM64 shell 中运行。

```sh
python3 phasechord/tools/check_fast_loop.py phasechord/build/atfe/Release/phasechord.elf --objdump "$ATFE_ROOT/bin/llvm-objdump" --out phasechord/build/atfe/Release/analysis
```

使用自动 `Release` 预设时，将 ELF 和分析目录改到 `phasechord/build/Release/`，按配置日志或缓存中的编译器路径选择同发行包的 objdump。

检查要求 `0x10000000` 起始处存在 512 字节对齐的 `.ccm_vector (NOLOAD)` 向量表镜像（`_sccmvec`/`_eccmvec`，与 Flash `.isr_vector` 的 `_sisr_vector`/`_eisr_vector` 长度一致且不与 `.ccmfunc` 重叠），并要求 `ADC1_2_IRQHandler`、`TIM2_IRQHandler`、`G431_IO_HandleDeadlineIrq`、`DMA2_Channel5_IRQHandler`、`EncoderSpi_HandleChainIrq`、`G431_IO_HandleAdcIrq`、`G431_IO_OnSample` 和 `G431_IO_CommitPwm` 的完整函数位于可执行原生 CCM SRAM 段（`0x10000000..0x10002800`），且链接符号 `_sccmfunc`、`_eccmfunc`、`_siccmfunc` 满足 4 字节对齐、覆盖完整热段与 Flash 加载边界，同时核对 22 KiB DMA-SRAM 区（`0x20000000..0x20005800`）与必需存在的 `_estack` 未越界进入 CCM 别名区。`check_fast_loop.py` 强制门禁校验上述 8 个 ADC/TIM2/编码器/快环入口与完整复制/SRAM 边界。向量表的 ADC、TIM2 和 DMA2_Channel5 项必须分别精确指向 `ADC1_2_IRQHandler`、`TIM2_IRQHandler`、`DMA2_Channel5_IRQHandler` 的 Thumb 入口，并校验各自进入板层采集、每拍 CC2 截止维护和编码器异步完成链的纯 CCM 路径以及后续采样和提交调用链。回退到 HAL 与非运行态冷路径（含开桥 CC3 与预取超时 CC4）仍可调用 Flash。[检查实现](../phasechord/tools/check_fast_loop.py)、[中断入口](../phasechord/Core/Src/stm32g4xx_it.c)

单音发生器 `ToneGenerator::Step` 与音频流播放器 `AudioStreamPlayer::Step` 的静音守卫同样须内联在 CCM 快环内（未播放时零 Flash 访问），实际发声路径 `StepActive()` 留在 Flash 不占 CCMRAM；带条件调用及链接器远跳目标均纳入检查。

检查还会查找轴采样调度、位置更新、电角预测、电流 PI、硬件 sin/cos、提交窗口检查、条件软限值更新和齿槽预计算插值留下的独立热调用。遇到链接器远跳 thunk 时，沿跳转继续检查实际目标。位置外环保留独立调用边界。[Release 编译约束](../phasechord/src/CMakeLists.txt)、[快环默认行为](fast-loop-experiments.md#默认行为与实验开关)

输出 `fast-loop.json`（ELF SHA256、原生 CCM 驻留与复制边界、调用约束与结论）、`fast-loop.disassembly.txt`（关键函数相对偏移）和 `firmware.disassembly.txt`（完整反汇编）。其中 `adc_irq`/`tim2_irq`/`tim2_deadline`/`encoder_irq`/`encoder_chain` 记录入口地址、函数范围、向量值及匹配结果，`ccm_vector_copy` 与 `ccm_copy` 分别记录向量表镜像和 `.ccmfunc` 的 Flash 源地址与 CCM 复制边界。CI 在 Release 构建后执行，并在失败时也归档分析目录。实际 ARM 链接反例覆盖错误的 ADC/TIM2/编码器向量、误驻留普通 SRAM 或 Flash、向量表镜像未对齐/截断/重叠、启动复制截断、缺少 `_estack`、SRAM 越界进入 CCM 别名区、Flash 远跳、未内联热函数、调用链缺失和不可执行段。[产物回归](../phasechord/tests/tools/fast_loop_test.py)

使用内置分段计时或短时控制历史时，在独立的 Release 构建目录设置 `-DPHASECHORD_CONTROL_PROFILE=ON` 或 `-DPHASECHORD_CONTROL_HISTORY=ON`。手工加入计时探针的构建使用 `-DPHASECHORD_DIAGNOSTIC_BUILD=ON` 标记身份。上述三个选项任一启用时，Release 均报告 `Release-diagnostic`（Debug 为 `Debug-diagnostic`），保留对应优化级别。检查这类定位产物时显式加 `--allow-diagnostic`，正式 CI 检查常规 Release 身份和约定的探针符号。[分段计时](fast-loop-experiments.md#分段计时)、[短时控制历史](fast-loop-experiments.md#短时控制历史)

静态检查确认链接形态。用与报告 SHA256 一致的 ELF、同一板卡和配置复测首次 PWM 提交、最大 ISR 用时、最小截止余量和超期计数。峰值、纹波和超调由外部示波器核对。[参数化复测](hardware-validation.md#按候选固件复测电流环)

### 烧录和调试板卡

快环的编码器预取、外环后置、分段计时、下一峰值锁存与音频功能开关（`-DPHASECHORD_AUDIO=ON|OFF`，默认 `ON`）使用独立 CMake 选项和构建目录。不需要音频时可在独立构建目录配置 `-DPHASECHORD_AUDIO=OFF`，一次性裁掉单音、提示音、`CAN_TONE`、实时音频流与 `!`/`@` 串口通道，回收对应 SRAM/Flash 并去除快环音频分支。默认使用 Full LTO、异步编码器、下一峰值锁存和 CORDIC 直接阻塞读取。既有构建目录会保留缓存中的锁存选项，切换时须显式设置 `-DPHASECHORD_PWM_LATCH_NEXT_PEAK=ON`。[快环实验构建](fast-loop-experiments.md#构建对照)

准备 OpenOCD 和 ST-LINK 探针，使用 SWD 连接目标板。烧录和调试前切断功率级供电，按台架接线要求给逻辑部分供电。烧录脚本和 VS Code 共用同一份 [OpenOCD 配置](../phasechord/tools/openocd.cfg)。

常规上板烧录 Release ELF 并校验、复位板卡。省略路径时，脚本先使用显式设置的 `ELF` 环境变量，否则选择 `phasechord/build/Release/phasechord.elf`；OpenOCD 从 `OPENOCD` 或 `PATH` 查找。

```powershell
./phasechord/tools/ocd.ps1 flash
```

故障定位时仍可显式指定 Debug：

```powershell
./phasechord/tools/ocd.ps1 flash phasechord/build/Debug/phasechord.elf
```

烧录显式预设产物时，传入 `phasechord/build/starm/Release/phasechord.elf` 或 `phasechord/build/atfe/Release/phasechord.elf`。脚本成功退出后，通过串口查询固件版本和采样状态。[连接板卡并查询固件](bringup.md)

需保留锁存现场时，用同一 ELF 符号表确定四字节对齐的 SRAM/CCM 地址，再通过 `probe -Address 地址 -Words 数量` 读取。入口复用现有 OpenOCD 配置，仅连接、读内存和断开，不暂停、复位、恢复执行或清故障；外设地址被拒绝，以免读取具有清除副作用的寄存器。运行中的多字读取不保证原子快照，连接失败后可重读并保留每次输出。

> [!CAUTION]
> `./phasechord/tools/ocd.ps1 erase` 会擦除整个主 Flash，包括存放持久化参数的末尾两页。需要保留配置时先备份。[备份与换机](developer-workflow.md#备份与换机)

在 VS Code 安装 Cortex-Debug 扩展，在 **运行和调试** 面板选择 **STM32G431CB Debug (ST-LINK)**，按 F5。默认入口会构建并加载自动选定工具链的产物。需要固定 ATfE 时，先按上文设置安装目录，再选择 **STM32G431CB ATfE Debug (ST-LINK)**。启动任务会先配置并构建对应的 Debug 固件，再加载 ELF。连接成功后，调试器会运行到 `main`。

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

配置时，CMake 查找 Qt 6.12.0。Windows x64 MSVC 和 Linux x86-64 缺少该版本时，CMake 会从官方镜像下载并校验动态 Qt SDK（仅包含 `qtbase`、`qtdeclarative`、`qtserialport`、`qtserialbus`，严格遵循 LGPLv3 边界）。下载的依赖缓存在构建目录的 `_deps/qt-6.12.0/`。[Qt SDK 配置](../desktop/cmake/QtSdk.cmake)

Qt SDK 下载遇到传输超时时最多重试两次，下载成功并通过 SHA256 校验后才解包。其他下载错误、重试耗尽或校验不符会立即终止配置，不写入 SDK 完成标记。配置还会检查 `Qt6Quick/Qt6QuickConfig.cmake` 是否存在；若动态缓存缺少该组件，清理所用构建目录内的 `_deps/qt-6.12.0/` 自动下载缓存，再用 `--fresh` 重新配置；不要删除自行指定的 Qt 安装目录。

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

要使用本机的 Qt SDK，在配置命令中指定 `-DCMAKE_PREFIX_PATH=QT_SDK_DIR` 或 `-DQt6_DIR=QT_CONFIG_DIR`。将 `QT_SDK_DIR` 替换为 SDK 根目录，`QT_CONFIG_DIR` 替换为 `Qt6Config.cmake` 所在目录。SDK 需包含 `Gui`、`Qml`、`Quick`、`QuickControls2`、`QuickControls2Basic`、`QuickLayouts`、`QuickShapes`、`SerialPort`、`SerialBus` 与 `Network` 组件（Linux 另需 `GuiPrivate`）。更换 SDK 时可加 `--fresh` 重新配置。修改 `desktop/qml/` 后可构建 `--target workbench_qml_qmllint` 运行 QML 静态检查。[工作台依赖](../desktop/CMakeLists.txt)

Windows 动态开发版链接完成后，CMake 调用所用 Qt SDK 的 `windeployqt --qmldir desktop/qml` 部署 QML 运行时、Qt DLL 和 Windows 平台插件；启用测试时也部署离屏插件（`qoffscreen`）。可在本机双击构建目录里的 `phasechord.exe`，或直接运行：

```powershell
./desktop/build/desktop/phasechord.exe --gui wave
```

程序应打开 **波形分析** 页并加载模型录波。也可用 `--cli list` 查看台架阶段。[工作台操作](../desktop/README.md)

### 构建发布版

发布构建使用 `desktop/build/release/`。Windows 在 VS Code 中选择 `Desktop Release` 后直接配置和构建。首次配置会从官方仓库浅克隆 Qt 6.12.0 的 `qtbase`、`qtshadertools`、`qtdeclarative`、`qtserialport` 和 `qtserialbus` 子模块，构建并安装静态 SDK 到 `desktop/build/qt-static/install`；`qtshadertools` 提供 Qt Quick 构建所需的 `qsb`。静态 SDK 采用 `-optimize-size -ltcg`，并裁剪未使用的 Controls 样式、非 PNG 图像格式与 QML 调试插件，升级配置标记（`.phasechord-profile`）时自动重配重编；后续配置复用该 SDK。如果已有 `-static -static-runtime` 静态 SDK，可以用 `CMAKE_PREFIX_PATH` 指定安装目录（外部 SDK 不触发上述缓存检查）。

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

Linux 发布版使用 LLVM 23（Clang、LLD 和 LLVM 归档工具）并对工作台启用 Full LTO，预编译 Qt SDK 保持动态链接。安装[发布工作流使用的工具链和系统依赖](../.github/workflows/release.yml)后，从仓库根目录运行。若 `build/release/` 曾使用其他编译器配置，首次配置时加 `--fresh`。

```sh
cd desktop
cmake --preset 'Desktop Release'
cmake --build --preset 'Desktop Release'
```

取用 `desktop/build/release/phasechord-linux-x86_64.AppImage`，不要单独分发构建目录中的 ELF；`packaging/appimage.sh` 会自动收集并打包依赖的 Qt 共享库、QML 模块和平台/串口总线插件（含 PeakCAN 插件）。

只需要上位机发布产物时，手动运行 GitHub Actions 的 `Release` 工作流，从运行记录下载 Windows EXE 和 Linux AppImage。手动运行不创建 GitHub Release。仓库公开后，运行记录中的产物同样可被他人下载，因此 Windows 构建须先满足下文的 Qt 静态分发条件，否则直接失败。

确认目标提交的 CI 通过后，推送 `desktop/v*` 标签。发布工作流为该提交构建并检查 Windows EXE 和 Linux AppImage，再发布这两个文件。对外分发 Windows 静态版前，维护者必须确认 Qt 静态链接许可及相应义务，按所选许可提供必要材料，并在推送标签前将仓库 Actions 变量 `PHASECHORD_STATIC_QT_DISTRIBUTION_APPROVED` 设为 `true`。推送 `firmware/v*` 标签时，发布工作流不重新构建固件，而是复用目标提交已通过 CI 的 STArmClang 产物（`phasechord-stm32g431` 的 `.bin`/`.elf`/`.map`）；ATfE ARM64 产物仅作 CI 双工具链验证，不随 GitHub Release 分发。[发布工作流](../.github/workflows/release.yml)

推送 `sdk/v*` 标签时，同样复用目标提交 CI 中已通过测试的两个预编译包。标签须与 [`sdk/CMakeLists.txt`](../sdk/CMakeLists.txt) 的版本一致，例如版本 `0.1.0` 对应 `sdk/v0.1.0`，发布新版本前先更新该版本号。仓库是公开的，Release 任何人都能下载。仓库尚无许可证，发布 SDK 前须先确定许可条款。预编译包静态链入的 libc++ 采用 Apache-2.0 附 LLVM 例外，以目标代码分发时不要求附带其声明。

| 标签 | GitHub Release 的附件 |
| --- | --- |
| `desktop/v*` | `phasechord-windows-x64.exe`、`phasechord-linux-x86_64.AppImage` |
| `firmware/v*` | `phasechord.bin`、`phasechord.elf`、`phasechord.map` |
| `sdk/v*` | `phasechord-sdk-<版本>-linux-aarch64.tar.gz`、`phasechord-sdk-<版本>-linux-x86_64.tar.gz` |

三者的版本号相互独立。需要一起发布时，在同一提交上打三个标签并一次推送，工作流会分别创建三个 Release，此时 SDK 与固件的协议版本一致。

<a name="在同一窗口索引固件和上位机"></a>

## 在同一窗口索引固件和工作台

在 VS Code 安装 clangd 扩展，从仓库根目录打开窗口。先按上文构建所选的固件预设，并配置固件主机测试和工作台，生成各工程的编译数据库。固件预设构建成功后，将本次数据库更新到 `phasechord/build/clangd/compile_commands.json`；即使 ELF 无需重链也会更新，编译失败时保留上次成功的配置。固件 `.clangd` 使用这个入口，不再强制指定 STArmClang，其他模块仍使用各自的数据库。

VS Code 允许 clangd 查询 STArmClang 和 ATfE 驱动，以取得目标与运行库头文件路径。移动仓库或更换工具链后，重新配置并构建受影响的工程。如果 clangd 仍在使用旧的编译数据库，在命令面板运行 **clangd: Restart language server**。

## 生成与校验配置表

修改 [`phasechord/src/config/config_schema.json`](../phasechord/src/config/config_schema.json) 后，从仓库根目录运行生成脚本并检查一致性（勿手改 3 个 `*_generated.hpp`）：

```powershell
python tools/generate_config_tables.py
python tools/generate_config_tables.py --check
python -m unittest tools/tests/config_schema_test.py
```

CI 的 `format` 任务运行 `python3 -m unittest discover -s tools/tests -p '*_test.py'`，自动覆盖上述 `--check` 漂移校验与 schema 约束回归。[配置格式与生成产物](config-format.md#标量顺序与单位)

## 格式化和静态分析 C/C++

将 LLVM 21 或更新版本的 `clang-format` 和 `clang-tidy` 加入 `PATH`。从仓库根目录检查单个文件，`--dry-run --Werror` 会报告格式差异并在有差异时返回非零状态。要应用格式，将这两个选项换为 `-i`。[格式规则](../.clang-format)、[格式化排除路径](../.clang-format-ignore)

```powershell
clang-format --dry-run --Werror phasechord/src/communication/stream_wire.h
```

检查当前提交相对基线的新增文件与改动行时，运行：

```powershell
python tools/check_format.py --base origin/main
```

检查使用仓库的格式和排除规则，只将触及改动行的格式替换计为违规；新增文件检查全文。基线是 Git 提交或引用，待检查版本须已提交并检出。CI 优先使用 PR 基分支提交或推送前的提交；基线为空、未获取或不是 HEAD 祖先时，改用 `origin/main` 与 HEAD 的共同祖先。CI 固定 clang-format 23，违规返回非零；已有未改行不要求在同一 PR 整理。[改动范围检查](../tools/check_format.py)

运行 `clang-tidy` 时，用 `-p` 指定该文件对应的构建目录。先配置相应工程。分析工作台代码时，先构建工作台以生成所需的 Qt 头文件。[静态分析规则](../.clang-tidy)

```powershell
clang-tidy -p phasechord/build/host-tests phasechord/tests/communication/command_test.c
clang-tidy -p desktop/build/desktop desktop/src/wave/wave_data.cpp
```

分析裸机固件时，使用与工具链相同 LLVM 主版本的 `clang-tidy`，并补充运行库路径。STArmClang 的编译数据库还需显式补充目标：

```powershell
$stArmBin = Split-Path -Parent (Get-Command starm-clang).Source
$stArmRuntime = Join-Path $stArmBin '../lib/clang-runtimes/arm-none-eabi'
clang-tidy -p phasechord/build/starm/Debug --extra-arg-before=--target=arm-st-none-eabi "--extra-arg=--sysroot=$stArmRuntime" phasechord/src/board/g431_io.c
```

ATfE 的数据库已包含裸机目标，使用对应构建目录和运行库根目录。下例在设置 `ATFE_ROOT` 的 PowerShell 中运行：

```powershell
$atfeRuntime = Join-Path $env:ATFE_ROOT 'lib/clang-runtimes/arm-none-eabi'
clang-tidy -p phasechord/build/atfe/Debug "--extra-arg=--sysroot=$atfeRuntime" phasechord/src/board/g431_io.c
```

## 保存构建和测试日志

从仓库根目录，用共享入口执行需要保留完整输出的命令：

```powershell
python tools/run_logged.py --log build/logs/firmware-tests.log -- ctest --test-dir phasechord/build/host-tests --output-on-failure --no-tests=error
```

入口保存完整 stdout/stderr，成功只显示状态、耗时、日志路径和 CTest 摘要；失败返回原命令退出状态并显示末尾 25 行。CI 对配置、构建和测试使用这一入口，并在成功或失败时归档日志。MSVC include 列表和完整源码诊断按需从日志读取，不默认回传到会话。[日志入口](../tools/run_logged.py)

## CI 的运行范围和缓存

推送 main 和手动运行 CI 时，全部任务都会执行，发布流程从这次运行中取用固件和 SDK 产物。PR 只执行受改动影响的构建任务，`format` 任务始终执行。

| PR 改动的路径 | 执行的构建任务 |
| --- | --- |
| `docs/`、`hardware/`、`.vscode/`、根目录的 `README.md` 和 `AGENTS.md` | 无 |
| `desktop/` | Windows 和 Linux 工作台 |
| `sdk/` | 两个架构的 SDK |
| 其他路径，包括 `phasechord/`、`tools/` 和工作流 | 全部 |

新增的目录默认触发全部任务。任务开始依赖上表中不触发它的目录时，须同步 `changes` 任务的规则和[回归测试](../tools/tests/ci_job_selection_test.py)。[CI 工作流](../.github/workflows/ci.yml)

CI 缓存以下内容，未命中时重新下载或编译：

- 工作台的编译结果。ccache 按源码、头文件和编译器内容判断能否复用。Windows CI 为此把调试信息写入目标文件（`/Z7`），本机预设不变。
- 工作台的 Qt SDK，`QtSdk.cmake` 变化后重新获取。

固件和 SDK 构建不使用缓存。PR 只能读取自身、目标分支和 main 保存的缓存，GitHub 会清除 7 天未使用的缓存。

发布工作流的 Windows 任务另外缓存编好的静态 Qt，MSVC 工具集或 `QtSdk.cmake` 变化后重新编译。标签只能读取自身和 main 保存的缓存，因此推送 `desktop/v*` 前 7 天内在 main 上手动运行过 `Release` 工作流时，标签触发的发布不必重新编译 Qt。
