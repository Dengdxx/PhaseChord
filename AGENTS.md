# Repository Guidelines

## 仓库结构

- `phasechord/` 存放基于 STM32G431 的 FOC 电机控制固件。自有源码在 `src/`，按 `motor/`、`config/`、`board/`、`communication/` 和 `trace/` 归组；主机测试在 `tests/` 下对应模块中，烧录工具在 `tools/`。`Core/` 和 `Drivers/` 保留 CubeMX 目录约定。手工修改 `Core/` 文件时，将改动放在 `USER CODE` 区块内，以便重新生成时保留。
- `desktop/` 包含 Qt 工作台和命令行工具。源码在 `src/` 下按功能归组，CLI 在 `src/cli/`，测试在 `tests/` 下对应模块中。运行时样式、诊断提示和模型录波在 `assets/`，台架配置示例在 `examples/`。改动上位机界面时，先在 `desktop/prototype/workbench.html` 验证布局比例与交互并获确认，再同步到 Qt 实现。
- `hardware/` 保存板卡工程源文件；维护文档在 `docs/`，文档图片和原理图阅读版在 `docs/artifacts/`。目录职责与生成文件约束见[仓库结构](docs/repository-structure.md)。

## 构建与运行

固件和工作台都用 CMake 和 Ninja 构建。固件默认 `Debug`、`Release` 在首次配置时按 STArmClang、ATfE 自动选择可运行的完整工具链；后续沿用缓存，不因 PATH 变化或编译失败切换。ATfE 安装目录可通过 `ATFE_ROOT` 指定，或从 PATH 的完整发行包识别；不要覆盖主机 Clang。CI 和复现使用显式的 `STArmClang Debug/Release`、`ATfE Debug/Release`，各自构建目录分开。工具链入口在 `phasechord/cmake/toolchains/`，切换已选编译器须清理缓存。在 Windows 上构建工作台或固件主机测试时，使用 Visual Studio 的 x64 开发者 PowerShell。

| 工作目录 | 配置 | 构建 |
| --- | --- | --- |
| `phasechord/` | `cmake --preset Debug` | `cmake --build --preset Debug` |
| `desktop/` | `cmake --preset "Desktop Debug"` | `cmake --build --preset "Desktop Debug"` |

构建优化版固件时，两条固件命令都改用 `Release` 预设。

上位机日常开发和常规 CI 使用动态链接的 `Desktop Debug`。推送 `desktop/v*` 标签时，发布工作流使用 `Desktop Release` 生成 Windows 单 EXE 和 Linux AppImage。[构建与部署](docs/build.md#构建和部署上位机)

## 代码风格与命名

使用 C11 和 C++17。

以本项目.clang

注释用中文。对外接口的注释要说明调用前提和失败时的行为。各模块通过 `.clangd` 指定 CMake 生成的编译数据库，供 clangd 做代码诊断。

项目自有的 C/C++ 源文件和头文件须在文件开头使用 Doxygen `@file` 文件级注释，简述文件职责。

## 测试

构建工作台后，在仓库根目录构建固件主机测试，再用 CTest 运行两组测试。

```sh
cmake -S phasechord/tests -B phasechord/build/host-tests -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Debug
cmake --build phasechord/build/host-tests
ctest --test-dir phasechord/build/host-tests --output-on-failure --no-tests=error
ctest --test-dir desktop/build/desktop --output-on-failure --no-tests=error
```

测试文件按 `*_test.c` 或 `*_test.cpp` 命名。固件测试放在 `phasechord/tests/`，工作台测试放在 `desktop/tests/`，分别在 `phasechord/tests/CMakeLists.txt` 和 `desktop/CMakeLists.txt` 中注册。CI 要求测试通过，未设覆盖率门槛。改动时序或保护逻辑时，还需在实板上测量验证。[软件验证](docs/software-validation.md)和[实板验证](docs/hardware-validation.md)