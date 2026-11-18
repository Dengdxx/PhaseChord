# PhaseChord · STM32G431CB 单轴伺服

<!-- 中文名：相弦。 -->

面向原理图中的 **STM32G431CBU6（UFQFPN48）**，使用 STM32Cube G4 V1.6.3、CMake/Ninja 和 STArmClang。以 moteus 为主参考，吸收 ODrive 的双时刻预测与校准方法，提供单轴电流/位置控制、非阻塞校准、Flash 参数和 UART/CAN 接口。

**软件已覆盖 P0–P6，实板验收均待执行。** 从 [分阶段实机测试套件](docs/hardware-tests/README.md) 开始；测试工具保留示波器、实际断电和独立角度基准的人工记录，不把主机仿真结果当成实物验收。

开发调试从[换机到第一次阶跃](docs/developer-workflow.md)开始。无需连板即可打开 [Qt 6.12 LTS 工作台](desktop/README.md)查看设备模拟场景和电机模型波形。波形页可叠加两轮同动作录波，以双游标测量时间和幅值差；命令行也可离线预览一次试验。连接真机时，工作台和命令行读取同一固件的就绪判定。

## 仓库结构

- [phasechord/](phasechord/)：STM32G431 固件、CubeMX 工程、主机测试和烧录脚本。
- [desktop/](desktop/)：PhaseChord 上位机的 GUI、CLI 与测试。
- [host/](host/)：台架配置示例与中文诊断提示。
- [docs/](docs/)：接线、标定、调试与验收手册。

板卡原理图：[PDF 原件](docs/schematics/SCH_Schematic1_1_2026-11-15.pdf) · [第 1 页：三相半桥驱动与电流采样](docs/schematics/phasechord-2026-11-15-1.png) · [第 2 页：电源、主控与接口](docs/schematics/phasechord-2026-11-15-2.png)。两张 PNG 均按 600 dpi 整页导出。

## 默认运行状态

- 上电加载有效配置并进入 IDLE，TIM1 计数与采样保持运行，MOE=0、AOE=0、六路互补输出保持 low idle；不自动转动或校准。无有效配置时使用未填写电机参数的默认值。
- ADC1/ADC2 同步注入采 A/B，C 相独立低频诊断；SPI1 每轮读取 MT6816。电流零偏需显式 `zero` 命令，不在上电时假设电流为零。
- USART1 接收中断缓冲、前台解析、DMA 回复，一行命令对应一行 JSON。FDCAN 启动 500 kbit/s 经典 CAN，节点 ID 默认 1；命令经轴状态机统一处理。
- 编码器片选 PC4 初始为高；WS2812 数据 PA4 初始为低；PB12 为按键输入。
- 显式启动后接入电流环和 1 kHz 位置/速度外环。TIM2 独立截止检查、COMP→TIM1 break、软件电流/速度检查和远程命令超时均走锁存关桥路径，清故障不会重新使能。
- R/L、方向/换相、编码器周期误差和齿槽标定按采样周期推进；结果先在 RAM 生效，`save` 在停机后保存两页配置。`stop` 降低目标电流再停机；`estop`、故障及取消电压校准立即关闭输出。

位置/速度模式可选限速、限加速度轨迹、持续跟随误差停机、机械参考与方向性软限位；电流模式可选 Iq 指令斜坡。电阻压降、dq 解耦、反电势、惯量与双向摩擦前馈均可独立整定。相电流线性窗可用实测 ADC 码设定，相电阻标定可选择两档目标电流并检查正交响应。默认参数保留已有运行方式；v1 校准参数和补偿表可直接加载。[操作与限位](docs/bringup.md) · [参数和单位](docs/config-format.md)

命令和运行边界见 [固件操作说明](docs/bringup.md)，参数见 [配置格式](docs/config-format.md)，标定方法见 [校准说明](docs/calibration.md)。母线电压目前由台架实测后配置；PA3 没有已确认前端，温度和回馈处理仍属于硬件验收范围。

## 时钟与外设

| 项目 | 配置 |
| --- | --- |
| HSE / SYSCLK | 25 MHz 晶振；PLL M=5、N=68、R=2，SYSCLK/HCLK=170 MHz |
| 电源 / 总线 | Range 1 Boost，Flash latency 4；APB1/APB2 均为 170 MHz |
| TIM1 | 中心对齐模式 1，默认 20 kHz；可选 30/40 kHz，按 ARR 返回实际频率；RCR=1，谷底统一更新三相 |
| ADC 触发 | TIM1 CH4 PWM1，CCR4=3825，TRGO2=OC4REF；ADC1 注入上升沿触发，ADC2 跟随双注入同时模式 |
| ADC1 / ADC2 | 12 bit，PLLP=340 MHz/8=42.5 MHz，ADC 异步分频 1；采样 12.5 cycles；ADC1 regular PA2 为独立诊断通道 |
| TIM2 | 170 MHz、32-bit 自由计数；CC1 捕获实际采样事件，CC2 独立维护 PWM 提交截止点 |
| SPI1 | Master、Mode 3、16 bit、MSB first、软件片选；时钟 /16=10.625 MHz；RX/TX DMA halfword、normal |
| USART1 / USART3 | 115200 baud、8N1；USART1 配置 RX/TX DMA byte、normal；USART3 为下载口附带串口 |
| FDCAN1 | HSE 25 MHz，classic CAN / normal，500 kbit/s；prescaler=1、Seg1=39、Seg2=10、SJW=10，采样点 80%；标准 ID 过滤及前台有界收发 |
| CORDIC | COSINE，6 cycles，scale 0，Q1.31，1 次写入/2 次读取；返回顺序为 **cos、sin** |

TIM1 的 MCU 死区编码初值为 34，在当前 tDTS 下约 200 ns；CCR4 也只是未上功率的初始采样位置。FD6288 的内部时延、实际门极死区和 INA240 建立时间需要实测，不能由这些初值认定已经满足闭环运行条件。

ADC 异步分频保持 1，以采用 [ES0431 Rev 10 §2.5.11](https://www.st.com/resource/en/errata_sheet/es0431-stm32g431xx441xx-device-errata-stmicroelectronics.pdf) 的双 ADC 并行转换规避配置。软件窗口检查包含触发延迟、采样孔径、死区、SPI 事务及寄存器提交余量，完整快环最坏耗时仍需实测。

## 引脚对应

逻辑 A/B/C 按 TIM1 CH1/2/3 定义；与原理图电机端的物理 C/B/A 顺序对应。

| 功能 | 引脚 / 复用 |
| --- | --- |
| 逻辑 A PWM | PA8 / AF6 → HIN3；PB13 / AF6 → LIN3 |
| 逻辑 B PWM | PA9 / AF6 → HIN2；PB14 / AF6 → LIN2 |
| 逻辑 C PWM | PA10 / AF6 → HIN1；**PB15 / AF4** → LIN1 |
| 逻辑 A 电流 | PA1，ADC1 IN2，injected rank1 |
| 逻辑 B 电流 | PA0，ADC2 IN1，injected rank1 |
| 逻辑 C 电流诊断 | PA2，ADC1 IN3，regular rank1 |
| 编码器 | PA5/PA6/PA7，SPI1 AF5；PC4 GPIO CS。原理图的 `SPI3_*` 网名在本 MCU 上应使用 SPI1 |
| USB 转串口 | PB6/PB7，USART1 TX/RX，AF7，经 CH343P 接 USB |
| 下载口串口 | PB10/PB11，USART3 TX/RX，AF7 |
| CAN | PA11/PA12，FDCAN1 RX/TX，AF9 |
| 按键 / 灯 | PB12 输入（外部上拉）；PA4 WS2812 数据输出低 |
| 预留模拟输入 | PA3 仅设模拟模式；原图 `ADC_IBUS` 未见前端，因此未将其当作有效测量通道 |
| 调试 | PA13 SWDIO、PA14 SWCLK |

SPI1 保留 DMA1 Channel1/2 初始化，快环实际使用带 TIM2 超时的两次短事务。USART1 使用接收中断和 Channel5 发送 DMA。NVIC 优先级：TIM2 截止、TIM1 启动更新及 break 为 0，ADC/SPI 为 1，通信为 3，SysTick 为 15。前台诊断用 BASEPRI 屏蔽控制数据更新，允许优先级 0 抢占；三相寄存器提交仅使用短 PRIMASK 区间。

## 构建与调试

工具需在 `PATH` 中：CMake 3.22+、Ninja、STArmClang。已验证编译器为 21.1.1。

```powershell
Push-Location phasechord
cmake --preset Debug
cmake --build --preset Debug

cmake --preset Release
cmake --build --preset Release
Pop-Location
```

产物为 `phasechord/build/Debug/phasechord.elf`、`phasechord/build/Release/phasechord.elf`，各构建目录同时包含 map 和 `compile_commands.json`。

```powershell
cmake -S phasechord/tests -B phasechord/build/host-tests -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Debug
cmake --build phasechord/build/host-tests
ctest --test-dir phasechord/build/host-tests --output-on-failure

# 将按 desktop/README.md 构建并部署的工作台目录加入 PATH 后执行。
phasechord.exe --cli list
phasechord.exe --cli run P0 --dry-run
```

固件主机工程的 15 组 CTest 覆盖控制、采样、通信与配置传输。上位机工程另有 11 组 CTest，覆盖诊断、台架流程、录波与离线机械辨识。主机上的永磁同步电机模型可用实际控制器输出的 PWM 模拟电流和编码器反馈，验证电流阶跃与低速换向。源码与运行验证的对应关系见 [软件验证记录](docs/software-validation.md)。

调试使用 `.vscode/launch.json`、`phasechord/openocd.cfg` 和 OpenOCD 的 `target/stm32g4x.cfg`。保留现有 CMSIS-DAP/SWD 选择；更换探针时调整接口配置。`phasechord/ocd.ps1` 的 flash/erase 操作已切换到 G4 目标，本次未执行烧录、擦除或连接板卡。

### 在同一窗口使用 clangd

在 VS Code 中启用 clangd 扩展，打开仓库根目录。首次使用时，按上面的命令配置固件 Debug 和固件主机测试，并按[上位机构建说明](desktop/README.md)配置桌面工程。使用 Ninja 生成器，三个构建目录分别为 `phasechord/build/Debug`、`phasechord/build/host-tests` 和 `build/desktop`。

各源码目录的 `.clangd` 会读取对应的 `compile_commands.json`。同时打开固件与上位机源码时，clangd 分别使用 Cortex-M4 和 Qt/Qwt 的编译参数。迁移仓库或更换工具链后，重新生成这些本地编译数据库；若窗口仍沿用旧配置，运行命令面板中的 `clangd: Restart language server`。

## 内存布局

| 区域 | 地址与容量 |
| --- | --- |
| RAM | `0x20000000` 起 32 KiB，包含 CCM 别名；不另加 10 KiB CCM |
| 程序 Flash | `0x08000000` 起 124 KiB |
| 配置页 | `0x0801F000`、`0x0801F800` 各 2 KiB；保存完整参数与两张校正表，最后写提交标记 |

栈预留为 6 KiB：命令处理与 Flash 双页编解码的静态调用栈合计已超过 4 KiB，另保留中断余量。快环及校准不分配堆；64 点波形缓冲静态分配。链接器 RAM 数字包含最小堆/栈预留，不代表实测运行栈水位。

当前完整固件：Debug Flash 99716 B / RAM 20824 B；Release Flash 84876 B / RAM 20936 B。程序位于 124 KiB 应用区内，配置页由运行时写入，ELF 不预填配置记录。

## CubeMX 再生成

[phasechord.ioc](phasechord/phasechord.ioc) 为配置入口，使用 CubeMX 6.18.1、STM32Cube G4 V1.6.3、CMake / Starm-Clang，并按外设分别生成文件。

CORDIC 功能配置放在 `phasechord/Core/Src/cordic.c` 的 `USER CODE CORDIC_Init 2` 中；保留用户代码选项应保持开启。链接脚本 `phasechord/STM32G431xx_FLASH.ld` 的末 4 KiB 参数预留属于本项目设置，修改芯片或生成选项后应核对布局。

运行时 PWM、采样、TIM2 截止及 COMP/DAC 由 `phasechord/board/g431_io.c` 管理；入口及中断 hook 位于 `USER CODE` 区。IOC 与生成源同步记录 PLLP/ADC 时钟及优先级，栈均设置为 6 KiB。

Windows 下使用 CubeMX CLI 时，`project path` 使用反斜杠路径；本机验证发现正斜杠路径会导致 CMake 出现重复绝对源码路径。可通过 CubeMX 随带 JRE 执行 `java.exe -jar STM32CubeMX.exe -q <命令文件>`。生成器检查和构建工作目录均在 `build/`，不作为工程依赖。

初始模板阶段已验证连续再生成时 IOC 与外设代码一致，CORDIC 用户代码及参数区预留也能保留。本机 CubeMX 6.18.1-RC2 导入时仍会打印 DMA/RIF 及部分 ADC/RCC 派生字段的 `OptionalMessage_ERROR`：DMA/RIF 提示在 ST 官方 G431 DMA 示例中同样复现，部分派生字段则由该生成器自行写回。已去除本项目额外的无效字段；这些工具导入提示与编译错误分开记录。

原 F407 的 Core、器件驱动、IOC、启动和链接文件已备份到忽略目录 `build/migration-f407/`。活动工程已换成 G431；旧研究资料保存在本地的 `reference/` 目录。

实物到手后按 [P0–P6 测试套件](docs/hardware-tests/README.md) 逐阶段测量和改进。`reference/`、`tmp/` 是本地研究/临时目录，不作为构建依赖或提交内容。
