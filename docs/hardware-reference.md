# 板卡与固件参考

原理图可下载 [PDF](artifacts/schematics/schematics.pdf)，也可查看[三相半桥和电流采样](artifacts/schematics/schematics_1.png)及[电源、主控和接口](artifacts/schematics/schematics_2.png)的分图。

工作台硬件引导的原理图与 PCB 来源为[无刷板工程](../hardware/brushless.epro)中的 `Schematic1_1` 和 `Board1_1 / PCB1_1`。板图为二维工程重建，不是实板照片，尚未实板核对；使用位号和测点前须确认实物版本与引脚方向。[工程板图与焊盘映射](../desktop/README.md#查看硬件测试引导)

## 默认状态与保护

固件加载有效的 Flash 配置后进入 IDLE。两页均无有效记录时使用默认参数，电机及台架参数需实测后填写。TIM1 继续计数并触发 ADC 采样，`MOE=0`、`AOE=0`，六路互补 PWM 输出保持低电平。上电不执行对齐或运动。查询与启动命令见[固件操作](bringup.md)。

COMP1 与 DAC3_CH1 检查 A 相，COMP3 与 DAC1_CH1 检查 B 相。A/B 的零偏和过流阈值可用时，固件按模拟电压向上越限设置两个比较器，并将输出路由到 TIM1 break。增益为负时，这条硬件路径保护负电流一侧。软件检查 A/B 及重建 C 相的绝对电流，补充硬件的覆盖范围。

开桥要求板层运行、硬件 break 已配置且当前未触发、采样有效。TIM2 独立截止检查、硬件 break、软件过流、超速、采样失效、远程命令超时及控制错误均可触发锁存关桥。排除故障并清除锁存后，需要显式启动。

`bus_voltage_v` 是外部实测后写入的配置值。当前固件未采集实时母线电压和温度。台架需另行保障过压、回馈和温升边界，并测量实际关断时间。见[硬件验证](hardware-validation.md)。

## 时钟与外设

| 项目 | 配置 |
| --- | --- |
| HSE、SYSCLK | 25 MHz 晶振。PLL M=5、N=68、R=2，SYSCLK 和 HCLK 为 170 MHz。 |
| 电源、总线 | Range 1 Boost，Flash latency 4。APB1 和 APB2 均为 170 MHz。 |
| TIM1 | 中心对齐模式 1，默认 20 kHz，可配置 30 或 40 kHz。RCR=1，默认在下一峰值统一更新三相；同拍谷底为可选构建。 |
| ADC 触发 | TIM1 CH4 PWM1，默认 CCR4=3825，TRGO2=OC4REF。上升沿触发 ADC1 注入转换，ADC2 在双 ADC 注入同时模式下跟随。 |
| ADC1、ADC2 | 12 位，PLLP=340 MHz/8=42.5 MHz，异步分频 1，采样时间 12.5 个 ADC 时钟周期。 |
| TIM2 | 170 MHz、32 位自由计数。CC1 捕获采样时刻，CC2 维护 PWM 提交截止，CC3 用于峰值构建的开桥校验，CC4 由异步编码器独占，用于预取截止。 |
| SPI1 | 主机、Mode 3、16 位、MSB first、软件片选，时钟为 170 MHz/16=10.625 MHz，PC4 片选配置为高速 GPIO 档位（`GPIO_SPEED_FREQ_HIGH`）。预取使用两路半字 DMA，启动预热及校准由同步路径读写 SPI 寄存器。 |
| TIM3、DMA1 CH1、DMA2 CH1..CH5 | 异步构建专用。`TIM3` 单脉冲（170 MHz）按 `CCR1..CCR4` 与更新事件依次驱动 `DMA2 CH1..CH5` 自动拉低/拉高片选并写 `SPI1` 命令，`DMA1 CH1` 自动收取两帧，`DMA1 CH2` 禁用；常态仅在末帧片选拉高后由 `DMA2 CH5` 触发一次完成中断，重读间隔仍用 `TIM3` 更新中断。DMA 收发命令/片选及接收缓冲均驻留 22 KiB 普通 SRAM。ADC 在消费本拍帧并检查采样与开桥状态后启动下一拍预取，与后续控制计算重叠。 |
| USART1、USART3 | USART1 由控制台直接寄存器驱动，使用 921600 baud、8N1 并启用 8 字节硬件 FIFO，采用 DMA1 Channel 4 循环接收（512 B 缓冲、HT/TC/TE 中断与 UART 错误中断）与前台轮询 DMA1 Channel 5 发送（无发送中断）；USART3 保持 115200 baud 引到下载口。 |
| FDCAN1 | PLLQ 170 MHz，默认开启 CAN FD + BRS（`can_fd=1`，`FDCAN_FRAME_FD_BRS`，启用自动重传与硬件 TDC，PA11/PA12 HIGH 速度），并支持通过持久配置 `can_fd=0` 切换至经典 CAN 2.0（`FDCAN_FRAME_CLASSIC`，1 Mbit/s，关闭 TDC）。仲裁段 Prescaler=1、Seg1=135、Seg2=34、SJW=34（1 Mbit/s，采样点 80.0%）；FD 数据段 Prescaler=1、Seg1=25、Seg2=8、SJW=8（5 Mbit/s，采样点 76.47%，TDCO=25、TDCF=0）。配置 2 组标准滤波器：Filter 0 在 FD 下将 `0x200 + node` 与 `0x100 + node` 路由至 `RX_FIFO0`、经典 2.0 下仅路由 `0x200 + node`；Filter 1 将 `0x300 + node`（64B/8B ISO-TP）管理帧路由至 `RX_FIFO1`。[CAN 帧格式](protocol.md#can-协议) |
| CORDIC | COSINE，6 个计算周期，scale 0，Q1.31，一次写入并按 cos、sin 顺序读取两次。 |

## 采样与 PWM 时序

1. TIM1 的 OC4REF 上升沿经 TRGO2 触发 A/B 两相同步注入转换。同一边沿经 TRGO、ITR0/TRC 由 TIM2 CC1 捕获，捕获值作为样本时间戳。ADC 校准或恢复采集后丢弃首轮注入结果。见 [ES0431 Rev 10 §2.5.9 至 §2.5.11](https://www.st.com/resource/en/errata_sheet/es0431-stm32g431xx441xx-device-errata-stmicroelectronics.pdf)及 [RM0440 Rev 9 表 291](https://www.st.com/resource/en/reference_manual/dm00355726.pdf#page=1292)。
2. 关桥时，ADC1 在注入结束后另行安排 C 相常规转换，约 1 kHz，用于诊断和逐相校零。控制和软件过流检查用同步的 A/B 重建 C 相。
3. 正常采样从上一拍的预取中取得编码器反馈。SPI1 用两次独立的 16 位事务发送 `0x8300`、`0x8400`，分别控制 CS。ADC 在 FOC 前启动下一拍事务，由 `TIM3` 硬件比较与更新事件经 `DMA2 CH1..CH5` 自动完成片选建立、双字发送与帧间保持，仅在末帧片选拉高后由 `DMA2 CH5` 触发单次完成中断（偶校验无错时不产生中间 `TIM3`/`DMA` 中断）。完成中断在核对 SPI 空闲无错与 `DMA1 CH1` 两字收满后解码并发布帧；偶校验失败且预算允许时再用 `TIM3` 安排重读。编码器时间戳取第一帧 CS 实际下降沿，`angle_delay_us` 从该时刻向前补偿传感器延迟。[MT6816 Rev 2.1 §8.6](https://www.magntek.com.cn/upload/pdf/202312/MT6816_Rev.2.1_%E4%B8%AD%E6%96%87%E7%89%88.pdf)、[采集驱动](../phasechord/src/board/encoder_spi.c)
4. 采样完整后执行位置估计、采样与 PWM 生效两个时刻的 CORDIC 换算、控制运算和三相 CCR 预装载提交。开桥时先写入中性比较值，默认等待峰值锁存确认及后续中性拍，再在谷底置位 MOE。TIM2 CC2 的截止点按绝对周期递推，缺少完整样本或整个触发流中断时仍能关桥。

![同步采集、同拍谷底锁存的对照构建在采样后读取编码器并提交三相 CCR。pwm_tick 指向随后生效区间的中点](artifacts/sample-pwm-timing.drawio.svg)

[查看原图（SVG，可放大）](artifacts/sample-pwm-timing.drawio.svg)

谷底装载的竖线与下方新旧 CCR 条带边界对齐，表示比较值从该更新边沿起生效。

图中编码器读取的位置对应同步采集，横向箭头表示事件先后，下方条带表示实际生效的 TIM1 比较值。`current_tick` 为 ADC 触发的捕获值。异步模式预取下一拍的两字结果，让传输与控制计算重叠，并用下一采样沿作为预取截止。若 CC4 到点时仍未完成，保护中断先锁存 SPI 故障并关闭已使能或待使能的桥。SPI 或 DMA 错误可提前触发同一路径。异步预取遇到首个偶校验坏帧时丢弃并计数，原截止前预算允许则完整重读一次，仅发布重读后有效的新角度。重读传输超时归为 SPI 故障，重读仍坏、预算不足或校验有效的缺磁帧归为编码器故障。同步预热和校准路径保持首错失败。[异步预取时序图](architecture.md#编码器预取与后置外环)、[独立截止与重读实现](../phasechord/src/board/encoder_spi.c)

同拍谷底为 `current_tick + sample`，提交截止点为 `current_tick + sample − edge_guard`，PWM 生效区间中点为 `current_tick + sample + ARR`。其中 `sample` 是 CCR4，`ARR` 是半周期计数，时差单位为 170 MHz 的 TIM2 ticks。`edge_guard` 包含配置余量和同步容差。提交前同时检查 TIM2 截止与 TIM1 剩余下计数时间，为连续写入三相 CCR 保留固定预算。[时刻推导](../phasechord/src/board/pwm_timing.h)、[提交窗口检查](../phasechord/src/board/g431_io.c)

谷底公式适用可选的同拍谷底模式。默认的下一峰值锁存将锁存、PWM 截止和电压中点各延后一段 `ARR`。开桥先验证峰值中性锁存，再在后续谷底使能。峰值模式同样要保证编码器在下一采样沿前就绪。[快环提交余量](fast-loop-experiments.md)

实际 PWM 周期由整数 ARR 决定，控制器与 `status.pwm_hz`、`status.pwm_dt` 使用同一周期。位置/速度外环平均每 1 ms 运行一次，使用实际执行间隔。

ADC 中断处理、采样钩子、PWM 提交以及编码器单次完成中断（`DMA2_Channel5_IRQHandler` 与 `EncoderSpi_HandleChainIrq`）放在 `.ccmfunc`，启动时复制到原生 CCM SRAM（`0x10000000`）经 I-Bus 零等待取指，避免与 DMA 争抢总线；非运行态冷路径与异常恢复留在 Flash，Flash ECC 隔离读函数 `ReadWord` 保留在 `.data` SRAM。这样可消除快环与编码器完成中断取指时的 Flash 等待及总线竞争，并减小提交时刻的波动。

TIM2 截止、TIM1 启动更新和 break 的 NVIC 优先级为 0，异步构建中 `SPI1`、`DMA1 CH1`、`DMA2 CH1..CH5` 和 `TIM3` 为 1，可抢占优先级 2 的 ADC，`PendSV` 1 kHz 外环为 3，通信（UART/DMA/FDCAN）为 4，SysTick 为 15。同步构建中 ADC 为 1、`PendSV` 为 2、通信为 4。前台 `G431_AxisLock` 用 BASEPRI 同时屏蔽 ADC 与 `PendSV`（异步编码器仍可推进传输），`G431_CommLock` 仅屏蔽优先级 ≥ 4 的通信中断而不阻塞 `PendSV` 或 ADC；更新板层采集管线时用 `G431_ControlLock` 同时屏蔽 ADC 和编码器服务，优先级 0 的保护仍可抢占。ADC 统一发布电流和编码器状态，前台按对齐字复制，若采样序号变化就重读。故障、开桥、比较提交和预取传输状态使用短 PRIMASK 临界区保护。[板层实现](../phasechord/src/board/g431_io.c)、[临界区实现](../phasechord/src/board/critical.h)、[固件控制路径](architecture.md)

TIM1 的死区编码初值为 34，约 200 ns。软件检查采样窗口时计入触发延迟、采样孔径和死区，也为同步 SPI 事务及寄存器提交预留时间。`max_isr_cycles` 记录从进入板层 ADC 处理到快环钩子和本拍收尾完成的最大周期数。启动预取和抢占本拍 ADC 的 SPI、DMA、TIM3 服务均计入该值。编码器整包用时和距下一采样沿的余量须另行测量。确认闭环条件和 30/40 kHz 的余量时，用示波器核对完整延迟、FD6288 内部时延、实际门极死区及 INA240 建立时间。[编码器预算](fast-loop-experiments.md#编码器预取预算)、[实板验证](hardware-validation.md)

## 引脚对应

TIM1 CH1、CH2、CH3 分别对应逻辑 A、B、C，相应的原理图电机端子是 C、B、A。

![固件逻辑 A、B、C 分别经 FD6288 的第 3、2、1 桥臂对应原理图电机端子 C、B、A](artifacts/phase-mapping.drawio.svg)

[查看原图（SVG，可放大）](artifacts/phase-mapping.drawio.svg)

这是逻辑信号对应图，不表示 PCB 位置或实际接线。电流标定、相序检查和录波中的 A/B/C 均按固件逻辑相解释。编码器接口的原理图网名虽为 `SPI3_*`，实际使用 SPI1。[逻辑相定义](../phasechord/src/board/g431_io.h)、[半桥原理图](artifacts/schematics/schematics_1.png)

| 功能 | 引脚与复用 |
| --- | --- |
| 逻辑 A PWM | PA8（AF6）接 HIN3，PB13（AF6）接 LIN3。 |
| 逻辑 B PWM | PA9（AF6）接 HIN2，PB14（AF6）接 LIN2。 |
| 逻辑 C PWM | PA10（AF6）接 HIN1，PB15（AF4）接 LIN1。 |
| 逻辑 A 电流 | PA1，ADC1 IN2，注入 rank 1。 |
| 逻辑 B 电流 | PA0，ADC2 IN1，注入 rank 1。 |
| 逻辑 C 电流诊断 | PA2，ADC1 IN3，常规 rank 1。 |
| 编码器 | PA5、PA6、PA7 复用 SPI1（AF5），PC4 为软件片选，空闲为高。原理图网名为 `SPI3_*`。 |
| USB 转串口 | PB6/PB7，USART1 TX/RX（AF7），经 CH343P 接 USB。 |
| 下载口串口 | PB10/PB11，USART3 TX/RX（AF7）。 |
| CAN | PA11/PA12，FDCAN1 RX/TX（AF9）。 |
| 按键、灯 | PB12 接外部上拉的按键输入，PA4 接 WS2812 数据线，初始为低。 |
| 预留模拟输入 | PA3 为模拟模式，原理图网名 `ADC_IBUS`，前端有待实板确认。 |
| 调试 | PA13 SWDIO、PA14 SWCLK。 |

## 内存布局

| 区域 | 地址与容量 |
| --- | --- |
| SRAM（DMA 可达） | 从 `0x20000000` 起 22 KiB（`.data`/`.RamFunc`/`.bss`/`.noinit` 与运行堆/栈，全部位于 DMA 可达区；`.noinit` 用于保存跨非断电复位的异常现场）。 |
| 原生 CCM SRAM | 从 `0x10000000` 起 10 KiB（`.ccmfunc` 快环代码，零等待取指，DMA 不可达）。 |
| 应用 Flash | 从 `0x08000000` 起 124 KiB。 |
| 配置页 | 第 62 页 `0x0801F000`、第 63 页 `0x0801F800`，各 2 KiB。见[配置记录格式](config-format.md#flash-记录布局)。 |

命令处理和 Flash 双页编解码的静态调用栈超过 4 KiB，链接脚本为运行和中断在 22 KiB DMA-SRAM 顶部预留 6 KiB 栈（`_estack = 0x20005800`）。快环和校准使用静态内存，串口与 CAN ISO-TP 管理通道在前台轮询下共用同一块 `1536` 字节静态 JSON 应答缓存（`ReplyBuffer`）。精简遥测使用独立的静态发送缓冲，前台按需组帧，固件没有录波缓存。链接器报告的 RAM 用量包含最小堆和栈预留，运行时栈水位与启动 CCM 复制仍需实板测量。见[链接脚本](../phasechord/STM32G431xx_FLASH.ld)、[串口发送缓冲](../phasechord/src/communication/console.c)。

STArmClang 与 ATfE 共用 [Reset_Handler](../phasechord/startup_stm32g431xx.s)：初始化系统，复制 `.data`、`.RamFunc` 和 `.tdata` 至普通 SRAM，复制 `.ccmfunc` 至原生 CCM SRAM 并执行 `DSB`/`ISB`，清零 `.tbss` 与 `.bss`（`.noinit (NOLOAD)` 位于 `.bss` 之后、`._user_heap_stack` 之前，不在清零范围内），以 `_set_tls(__tls_base)` 设置 Picolibc 的单线程 TLS，再调用 `__libc_init_array` 和 `main`。`errno` 依赖 TLS，不能仅调用构造函数初始化并假定运行库已建立线程指针。两套工具链均用 `-nostartfiles`，不再加入默认启动对象。

向量表将 `NMI`、`HardFault`、`MemManage`、`BusFault` 与 `UsageFault` 指向 `CrashTrampoline_*`，绕过 `Core/Src/stm32g4xx_it.c` 中保留的旧默认 handler。四个 Fault 入口无栈直清 `TIM1->BDTR` 的 `MOE|AOE`，校验/修复 `MSP` 至 `[_sstack+512, _estack]` 后调用 `CrashRecord_OnCpuFault` 写入 128 B 异常记录（魔数最后写入防撕裂）并停机不复位；`CrashTrampoline_Nmi` 会先 `push {r4, lr}`（占用 8 B `MSP`）调用 `ConfigFlash_HandleNmi`，可恢复的配置页 ECCD NMI（无 `CSSF`）正常返回，其余返回 0 时才转入 `CrashTrampoline_Common`（若 NMI 发生时 `MSP` 已损坏，这 8 B 压栈早于 `MSP` 修复）。`main.c` 在 `HAL_Init()` 后调用 `CrashRecord_TargetBootInit()` 读取并清零 `RCC->CSR`、使能 `MemManage`/`BusFault`/`UsageFault` 异常；`Error_Handler()` 经 `CrashRecord_DisableTim1Raw()` 与 `G431_IO_DisableOutputs()` 关桥后写入 `CRASH_KIND_ERROR_HANDLER` 记录。[启动入口](../phasechord/startup_stm32g431xx.s)、[目标端钩子](../phasechord/src/board/crash_record_g431.c)

链接脚本同时保留传统的初始化数组边界和新版 Picolibc 使用的 `__bothinit_array_start/end`，后者覆盖连续的 `.preinit_array` 与 `.init_array`。这些区段仍位于 FLASH；不使用上游 LLD 不接受的 `READONLY` 扩展。[共用工具链设置](../phasechord/cmake/toolchains/llvm-arm.cmake)

## CubeMX 再生成

用 CubeMX 6.18.1 打开工程文件，选用 STM32Cube G4 V1.6.3、CMake 和 Starm-Clang。工程为每个外设单独生成文件。见 [phasechord.ioc](../phasechord/phasechord.ioc)。

1. 保持 **Keep User Code** 开启。外设启动与中断入口位于 `USER CODE` 区。CORDIC 功能配置在 `cordic.c` 的 `CORDIC_Init 2` 用户代码区。
2. 若通过 Windows 命令行生成，可用 CubeMX 自带的 JRE 执行 `java.exe -jar STM32CubeMX.exe -q <命令文件>`。`project path` 使用反斜杠，以免生成的 CMake 文件重复包含绝对源码路径。
3. 再生成后核对 PLLP 和 ADC 分频、中断优先级、用户代码及 6 KiB 栈。确认预设仍引用 `cmake/toolchains/` 中的自维护入口，不改为生成的工具链文件。
4. 核对启动代码在构造函数之前设置 TLS、异常向量仍指向 `CrashTrampoline_*`、`main.c` 保留 `CrashRecord_TargetBootInit()` 与 `Error_Handler()` 钩子，以及链接脚本保留 `.noinit (NOLOAD)`、两种初始化数组边界且未加回 `READONLY`。确认配置记录仍占用 Flash 末尾 4 KiB，再分别构建两套工具链的固件。见[构建与调试](build.md)。

CubeMX 6.18.1-RC2 导入时曾针对 DMA/RIF 和部分 ADC/RCC 派生字段输出 `OptionalMessage_ERROR`，部分 ADC/RCC 派生字段会由生成器写回。遇到该消息时，用上述检查核对再生成后的配置。
