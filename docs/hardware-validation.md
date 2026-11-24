# 分阶段验证驱动板

P0 至 P6 的实板验收均待执行。首次上板先完成逻辑供电、复位电平和被动采样检查，再接通主功率。各阶段可以单独运行，每轮记录板卡、固件版本、电机、夹具、实测供电、探头和温度。工作台执行自动检查，实际电平、保护时序和运动误差以独立仪表测量为准。

接通主功率前，固定电机、给运动部件留足行程，并准备限压限流电源和独立断电手段。探头须满足测点的电压与共模范围。带运动的试验须确认电源能承受制动回馈。失去通信或无法确认桥已关断时，直接切断台架电源。引脚和测量口径见[板卡参考](hardware-reference.md)。

> [!CAUTION]
> 工作台的 **硬件测试引导** 不连接板卡、不执行试验，板图和落点来自工程 PCB 与原理图的焊盘映射，尚未实板核对。实际供电、接线和探头参考端须按对应版本的[板卡参考与原理图](hardware-reference.md)及本板实物核对，不能只按图中左右位置推断引脚。[工程图与使用条件](../desktop/README.md#查看硬件测试引导)

## 阶段与供电边界

![每轮独立选择一个阶段：P0 和 P1 保持输出关闭，P2 隔离电机，P3 和 P6 锁轴，P4 和 P5 按动作准备行程；带电入口须满足限压限流、固定和独立断电条件](artifacts/op-validation-stages.drawio.svg)

[查看原图（SVG，可放大）](artifacts/op-validation-stages.drawio.svg)

各分支是本轮的独立选项，编号不会让工具自动进入下一阶段或接通电源。选择功率试验前，先人工确认 P0/P1 的电平和采样结果，以及本轮保护前提。`--power` 只是允许本轮使能输出，不能证明台架安全。P5 的 R/L 要保持轴静止，扫转和补偿对照则要留出运动空间；P6 的 Flash 掉电检查是另行断开主功率的人工试验，不属于图中的 CAN/扫频动作。

阶段入口和权限检查见[试验调度](../desktop/src/cli/experiment.cpp)，各阶段动作见[阶段实现](../desktop/src/cli/stages.cpp)。[模拟阶段测试](../desktop/tests/cli/native_bench_test.cpp)检查独立运行、关桥和异常处理，不构成实板验收证据。

## 准备并运行阶段

先部署工作台并将 `phasechord.exe` 所在目录加入 `PATH`，再从仓库根目录运行以下命令。`list` 列出阶段，`--dry-run` 打印该阶段要补的台架证据，执行时不打开串口或 CAN。[部署工作台](build.md#构建和部署工作台)

```powershell
phasechord.exe --cli list
phasechord.exe --cli run P0 --dry-run
phasechord.exe --cli ports
```

1. 在 `build/` 下复制一份[台架配置示例](../desktop/examples/bench-profile.example.json)，例如 `build/bench-profile.json`。在 `bench` 下记录本次条件，在对应阶段填写实测目标和判定阈值。`bench` 中的值随结果保存。板上参数需单独写入，并读回确认。[固件参数操作](bringup.md)
2. 关闭占用串口的应用，将示例的 `COM5` 换成板卡端口。保持轴处于 `idle`、`pwm=0`、`armed=0`。每次指定一个尚不存在的输出目录。
3. 以下以 P0 为例。运行其他阶段时，替换 `P0` 和输出目录名。P0 和 P1 无需 `--power`。P1 会校零，开始前应确认三相实际电流均为零。P2 至 P6 必须加 `--power`，表示允许本次使能输出。P3 至 P6 还可能使电机转动。

   ```powershell
   phasechord.exe --cli run P0 --port COM5 --profile build/bench-profile.json --out build/bench/P0-001
   ```

## 各阶段的实板检查

### P0 芯片、时钟与复位电平

1. 断开主功率，经 SWD 烧录固件。记录 Debug 或 Release 构建，检查 map 文件中应用区和 RAM 的占用，确认应用没有占用配置页。[烧录和调试](build.md#烧录和调试板卡) [内存布局](hardware-reference.md#内存布局)
2. 基线使用 20 kHz。运行 P0，核对器件 ID、`sysclk_hz`、`tick_hz`、采样频率和错误计数。记录实际芯片的器件号和修订号，并用适合的探头或时钟输出测量 HSE 与系统时钟。标称时钟为 25 MHz HSE 和 170 MHz SYSCLK。
3. 测量逻辑供电和 ADC 参考电压。用示波器观察上电、SWD 复位及启动后的 IDLE，确认 FD6288 的六路 HIN/LIN 均为低，状态保持 `pwm=0`、`armed=0`。

### P1 电流采样与编码器

1. 保持 PWM 关闭且转子静止。按台架允许的噪声填写 `p1.max_zero_noise_a`，运行 P1。校零后按提示缓慢转轴并反向，两次经过编码器零点，核对 `position_whole`、`position_turn`、方向和噪声。
2. 对 A/B/C 相分别施加已知正负电流，用参考电流表标定并用其他电流点复核有符号增益。逻辑 A/B/C 对应物理桥臂 C/B/A。C 相独立 ADC 供停机诊断，控制中的 C 相电流由 A/B 重建。测出三相共用的线性区，将最小和最大码写入 `adc_min_counts` 和 `adc_max_counts`，确认零点及噪声仍在有效窗内。复测温升后的偏置、增益和线性区。
3. 用逻辑分析仪记录 SPI 的两次 16 位事务、片选时序及延迟。用受控刺激检查丢帧、校验错误、失磁和恢复时的 `encoder_valid`、错误计数和关桥状态。失去位置连续性后须重建机械参考。[参考点与软限位](bringup.md#使用运动限位)

可用 `capture` 记录 PWM 关闭时的零电流和已知电流。下例测 A 相，第二次采样前由参考电流表确认注入的电流和方向。`--amps` 使用参考电流表的带符号读数。

```powershell
phasechord.exe --cli capture --port COM5 --seconds 5 --out build/bench/P1-zero
phasechord.exe --cli capture --port COM5 --seconds 5 --out build/bench/P1-a-positive
$referenceCurrent = Read-Host "参考电流表读数（A，带符号）"
phasechord.exe --cli gain --zero build/bench/P1-zero/status.csv --known build/bench/P1-a-positive/status.csv --phase a --amps $referenceCurrent
```

`gain` 返回 `gain_a_per_count` 和可用 `command` 发送给板卡的命令。工具要求两段样本的 ADC 码均有效。写入后用独立电流点核对换算值。

支持 `trace_adc` 的固件还可在工作台[实时示波](../desktop/README.md#实时示波)中查看校零前的 A/B/C 相原始码。C 相只在关桥时更新；原始码可见不代表电流换算有效。增益计算仍使用上例的 `status.csv`，阶段录波使用的 `trace arm` 不携带 ADC 扩展。[原始码与有效位实现](../phasechord/src/trace/trace.hpp)、[电流线性窗测试](../phasechord/tests/board/measurement_test.c)

### P2 PWM 时序与故障关桥

1. 保持电机与功率级隔离。检查逻辑极性后，根据实测母线、电流增益和台架限流设置板上参数和 `trip_current_a`。从中性占空比开始，按 `p2.duties` 选择占空比，再以 `--power` 运行 P2。
2. 用示波器核对六路互补关系和实际门极死区。确认三相新占空比在同一谷底生效，每个 PWM 周期采样一次。测量采样孔径与模拟前端的建立窗口，记录采样到 PWM 提交的最小余量。
3. 捕获 P2 注入缺 ADC、缺 SPI、未及时提交和软件 break 时的六路波形，记录关断延迟。确认故障锁存、输出变低。恢复采样后，确认故障依旧锁存。工具在关桥且采样恢复后尝试 `clear`，并在恢复超时内等待固件接受。清除后状态应回到 `idle`，输出保持关闭。串口 `status.fault_tick` 是轴首次锁存故障所用样本的 TIM2 采样计数，实物关断时刻以探头为准。[故障记录实现](../phasechord/src/motor/axis_controller.cpp)、[样本时间戳测试](../phasechord/tests/motor/axis_controller_test.cpp)
4. 在同一隔离台架上，分别用独立模拟激励跨过 COMP1 和 COMP3 的阈值，记录对应的电流及阈值到六路关断的延迟。两比较器检测 A/B 路模拟电压向上越限，其他相位及方向须有独立的保护依据。在无主功率的测试中，还可经调试器确认 HardFault、BusFault 等处理程序清除 MOE 并保持关桥，之后须复位恢复。

### P3 电流阶跃、限压与停机

1. 用适合预期力矩的夹具锁住电机轴。确认实测相 R/L、极对数、方向、换相偏置、母线及限流均已配置，校零和电流增益均已核对。以 20 kHz 为基线。根据夹具选择小幅的 `p3.step_a`、短时的 `p3.saturation_a`、稳态 Iq 和峰值 Id 阈值，以及允许的限压恢复误差。根据电流与 `stop_ramp_a_s` 设置 `p3.stop_timeout_s`。
2. 以 `--power` 运行 P3，对照正负向电流、Id 扰动、占空比和提交余量。检查 `voltage_limited` 曾置位，降回小电流后解除限压且 Iq 恢复。用独立电流探头记录上升时间、过冲、稳态误差和限压恢复时间。
3. 确认 `stop` 的电流斜坡和停机后的六路低电平。在单独一轮检查台架急停和物理关断延迟。若录波窗口只覆盖部分停机过程，用 `status.csv` 和示波器记录补足。

对照电阻、电感或反电势前馈时，保持电机、夹具、供电、绕组温度和试验动作一致，每轮只改一项。电感交叉项和反电势项需要可控的同转速、同负载工况。用 `compare` 对照同名动作。`iq_positive`、`iq_negative`、`saturation` 和 `controlled_stop` 分别对应两向阶跃、限压和停机。[单动作试验和记录对照](developer-workflow.md)

### P4 位置与速度

1. 用独立力矩基准测得电机轴 Kt，按相电流峰值填写。核实机械方向、行程、位置增益、速度和力矩限值。按夹具可用行程选择 `p4.move_turns`、`p4.speed_turns_s`、`p4.hold_s` 和判定阈值，确保正反位置区间与后续持续转动均有机械余量。
2. 以 `--power` 运行 P4。检查位置保持漂移、正反相对移动、正反低速和停止后切换到零电流模式时的 Iq 峰值。用独立的角度与速度基准核对方向、跨圈连续性和跟踪误差。另选一轮在驻留时施加已知小外扰，记录最大偏差、恢复时间和残余误差。
3. 需要辨识机械参数或对照位置跟踪时，将 `p4.move_trace_decimation` 设为 1 至 500 的整数，设为 0 则跳过移动录波。实时串口录波按 `p4.hold_s` 截取动作窗口，实际分频至少为 400。旧固件记录每次动作的前 64 个采样点。两种录波的移动标签均为 `position_forward` 和 `position_reverse`，并包含 `velocity_ref`、`acceleration_ref` 和 `position_error`。[惯量与摩擦辨识](mechanics.md)

对照轨迹或惯量前馈时，保持负载和轨迹限值一致，用 `compare --action-label` 选择同一方向的标签。

若需试验外部力矩前馈，填写非零的 `p4.torque_ff_nm`。工具在两次定位动作后施加一次有符号力矩。幅值上限为 `torque_limit_nm` 与 `Kt × current_limit_a` 的较小值。`p4.torque_ff_hold_s` 取 0.1 至 0.5 秒。根据夹具余量设置 `p4.torque_ff_max_travel_turns`，且该值不得超过 `p4.move_turns`。工具在前馈施加及撤回后监视主机采样的位移。使用台架限位和独立断电手段处理两次主机采样之间的失控风险。

另选一轮验证机械参考、软限位和跟随误差。先停机设参考，保留足够机械余量，再从两方向小步接近软件边界。检查跟随误差超限后的锁存与关桥。[参考点、软限位与跟随保护](bringup.md#使用运动限位)

### P5 校准与补偿

1. 按所选校准项准备静止或可自由转动的台架，设定实测极对数和允许的激励电压、电流与速度。[单轴校准](calibration.md)
2. 在 `p5.calibrations` 选择要执行的项目，为各项设置 `*_timeout_s`，再以 `--power` 运行 P5。用独立量具核对 R/L、换相偏置、编码器误差和齿槽补偿效果。若校准失败，检查故障原因和关桥状态，并读回参数确认原有有效结果。
3. `p5.compare_compensation` 默认启用，会运行正反向低速动作。只校准时设为 `false`。需要对照时填写速度、持续时间和停机超时，给持续转动留足行程。各轮保持同一负载、温度和运动条件。用 `tables.csv` 核对量化及跨圈连续性，用独立的角度或力矩基准查低速纹波、保持误差和温漂。`p5.cancel_resistance_calibration` 可检查测阻时执行停机后的关桥。
4. 在独立限流下，以相同绕组、母线和温度复测固定电压、目标电流两种电阻校准。`result.json` 的 `metrics.r_windows` 保存最近一次电阻校准的两档电流和电压。对照 `cal status`，检查响应不足或正交电流异常时的退出和结果保留。[测阻参数与诊断](calibration-source.md#相电阻)
5. 每个成功校准先在 RAM 生效；某项失败不会回滚之前已成功的项目。P5 不会自动执行 `save`。复核后，在 IDLE 下手动保存，重启并读回关键参数、使能位和表节点，检查 PWM 保持关闭。[结果生效与保存边界](calibration.md#复核并保存结果)

### P6 CAN 超时、扫频与掉电恢复

1. 用适合预期力矩的夹具锁住电机轴。按试验限流填写 `p6.step_a`、`p6.hold_s` 和 `p6.stop_timeout_s`。如测 CAN，连接已终端匹配的 500 kbit/s 经典 CAN 总线和适配器，检查配置中的 `can_node_id`，按期望负载和命令超时填写 `p6.can_load_hz`。例如，已安装 PCAN 驱动且使用第一条 USB 通道时运行以下命令。

   ```powershell
   phasechord.exe --cli run P6 --port COM5 --profile build/bench-profile.json --out build/bench/P6-001 --power --can-interface pcan --can-channel PCAN_USBBUS1
   ```

   省略两个 CAN 参数时，工具仅运行扫频，CAN 检查标为 `pending`。启用 CAN 后，核对总线占用、心跳停止后的关桥与锁存、物理断线和 Bus-Off 恢复。用总线分析仪和示波器记录最后一帧到实际关桥的时间。[CAN 帧格式和恢复行为](protocol.md#can-协议)

2. 对照 20、30、40 kHz 下的同一电流阶跃。实测载波、最后一次采样到谷底的窗口、最大 ISR 用时、最小提交余量、纹波、输入输出功率和温升。完成扫频后工具恢复原频率。若被中断，先确认停机，再读回 `pwm_hz` 和其他改动项。
3. 单独验证 Flash 掉电。断开主功率，保留可控的逻辑供电，先备份运行配置，并通过 SWD 备份两个配置页。保存一份基线，重启核对基线参数和关闭状态。修改可区分的候选参数，分别在擦除、数据写入和提交前切断逻辑供电，恢复后应读取完整的旧配置。提交完成后切断供电，恢复时应读取新配置。记录各次断电的实际阶段。验证两页均无有效记录时能回到默认状态并保持关桥，再恢复备份、重启并复核参数和表节点。[配置页与提交规则](config-format.md)

## 阅读结果和记录实测证据

| 文件 | 用途 |
| --- | --- |
| `result.json` | 查看 `checks`、`error`、`metrics`、`events` 以及本轮读回的 `runtime_parameters`。 |
| `status.csv` | 按主机时间和工况标签查看状态、累计错误和多圈位置。多圈位置为 `position_whole` 加 `position_turn`。 |
| `trace.csv` | 用板上 `tick` 和 `result.json` 中的 `info.tick_hz` 分析按动作分组的录波。相邻时间差须处理 32 位回绕。`position` 是单圈值。 |
| `tables.csv`、`can.csv` | 分别保存补偿表的量化值、尺度和解码值，以及 CAN 请求的应答。 |

CSV 有对应数据时才生成。用 `phasechord.exe --cli analyze build/bench/P3-001/trace.csv` 查看各动作的录波统计。命令默认使用 170 MHz。若 `result.json` 中的 `info.tick_hz` 为其他值，以 `--tick-hz` 传入计数频率（Hz）。

串口实时录波时，`result.json` 的 `trace_actions` 按动作记录请求分频 `requested_decimation`、实际分频 `decimation` 和丢样数 `sample_gaps`。分频被提升或出现丢样时，`resolution_limited` 为 `true`。检查瞬态峰值和关断时序时，使用与所需时间分辨率相符的外部测量。[实时录波与旧版板上录波协议](protocol.md#实时录波)

`result` 为 `pending` 且退出码为 0，表示没有失败项，仍有实测或分辨率不足的项目需要确认。将实测值、仪表波形、测量条件和判定与试验目录一起归档。`result` 为 `fail` 时，查看失败项和 `error`。带电试验异常时，工具尝试发送急停。确认桥输出已关闭后，再按 `events` 中的写入记录恢复参数。
