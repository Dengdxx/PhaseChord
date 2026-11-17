# KAMI_FOC：STM32G431CB 初始模板

面向原理图中的 **STM32G431CBU6（UFQFPN48）**，使用 STM32Cube G4 V1.6.3、CMake/Ninja 和 STArmClang。上电完成外设初始化后进入空循环，作为后续单轴控制代码的起点。

## 默认运行状态

- TIM1、TIM2 仅初始化，不启动计数器或 PWM。TIM1 的 MOE 未使能，六路 PWM 引脚配置下拉及低电平 idle 状态，自动重新使能输出关闭。
- ADC1/ADC2 已配置通道和触发关系，但尚未启动校准或转换；SPI/DMA、UART/DMA、FDCAN 尚未发起传输。
- 编码器片选 PC4 初始为高；WS2812 数据 PA4 初始为低；PB12 为按键输入。
- 不包含电机控制、自动对齐、参数存储或通信协议实现。COMP/DAC 的实际过流阈值及 break 输入尚待电机参数与保护方案确定。

## 时钟与外设

| 项目 | 配置 |
| --- | --- |
| HSE / SYSCLK | 25 MHz 晶振；PLL M=5、N=68、R=2，SYSCLK/HCLK=170 MHz |
| 电源 / 总线 | Range 1 Boost，Flash latency 4；APB1/APB2 均为 170 MHz |
| TIM1 | 中心对齐模式 1，PSC=0、ARR=4250，载波配置为 20 kHz；RCR=1；CH1–3 比较值 2125 |
| ADC 触发 | TIM1 CH4 PWM1，CCR4=3825，TRGO2=OC4REF；ADC1 注入上升沿触发，ADC2 跟随双注入同时模式 |
| ADC1 / ADC2 | 12 bit，异步时钟 SYSCLK/4=42.5 MHz，采样时间 12.5 cycles，序列完成语义；ADC1 regular PA2 为软件触发诊断通道 |
| TIM2 | 32-bit 向上计数，PSC=0、ARR=0xFFFFFFFF；供后续时间戳/截止检查使用 |
| SPI1 | Master、Mode 3、16 bit、MSB first、软件片选；时钟 /16=10.625 MHz；RX/TX DMA halfword、normal |
| USART1 / USART3 | 115200 baud、8N1；USART1 配置 RX/TX DMA byte、normal；USART3 为下载口附带串口 |
| FDCAN1 | HSE 25 MHz，classic CAN / normal，500 kbit/s；prescaler=1、Seg1=39、Seg2=10、SJW=10，采样点 80%；尚未设置上层过滤/通知或启动总线 |
| CORDIC | COSINE，6 cycles，scale 0，Q1.31，1 次写入/2 次读取；返回顺序为 **cos、sin** |

TIM1 的 MCU 死区编码初值为 34，在当前 tDTS 下约 200 ns；CCR4 也只是未上功率的初始采样位置。FD6288 的内部时延、实际门极死区和 INA240 建立时间需要实测，不能由这些初值认定已经满足闭环运行条件。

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

SPI1 RX/TX 使用 DMA1 Channel1/2，USART1 RX/TX 使用 DMA1 Channel4/5。NVIC 抢占优先级：TIM2/break 为 0，TIM1/ADC/SPI DMA 为 1，通信及 UART DMA 为 3，SysTick 为 15。启用 NVIC 不等于已经启动相应外设操作。

## 构建与调试

工具需在 `PATH` 中：CMake 3.22+、Ninja、STArmClang。已验证编译器为 21.1.1。

```powershell
cmake --preset Debug
cmake --build --preset Debug

cmake --preset Release
cmake --build --preset Release
```

产物为 `build/Debug/KAMI_FOC.elf`、`build/Release/KAMI_FOC.elf`，各构建目录同时包含 map 和 `compile_commands.json`。

调试使用 `.vscode/launch.json`、`openocd.cfg` 和 OpenOCD 的 `target/stm32g4x.cfg`。保留现有 CMSIS-DAP/SWD 选择；更换探针时调整接口配置。`ocd.ps1` 的 flash/erase 操作已切换到 G4 目标，本次未执行烧录、擦除或连接板卡。

## 内存布局

| 区域 | 地址与容量 |
| --- | --- |
| RAM | `0x20000000` 起 32 KiB，包含 CCM 别名；不另加 10 KiB CCM |
| 程序 Flash | `0x08000000` 起 124 KiB |
| 参数预留 | `0x0801F000` 起 4 KiB，即最后两个 2 KiB 页；当前没有保存实现 |

2026-11-18 构建时，链接器报告 Debug 使用 Flash 20728 B，Release 使用 18096 B；两者 RAM 区域使用 2848 B。RAM 数字包含链接脚本中的最小堆/栈预留，不代表实测运行栈水位。

## CubeMX 再生成

[KAMI_FOC.ioc](KAMI_FOC.ioc) 为配置入口，使用 CubeMX 6.18.1、STM32Cube G4 V1.6.3、CMake / Starm-Clang，并按外设分别生成文件。

CORDIC 功能配置放在 `Core/Src/cordic.c` 的 `USER CODE CORDIC_Init 2` 中；保留用户代码选项应保持开启。链接脚本 `STM32G431xx_FLASH.ld` 的末 4 KiB 参数预留属于本项目设置，修改芯片或生成选项后应核对布局。

Windows 下使用 CubeMX CLI 时，`project path` 使用反斜杠路径；本机验证发现正斜杠路径会导致 CMake 出现重复绝对源码路径。可通过 CubeMX 随带 JRE 执行 `java.exe -jar STM32CubeMX.exe -q <命令文件>`。生成器检查和构建工作目录均在 `build/`，不作为工程依赖。

已验证连续再生成时 IOC 与外设代码一致，CORDIC 用户代码及参数区预留也能保留。本机 CubeMX 6.18.1-RC2 导入时仍会打印 DMA/RIF 及部分 ADC/RCC 派生字段的 `OptionalMessage_ERROR`：DMA/RIF 提示在 ST 官方 G431 DMA 示例中同样复现，部分派生字段则由该生成器自行写回。已去除本项目额外的无效字段；这些工具导入提示与编译错误分开记录。

原 F407 的 Core、器件驱动、IOC、启动和链接文件已备份到忽略目录 `build/migration-f407/`。活动工程已换成 G431；旧研究内容继续保留在 [reference 索引](reference/README.md)。

已完成软件构建与静态配置核对；尚未进行实板时钟、波形、ADC、编码器或 CAN 通信验证。后续控制实现按 [G431 单轴移植方案](reference/stm32g431-single-axis-port-plan.md)推进。
