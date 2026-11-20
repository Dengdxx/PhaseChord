# PhaseChord · STM32G431CB 单轴伺服

<!-- 中文名：相弦。 -->

PhaseChord 用 STM32G431CBU6（UFQFPN48）控制单轴电机，配有 Qt 上位机。固件支持电流和位置控制、非阻塞校准和 Flash 参数存储，可通过 UART 或 CAN 通信。控制实现主要参考 moteus，双时刻预测和校准方法参考 ODrive。

软件已覆盖 P0–P6，各阶段的实板测试均待执行。主机仿真用于验证软件。上板验收时，示波器测量、实际断电测试和独立角度基准的核对结果需手工记录。步骤见[分阶段实机测试套件](docs/hardware-tests/README.md)。

换电机、做首次电流阶跃的步骤见[开发调试指南](docs/developer-workflow.md)。离线时，可在 [Qt 6.12 LTS 工作台](desktop/README.md)查看设备模拟场景和电机模型波形，或用命令行预演试验。波形页可叠加同一动作的两次录波，用双游标测量时间差和幅值差。连板后，工作台和命令行都读取固件给出的动作就绪状态。

## 仓库结构

- [phasechord/](phasechord/) 存放 STM32G431 固件、CubeMX 工程、主机测试和烧录脚本。
- [desktop/](desktop/) 存放上位机 GUI、CLI 和测试。
- [host/](host/) 存放台架配置示例和中文诊断提示。
- [docs/](docs/) 存放接线、标定、调试和验收手册。

板卡原理图可下载 [PDF 原件](docs/schematics/SCH_Schematic1_1_2026-11-15.pdf)，也可按页查看 600 dpi 整页 PNG。

- 三相半桥驱动和电流采样见[第 1 页](docs/schematics/phasechord-2026-11-15-1.png)。
- 电源、主控和接口见[第 2 页](docs/schematics/phasechord-2026-11-15-2.png)。

## 构建与调试

构建固件需要 CMake 3.22+、Ninja 和 STArmClang，三者都要在 `PATH` 中。以下命令从仓库根目录运行，Debug 和 Release 均已用 STArmClang 21.1.1 验证。

```powershell
Push-Location phasechord
cmake --preset Debug
cmake --build --preset Debug

cmake --preset Release
cmake --build --preset Release
Pop-Location
```

Debug 和 Release 分别生成 `phasechord/build/Debug/phasechord.elf` 和 `phasechord/build/Release/phasechord.elf`。两个构建目录都有 map 文件和 `compile_commands.json`。Release 使用 Full LTO，C/C++ 默认用 `-Oz`，轴控制、位置估计和伺服三个快环源文件用 `-O2`。逐源文件的 `.su` 栈用量报告可在 Debug 构建中查看。

在仓库根目录运行以下命令，可构建并运行固件主机测试，也可离线预演 P0。

```powershell
cmake -S phasechord/tests -B phasechord/build/host-tests -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Debug
cmake --build phasechord/build/host-tests
ctest --test-dir phasechord/build/host-tests --output-on-failure

# 将按 desktop/README.md 构建并部署的工作台目录加入 PATH 后执行。
phasechord.exe --cli list
phasechord.exe --cli run P0 --dry-run
```

固件主机工程有 15 组 CTest，覆盖控制、采样、通信和配置传输。主机上的永磁同步电机模型用实际控制器输出的 PWM 模拟电流和编码器反馈，用于验证电流阶跃和低速换向。上位机另有 11 组 CTest，覆盖诊断、台架流程、录波和离线机械辨识。各项检查对应的源码和运行结果见[软件验证记录](docs/software-validation.md)。

在 VS Code 的运行和调试面板选择 `STM32G431CB Debug (OpenOCD)`，按 F5。启动任务会先用 Debug preset 配置并构建固件，再加载 `phasechord/build/Debug/phasechord.elf`。调试和 `phasechord/ocd.ps1` 共用 `phasechord/openocd.cfg`，默认使用 CMSIS-DAP/SWD，换探针时需调整接口配置。连接板卡、烧录和擦除仍待实测。

### 在同一窗口使用 clangd

在 VS Code 中启用 clangd 扩展，从仓库根目录打开窗口。首次使用时，按上文配置固件 Debug 和固件主机测试，再按[上位机构建说明](desktop/README.md)配置桌面工程。三个工程都用 Ninja，构建目录分别为 `phasechord/build/Debug`、`phasechord/build/host-tests` 和 `build/desktop`。

各源码目录的 `.clangd` 会读取对应的 `compile_commands.json`，让同一窗口里的固件和上位机分别使用 Cortex-M4 和 Qt/Qwt 的编译参数。移动仓库或更换工具链后，重新生成编译数据库。如果窗口仍在用旧配置，在命令面板运行 `clangd: Restart language server`。

## 默认运行状态

上电后，固件加载有效配置并进入 IDLE。找不到有效配置时，固件使用默认配置，其中电机参数留空。TIM1 继续计数并触发 ADC 采样，MOE=0、AOE=0，六路互补输出保持 low idle。编码器片选 PC4 初始为高，WS2812 数据线 PA4 初始为低，PB12 为按键输入。

ADC1 和 ADC2 同步注入采样 A、B 两相电流，C 相另作低频诊断。SPI1 每轮读取 MT6816。电流零偏需在确认实际零电流后用 `zero` 校准。

USART1 在接收中断中缓冲数据，前台解析命令，再用 DMA 回复，每行命令对应一行 JSON。FDCAN 上电启动 500 kbit/s 经典 CAN，默认节点 ID 为 1。两种接口的命令都交给轴状态机处理。

### 启动与停机

转动和校准都需要显式启动。启动运行后，固件接入电流环和 1 kHz 位置/速度外环。TIM2 独立截止检查、COMP→TIM1 break、软件电流和速度检查、远程命令超时均可触发锁存关桥。清除故障后还需重新使能。`stop` 先降低目标电流再停机。`estop`、故障和取消电压校准都会立即关闭输出。

### 校准与控制参数

R/L、方向与换相、编码器周期误差和齿槽标定都按采样周期推进。结果先在 RAM 生效，停机后用 `save` 保存，固件交替写入两页 Flash 配置。v1 校准参数和补偿表可以直接加载。相电流线性窗可用实测 ADC 码设定，测相电阻时可选用两档目标电流并检查正交响应。标定步骤见[校准说明](docs/calibration.md)。

位置和速度模式可设置速度上限、加速度受限的轨迹、持续跟随误差停机条件、机械参考和方向性软限位。电流模式可设置 Iq 指令斜坡。电阻压降、dq 解耦、反电势、惯量和双向摩擦前馈可分别整定，默认参数保留原有运行方式。命令和运行边界见[固件操作说明](docs/bringup.md)，参数和单位见[配置格式](docs/config-format.md)。

母线电压目前由台架实测后写入配置。温度和回馈处理仍需实板验收。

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

TIM1 的 MCU 死区编码初值为 34，在当前 tDTS 下约为 200 ns。表中的 CCR4 是功率级上电前的初始采样位置。确认闭环运行条件前，需要实测 FD6288 的内部时延、实际门极死区和 INA240 的建立时间。

ADC 异步分频保持为 1，按勘误表规避双 ADC 并行转换的问题。[ES0431 Rev 10 §2.5.11](https://www.st.com/resource/en/errata_sheet/es0431-stm32g431xx441xx-device-errata-stmicroelectronics.pdf)

软件检查采样窗口时会计入触发延迟、采样孔径、死区、SPI 事务和寄存器提交余量。完整快环的最坏耗时仍需实测。

## 引脚对应

TIM1 CH1、CH2、CH3 分别对应逻辑 A、B、C，相应的原理图电机端子是 C、B、A。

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
| 预留模拟输入 | PA3 仅配置为模拟模式，预留作测量输入。原理图中 `ADC_IBUS` 的前端有待确认 |
| 调试 | PA13 SWDIO、PA14 SWCLK |

SPI1 保留 DMA1 Channel1/2 的初始化。快环通过两次短事务读取编码器，固件按 TIM2 计数判断每次事务是否超时。USART1 用中断接收，用 Channel5 的 DMA 发送。

TIM2 截止、TIM1 启动更新和 break 的 NVIC 优先级为 0，ADC/SPI 为 1，通信为 3，SysTick 为 15。前台诊断用 BASEPRI 屏蔽控制数据更新，优先级 0 的中断仍可抢占。提交三相寄存器时，固件只在短时间内设置 PRIMASK。

## 内存布局

| 区域 | 地址与容量 |
| --- | --- |
| RAM | `0x20000000` 起 32 KiB，其中 10 KiB 对应 CCM 别名 |
| 程序 Flash | `0x08000000` 起 124 KiB |
| 配置页 | `0x0801F000`、`0x0801F800` 各 2 KiB；保存完整参数与两张校正表，最后写提交标记 |

命令处理和 Flash 双页编解码的静态调用栈合计超过 4 KiB，计入中断余量后预留 6 KiB 栈空间。快环和校准无需分配堆内存，64 点波形使用静态缓冲区。链接器报告的 RAM 用量含最小堆和栈预留，运行时栈水位需另测。

软件验证时，Debug 构建使用 99716 B Flash 和 20824 B RAM，Release 构建使用 84876 B Flash 和 20936 B RAM。ELF 中的程序位于 124 KiB 应用区，配置记录由固件在运行时写入预留页。

## CubeMX 再生成

用 CubeMX 6.18.1 打开 [phasechord.ioc](phasechord/phasechord.ioc)。工程使用 STM32Cube G4 V1.6.3，生成选项为 CMake / Starm-Clang，每个外设单独生成文件。

再生成时保持「保留用户代码」选项开启。CORDIC 的功能配置位于 `phasechord/Core/Src/cordic.c` 的 `USER CODE CORDIC_Init 2` 区。链接脚本 `phasechord/STM32G431xx_FLASH.ld` 将 Flash 末尾 4 KiB 留给参数，更换芯片或修改生成选项后需核对这段布局。

固件运行时由 `phasechord/board/g431_io.c` 管理 PWM、采样、TIM2 截止和 COMP/DAC，调用入口和中断 hook 位于 `USER CODE` 区。IOC 与生成代码中的 PLLP/ADC 时钟和中断优先级一致，栈都设为 6 KiB。

Windows 下可用 CubeMX 自带的 JRE 执行 `java.exe -jar STM32CubeMX.exe -q <命令文件>`。`project path` 使用反斜杠，使用正斜杠时，生成的 CMake 文件会出现重复的绝对源码路径。生成器检查和构建都使用 `build/` 下的本地工作目录。

初始模板连续再生成时，IOC 与外设代码保持一致，CORDIC 用户代码和参数区预留都能保留。工程已清理多余的无效字段。CubeMX 6.18.1-RC2 导入时仍会针对 DMA/RIF 和部分 ADC/RCC 派生字段输出 `OptionalMessage_ERROR`。ST 官方的 G431 DMA 示例也会出现 DMA/RIF 提示，部分 ADC/RCC 派生字段会由生成器自行写回。是否编译通过以构建结果为准。

原 F407 的 Core、器件驱动、IOC、启动和链接文件备份在 Git 忽略的 `build/migration-f407/`。本地的 `reference/` 存放旧研究资料，`tmp/` 用于暂存。两者都在 Git 忽略列表中，构建时可以省略。
