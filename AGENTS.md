# Repository Guidelines

## 仓库结构

- `phasechord/` 存放基于 STM32G431 的 FOC 电机控制固件。自有源码在 `src/`，按 `motor/`、`config/`、`board/` 和 `communication/` 归组；主机测试在 `tests/` 下对应模块中，烧录工具在 `tools/`。`Core/` 和 `Drivers/` 保留 CubeMX 目录约定。手工修改 `Core/` 文件时，将改动放在 `USER CODE` 区块内，以便重新生成时保留。
- `desktop/` 包含 Qt 6.12 Qt Quick（QML + Qt RHI 场景图）工作台和同一程序的命令行工具。`qml/` 存放界面入口、公共组件和各功能页面，`src/` 按域模型、ViewModel 和场景图图元归组（CLI 在 `src/cli/`），测试在 `tests/` 下对应模块中。运行时图片与配置在 `assets/`，台架配置示例在 `examples/`。改动 QML 界面或新增接口后须通过 `workbench_qml_qmllint` 检查及对应 CTest 回归。
- `sdk/` 是 Linux 板卡经 SocketCAN 或串口控制驱动板的 C/C++ 库，构建和测试见 [`sdk/README.md`](sdk/README.md)。它直接复用固件的协议代码并解析其文本回复，修改线协议、状态或故障枚举时须同步 `sdk/include/phasechord/sdk.h`。
- `hardware/` 保存板卡工程源文件；维护文档在 `docs/`，文档图片和原理图阅读版在 `docs/artifacts/`。目录职责与生成文件约束见[仓库结构](docs/repository-structure.md)。
- 修改设备配置字段描述 [`phasechord/src/config/config_schema.json`](phasechord/src/config/config_schema.json) 后，运行 `python tools/generate_config_tables.py` 同步生成 3 个 `*_generated.hpp`，勿手工编辑生成文件；校验使用 `--check` 与 `tools/tests/config_schema_test.py`（CI `format` 任务自动执行）。

## 构建与运行

固件和工作台都用 CMake 和 Ninja 构建。工具链安装、预设和完整命令以[构建与部署](docs/build.md)为准。固件默认 `Debug`、`Release` 首次配置时按 STArmClang、ATfE 自动选择可运行的完整工具链，后续沿用缓存，编译失败不会切换工具链。CI 和复现实验使用显式的 `STArmClang Debug/Release`、`ATfE Debug/Release`，各自构建目录分开。ATfE 用 `ATFE_ROOT` 或 PATH 中的完整发行包定位，保留本机 Clang 供主机测试使用；切换已选编译器须清理缓存。自维护入口在 `phasechord/cmake/toolchains/`。

Windows 上构建工作台或固件主机测试时，使用 Visual Studio 的 x64 开发者 PowerShell。固件常规上板使用 Release；定位时显式选择 Debug 或带诊断身份的 Release。

构建、测试的完整日志落盘，默认只返回失败片段、测试摘要和产物路径。[日志入口](tools/run_logged.py)、[CI 工作流](.github/workflows/ci.yml)

功率级动作由用户完成，除非用户坚持。固件准备、只读 OpenOCD 诊断和参数化复测分别见[烧录和调试](docs/build.md#烧录和调试板卡)、[实板验证](docs/hardware-validation.md)及[开发流程](docs/developer-workflow.md)。

## 代码风格与命名

使用 C11 和 C++17。`sdk/` 的动态库内部和测试使用 C++23，公开头文件保持 C99 和 C++11。

遵循根目录的 [`.clang-format`](.clang-format) 和 [`.clang-format-ignore`](.clang-format-ignore)。检查命令与静态分析规则见[格式化和静态分析](docs/build.md#格式化和静态分析-cc)。CI 仅检查新增文件与改动行，存量格式整理另行处理。

注释用中文。对外接口的注释要说明调用前提和失败时的行为。各模块通过 `.clangd` 指定 CMake 生成的编译数据库，供 clangd 做代码诊断。

项目自有的 C/C++ 源文件和头文件须在文件开头使用 Doxygen `@file` 文件级注释，简述文件职责。

## 测试

构建工作台及固件主机测试后，用 CTest 运行两组回归。完整命令见[构建与部署](docs/build.md)，改动与测试的对应关系见[软件验证](docs/software-validation.md)。构建改动还须验证仅修改自有头文件的增量重编译；固件 Release 须检查最终 ELF 的快环链接约束。

测试文件按 `*_test.c`、`*_test.cpp` 命名；工具测试按语言使用 `*_test.py` 或 `*_test.ps1`。固件测试放在 `phasechord/tests/`，工作台测试放在 `desktop/tests/`，分别在对应 CMake 入口注册；跨项目工具的回归放在 `tools/tests/`。CI 要求测试通过，未设覆盖率门槛。改动时序或保护逻辑时，还须按[实板验证](docs/hardware-validation.md)测量，静态检查和主机测试不能证明实际执行时间或板卡验收通过。

## Agent 技能配置

- **Issue 追踪**：使用 `Dengdxx/PhaseChord` 的 GitHub Issues，通过 `gh` CLI 操作；不将外部 PR 纳入 triage 队列。详见 [issue-tracker.md](docs/agents/issue-tracker.md)。
- **Triage 标签**：沿用默认 5 个状态标签（`needs-triage`、`needs-info`、`ready-for-agent`、`ready-for-human`、`wontfix`）。详见 [triage-labels.md](docs/agents/triage-labels.md)。
- **领域文档**：单上下文布局，术语表 `GLOSSARY.md` 与架构决策记录 `docs/adr/` 放在仓库根目录，按需创建。详见 [domain.md](docs/agents/domain.md)。
