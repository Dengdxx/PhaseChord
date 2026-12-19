# HAL 与 LL 使用评估

项目已经使用 LL，但主要采用“HAL 初始化和低频服务、快环直接访问寄存器”的组合。建议保留这个边界，按测得的热点局部调整；目前没有证据支持全面替换 HAL 能显著改善快环。最值得先评估的是 USART1 的逐字节 RX，而 ADC、PWM、编码器 SPI、CORDIC 的主要运行路径已经绕过 HAL。[ADC/PWM](../phasechord/src/board/g431_io.c#L156)、[SPI](../phasechord/src/board/encoder_spi.c#L329)、[CORDIC](../phasechord/src/motor/axis.cpp#L45)、[UART](../phasechord/src/communication/console.c#L32)

> [!NOTE]
> 本文保留 2026-12-13 的 HAL/LL 评估快照。此后 [`console.c`](../phasechord/src/communication/console.c) 已将 USART1 重构为直接寄存器驱动（921600 baud、8 字节硬件 FIFO、`DMA1_Channel4` 512 字节循环 RX 与无中断轮询 `DMA1_Channel5` TX）；`Core/Src/usart.c` 中的 `115200`/`DMA_NORMAL` 仅是接管前的 CubeMX 初始生成值。下文与 USART1 相关的旧评估文字仅反映重构前基线。

核查日期：2026-12-13。驱动范围为仓库中的 STM32G4 HAL v1.2.7，以及 ST 官方同版本源码；版本由 [HAL 版本常量](../phasechord/Drivers/STM32G4xx_HAL_Driver/Src/stm32g4xx_hal.c#L53)确认。

## 当前用了哪些 LL

- **自有代码直接调用 LL**：`StartPhaseC()` 调用 `LL_ADC_REG_StartConversion(ADC1)`，启动 C 相常规采样。它是 LL header 中的 `__STATIC_INLINE` API，直接操作 ADC 寄存器，不要求 `USE_FULL_LL_DRIVER`。[调用](../phasechord/src/board/g431_io.c#L805)、[官方实现和 ADC 状态前提](../phasechord/Drivers/STM32G4xx_HAL_Driver/Inc/stm32g4xx_ll_adc.h#L7799)
- **HAL 内部使用 LL**：`stm32g4xx_hal_adc.h` 包含 LL ADC header；`HAL_ADC_Start()` 在处理 HAL 状态后也调用 `LL_ADC_REG_StartConversion()`。因此在 HAL 文件中搜到 LL，不代表自有代码已迁移为 LL。[包含关系](../phasechord/Drivers/STM32G4xx_HAL_Driver/Inc/stm32g4xx_hal_adc.h#L31)、[HAL 启动流程](../phasechord/Drivers/STM32G4xx_HAL_Driver/Src/stm32g4xx_hal_adc.c#L1219)
- **独立 LL 初始化函数未启用**：默认构建定义 `USE_HAL_DRIVER`，没有定义 `USE_FULL_LL_DRIVER`；虽然源文件列表有 `stm32g4xx_ll_adc.c`，其实现整体受后一个宏保护。`LL_ADC_Init()` 等声明也受该宏保护；这与无需编译 `.c` 文件的 inline API 是两回事。[构建定义与源文件](../phasechord/cmake/stm32cubemx/CMakeLists.txt#L5)、[源文件条件](../phasechord/Drivers/STM32G4xx_HAL_Driver/Src/stm32g4xx_ll_adc.c#L18)、[初始化声明](../phasechord/Drivers/STM32G4xx_HAL_Driver/Inc/stm32g4xx_ll_adc.h#L9142)
- **直接寄存器操作属于项目自己的驱动路径**：`ADC1->JDR1`、`TIM1->CCR1`、`SPI1->DR`、`CORDIC->WDATA`，以及 `SET_BIT` / `MODIFY_REG` 等宏不能计为 LL API 调用。[ADC](../phasechord/src/board/g431_io.c#L928)、[PWM](../phasechord/src/board/g431_io.c#L156)、[SPI](../phasechord/src/board/encoder_spi.c#L329)、[CORDIC](../phasechord/src/motor/axis.cpp#L45)

## 哪些地方可能有收益

| 路径 | 当前实现 | 建议 |
| --- | --- | --- |
| 初始化、ADC 校准 | CubeMX 生成的 HAL 配置；板层用 HAL 校准和启动注入采样。[配置](../phasechord/Core/Src/adc.c)、[校准和启动](../phasechord/src/board/g431_io.c#L243) | 优先保留。替换启动阶段的调用通常不改变每拍控制成本；只有启动耗时或镜像大小成为实际限制时再评估。 |
| 快环 ADC / PWM | 自有 ISR 读取 JDR、清标志并控制；三个 PWM CCR 连续写入。正常 JEOS 路径在进入 HAL 前返回。[ISR](../phasechord/Core/Src/stm32g4xx_it.c#L295)、[读取](../phasechord/src/board/g431_io.c#L928)、[写入](../phasechord/src/board/g431_io.c#L156) | 已获得绕过 HAL 分发的结构性收益。改成等价 LL inline 写法主要影响表达方式，速度需核对最终机器码。保留 ADC 状态前提与 PWM 的 MOE、锁存边沿约束。 |
| 编码器 SPI / CORDIC | SPI 同步传输直接读写 DR，异步路径直接配置 DMA 并处理 IRQ；CORDIC 直接写入参数和读取结果。[SPI 同步](../phasechord/src/board/encoder_spi.c#L329)、[DMA](../phasechord/src/board/encoder_spi.c#L217)、[CORDIC](../phasechord/src/motor/axis.cpp#L45) | 没有可通过简单 HAL→LL 替换消除的主要运行开销；关注传输时序、结果等待及控制调度。 |
| USART1 RX / TX | 2026-12-13 基线为 RX 每次 1 字节回调重挂 + HAL TX DMA；现已重构为直接寄存器驱动 + `DMA1_Channel4` 512 B 循环 RX + 零中断轮询 `DMA1_Channel5` TX（[串口收发](../phasechord/src/communication/console.c)） | 仍需在台架测量新实现下的 RX 压力占用、错误恢复与快环提交余量。 |
| FDCAN | 自有 CAN 服务使用 HAL 管理过滤器、队列、状态和恢复。[CAN 服务](../phasechord/src/communication/can.c#L69) | ST 官方 G4 驱动 v1.2.7 没有 FDCAN LL 外设驱动，核查时官方主分支也只有 HAL FDCAN；不能按现成 LL API 直接替换。[v1.2.7 文件列表](https://github.com/STMicroelectronics/stm32g4xx-hal-driver/tree/v1.2.7/Inc)、[核查时官方源码列表](https://github.com/STMicroelectronics/stm32g4xx-hal-driver/tree/a6001282dfacfff57e9710250f15e4333b578865/Inc) |

UART 的 RX DMA 已在 CubeMX 中配置，但当前模式为 `DMA_NORMAL`，控制台没有使用它。采用循环 DMA / IDLE 时，需要同时设计缓冲回绕、满缓冲、错误恢复和按换行解析；IDLE 只是接收事件，不能代替当前命令行结束条件。[DMA 配置](../phasechord/Core/Src/usart.c#L174)、[HAL 事件语义](../phasechord/Drivers/STM32G4xx_HAL_Driver/Src/stm32g4xx_hal_uart_ex.c#L874)、[控制台解析](../phasechord/src/communication/console.c#L137)

USART1 实际在 `USER CODE` 中改为 921600 baud、8N1，并开启 8 字节 FIFO；不能只按前面的 115200 初始配置判断。理论满载为 92160 字节/秒，现有单字节接收仍会逐字节完成回调并重挂；这不是实测 IRQ 频率或 CPU 占用。[实际配置](../phasechord/Core/Src/usart.c#L72)、[接收回调](../phasechord/src/communication/console.c#L38)

Flash 保存属于停机服务：保存命令先暂停采样，擦写还拒绝 MOE 开启。HAL 到 LL 的替换不能消除 Flash 硬件的编程与擦除等待；应按 F09 分开测量等待与软件锁成本。编码器路径中的 `HAL_NVIC_ClearPendingIRQ()` 则只是 CMSIS 封装，应先核对最终机器码，避免把函数名称当作状态机成本。[保存前提](../phasechord/src/motor/axis.cpp#L728)、[Flash 操作](../phasechord/src/config/config_flash.c#L113)、[NVIC 封装](../phasechord/Drivers/STM32G4xx_HAL_Driver/Src/stm32g4xx_hal_cortex.c#L353)

## 混用时的边界

HAL 初始化后由 LL 或自有寄存器路径运行是可行的；本项目已这样使用 ADC。前提是明确每条运行路径的所有者，满足 LL 注明的外设状态、时钟和调用顺序，并让 IRQ 对已接管事件只处理一次。[ADC 混用入口](../phasechord/Core/Src/stm32g4xx_it.c#L295)、[LL ADC 调用前提](../phasechord/Drivers/STM32G4xx_HAL_Driver/Inc/stm32g4xx_ll_adc.h#L7799)

LL 操作寄存器不会自动维护 HAL handle。UART 的 `RxState`、缓冲指针、计数及 `RxISR` 由 HAL 启动和 IRQ 流程更新；直接读走 RDR 或提前清除标志后继续依赖 HAL IRQ，可能使完成回调不发生、计数失配或下一次启动返回 `HAL_BUSY`。当前控制台还通过 `RxState` / `gState` 判断恢复与发送缓冲释放，局部替换必须同时调整这些依赖。[HAL 接收入口](../phasechord/Drivers/STM32G4xx_HAL_Driver/Src/stm32g4xx_hal_uart.c#L1379)、[接收状态初始化](../phasechord/Drivers/STM32G4xx_HAL_Driver/Src/stm32g4xx_hal_uart.c#L3449)、[IRQ 分发](../phasechord/Drivers/STM32G4xx_HAL_Driver/Src/stm32g4xx_hal_uart.c#L2204)、[完成流程](../phasechord/Drivers/STM32G4xx_HAL_Driver/Src/stm32g4xx_hal_uart.c#L4181)、[项目状态依赖](../phasechord/src/communication/console.c#L57)

## 下一步验证

先沿用现有 F08 的 RX 压力基线，记录输入速率、中断占用、错误计数与快环提交余量；再用同一工具链、优化选项和工况对照接收方案及最终 ELF。LL 可能减少特定 HAL 路径的状态管理与分发，但节省多少周期、Flash 或抖动只能由对应产物和实测给出。本评估仅核查源码，未做板卡测量。[F08 状态](performance-optimization.md#条目状态)、[快环计时与对照](fast-loop-experiments.md#分段计时)、[实板测量要求](hardware-validation.md)
