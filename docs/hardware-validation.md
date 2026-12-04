# 按任务验证驱动板与电机

单板基本运行、板型验收和算法版本验证分别记录。当前 PCB 素材尚未实物核对，也没有可据此声明通过的实板验收记录。首次上板从断电检查、固件准备及首次人工供电测量开始，不需要先学习 P0–P6；它们只保留为兼容阶段与历史标识。软件自动检查不能代替实际电平、门极时序、过流阈值或机械误差的独立测量。

接通主功率前，固定电机、给运动部件留足行程，并准备限压限流电源和独立断电手段。探头须满足测点的电压与共模范围。带运动的试验须确认电源能承受制动回馈。失去通信或无法确认桥已关断时，直接切断台架电源。引脚和测量口径见[板卡参考](hardware-reference.md)。

> [!CAUTION]
> 板图和落点来自工程 PCB 与原理图映射，不是已核对的实物接线依据。新增 C1/C20/C72 供电候选没有可靠外露接触点时只显示区域，不用焊盘中心补造精确表笔终点；六路 Vgs 候选的网络与接触点缺失不能被省略。未确认供电范围、限流或适用采样/保护证据时，禁止对应带电步骤。普通准备勾选、板上 ready 或模拟成功都不能解锁这些条件。[板卡参考与原理图](hardware-reference.md)、[工程图与使用条件](../desktop/README.md#查看硬件测试引导)

## 按目的选择任务

Issue 16 的 Release/LTO 余量对照、峰值锁存首拍检查与分段计时查询按[快环提交余量](fast-loop-experiments.md#上板顺序)执行；该试验不替代下述板型及保护验收。

[共用任务目录](../desktop/assets/hardware_guide/tasks.json)定义单板、板型和算法任务，任务引用独立测量场景，不在 GUI 和 CLI 各维护一套接线或判据。目录加载器检查稳定 ID、依赖、PCB 身份、元件/引脚/焊盘/网络引用和参考端限制。[目录校验](../desktop/src/hardware_guide/guide_catalog.cpp)、[会话与证据](../desktop/src/hardware_guide/guide_session.cpp)

| 目的 | 顺序或前提 | 结论边界 |
| --- | --- | --- |
| 首次上板 | 断电检查 → 固件准备 → 首次供电/静态关桥 → 识别、静态采样、手转编码器 → 校零、采样可信及保护准备 → 相线断开的单项 PWM/故障 | 不因供电读数或软件故障注入通过就允许电机转动 |
| 电机基础调试 | 接电机锁轴测 R/L；松轴校准换相或编码器；重新锁轴验证正负小电流及停机 | 按电流模式结束，或按需继续位置保持和小幅定位；两个模式独立显示 |
| 板型验收 | 按供电、采样、PWM/保护、锁轴、可转动、行程、CAN 和受控掉电条件分组取证，记录各测项的 `mechanical.bench_id` | 按各任务已测工况汇总同板卡/固件与当前装配证据，不要求所有阶段等于当前台架；独立仪表、参数及批准仍核对 |
| 指定信号与异常排查 | 直接查任务或场景；前置未过仍可查看位置和原因 | 能查看不等于允许执行，不自动清故障或触发动作 |
| 继续测试与换机 | 先核对关桥、身份、装配、固件及参数；换机要求适用板卡电气验收，不要求新电机先完成整套验收 | 受变更影响的基础前置、校准及电机证据逐项复验；板卡准入不代替动作许可，未知状态不自动续跑 |
| 算法试验与对照 | 基本控制已验证，再选研究变量、激励和观测量，保留同工况基线 | 不强制执行所有性能研究，分析差值不自动说明候选更好 |

![硬件能力与电机基础调试按依赖进行；按需算法试验复用任务、录波和证据，结论分别记录](artifacts/phasechord-motor-use-full-workflow.drawio.svg)

[全流程图](artifacts/phasechord-motor-use-full-workflow.drawio.svg)是范围总览，不是自动连续执行脚本。每次受控动作前都要检查当前准入；独立仪表及版本证据不能被软件状态替代。

## 首次供电测量

`power.first-dcbus` 在同一台架准备下逐项记录五路供电、静态电流、六路 Vgs 及安全结束，共 13 个测项；可只重测目标项，不覆盖其他记录。上电、换探头和断电均是人工操作。

| 测项 | 测量端 | 参考端 | 定位状态 |
| --- | --- | --- | --- |
| DCBUS | C1.1 / e2 · DCBUS | C1.2 / e3 · PGND | 工程候选区域，外露接触点待核对 |
| 5V | C20.2 / e18 · 5V | C20.1 / e19 · GND | 工程候选区域，外露接触点待核对 |
| VCC | C27.1 / e11 · VCC | C27.2 / e12 · GND | 复用逻辑供电场景，实物仍未核对 |
| VCCA | C21.1 / e11 · VCCA | C21.2 / e12 · GND | 复用 ADC 参考场景，实物仍未核对 |
| 驱动供电 VGS | C72.2 / e18 · VGS | C72.1 / e19 · GND | 工程候选区域，外露接触点待核对 |

1. 断电核对板卡版本、器件方向、母线明显短路、接线极性、GND/PGND 连接与各供电来源。仅 SWD 供电不设为必经步骤，先验证供电能力、反灌和 VCCA 行为。
2. 从维护者确认的配置取得允许母线范围、上电限流、静态电流上限及各轨/六路 Vgs 容差；未确定时不能进入对应带电操作。`Power_24V` 等工程名称不是允许的上电电压，限流不能防止过压。
3. 人工上电并记录设定/实测电压、电流和限流状态。异常电流、保护动作、异常发热或异味时立即独立断电。
4. 使用各测项自己的参考端记录 DC 电压；GND/PGND 不随意共接。高侧 Vgs 是浮动栅源测量，使用适用的手持万用表或差分/隔离探头，核对电压及共模范围，禁用普通接地示波器地夹。接触或夹具变更前先关桥，按台架要求断电。
5. 六路静态 Vgs、静态电流和安全结束缺任一必要证据时，整个任务不能通过。静态 Vgs 不能证明上电/复位瞬态、互补或关断延迟；相端平均电压只能粗查占空比与相序。

[批准配置示例](../desktop/assets/hardware_guide/approval.example.json)故意留空并设为未批准，不从 3.3 V、5 V 或 VGS 标称值自动生成容差。缺阈值/读数为待补证据，越限为失败，不能确认关桥则中止/状态未知。板型证据不足时，只能由维护者限定研发工况，不能把单板运行结论当保护通过。

## 阶段与供电边界

![每轮独立选择一个阶段：P0 和 P1 保持输出关闭，P2 隔离电机，P3 和 P6 锁轴，P4 和 P5 按动作准备行程；带电入口须满足限压限流、固定和独立断电条件](artifacts/op-validation-stages.drawio.svg)

[查看原图（SVG，可放大）](artifacts/op-validation-stages.drawio.svg)

这张图说明兼容 CLI 的阶段边界，不是首次上板依赖路线。旧阶段是显式选择的批次，内部仍可连续包含多个动作；换探头、补抓波形或重测一项时使用单项入口，不让 P2/P5 批次替代逐项准备。选择功率试验前，先核对适用的供电、采样与保护证据。`--power` 只是允许本轮使能输出，不能证明台架安全。P5 的 R/L 要保持轴静止，扫转和补偿对照则要留出运动空间；P6 的 Flash 掉电检查是另行断开主功率的人工试验，不属于图中的 CAN/扫频动作。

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

1. 断开主功率，按已经验证的逻辑供电方式经 SWD 烧录固件；不能假定仅 SWD 供电适用于所有板卡。记录构建提交和 Debug/Release 类型，检查 map 文件中应用区和 RAM 的占用，确认应用没有占用配置页。[烧录和调试](build.md#烧录和调试板卡) [内存布局](hardware-reference.md#内存布局)
2. 基线使用 20 kHz。运行 P0，核对器件 ID、`sysclk_hz`、`tick_hz`、采样频率和错误计数。记录实际芯片的器件号和修订号，并用适合的探头或时钟输出测量 HSE 与系统时钟。标称时钟为 25 MHz HSE 和 170 MHz SYSCLK。
3. 测量逻辑供电和 ADC 参考电压。用示波器观察上电、SWD 复位及启动后的 IDLE，确认 FD6288 的六路 HIN/LIN 均为低，状态保持 `pwm=0`、`armed=0`。

### P1 电流采样与编码器

1. 保持 PWM 关闭且转子静止。按台架允许的噪声填写 `p1.max_zero_noise_a`，运行 P1。校零后按提示缓慢转轴并反向，两次经过编码器零点，核对 `position_whole`、`position_turn`、方向和噪声。
2. 对 A/B/C 相分别施加已知正负电流，用参考电流表标定并用其他电流点复核有符号增益。逻辑 A/B/C 对应物理桥臂 C/B/A。C 相独立 ADC 供停机诊断，控制中的 C 相电流由 A/B 重建。测出三相共用的线性区，将最小和最大码写入 `adc_min_counts` 和 `adc_max_counts`，确认零点及噪声仍在有效窗内。复测温升后的偏置、增益和线性区。
3. 用逻辑分析仪记录 SPI 的两次 16 位事务。测量 CS 下降到首个 SCK、末个 SCK 到 CS 上升、两帧之间的高电平及整次采集的持续时间。对预取构建，核对稳定采样时 `encoder_prefetched=1`，记录预取相对下一采样沿的余量。用受控刺激检查丢帧、校验错误、失磁和恢复时的 `encoder_valid`、错误计数和关桥状态。失去位置连续性后须重建机械参考。[参考点与软限位](bringup.md#使用运动限位)、[快环对照](fast-loop-experiments.md#上板顺序)

可用 `capture` 记录 PWM 关闭时的零电流和已知电流。下例测 A 相，第二次采样前由参考电流表确认注入的电流和方向。`--amps` 使用参考电流表的带符号读数。

```powershell
phasechord.exe --cli capture --port COM5 --seconds 5 --out build/bench/P1-zero
phasechord.exe --cli capture --port COM5 --seconds 5 --out build/bench/P1-a-positive
$referenceCurrent = Read-Host "参考电流表读数（A，带符号）"
phasechord.exe --cli gain --zero build/bench/P1-zero/status.csv --known build/bench/P1-a-positive/status.csv --phase a --amps $referenceCurrent
```

`gain` 返回 `gain_a_per_count` 和可用 `command` 发送给板卡的命令。工具要求两段样本的 ADC 码均有效。写入后用独立电流点核对换算值。

当前固件通过 `status.raw`、`raw_valid` 和 `current_valid` 核对 ADC 码及换算有效性，增益计算使用上例的 `status.csv`。C 相只在关桥时独立更新；原始码可读不代表电流换算有效。返回 `trace_adc=1` 的旧固件仍可使用工作台[实时示波](../desktop/README.md#实时示波)，当前固件已移除该数据通道。[电流线性窗测试](../phasechord/tests/board/measurement_test.c)

### P2 PWM 时序与故障关桥

1. 保持电机与功率级隔离。检查逻辑极性后，根据实测母线、电流增益和台架限流设置板上参数和 `trip_current_a`。从中性占空比开始，按 `p2.duties` 选择占空比，再以 `--power` 运行 P2。
2. 用示波器核对六路互补关系和实际门极死区。确认三相新占空比在 `info.pwm_latch_mode` 所示边沿统一生效，每个 PWM 周期采样一次。默认锁存在下一峰值，同拍谷底为可选对照。测量采样孔径与模拟前端的建立窗口，记录采样到 PWM 提交的最小余量。
3. 捕获 P2 注入缺 ADC、缺 SPI、未及时提交和软件 break 时的六路波形，记录关断延迟。确认故障锁存、输出变低。恢复采样后，确认故障依旧锁存。工具在关桥且采样恢复后尝试 `clear`，并在恢复超时内等待固件接受。清除后状态应回到 `idle`，输出保持关闭。串口 `status.fault_tick` 是轴首次锁存故障所用样本的 TIM2 采样计数，实物关断时刻以探头为准。[故障记录实现](../phasechord/src/motor/axis_controller.cpp)、[样本时间戳测试](../phasechord/tests/motor/axis_controller_test.cpp)
4. 在同一隔离台架上，分别用独立模拟激励跨过 COMP1 和 COMP3 的阈值，记录对应的电流及阈值到六路关断的延迟。两比较器检测 A/B 路模拟电压向上越限，其他相位及方向须有独立的保护依据。在无主功率的测试中，还可经调试器确认 HardFault、BusFault 等处理程序清除 MOE 并保持关桥，之后须复位恢复。

`inject spi` 丢弃本拍的编码器结果，用于检查 TIM2 CC2 对缺帧的关桥。异步构建还需单独验证接收 DMA 未按时完成时的 TIM2 CC4 关桥。可在无主功率的故障试验中受控地阻止接收 DMA 完成，记录下一采样沿的关桥和故障锁存，区分两种注入的记录。[板层注入](../phasechord/src/board/g431_io.c)、[编码器预取截止](../phasechord/src/board/encoder_spi.c)

### P3 电流阶跃、限压与停机

1. 用适合预期力矩的夹具锁住电机轴。确认实测相 R/L、极对数、方向、换相偏置、母线及限流均已配置，校零和电流增益均已核对。以 20 kHz 为基线。根据夹具选择小幅的 `p3.step_a`、短时的 `p3.saturation_a`、稳态 Iq 和峰值 Id 阈值，以及允许的限压恢复误差。根据电流与 `stop_ramp_a_s` 设置 `p3.stop_timeout_s`。
2. 以 `--power` 运行 P3，用 `status.csv` 核对正负向稳态电流、限幅标志和提交余量；用外部示波器与适用的电流探头记录上升沿、纹波、过冲及限压恢复。检查 `voltage_limited` 曾置位，降回小电流后解除限压且 Iq 恢复。当前固件不经串口提供快环波形，CLI 中依赖波形的峰值与瞬态检查保持 `pending`，按对应判据补充外测记录。
3. 用示波器确认 `stop` 的电流斜坡和停机后的六路低电平，另存 `status.csv` 中的关桥状态。在单独一轮检查台架急停和物理关断延迟。低频状态轮询不能证明两次查询间没有电流尖峰，也不能给出实际关断延迟。

对照电阻、电感或反电势前馈时，保持电机、夹具、供电、绕组温度和试验动作一致，每轮只改一项。电感交叉项和反电势项需要可控的同转速、同负载工况。用 `compare` 对照同名动作。`iq_positive`、`iq_negative`、`saturation` 和 `controlled_stop` 分别对应两向阶跃、限压和停机。[单动作试验和记录对照](developer-workflow.md)

### P4 位置与速度

1. 用独立力矩基准测得电机轴 Kt，按相电流峰值填写。核实机械方向、行程、位置增益、速度和力矩限值。按夹具可用行程选择 `p4.move_turns`、`p4.speed_turns_s`、`p4.hold_s` 和判定阈值，确保正反位置区间与后续持续转动均有机械余量。
2. 以 `--power` 运行 P4。检查位置保持漂移、正反相对移动、正反低速和停止后切换到零电流模式时的 Iq 峰值。用独立的角度与速度基准核对方向、跨圈连续性和跟踪误差。另选一轮在驻留时施加已知小外扰，记录最大偏差、恢复时间和残余误差。
3. 当前固件不提供移动录波；对照跟踪波形或辨识机械参数须使用独立采集，不能用低频 `status.csv` 替代。兼容旧固件时，`p4.move_trace_decimation` 可设为 1 至 500 的整数，设为 0 跳过录波。旧实时流按 `p4.hold_s` 截取动作窗口，实际分频至少为 400；v3 缓存保存每次动作的前 64 点。两种历史录波的移动标签均为 `position_forward` 和 `position_reverse`，并包含 `velocity_ref`、`acceleration_ref` 和 `position_error`。[惯量与摩擦辨识](mechanics.md)

对照轨迹或惯量前馈时，保持负载和轨迹限值一致，用 `compare --action-label` 选择同一方向的标签。

若需试验外部力矩前馈，填写非零的 `p4.torque_ff_nm`。工具在两次定位动作后施加一次有符号力矩。幅值上限为 `torque_limit_nm` 与 `Kt × current_limit_a` 的较小值。`p4.torque_ff_hold_s` 取 0.1 至 0.5 秒。根据夹具余量设置 `p4.torque_ff_max_travel_turns`，且该值不得超过 `p4.move_turns`。工具在前馈施加及撤回后监视主机采样的位移。使用台架限位和独立断电手段处理两次主机采样之间的失控风险。

另选一轮验证机械参考、软限位和跟随误差。先停机设参考，保留足够机械余量，再从两方向小步接近软件边界。检查跟随误差超限后的锁存与关桥。[参考点、软限位与跟随保护](bringup.md#使用运动限位)

### 保留试转的首次故障

试转保护、停机被拒或上位机失联时，先按台架流程确认输出安全。输出未知时，使用独立断电手段。在 `clear` 或重启前保存完整的 `info` 和 `status` 应答。工作台已重新取得设备连接时，可用 `phasechord.exe --cli command --via-gui status` 读回状态。记录 `state`、`pwm`、`armed`、`fault` 和 `board_fault`，以及首次轴故障的 `fault_cycle`、`fault_tick`、`fault_ia`、`fault_ib` 和 `fault_encoder`。[串口协议](protocol.md)、[首次故障锁存](../phasechord/src/motor/axis_controller.cpp)

| 状态值 | 排查方向 |
| --- | --- |
| `fault=1`、`board_fault=2` | 板层报告编码器 SPI 传输失败或超期。检查片选、DMA 和下一采样沿前的完成余量。 |
| `fault=1`、`board_fault=3` | SPI 事务已完成，编码器结果仍无效。对照偶校验和磁通不足计数。 |
| `fault=6` | 远程命令超时。对照链路和工作台事件的时间顺序。 |
| `fault=9` | 急停是当前锁存的首个轴故障。对照操作者或工作台的急停记录。 |

对照同一轮试转前后的计数。`spi_errors` 统计驱动记录的传输失败，包括错过预取截止点。板层因缺帧锁存 `board_fault=2` 时，该计数可能保持原值，例如 `inject spi` 丢弃本拍结果。`parity_errors` 统计每个偶校验失败的包，重读恢复后仍保留这次计数。`magnet_errors` 统计通过校验且报告磁通不足的包。需要区分重读结果时，用与板上固件对应的 ELF 符号定位 `retry_counters`，通过只读 SWD 查询 `parity_retries`（已启动重读）、`parity_recovered`（重读有效且按时发布）和 `parity_retry_no_budget`（原截止前余量不足）。[编码器错误和重读实现](../phasechord/src/board/encoder_spi.c)、[只读内存探测](build.md#烧录和调试板卡)

工作台收到 `stop` 拒绝后读取 `status`。已锁存故障且读回确认关桥时，界面保留原故障码。首次读回无法确认关桥时，工作台尝试急停并复核，仍无法确认时显示输出未知。试转保护栏识别小写 `fault` 状态及非零故障码。[试转停机确认](../desktop/src/hardware_guide/guide_spin_session.cpp)、[保护栏](../desktop/src/hardware_guide/guide_spin_panel.cpp)

### P5 校准与补偿

1. 按所选校准项准备静止或可自由转动的台架，设定实测极对数和允许的激励电压、电流与速度。[单轴校准](calibration.md)
2. 在 `p5.calibrations` 选择要执行的项目，为各项设置 `*_timeout_s`，再以 `--power` 运行 P5。用独立量具核对 R/L、换相偏置、编码器误差和齿槽补偿效果。若校准失败，检查故障原因和关桥状态，并读回参数确认原有有效结果。
3. `p5.compare_compensation` 默认启用，会运行正反向低速动作。只校准时设为 `false`。需要对照时填写速度、持续时间和停机超时，给持续转动留足行程。各轮保持同一负载、温度和运动条件。用 `tables.csv` 核对量化及跨圈连续性，用独立的角度或力矩基准查低速纹波、保持误差和温漂。`p5.cancel_resistance_calibration` 可检查测阻时执行停机后的关桥。
4. 在独立限流下，以相同绕组、母线和温度复测固定电压、目标电流两种电阻校准。`result.json` 的 `metrics.r_windows` 保存最近一次电阻校准的两档电流和电压。对照 `cal status`，检查响应不足或正交电流异常时的退出和结果保留。[测阻参数与诊断](calibration-source.md#相电阻)
5. 每个成功校准先在 RAM 生效；某项失败不会回滚之前已成功的项目。P5 不会自动执行 `save`。复核后，在 IDLE 下手动保存，重启并读回关键参数、使能位和表节点，检查 PWM 保持关闭。[结果生效与保存边界](calibration.md#复核并保存结果)

预取构建进入校准时，确认同拍同步读取且 `encoder_prefetched=0`，编码器和位置在模式切换时保持有效。校准结束并完成预热后，确认重新采用预取。应用校准结果时可能暂停采集并重建位置参考，结合采样状态判断连续性变化。[校准切换](architecture.md#从电流指令到-pwm)

### P6 CAN 超时、扫频与掉电恢复

1. 用适合预期力矩的夹具锁住电机轴。按试验限流填写 `p6.step_a`、`p6.hold_s` 和 `p6.stop_timeout_s`。如测 CAN，连接已终端匹配的 500 kbit/s 经典 CAN 总线和适配器，检查配置中的 `can_node_id`，按期望负载和命令超时填写 `p6.can_load_hz`。例如，已安装 PCAN 驱动且使用第一条 USB 通道时运行以下命令。

   ```powershell
   phasechord.exe --cli run P6 --port COM5 --profile build/bench-profile.json --out build/bench/P6-001 --power --can-interface pcan --can-channel PCAN_USBBUS1
   ```

   省略两个 CAN 参数时，工具仅运行扫频，CAN 检查标为 `pending`。启用 CAN 后，核对总线占用、心跳停止后的关桥与锁存、物理断线和 Bus-Off 恢复。用总线分析仪和示波器记录最后一帧到实际关桥的时间。[CAN 帧格式和恢复行为](protocol.md#can-协议)

2. 对照 20、30、40 kHz 下的同一电流阶跃。实测载波、最后一次采样到谷底的窗口、最大 ISR 用时、最小提交余量、纹波、输入输出功率和温升。完成扫频后工具恢复原频率。若被中断，先确认停机，再读回 `pwm_hz` 和其他改动项。
3. 单独验证 Flash 掉电。断开主功率，保留可控的逻辑供电，先备份运行配置，并通过 SWD 备份两个配置页。保存一份基线，重启核对基线参数和关闭状态。修改可区分的候选参数，分别在擦除、数据写入和提交前切断逻辑供电，恢复后应读取完整的旧配置。提交完成后切断供电，恢复时应读取新配置。记录各次断电的实际阶段。验证两页均无有效记录时能回到默认状态并保持关桥，再恢复备份、重启并复核参数和表节点。[配置页与提交规则](config-format.md)

## 实板走查与误导记录

当前完成的是软件构建、主机/模拟设备和 GUI/CLI 回归；尚未取得本板供电、接触点、采样/保护和实际运动的走查证据。以下步骤只能在对应供电范围、仪器、采样/保护和台架已经确认后实测。不能为了走查而关闭这些阻塞，也不能把模拟结果记为实板通过。

| 场景 | 操作者走查与应有结果 | 必须保存的证据 |
| --- | --- | --- |
| 首次入口 | 不学习 P0–P6，找到当前任务、阻塞和下一步 | 入口/提示、人工板卡标识、PCB与固件来源 |
| 供电任务 | 同一准备逐项记录，确认五轨、静态电流、六 Vgs 和安全结束；候选点未核对保持限制 | 批准范围、仪器/表笔、点与参考、读数及实际接线照片 |
| 单项 PWM/故障 | 换探头时不自动输出，独立确认后只执行一项；能只补抓目标波形 | 命令/时限、参数、外部波形、关桥与故障现场 |
| 夹具与接线切换 | 先确认停机并按台架要求断电，再锁轴/松轴/留行程 | 实际机械与相线条件、本次准备声明、适用采样保护证据 |
| 取消与断联 | 已确认关桥的取消与未知分开；未知先独立断电，新连接核对再人工继续 | 中断点、停机状态、新读回、差异/复验范围和原历史 |
| 保存与重启 | 独立保存后人工重启，以全部标量及两张表的实际读回为通过依据 | 保存前后完整配置、重启声明、实际读回及差异 |
| 算法对照 | 每次一个研究变量、同工况重复，动态前馈须有实际速度/加速度 | 基线/候选、原 attempt、采样覆盖、分析与独立判据 |

每次走查记录操作者目的、页面/任务/测项、实际条件、预期与观察、错误提示、遗漏的信息、重复操作、独立安全处置和附件路径。问题记录须区分“模拟回归发现”与“实板发现”，并说明是否阻止带电或使证据不充分。先保留原证据，再修提示或重测，不能覆盖失败现场。

## 按候选固件复测电流环

已确认本板供电、采样、保护和锁轴条件后，可用参数化入口重复正、负电流动作。它复用已有配置、就绪查询、`trial iq-step` 和关桥命令，不改变控制算法、保护限值或带电准入。备份使用已有 `config backup` 的完整文件，读回使用离线 `config diff` 按固件精度比较参数和表。工具应用测试配置到 RAM，结束时只在确认无故障 idle 后恢复本轮开始前的 RAM 配置，不执行 `save`。[配置备份与恢复](developer-workflow.md#备份与换机)、[复测入口](../desktop/tools/retest.py)

从仓库根目录先保存计划，替换端口、路径和数值为本轮已核对的条件：

```powershell
python desktop/tools/retest.py --cli-exe phasechord.exe --elf phasechord/build/Release/phasechord.elf --config before.json --port COM5 --direction both --amps 0.05 --max-iq-error-a 0.02 --max-id-a 0.03 --out build/retest
```

默认不打开串口、不烧录，只在输出根目录下新建时间戳目录，保存输入副本、SHA256 和动作计划。用户按[烧录步骤](build.md#烧录和调试板卡)自行烧录并记录实际 ELF 的 SHA256、校验日志和板卡，再用相同输入在上述命令后加 `--execute --power` 执行。`--direction` 可选 `positive`、`negative` 或 `both`；`--amps` 是正的幅值。时长、受控停机超时及 CLI 子进程超时分别用 `--hold-s`、`--timeout-s`、`--command-timeout-s` 指定。

每轮创建独立目录，保留旧结果，包括失败或中断的结果：

| 记录 | 用途 |
| --- | --- |
| `inputs/candidate.elf`、`inputs/configuration.json` | 保留实际候选文件、完整测试配置和对应 SHA256 |
| `configuration-before.json`、`configuration-applied.json`、`configuration-after.json` | 查看开始前、应用后的全量读回和可完成时的恢复验证 |
| `action-positive/`、`action-negative/` | 保留既有 CLI 的动作结果、状态采样和可用录波 |
| `logs/` | 每条 CLI/OpenOCD 子进程的完整 stdout、stderr，包含只读身份及关桥查询 |
| `result.json` | ELF 与 CLI 文件 SHA、执行器版本、板端身份、方向、参数、命令退出状态、关桥、恢复及待补证据 |

`execution=passed` 只表示本轮软件动作与收尾完成；缺独立波形和实际安装关联证据时，`acceptance` 仍为 `pending`。板端提交号与 `Release` 身份不能区分同提交下的未提交 ELF，因此记录的候选 SHA 不能单独证明板上正在运行该文件，`flash.installation_verified` 保持 `false`，应结合用户烧录记录复核。外部证据和人工验收结论追加保存，不覆盖自动结果。

动作、传输、关桥或恢复失败返回非零，完整或部分结果仍归档。UID 不符、开始前已有输出或身份查询失败时，预检拒绝，不启动本轮写入或急停既有动作。本轮已开始配置应用或动作后的失败会尽力请求停机，并在新 CLI 连接上读回状态；未确认 `pwm=0`、`armed=0` 时标记未知。故障或通信未知时不自动清故障、复位或恢复参数，先按现场条件独立关断，再用保留的完整备份人工恢复。

需要在失败后读取已锁存的诊断数据时，加 `--probe-address` 和 `--probe-words`，地址由同一候选 ELF 的符号表确定；OpenOCD 可用 `--openocd` 指定，默认沿用 `OPENOCD` 和现有配置。工具委托 `ocd.ps1 probe` 读取 SRAM/CCM，不暂停或复位。连接失败后可以单独重读并把日志追加到该轮附件；运行中多字读取的非原子性也应记录。

每次比较保持 ELF、板卡、实际配置、方向、采样频率和台架条件可追溯。首次 PWM 提交、最小余量和超期计数需在同一固件与配置下测量；锁轴电流的峰值、纹波和超调仍由独立示波器补证。静态链接检查通过不能替代这些测量。[Release 检查范围](build.md#检查-release-快环产物)、[软件模拟回归](../desktop/tests/tools/retest_test.py)

## 阅读结果和记录实测证据

| 文件 | 用途 |
| --- | --- |
| `result.json` | 查看 `checks`、`error`、`metrics`、`events` 以及本轮读回的 `runtime_parameters`。 |
| `status.csv` | 按主机时间和工况标签查看状态、累计错误和多圈位置。多圈位置为 `position_whole` 加 `position_turn`。 |
| `trace.csv` | 仅有录波的旧固件或模型数据生成。用板上 `tick` 和 `result.json` 中的 `info.tick_hz` 分析按动作分组的录波。相邻时间差须处理 32 位回绕。`position` 是单圈值。 |
| `tables.csv`、`can.csv` | 分别保存补偿表的量化值、尺度和解码值，以及 CAN 请求的应答。 |

CSV 有对应数据时才生成。当前固件的试验记录保留低频状态、动作与故障结果，波形证据使用另行归档的示波器文件。对已有 `trace.csv` 的旧固件或模型记录，用 `phasechord.exe --cli analyze build/bench/P3-001/trace.csv` 查看各动作的录波统计。命令默认使用 170 MHz。若 `result.json` 中的 `info.tick_hz` 为其他值，以 `--tick-hz` 传入计数频率（Hz）。

兼容旧固件的串口实时录波时，`result.json` 的 `trace_actions` 记录请求/实际分频、丢样和采集覆盖。`resolution_limited` 为 `false` 不证明证据足够：实际最大样点间隔、丢样、激励开始/结束覆盖都须满足判据；低速 status 轮询不能证明短时峰值或关断延迟。已观察越限仍为失败，未观察到峰值不能据此判合格。检查这些指标时，使用与所需分辨率相符的独立外测。[历史录波协议](protocol.md#实时录波)

`result` 为 `pending` 且退出码为 0，表示没有失败项，仍有实测或分辨率不足的项目需要确认。将实测值、仪表波形、测量条件和判定与试验目录一起归档。`result` 为 `fail` 时，查看失败项和 `error`。严格单项路径另外记录执行终态、参数读回与停机证据；旧阶段的异常急停只是尽力写出，不能当作关桥确认。通信失步后不拿迟到应答证明停机，不自动清除、续跑或保存。先独立断电并在新连接上核对身份、参数和关桥，再明确选择恢复或重测。
