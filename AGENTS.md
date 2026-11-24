# Repository Guidelines

## 仓库结构

- `phasechord/` 存放基于 STM32G431 的 FOC 电机控制固件。控制算法放在 `control/`，轴状态和配置放在 `app/`，板级硬件访问放在 `board/`，UART 和 CAN 通信放在 `communication/`。手工修改 CubeMX 生成的 `Core/` 文件时，将改动放在 `USER CODE` 区块内，以便重新生成时保留。
- `desktop/` 包含 Qt 工作台和命令行工具。命令实现在 `desktop/cli/`，样式和图标在 `desktop/art/`，示例波形在 `desktop/demo/`。
- `host/` 存放台架配置示例和中文诊断提示。板卡原理图在 `docs/schematics/`。

## 构建与运行

固件和工作台都用 CMake 和 Ninja 构建。构建固件前，将 STArmClang 加入 `PATH`。在 Windows 上构建工作台或固件主机测试时，使用 Visual Studio 的 x64 开发者 PowerShell。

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