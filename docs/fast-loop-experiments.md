# 对照快环提交余量

按 [Issue 16 的决定](https://github.com/Dengdxx/PhaseChord/issues/16)，默认使用 PWM 20 kHz、电流环 20 kHz（1:1）、下一峰值锁存，以及提交后执行的 1 kHz 位置外环，保留 Release Full LTO。编码器默认异步预取下一拍的结果，同拍同步读取和同拍谷底锁存各自保留为可选对照。实际更新相位、提交余量、SPI 时序和电流波形须按工况实测。

## 默认行为与实验开关

以下选项在固件 CMake 配置时指定。锁存模式属于构建选项，不写入配置页；同一峰值 ELF 可通过 RAM 中的 `pwm_hz` 分别测试 20/30/40 kHz。

| CMake 选项 | 默认 | 行为 |
| --- | --- | --- |
| `PHASECHORD_DEFER_POSITION_OUTER` | `ON` | 成功提交 PWM 后将 1 kHz 位置外环与轨迹计算调度至低优先级 `PendSV`（可被 ADC 抢占），新 Iq 在下一拍电流环读取。提交失败、关桥和取消期间不推进。 |
| `PHASECHORD_CACHE_MODULATION` | `ON` | 缓存母线倒数和调制电压限值；实际母线输入变化时重算，仍支持逐拍变更母线输入。 |
| `PHASECHORD_ENCODER_ASYNC` | `ON` | 正常采样消费上一拍预取的 MT6816 结果。关闭时用同拍同步读取做对照。 |
| `PHASECHORD_PWM_LATCH_NEXT_PEAK` | `ON` | 下一峰值锁存，延长提交窗口，并同步改变 PWM 角度预测的目标时刻；关闭时对照同拍谷底。 |
| `PHASECHORD_CONTROL_PROFILE` | `OFF` | 诊断：在 ISR 中记录分段 DWT 最大耗时，Release 构建身份变为 `Release-diagnostic`。关闭时打点宏不产生 DWT 读取、存储或调用。 |
| `PHASECHORD_CONTROL_HISTORY` | `OFF` | 诊断：在每次 `G431_IO_OnSample` 末尾（`CommitPwm` 与后置外环之后，以 `flags` 位 5 区分是否已提交）记录最近 24 拍控制状态与 TIM2 170 MHz 时间戳并在首故障冻结，诊断构建身份追加 `-diagnostic`（如 `Release-diagnostic`、`Debug-diagnostic`）。关闭时不分配静态缓冲且零快环开销。 |
| `PHASECHORD_CORDIC_PRECISION_CYCLES` | `6` | 支持 `5`、`6`；精度和耗时需单独对照，不能只依据程序输出正常就接受 5 周期。 |

默认数值路径还将原始编码器方向归一化改为整数掩码、内联 MT6816 解码，并在位置整圈差能用 32 位表达时避免 64 位转浮点（超出该范围仍走原来的 64 位转换）；外环 1 kHz 参考曲线生成器内联了单精度象限归约多项式正余弦与条件减法取整，避免后置外环在 ISR 中触发软件 `sinf`/`cosf`/`floorf`。Flash 预取沿用已启用的配置。

轴配置时计算 `cogging_scale_a / 32767.0f` 并与齿槽表一起更新。已启用齿槽补偿的闭环拍直接用缓存系数和归一到 `[0, 1)` 的位置插值，跨零仍连接首末节点。兼容的 `CoggingCurrent` 仍接收 `[0, 1)` 的位置，零比例返回 `+0`。准备好的插值和软行程、软速度条件路径里的 `UpdateCurrentLimits` 均在 Release 强制内联，沿用原运算和限值公式。[轴控制](../phasechord/src/motor/axis_controller.cpp)、[齿槽插值](../phasechord/src/motor/calibration.hpp)

`Reset_Handler` 在复制 `.ccmfunc` 后将 Flash `.isr_vector`（`472 B`）拷入原生 CCM 起始区 `.ccm_vector (NOLOAD)`（`0x10000000`，天然满足 `VTOR` 512 字节对齐，零额外 Flash 占用）并切换 `SCB->VTOR = 0x10000000`。`ADC1_2_IRQHandler`、`TIM2_IRQHandler`（`52 B`）、`G431_IO_HandleDeadlineIrq`（`178 B`）与快环主路径均位于原生 CCM SRAM（`.ccmfunc`），向量直接指向 CCM 入口；开桥 `CC3` 与预取超时 `CC4` 在 `TIM2_IRQHandler` 入口按寄存器标志短路并留在 Flash，非运行态冷路径及板层未接管的中断同样留在 Flash 或交由 HAL 处理。[中断入口](../phasechord/Core/Src/stm32g4xx_it.c)、[链接证据](build.md#检查-release-快环产物)

跟随误差保护仍在提交前的外环节拍检查当前已发布的参考；电流有效性、过流、超速和命令超时也在提交前。后置外环失败或观察到板层故障时立即要求关桥。外环后置增加一拍 Iq 生效延迟，20 kHz 时为 50 µs，30 kHz 时约 33.3 µs，40 kHz 时为 25 µs。

提交超期仍锁存关桥。已在 STArmClang Release `next_peak` 实板验证：20 kHz 原生 CCM 启动复制（OpenOCD `probe` 2454 字全匹配）、22 KiB DMA-SRAM 隔离（`P0`、零点噪声、闭环试转与前序 `TIM7` 版本 `P2` 故障注入均通过）、`PositionEstimator::update` 与 `CommitWindowOpen` 内联、`TIM3 + DMA2` 编码器硬件自动化链与纯 CCM 完成中断后的运行态提交余量；以及迁入 `PendSV` 1 kHz 外环与缩短运行期轴锁后的同频 `1:1:1` 20/30/40 kHz 稳态（`current`/`velocity`）、40 kHz 重外环组合（`ref sine`/`chirp`、二阶位置滤波 + `move`、跟随保护、活跃 `tone`、默认 `sample_fraction=0.90`）与 40 kHz `ref`/`tone` 命令突发测试（全部零错误、零超期、零 SPI 故障）。外接示波器波形与关断时间、运行时栈水位、硬件链版 `P2` 故障注入、高速/重载/限压工况及独立多速率分频方案仍待另行实现或实板验收。

## 构建对照

从仓库根目录配置独立目录，避免覆盖已验证的固件。下列命令使用相同的 Release/LTO 工具链。CMake 只在首次配置时采用选项默认值；既有目录须显式设置锁存开关，不能只重新构建后假定已切换：

```powershell
$toolchain = (Resolve-Path phasechord/cmake/toolchains/starm-clang.cmake).Path
cmake -S phasechord -B phasechord/build/valley -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_TOOLCHAIN_FILE=$toolchain" -DPHASECHORD_PWM_LATCH_NEXT_PEAK=OFF
cmake --build phasechord/build/valley

cmake -S phasechord -B phasechord/build/valley-sync-encoder -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_TOOLCHAIN_FILE=$toolchain" -DPHASECHORD_PWM_LATCH_NEXT_PEAK=OFF -DPHASECHORD_ENCODER_ASYNC=OFF
cmake --build phasechord/build/valley-sync-encoder

cmake -S phasechord -B phasechord/build/peak -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_TOOLCHAIN_FILE=$toolchain" -DPHASECHORD_PWM_LATCH_NEXT_PEAK=ON
cmake --build phasechord/build/peak

cmake -S phasechord -B phasechord/build/peak-profile -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_TOOLCHAIN_FILE=$toolchain" -DPHASECHORD_PWM_LATCH_NEXT_PEAK=ON -DPHASECHORD_CONTROL_PROFILE=ON
cmake --build phasechord/build/peak-profile
```

需要单独核对外环后置与缓存收益时，在另一个谷底构建中关闭 `PHASECHORD_DEFER_POSITION_OUTER` 和 `PHASECHORD_CACHE_MODULATION`；其余优化仍保留。直接读取 CORDIC 的 6/5 周期构建也各用独立目录，先保持谷底模式与相同 PWM 频率。

每个 ELF 均运行[快环链接检查](build.md#检查-release-快环产物)。分段计时构建显式加 `--allow-diagnostic`。记录实际 ELF、SHA256、`info` 和完整参数备份；`build_revision` 无法区分同一提交下的不同开关和未提交源码。

同步对照使用当前编码器驱动串行等待两帧。旧版 `3bc4850` 将 SPI 移位与 ADC 记账重叠。用上述同源码构建比较预取开关时，记录 `info.encoder_async` 和实际采样中的 `status.encoder_prefetched`。[同步读取实现](../phasechord/src/board/encoder_spi.c)

同拍同步读取、同谷底锁存和下一峰值锁存均长期保留。编码器采集与 PWM 锁存是两个独立开关，默认组合为异步编码器和下一峰值锁存。关闭预取即可在选定的锁存模式下验证同拍同步读取。

## 锁存与开桥时序

中心对齐 PWM 中，ADC 在下计数的 `sample_fraction × ARR` 触发。设该触发时刻为零：

| 时刻 | 同一谷底 | 下一峰值 |
| --- | --- | --- |
| 新 CCR 锁存 | `sample` | `sample + ARR` |
| 提交截止 | 锁存前 `edge_guard` | 锁存前 `edge_guard` |
| 写三相 CCR 的起点上界 | 须早于截止前 48 ticks | 须早于截止前 48 ticks |
| 电压作用区间中点 `pwm_tick` | `sample + ARR` | `sample + 2 × ARR` |

170 MHz 下，`edge_guard = ceil(deadline_margin_ns × 170 / 1000) + 16`，单位为 TIM2 ticks。原有截止中断、三相写入保护量与硬件 break 均保留。`status.deadline_margin`、`min_deadline_margin` 在峰值模式下表示距峰值锁存边沿的时间，不能再按距谷底解释。

以 `sample_fraction=0.99`、`deadline_margin_ns=2000` 为例，170 MHz 计数下的理论值如下。表中不含运行时测量结果。

| 模式 | ARR | 捕获至锁存 | 捕获至截止 | CCR 写入起点上界 | 捕获至电压中点 |
| --- | --- | --- | --- | --- | --- |
| 谷底 20 kHz | 4250 | 4208 ticks / 24.75 µs | 3852 / 22.66 µs | 3804 / 22.38 µs | 8458 / 49.75 µs |
| 峰值 20 kHz | 4250 | 8458 / 49.75 µs | 8102 / 47.66 µs | 8054 / 47.38 µs | 12708 / 74.75 µs |
| 峰值约 30 kHz | 2833 | 5638 / 33.16 µs | 5282 / 31.07 µs | 5234 / 30.79 µs | 8471 / 49.83 µs |
| 峰值 40 kHz | 2125 | 4229 / 24.88 µs | 3873 / 22.78 µs | 3825 / 22.50 µs | 6354 / 37.38 µs |

40 kHz 若使用默认 `sample_fraction=0.90`（`CCR4=1913`），峰值锁存与提交截止分别提前至 `4038` 与 `3682` ticks。

峰值模式仍在谷底置 MOE：先提交中性值，等待实际峰值更新确认锁存，再确认下一采样拍的中性提交和轴钩子已结束，通过 TIM2 CC3 在随后谷底附近开桥。任何条件缺失或 CC3 过早均关桥报错；停止、故障和暂停取消挂起的开桥。RCR 相位、中性锁存及首次六路输出必须通过示波器核对，功能模型不能证明定时器真实相位。

RCR 初始化依据 [RM0440 Rev 9 §29.3.3、§29.3.5](https://www.st.com/resource/en/reference_manual/dm00355726.pdf)：先以 RCR=0 产生 UG，启动计数后在短临界区写 RCR=1，选择峰值更新。CORDIC 结果直接阻塞读取，依据同一手册 §17.3.6。

## 编码器预取预算

20 kHz 下两个采样沿相隔 50 µs，预取的可用时间从本拍请求算到下一采样沿。170 MHz、SPI /16 的时钟为 10.625 MHz，每包读取两个 16 位字。片选建立、单字移位、片选保持及包内高电平间隔分别使用 26、256、12 和 20 个 TIM2 ticks。

`EncoderSpi_Init()` 将 PC4 片选配置为 `GPIO_SPEED_FREQ_HIGH`，SPI1 的 PA5/PA6/PA7 也使用 `HIGH`。GPIO 档位不能证明实际边沿或有效脉宽；须在 PC4 实测 12 ticks 保持窗口及硬件链两帧间 36 ticks 高电平窗口，并核对负载下的 SCK/MOSI 时序。此前偶校验重读记录没有独立波形证据，不能仅据 GPIO 配置归因。[编码器初始化](../phasechord/src/board/encoder_spi.c)、[SPI1 引脚](../phasechord/Core/Src/spi.c)、[实板测量](hardware-validation.md#p1-电流采样与编码器)

| 取数范围 | 硬件计数下限 | 时间下限 |
| --- | --- | --- |
| 两字完整包（`TIM3+DMA2` 硬件链） | `2 × (26 + 256 + 72 + 12) + 36 = 768` ticks | 4.52 µs |
| 首包及一次完整重读 | `2 × 768 + 36 = 1572` ticks | 9.25 µs |

实际耗时还包括启动等待与单次 CCM 完成中断服务（已不再产生 5 次中间软件中断）；`72` ticks 为覆盖 DMA 总线仲裁与 `/16` 分频器相位的保护余量。此前 `/32`（`5.3125 MHz`）下 40 kHz 重读门槛为 `current_tick + 2662`，`velocity +3` 运行至 1.30 s 时因偶校验错剩余 `1430 < 1588` ticks（差 `158 ticks`）直接报 `board_fault=3`。提频至 `/16` 后 40 kHz 重读门槛放宽至 `current_tick + 3190`（+`528 ticks / 3.11 µs`）；实板 3 s 空闲 + 20.4 s `+3/-3/+6/-6/0` turn/s（约 93.6 万包）下 `3/3` 偶校验错均重读恢复、`parity_retry_no_budget=0`、`first_prefetch_fault=0`，随后的 40 kHz 重负载 7/7 零新增偶校验错。按上一节的 PWM 提交时刻表，峰值模式在 20 kHz 和约 30 kHz 逼近允许的最晚 CCR 写入起点时，距离下一采样沿只剩 446 和 432 ticks。这两个差值描述 PWM 时序，当前预取从 FOC 前启动，预取完成余量须单独核对。[时序常量](../phasechord/src/board/pwm_timing.h)、[采集驱动](../phasechord/src/board/encoder_spi.c)

异步拍先取本拍结果并执行 `EncoderReady`，再按有效采样时间戳发出唯一一次下一拍预取请求，随后进入 FOC。ADC 优先级为 1，SPI、DMA、TIM3 服务优先级为 2（低于 ADC、高于优先级 3 的 `PendSV` 外环），常态有效帧在末帧片选拉高后由 `DMA2_Channel5_IRQHandler` 在 CCM 中发布，不再抢占 PWM 提交；TIM2 截止和 TIM1 更新、break 的保护中断仍为 0。偶校验失败时的完整重读沿用原采样截止，TIM2 CC4 独立检查超时。[预取与外环时序图](architecture.md#编码器预取与后置外环)

提前启动前的一次 20 kHz 实板试转中，从排队到首包解码用了 14.50 µs。该拍排队时距下次采样还有 27.51 µs，重读收尾在排队后 27.95 µs 才获得服务，晚于截止 0.44 µs，锁存 SPI 故障。按这次测量估算，一包约需 12–15 µs，含一次重读约需 25–30 µs。要确定最坏用时，须在目标版本和工况下测量从排队到发布的耗时和距下次采样的剩余时间。

2026-12-04 的定位试验使用后置外环拍在 CCR 提交后启动预取的历史 `Release-diagnostic` 构建。同一台架在 20 kHz 串联外环下以 6 rev/s 为目标正反交替运行约 2 分钟，两次偶校验失败均在原截止前重读恢复，SPI 和位置连续性错误均为 0，停机后确认 PWM 关闭且未 armed。这组结果覆盖该板和该次试转工况。常规 Release 的独立长测、不同频率、负载和通信压力的结果仍待记录。[提前预取改动](https://github.com/Dengdxx/PhaseChord/commit/c427cf017c28f42d658b2b0bf52923e09d0f8e7d)

## 分段计时

只有 `PHASECHORD_CONTROL_PROFILE=ON` 的诊断固件记录分段值。统计由 `timing status` 显式读取，精简串口遥测通过 `stream on` 单独开启。`timing reset` 要求 IDLE、PWM 关闭且未 armed，`timing status` 是只读查询。

```powershell
phasechord.exe --cli command 'timing reset' --port COM6
# 在下文的有界试验结束后查询。
phasechord.exe --cli command 'timing status' --port COM6
```

`max_segment_cycles` 的 7 个槽依次表示：

| 槽 | 测量区间 |
| --- | --- |
| 0 | 固定为 0，入口基准槽 |
| 1 | 采集处理入口至取到预取结果或完成本拍同步读取 |
| 2 | 编码器结果就绪至位置估计完成 |
| 3 | 位置估计完成至电流控制完成，包含控制调度和保护 |
| 4 | 电流控制完成至写完三相 CCR |
| 5 | CCR 提交至实际位置外环完成，包含首字启动开销，仅后置外环实际更新的拍计入此槽 |
| 6 | 最后一个实际阶段至末尾打点 |

`max_to_pwm_cycles` 从采集处理入口计到写完 CCR，`max_irq_cycles` 计到末尾打点。计时起点位于 `G431_IO_HandleAdcIrq` 内，ADC 触发、异常进出栈及外层 ADC 中断入口开销在统计范围之外。聚合最大值的成本发生在末尾打点之后，只计入诊断版 `status.max_isr_cycles`。分段计时本身也有开销，最终余量用关闭分段计时的同模式固件确认。

槽 1 在取得本拍结果后结束。启动下一拍的开销和抢占 ADC 的服务时间计入后续分段，须结合实际 CS/SCK、下一采样沿和 CCR 提交时刻分别判断预取、提交和首次开桥余量。

关闭外环后置时，外环耗时计入槽 3，槽 5 保持为 0。只有入口、编码器结果、估计、电流环、提交及结束均齐全的帧更新耗时最大值。`frames` 统计执行了末尾聚合的帧，`current_frames` 记录其中打点完整的帧，缺少任一必需打点的帧计入 `discarded_frames`。打点前提前退出的中断不在这些计数中。成功提交后外环才故障的帧仍可能计入统计，故障结论以 `status` 为准。各段最大值可能来自不同帧，不能把最大值相加当作一次 ISR 耗时。DWT 周期除以 170 得到 µs。

## 短时控制历史

仅在启用 `-DPHASECHORD_CONTROL_HISTORY=ON` 的诊断构建中分配静态环形缓冲，可与 `-DPHASECHORD_CONTROL_PROFILE=ON` 同时启用。默认关闭时零静态 RAM 占用且快环宏展开为空操作。

```powershell
$toolchain = (Resolve-Path phasechord/cmake/toolchains/starm-clang.cmake).Path
cmake -S phasechord -B phasechord/build/peak-history -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_TOOLCHAIN_FILE=$toolchain" -DPHASECHORD_PWM_LATCH_NEXT_PEAK=ON -DPHASECHORD_CONTROL_HISTORY=ON
cmake --build phasechord/build/peak-history
```

- **容量与内存预算**：基于 22 KiB RAM（`22528 B`，含 6 KiB 栈与 512 B 堆），每条记录 `ControlHistory_Sample` 紧凑定长为 48 字节，默认保存 24 条样本，环形状态加控制头共占 1180 字节 `.bss`。叠加 `PHASECHORD_CONTROL_PROFILE=ON` 与 `PHASECHORD_AUDIO=ON` 后的真实余量与栈水位仍须在目标 ELF 上核对。
- **信号与时基**：在每次 `G431_IO_OnSample` 末尾（`G431_IO_CommitPwm`、后置外环与校准进度更新之后）调用 Flash 记录入口，不占 `.ccmfunc`、不延迟 CCR 提交；但调用位于 `CONTROL_PROFILE_FINISH()` 与 `isr_cycles` 统计之前，其开销会计入 `status.isr_cycles`/`max_isr_cycles` 及分段计时槽 6。记录字段含 `cycle`、`tick`（170 MHz TIM2 触发捕获计数或当前计数值）、`encoder_raw`、已提交拍的 `deadline_margin_ticks`（饱和截断至 `uint16_t` 上限 `0xffff`，未提交置 `0`）、轴/板层状态与故障、8 位 `flags`（其中 `current_valid` 仅指 A/B 两相）及 `ia`/`ib`/`id`/`iq`/`iq_ref`/`vd`/`vq`/`vel`。
- **首故障冻结与读出**：任一写入样本携带非零 `axis_fault`/`board_fault`，或前台/阻抗路径新锁存故障，立即冻结缓冲不再覆写并保留 `freeze_*` 现场。事后通过串口或 CAN ISO-TP 发送 `history status`（含整窗 CRC-32/ISO-HDLC、`dropped` 及已提交最小截止余量）和 `history read <offset> [count]`（每页最多 6 条，24 条分 4 页完整读回）核对完整性；`history reset` 仅在 IDLE、关桥且未 armed 时清空缓冲并递增 `generation`。完整字段与错误码见[串口命令](protocol.md#串口命令)。
- **实板验证边界**：静态检查覆盖 Release 链接形态与诊断身份约束，主机测试覆盖缓冲回绕、首故障冻结、CRC32、分页、关闭宏零副作用及命令解析/格式化；`axis.cpp` 中的提交后调用顺序当前依赖源码评审，无自动化断言。启用历史记录后的实际最小 PWM 提交余量、槽 6 开销与栈水位仍须在同一诊断 ELF 上板卡实测。

## 上板顺序

沿用已验证板卡的锁轴、小电流工况：12.4 V、外部限流 0.5 A、目标 ±0.05 A，各保持 0.5 s，软件限流 0.5 A、过流阈值 1 A。实际波形、首次使能和关断仍由示波器记录。每次换 ELF 都先确认实际关桥，沿用已验证的供电方式烧录，再重新读回身份与参数；涉及接线变更时先断主功率。

1. **谷底 20 kHz**：固定锁存方式、参数和测试动作，对照默认预取和同步构建。先关桥观察静态采样、手转与片选，再测正负小电流及停机。记录最小提交余量、最大 ISR、编码器错误、超期及其他采样错误增量。需要时再单独关闭外环后置或缓存进行比较。
2. **谷底诊断版**：重复相同动作，查询分段值。完成后用非诊断版确认实际余量，避免把打点开销当成优化本身。
3. **峰值 20 kHz**：先核对载波、采样、峰值装载和谷底开桥，再跑相同正负小电流。检查首拍中性输出、首次提交与谷底开桥余量，以及停止或故障取消开桥。分别测量缺 ADC、缺 SPI、提交超期和 break 的实际关断时间，核对保护时序余量。
4. **后续频率研究（非本轮）**：本轮保持峰值 20 kHz。以后若单独研究 30 kHz，只改 RAM 中的 `pwm_hz` 并重新核对提交窗口、预取截止及关桥保护，再比较同电流带宽下的阶跃、纹波、超调与余量。保留 20 kHz 参数备份用于恢复。
5. **阻抗与故障态采样**：复用峰值 20 kHz 测量口径，覆盖电流和阻抗模式，记录预取与提交余量。故障锁存后确认 ADC 与编码器继续报告采样，随后模拟失样，核对位置作废且首故障现场保留；恢复采样并清障后再次触发，核对现场更新。
6. **位置与 CORDIC**：电流对照完成后，再按位置模式需要解除锁轴，覆盖外环更新拍、轨迹、跟随保护和停止；CORDIC 6 周期直接读与 5 周期各单独比较。高速、重载、限压工况另行扩大，不能由锁轴小电流代替。

使用已有[参数化复测工具](hardware-validation.md#按候选固件复测电流环)保存每条命令、完整配置、关桥状态和结果。电流瞬态与实际门极时序缺失时，保留待补证据结论。

## 后续工作与已作取舍

下表列出 Issue 16 尚待实现的优化和验证前提。

| 尚未完成的实现 | 当前边界与下一步 |
| --- | --- |
| 死区和齿槽校准 | 死区补偿的除法分母随电流变化。齿槽校准先算测量 Iq，随后电流环再次做 Clarke/Park。分别测量对应分支的开销，再评估动态除法和复用变换结果的方案。 |
| MT6816 单片选连续读取 | 当前使用两个独立片选。已查的 Rev 2.1 手册未给出可依赖的 burst 或跨较长间隔的高低字节一致性约定；单片选合并事务尚未实现，须先取得协议依据并做实板复核。 |
| 原生 CCM 与中断向量迁移 | 已完成快环入口（`.ccmfunc`）、512 B 对齐 CCM 向量表镜像（`.ccm_vector` @ `0x10000000`，`472 B`，`SCB->VTOR=0x10000000`，OpenOCD `probe` 118/118 字全匹配）以及每拍 `TIM2_IRQHandler`/`G431_IO_HandleDeadlineIrq` 迁移（开桥 `CC3` 与预取超时 `CC4` 短路留在 Flash）。Release `CCMRAM` 占 `9,636 / 10,240 B`（余 `604 B`），Profile 占 `9,824 B`（余 `416 B`），`check_fast_loop.py`（Release 与 Profile）均通过。示波器外部时序复核、运行时栈水位实测及硬件链版 `P2` 故障注入专项复核仍待补完。 |
| 40 kHz 同频与多速率控制 | 叠加编码器去抢占（`ADC=1 < ENCODER=2 < PendSV=3`）与 CCM 向量表/`TIM2` 迁移后的同频 `1:1:1` 40 kHz Release（`SPI /16`）已实板零错误通过：稳态 `current` `isr=2243`、`max_isr=2367`（基线 `2677`，−310）、`min_m=1662`（基线 `1613`）；`velocity` `isr=2365`、`max_isr=2900`（基线 `3093`，−193）、`min_m=1675`（基线 `1543`）；20/30 kHz 同步降至 `max_isr=2371/2904`。40 kHz 重外环 7/7 全部通过：`max_isr=3110`–`3225`（基线 `3313`–`3418`），`min_m=1233`–`1501`（基线 `1037`–`1294`，`par=1` 重读恢复）；`ref`/`tone` 命令突发 8/8（`sf=0.99` 与 `0.90`）零错误通过（`ref` `min_m=902`–`1152`，`tone` `min_m=1145`–`1249`，较基线 +154/+270）；25.29 s `1,011,772` 包 `+6/-6` 正反转耐久 `max_isr=2900`、`min_m=1482`（基线 `3655`/`1254`），累计 `4/4` 偶校验错全部重读恢复（`retry_counters={4,4,0}`，`first_prefetch_fault=0`）。PWM、电流环与编码器的独立分频调度尚未实现；外接示波器时序、高速/重载/限压工况验收仍待补完。 |
| 控制计算分层 | 已实现并实板验证 1 kHz 延迟外环分层（`ScheduleOuterAfterPwmCommit` 快照输入 → 低优先级 `PendSV` 无锁 `ComputeScheduledOuter` → 短 `G431_AxisLock` 内 `CommitScheduledOuter` 以 `outer_epoch_` 失效校验与 1 ms 超时 `kControl` 自保）及运行期前台锁外快照/预检（`Dispatch`、`ReferenceCurveGenerator::Prepare` + 32 位字拷贝、`PrepareTone`/`DispatchTone`）。电流环仍留在 CCM ADC 中断内。 |

实现依据见[伺服计算](../phasechord/src/motor/servo.cpp)、[轴控制](../phasechord/src/motor/axis_controller.cpp)、[齿槽标定](../phasechord/src/motor/calibration.cpp)和[编码器驱动](../phasechord/src/board/encoder_spi.c)。后续采用 ST MCSDK、AN4296 等来源中的编译或内存布局做法时，需核对其运行条件。

MT6816 当前事务依据为[原厂 Rev 2.1 手册 §8.6.2、§8.6.5](https://www.magntek.com.cn/upload/pdf/202312/MT6816_Rev.2.1_%E4%B8%AD%E6%96%87%E7%89%88.pdf)。没有找到合并事务约定不等于证明硬件不支持，不能据此直接更改线上事务格式。

已经实现但仍需实板验证的项目包括：

- 分段 DWT、最小提交余量、首拍与启动/停机/故障关桥时间；用测量值校正收益估算。
- 异步两帧的 CS/SCK 外部示波器边沿裕量、真实观测延迟与下一采样前的预取余量，以及 SPI、DMA 和 TIM3 的总线交互边界。现有 ADC 分段统计不能代替这些物理量测量。
- 峰值锁存的真实更新相位、20/30 kHz 电流阶跃与带宽，以及 CORDIC 直接读取和 5/6 周期精度对照；Flash 预取开启后的专门开/关对照也尚未完成。
- 位置外环在其他频率、负载和通信压力下的表现，以及校准、高速、重载和限压工况。主机测试、实际 ELF 功能模型与链接检查不能替代这些实测。

暂不采用的建议是 `UDIS` 回收写入保护量、超期自动顺延/跳拍，以及将跟随误差故障检查后移。当前保留保护余量、超期关桥和提交前的跟随检查；这些属于明确取舍，不作为普通性能优化补做。

下一轮以保留的谷底 20 kHz 数据为基线，优先完成默认峰值 20 kHz 的首拍中性锁存、谷底开桥和正负小电流实测，同时检查预取截止及中断抢占开销。此前谷底模式的 ISR 和余量数据不能直接当作峰值模式的测量结果。30/40 kHz 不属于本轮默认目标；同步路径继续保留。
