# UART 和 CAN 协议

当前固件的 `info` 应答包含 `"fw": 4`、`"uart_stream": 1`、`"trace_stream": 0`、`"trace_adc": 0` 和 `"can_isotp": 1`。`fw` 表示协议号，构建身份由 `build_revision` 和 `build_type` 给出，能力按对应字段判断。串口与 CAN ISO-TP 管理通道均支持命令应答、状态查询和配置传输，经典 CAN 实时帧用于轴控制和状态反馈。串口精简遥测由前台组帧，在显式开启后推送。电流环高频波形使用外部示波器测量。[连接板卡并查询固件](bringup.md)

## 串口命令

USART1 使用 921600 baud、8N1（启用 8 字节硬件 FIFO）。命令为一行可打印 ASCII，最多 127 个字符，以 CR 或 LF 结束。命令区分大小写，参数用空格分隔。每条命令返回一行 JSON，`ok` 表示命令是否被接受。普通命令应答期间等待回复后再发下一条命令；开启 `stream on` 后，固件在前台空闲时连续推送 `$` 开头的精简遥测帧。[串口收发](../phasechord/src/communication/console.c)、[命令解析](../phasechord/src/communication/command.c)

工作台的 `--cli command` 屏蔽启动、运动、直接 PWM、带电校准、故障注入和音频注入。台架带电动作通过带超时和停机流程的试验命令执行。[校准](calibration.md)、[电流阶跃](developer-workflow.md)、[实板验证](hardware-validation.md)

下表的尖括号内是命令参数。

| 命令 | 行为 |
| --- | --- |
| `help`、`info`、`status` | 查看命令、固件信息或运行状态，含锁存的首个故障现场。 |
| `timing status`、`timing reset` | 只读查询诊断分段 DWT 最大值，或在 IDLE、关桥且未 armed 时清零统计。关闭分段计时的构建查询返回 `enabled=false`，复位返回 `timing_disabled`。详见[计时口径](fast-loop-experiments.md#分段计时)。 |
| `ready <动作>` | 查询 `open_loop`、`current`、`position`、`impedance`、`r`、`l`、\`commutation\`、\`encoder\` 或 `cogging` 等的就绪状态，返回 `ready` 和首个阻塞原因 `reason`。闭环与校准动作自协议 v3 起支持；`info.ready_pwm` 为 `1` 时支持 `ready pwm`；`info.open_loop` 为 `1` 时支持 `ready open_loop`（不要求编码器及 R/L/换相标定，仅要求停机空闲、电压模式采样与门极故障正常）；`info.tone` 为 `1` 时还支持 `ready tone`。 |
| `zero` | 在 IDLE 且实际零电流时启动三相零偏采集。每相取 128 个连续有效点，C 相在无无效样本时约需 128 ms。 |
| `gain <相> <增益>` | 写入带符号的增益，单位为 A/count。相名为 `a`、`b` 或 `c`。 |
| `get <键>`、`set <键> <值>` | 读取或更新标量。写入限 IDLE，成功后应用到 RAM。见[参数键和单位](config-format.md#标量顺序与单位)。 |
| `save`、`load`、`defaults` | 在 IDLE 保存 RAM 到 Flash、从 Flash 加载到 RAM 或把 RAM 恢复为默认参数。无有效页时 `load` 应用默认值并返回失败。 |
| `cfg <操作>` | 分块传输当前或默认的完整配置。见[串口配置传输](config-format.md#串口配置传输)。 |
| `start open_loop`、`open_loop <电压> <电频率Hz>` | 在满足 `ready open_loop` 前提后启动连续开环旋转电压矢量（`open_loop` 态，初始电压和电频率为 0，不强制编码器有效），再设置 q 轴开环电压幅值（`>= 0`，受母线电压与 `min_duty` 约束）和带符号电频率 `elec_hz`。 |
| `start current`、`iq <安培>` | 启动零 Iq 目标的电流模式，再设置目标。 |
| `start position` | 启动配置选定的外环，速度参考取零。从当前位置建立位置目标。串联外环缺少有效位置增益或移动限速时，以零速直控启动。 |
| `start impedance` | 在机械参考与闭环前提满足后，显式进入零初始增益/前馈的阻抗模式；设定可通过串口 `impedance` 或经典 CAN `0x100 + node` 更新。 |
| `impedance <q> <omega> <kp> <kd> <tau_ff>` | 在 `impedance` 态下以 SI 浮点原子替换五字段目标并刷新看门狗；返回 JSON 回执（含 `ok`、状态、故障、`q`/`omega`/`iq` 与 `valid` 数组，拒收时附原因）。详见[阻抗协议](impedance-control.md)。 |
| `move <圈数>`、`velocity <圈每秒>` | `move` 相对实测位置移动。串联位移要求移动限速大于零且低于硬超速阈值。串联定速直接给速度环设定目标，给定绝对值须低于硬超速阈值。单外环按规划速度推进位置参考，定速绝对值超过硬超速阈值时拒绝。两者共用轨迹加速度，单位以电机轴为准。[外环选择与增益](servo-source.md#位置外环) |
| `ref <sine\|tri\|chirp> <pos\|vel> ... [ff=0\|1]`、`ref ff <0\|1>`、`ref stop` | 在 `position` 运行态下启动或更新外环 1 kHz 参考曲线（正弦、梯形速度三角或末频连续保持的线性扫频；均含 0.4 s C² 汉宁软起振并校验峰值速度与软行程）。`ref ff` 在线开关速度、摩擦与惯量前馈，`ref stop` 保持位置闭环并停止参考推进。 |
| `reference <圈数>`、`motion` | 在 IDLE、关桥且编码器有效时，把当前实测位置赋为给定机械坐标。用 `motion` 读取机械参考、规划速度和加速度、跟随误差。 |
| `torque_ff <牛米>` | 写入位置模式的外部力矩前馈，受配置力矩上限和最终 Iq 限值约束。输入零取消。 |
| `ping` | 刷新远程电流、位置或开环命令时限，默认 500 ms。 |
| `stop` | 按 `stop_ramp_a_s` 降低闭环 Iq 目标后关桥。重复发送会继续当前斜坡。直接 PWM 测试、开环运行和校准会立即取消并关桥。 |
| `estop`、`clear` | 立即关桥并锁存急停，或在故障源排除且采样有效后清故障回到 IDLE。 |
| `pwm <A占空比> <B占空比> <C占空比> <毫秒>` | 直接 PWM 测试。占空比取 `min_duty` 至 `1 - min_duty`，时长为 1 至 10000 ms 的整数，到期自动关桥。 |
| `cal <动作>`、`cal status` | 启动有时限的带电校准，或读取最近一次 R 的低、高两档窗口与本轮 R/L 测量阶段的运动诊断。标定动作见[单轴校准](calibration.md#执行单项校准)。 |
| `inject <故障>` | 输出运行时注入一次缺采样（`adc`）、缺编码器读数（`spi`）、计算超期（`overrun`）或软件 break（`break`）。 |
| `tone <通道> <赫兹> <伏特> <毫秒>`、`tone play <序列> <伏特>`、`tone stop` | 沿 q 轴叠加定时长正弦电压，让电机发声；空闲时会开桥。`tone play` 播放内置提示音，`tone stop` 让全部通道提前释放。见[音频注入](#音频注入)。 |
| `table <表名> <索引>` | 读取 `encoder` 或 `cogging` 表中 0 至 255 号量化节点及尺度。 |
| `telemetry <status\|on\|off>` | 查询或开关 CAN `100 ms` 周期状态广播（`0x280 + node`，上电默认关闭；`status.can_telemetry` 同步报告当前状态）。 |
| `stream <status\|on [Hz]\|off>` | 查询或开关 USART1 前台精简遥测推流（`on` 默认 200 Hz，范围 1 至 500 整数 Hz），开启后在前台空闲时推送 66 字节 `$` 帧，不占用快环中断；状态枚举同步识别 `"impedance"` 与 `"tone"`。 |

UART 和 CAN 启动闭环时都启用远程命令超时。已接受的电流、运动和力矩设定，以及心跳，会刷新时限。查询状态期间时限照常递减。`tone` 和 `tone stop` 不刷新时限，播放期间仍须按时发送心跳。校准和直接 PWM 测试分别使用校准总时限和指定时长。校零或校准结果应用完成后，轴才接受下一次启动。[轴请求实现](../phasechord/src/motor/axis.cpp)、[轴状态机](../phasechord/src/motor/axis_controller.cpp)

### 固件信息与就绪

`info` 保留原有字段，并追加以下构建身份与能力信息：

| 字段 | 含义 |
| --- | --- |
| `build_revision` | 每次构建查询 HEAD 得到的 12 位提交号；无法取得 Git 信息时为 `unknown`。未提交改动不会改变这个值。 |
| `build_type` | 构建类型，如 `Debug`、`Release` 或带分段计时的 `Release-diagnostic`。 |
| `ready_pwm` | 数值 `1` 表示支持 PWM 就绪查询。不能仅凭 `fw=4` 假定该能力存在。 |
| `can_impedance`、`can_impedance_version`、`serial_impedance` | `1` / `1` / `1` 表示支持经典 CAN 阻抗 v1、921600 串口 `impedance` 命令、`ready impedance` 与 `start impedance`。报文精度与串口 JSON 格式见[阻抗协议](impedance-control.md)。 |
| `open_loop` | 数值 `1` 表示支持连续开环模式（`ready open_loop`、`start open_loop`、`open_loop` 及 `status.state = "open_loop"`）。 |
| `uart_stream` | 数值 `1` 表示支持串口开关式精简遥测推流（`stream status\|on [Hz]\|off`）。 |
| `tone` | 数值 `1` 表示支持 `tone` 各命令、`ready tone`、`status.tone` 字段、`tone` 轴状态和 CAN 操作码 12。 |
| `ref_curve` | 数值 `1` 表示支持外环 1 kHz 参考曲线命令 `ref`、`ref ff` 与 `ref stop`。 |
| `trace_stream`、`trace_adc` | 当前均为 `0`，不支持串口实时录波及 ADC 扩展。旧固件返回 `1` 时才适用下文的历史录波协议。 |
| `pwm_latch_mode` | `same_valley` 或 `next_peak`，表示本构建的 CCR 锁存边沿。 |
| `pwm_latch_offset_ticks`、`pwm_cutoff_offset_ticks` | 采样捕获到锁存、提交截止点的 TIM2 ticks；未成功配置时为 0。 |
| `defer_position_outer`、`cache_modulation`、`cordic_blocking_read`、`control_profile` | 本构建的外环后置、调制系数缓存、CORDIC 直接阻塞读和分段计时开关，布尔值。 |
| `encoder_async` | 本构建的编码器预取开关，布尔值，默认 `true`。本拍实际使用的采集方式见 `status.encoder_prefetched`。 |
| `cordic_precision_cycles` | CORDIC 精度周期数，5 或 6。 |

提交或切换源码版本后，增量构建会自动刷新提交身份，不需要仅为此重新运行 CMake 配置。身份未变化时不改写私有生成头。记录固件时同时保留协议号、构建提交与类型；`unknown` 不能当作可识别的版本，需补充实际烧录来源。[身份生成](../phasechord/cmake/build_revision.cmake)、[info 应答实现](../phasechord/src/motor/axis_observation.cpp)

`ready pwm` 不执行输出，不检查尚未提供的占空比与时长。Controller 查询复用原 PWM 请求的状态前提，不强加 R/L 或换相校准；前台还报告适用的板层开桥阻塞。原 PWM 请求的参数范围、受理回复及实际保护路径不变，因此请求可受理与当前实际可开桥是不同事实。[PWM 查询与受理回归](../phasechord/tests/motor/axis_pwm_ready_test.cpp)、[只读应答与容量回归](../phasechord/tests/communication/axis_observation_test.cpp)

就绪查询不会清故障、启动轴或刷新远程闭环时限。`ready=true` 不等于具体命令参数合法，也不代表供电、接线、采样增益、机械条件或保护已经实板验收；带电动作仍须具备相应台架条件与证据。[实板验证边界](hardware-validation.md)

### 音频注入

`tone` 把正弦电压加到电流环的 q 轴电压前馈上，电机绕组和转子充当扬声器。音频电压与其他前馈一起经过电压圆限幅和积分回算，限压时不会让电流环积分饱和。共 4 个通道（0 至 3），各自计时，输出求和。对正在发声的通道再发 `tone` 会改写它，相位和包络保持连续。起音和释放各约 2 ms。[发生器](../phasechord/src/motor/tone.hpp)、[受理条件](../phasechord/src/motor/axis_controller.cpp)

电流模式和位置模式下，音频叠加在正常控制上。轴空闲时收到 `tone`，固件按 `start current` 的全部前提开桥，进入 `tone` 状态，以 Iq = 0 的电流环发声，不加齿槽补偿；最后一个通道释放完后自动关桥回到空闲。`tone` 状态不接受 `iq`、`move` 等运动命令，也不受远程命令时限约束，时长上限 10 s 就是它的时限。`ready tone` 查询状态和空闲发声的开桥前提，不检查通道、频率、幅值和时长。

参数依次为通道、频率（Hz）、q 轴电压幅值（V）和时长（ms），通道和时长须为整数。固件按下表顺序检查，拒绝时 `error` 和 `reason` 给出首个不满足的条件。限值全部由已装载的配置推导。

| 条件 | 拒绝原因 |
| --- | --- |
| 轴处于电流模式、位置模式或 `tone` 状态，或空闲且满足电流模式的启动前提 | 非空闲时为 `tone_state`；空闲时为 `ready current` 的阻塞原因 |
| 通道为 0 至 3 | `tone_channel` |
| 频率在 100 Hz 至 `pwm_hz / 4` 之间 | `tone_frequency` |
| 时长为 1 至 10000 ms | `tone_duration` |
| 电压大于 0，且各通道幅值之和不超过可用相电压幅值的 25% | `tone_voltage` |
| 各通道电流纹波估计之和不超过 `(trip_current_a − current_limit_a) / 2` | `tone_current` |

求和时，被改写的通道取新旧幅值的较大者，其余通道取各自当前的幅值。可用相电压幅值为 `((1 − 2·min_duty)·bus_voltage_v − 2·deadtime_comp_v) / √3`。12 V 母线、默认 `min_duty` 0.15、未启用死区补偿时约为 4.85 V，全部通道合计上限约 1.21 V。

受理后应答 `{"ok":true,"tone":{"channel":0,"hz":1000,"v":0.5,"ms":200,"ripple_a":0.0789}}`。`ripple_a` 是本通道按开环 RL 模型算出的电流纹波幅值 `V / √(R² + (2πf_eff·L)²)`，单位 A；其中旋转态按逆 Park 差频下边带取保守频率 `f_eff = max(0, f_tone − |f_elec|)`（静止时 `f_eff = f_tone`）。它是估计值，不是上界：闭环模型中，环路延时让 1 kHz 的纹波比估计高约 4%，受理时只用一半过流余量来覆盖这类偏差。实际纹波须按[实板验证](hardware-validation.md#音频注入)测量。

`tone play <序列> <伏特>` 在通道 0 上依次播放内置序列 `startup`、`done` 或 `alert`，每个音用同一电压。开始前基于同一份通道/电角频率快照在控制锁外检查全部音符，任一参数越限时返回该原因并保持原播放状态；未知序列返回 `tone_melody`。通过预检后，前台按时间逐个提交音符，每个音仍按上表受理，音符之间不关桥。已被受理的新 `tone`、`tone stop`，以及让音提前静音的 `stop` 或故障，都会结束序列；被拒绝的单音命令不会打断当前序列。固件不会自行播放提示音。[序列](../phasechord/src/motor/tone_sequence.hpp)、[预检](../phasechord/src/motor/axis_controller.cpp)

闭环中 `stop`、急停、故障和远程命令超时都会立即静音，不走释放；`tone` 状态下 `stop` 立即关桥，未及开桥即收到 `tone stop` 时直接退回空闲，不再请求使能。`tone stop` 对已起音通道走释放，`tone` 状态下释放完再关桥。低于 `current_bandwidth_hz` 的音会被电流环抵消一部分，音量下降。20 kHz 下占空比每格约为母线电压的 1/4250，12 V 时约 3 mV，幅值接近这个量级的音会被量化掉。

### 状态字段

| 字段 | 含义 |
| --- | --- |
| `fresh` | 板层采样在运行，最近一次有效触发距查询时刻少于三个 PWM 周期。 |
| `raw_valid`、`current_valid`、`adc_range` | 原始转换有效标志、标定后电流可用标志及 ADC 码线性窗。C 相的原始数据只在关桥时更新。 |
| `encoder_prefetched` | 数值 `1` 表示本拍发布了上一拍预取的编码器结果。同步读取或缺帧时为 `0`。读数是否可用由 `encoder_valid` 给出。 |
| `position_whole`、`position_turn`、`velocity` | 最近一次实际编码器观测时刻的位置整数圈数、单圈小数和机械速度（圈/s）。两项位置相加得到多圈位置。 |
| `position_valid`、`continuity_losses` | 位置有效标志和位置连续性丢失次数。连续性中断或重新配置后，多圈位置起点重新建立。 |
| `voltage_limited`、`current_limited` | 电压和电流限幅标志。 |
| `fault`、`board_fault` | 轴和板层各自的故障码，见下文故障码表。 |
| `fault_cycle`、`fault_tick`、`fault_ia`、`fault_ib`、`fault_encoder` | 轴首次锁存故障所用样本的拍号、TIM2 计数、A/B 相电流与编码器原始码。在 `fault` 非零时作为当前锁存现场解释。 |
| `state` | 轴状态字符串：`"idle"`、`"current"`、`"position"`、`"calibration"`、`"fault"`、`"pwm_test"`、`"stopping"`、`"open_loop"`（枚举值 `7`）、`"impedance"`（枚举值 `8`）或 `"tone"`（枚举值 `9`）。开环态保留 A/B 电流采样检测、硬件 break、软件过流跳闸、远程超时看门狗以及编码器有效时的超速保护；不因无编码器而阻断输出。 |
| `tone` | `1` 表示任一通道正在发声或释放。 |
| `vq` | 送入逆 Park 的 q 轴电压，播放时包含音频分量。 |

字段和枚举定义见[串口应答实现](../phasechord/src/motor/axis.cpp)、[轴状态与故障](../phasechord/src/motor/axis_controller.hpp)和[板层采样与故障](../phasechord/src/board/g431_io.h)。

### 故障码

`status.fault` 表示轴首次锁存的原因，成功清故障后归零。后续急停保留已锁存的首因。`fault=1` 时结合 `board_fault` 区分板层原因。普通 `stop` 在轴已故障时返回 `ok=false`，关桥状态通过 `status.pwm` 和 `status.armed` 核对。[请求与首因锁存](../phasechord/src/motor/axis_controller.cpp)

| `fault` | 含义 |
| --- | --- |
| 0 | 无轴故障 |
| 1 | 板层故障 |
| 2 | 采样或 A/B 电流换算无效 |
| 3 | 编码器或位置估计无效 |
| 4 | 软件过流 |
| 5 | 超速 |
| 6 | 远程命令心跳超时 |
| 7 | 控制计算失败，或未被板层分类的开桥、PWM 提交失败 |
| 8 | 校准失败 |
| 9 | 急停 |
| 10 | 持续跟随误差 |

| `board_fault` | 含义 |
| --- | --- |
| 0 | 无板层故障 |
| 1 | A/B ADC 采样缺失、无效、越界或拍号不符 |
| 2 | 编码器 SPI 传输失败或未在截止前完成 |
| 3 | 编码器偶校验失败或磁通密度不足 |
| 4 | PWM 提交超期、截止处理迟到或开桥时序错误 |
| 5 | TIM1 硬件 break |

`fault=1, board_fault=2` 可能来自传输、DMA 或预取截止中的不同路径。比较本轮 `spi_errors`、`parity_errors` 和 `continuity_losses` 的增量，再按同一 ELF 的诊断记录细分。偶校验错误计数也包含随后被重读恢复的坏包。[保留试转的首次故障](hardware-validation.md#保留试转的首次故障)

### 精简串口遥测推流

发送 `stream on`（或 `stream on <Hz>`，整数 1 至 500，默认 200 Hz）后，固件在前台 `Console_Poll` 读取到串口 RX 环空闲、无待发命令回复且 UART TX DMA 空闲时，按 `TIM2` 硬件节拍采样 `Observe()` 无锁快照并推送一行 66 字节精简帧，不触碰 20 kHz 快环中断也不占用串口/CAN 共用 `ReplyBuffer`。发送 `stream off` 即停止推流；与 `@` 历史录波帧不同，`$` 帧由串口收发层自动分流，不影响同步 JSON 命令交互。

每行由 `$`、64 个无填充标准 Base64 字符和 LF 组成（共 66 字节），解码后的 48 字节按小端布局，前 46 字节为载荷，末 2 字节为 CRC-16/CCITT-FALSE：

| 字节偏移 | 类型 | 字段与说明 |
| --- | --- | --- |
| 0 | `uint32` | `tick`，优先取采样 `TIM2` 捕获计数，未运行时回落当前 `TIM2->CNT`。 |
| 4、5、6、7 | `uint8` | `state`、`fault`、`board_fault`、`flags`（位 0–7 依次为 `pwm`、`fresh`、`encoder_valid`、`current_limited`、`voltage_limited`、`outer_cascade`、`reference_valid`、`position_valid`）。 |
| 8、12、16 | `int32`、`float32`、`float32` | `position_whole`（圈）、`position_turn`（圈）、`velocity`（圈/s）。 |
| 20、24 | `float32` | `reference_velocity`（圈/s）、`position_error`（圈）。 |
| 28、32、36、40 | `float32` | `iq`、`iq_ref`、`id`（A）与 `vq`（V）。 |
| 44 | `uint16` | `seq`，递增帧序号（每次开启归零）。 |
| 46 | `uint16` | 前 46 字节的 CRC-16/CCITT-FALSE。 |

详见[帧定义](../phasechord/src/communication/stream_wire.h)。

### 实时录波

本节仅供读取旧固件和历史记录。当前固件已删除录波缓存、触发、编码及串口推流路径，`trace` 命令不再受理。`status` 仍可读取最近一次控制结果和故障统计；轮询数据不能证明电流上升沿、高频峰值或实际关断延迟。

旧固件的 `info` 返回 `"trace_stream": 1` 时，`trace start <分频>` 从下一拍开始发送。`trace arm <分频>` 等待固件接受 `iq`、`move`、`velocity`、`torque_ff`、`stop`、`estop`、`pwm` 或带电 `cal` 请求，再从下一拍开始。CAN 上对应的轴请求也会触发录波。分频取 1 至 10000 的整数，小于 400 时固件上调至 400。成功应答中的 `trace` 为 `"start"` 或 `"arm"`，`decimation` 为实际分频，`tick_hz` 为时间戳频率（Hz）。默认 20 kHz PWM 下，分频 400 对应 50 个样本/s。

![旧固件的采样中断只保留最新待发样本，UART DMA 在传帧发完后优先应答，工作台分流并完整缓存已收到的样点](artifacts/data-live-trace.drawio.svg)

[查看原图（SVG，可放大）](artifacts/data-live-trace.drawio.svg)

旧固件的采样中断按分频发布到一个最新单样本槽，新样本会覆盖尚未取走的旧样本。前台取样后在控制锁外计算 CRC 并编码 Base64。UART DMA 空闲时优先处理命令应答，再取录波帧；已开始发送的帧会发完。

发送 `trace stop` 停止录波采集、取消等待触发并清空待发样本，应答中的 `trace` 为 `"stop"`。该命令可重复调用。

每个样本行由 `@`、88 个标准 Base64 字符和 LF 组成，共 90 字节。解码后的 66 字节按下表排列，多字节字段使用小端序，浮点值使用 IEEE 754 binary32。

| 字节偏移 | 类型 | 字段与单位 |
| --- | --- | --- |
| 0、4 | `uint32` | `tick` 为 ADC 触发的 TIM2 捕获值，`cycle` 为 PWM 周期计数。 |
| 8、12、16、20、24 | `float32` | `ia`、`ib`、`id`、`iq`、`iq_ref`，电流和 Iq 目标，单位 A。 |
| 28、32、36 | `float32` | `da`、`db`、`dc`，轴状态缓存中的三相占空比指令。正常提交后，比较值在谷底生效，晚于本拍电流采样。 |
| 40 | `float32` | `position`，单圈机械位置的小数部分，单位为圈。 |
| 44、48、52、56 | `float32` | `velocity` 和 `velocity_ref` 为实测与规划速度（圈/s），`acceleration_ref` 为规划加速度（圈/s²），`position_error` 为实测减规划的位置误差（圈）。 |
| 60、61、62、63 | `uint8` | `state`、`fault`、`voltage_limited`、`current_limited`，分别为轴状态、轴故障和两个限幅标志。 |
| 64 | `uint16` | 前 64 字节的 CRC-16/CCITT-FALSE。 |

当 `info` 也返回 `"trace_adc": 1` 时，可用 `trace start_adc <分频>` 开始录波，应答中的 `trace` 为 `"start_adc"`。扩展帧保留上表的前 64 字节，在偏移 64、66、68 处追加 A、B、C 相的 `uint16` ADC 原始码，再在偏移 70 处写入前 70 字节的 CRC。整行由 `@`、96 个 Base64 字符和 LF 组成，共 98 字节。原始码范围为 0–4095，`0xffff` 表示没有有效转换。C 相只在关桥期间更新，开桥或待开桥时在录波中标为缺测。`trace start`、`trace arm` 仍使用 90 字节帧，两种格式均用 `trace stop` 停止。

主机按 32 位无符号差值计算相邻 `tick` 的间隔，再除以 `tick_hz` 得到秒。工作台将相邻 `cycle` 的无符号差与 `decimation` 比较，差值不等时在图中断开。[帧格式与 CRC](../phasechord/src/trace/trace_stream_wire.h)、[历史帧解码](../desktop/src/wave/wave_stream.cpp)

工作台在本机缓存通过校验的样本；完整缓存指已收到的样点，不会补回板上覆盖或链路丢失的点。暂停跟随、移动时窗和清除缓存都由工作台处理，采样会继续；缓存满时淘汰最旧的样点。显示减点只改变绘制坐标，游标与窗口内分析仍使用完整样点。[工作台实时示波](../desktop/README.md#实时示波)、[帧校验](../desktop/src/wave/wave_stream.cpp)、[缓存与时轴](../desktop/src/wave/wave_page.cpp)、[绘制与游标](../desktop/src/wave/wave_plot.cpp)

### 旧版板上录波

协议 v3 的板上缓存保存 64 点，采满即停。它用 `trace arm <分频>` 或 `trace start <分频>` 启动采集，实际分频等于请求值。等待 `status` 返回 `"trace_ready": 1` 和 `"trace_count": 64` 后，用 `trace get <索引>` 查询 0 至 63 号样本，每个样本返回一行 JSON。部分旧版 v4 固件支持上述实时录波；当前 v4 固件两种方式均不支持。[在工作台下载旧版录波](../desktop/README.md#读取旧固件的板上录波)

## CAN 协议

阻抗扩展另使用 `0x100 + node` 设定五字段、`0x180 + node` 返回位置/速度/Iq，旧帧地址和语义保留；旧实时帧增加操作码 `13` 显式启动阻抗模式。固定量程、位序、受理和有效位见[经典 CAN 单轴阻抗控制 v1](impedance-control.md)。

板卡使用经典 CAN，速率为 500 kbit/s，节点号取 `can_node_id`，默认 `1`，范围为 1 至 127。协议只接收本节点的 11 位标准 ID、8 字节的数据帧。总线需要终端匹配。

| 方向 | 标准 ID | 字节 0–3 | 字节 4–7 |
| --- | --- | --- | --- |
| 主机到板卡 | `0x200 + node` | 操作码、`0`、`0`、`0`；操作码 12 例外，见下文 | 有限的 IEEE 754 小端 `float32` 参数。无参数时填零。 |
| 板卡到主机 | `0x280 + node` | 轴状态、轴故障、请求操作码、是否接受（`0` 或 `1`） | 当前测得的 Iq，小端 `float32`，单位为 A。 |

| 操作码 | 动作 | 操作码 | 动作 |
| ---: | --- | ---: | --- |
| 0 | 查询状态 | 6 | 启动位置模式 |
| 1 | 斜坡停机 | 7 | 清故障 |
| 2 | 急停 | 8 | 心跳 |
| 3 | Iq（A） | 9 | 速度（圈/s） |
| 4 | 相对位置（圈） | 10 | 将当前位置设为已知参考（圈） |
| 5 | 启动电流模式 | 11 | 外部前馈力矩（N·m） |
| 12 | 音频注入（Hz） | 13 | 启动阻抗模式 |

操作码 12 的字节 1 至 3 依次为通道、幅值和时长，float32 为频率。幅值每格 10 mV，时长每格 10 ms，最长 2.55 s；幅值为 0 表示停止全部通道，此时其余字段忽略。受理条件与串口 `tone` 相同，回执只有接受位，不带拒绝原因和纹波估计。它不刷新远程命令时限。轴状态字节的 `9` 表示 `tone` 状态、`8` 表示 `impedance` 状态、`7` 表示 `open_loop` 状态。

帧通过格式检查后，固件尝试发送命令应答。周期状态广播默认关闭；经 `telemetry on` 开启后（`status.can_telemetry` 为 `1`），无 ISO-TP 待发且未等待重配时约每 `100 ms` 另发一帧周期状态，断电/重启后恢复为关闭。周期状态和成功的状态查询应答的操作码均为 `0`，接受位均为 `1`。显式发往 `0x200 + node` 的实时命令回执始终开启。轴状态和故障字段分别使用 `AxisState` 和 `AxisFault` 的数值。发送 FIFO 满时丢弃待发送帧并累计错误。[帧解析](../phasechord/src/communication/can_protocol.c)、[总线收发](../phasechord/src/communication/can.c)、[轴状态枚举](../phasechord/src/motor/axis_controller.hpp)

反馈帧遇到瞬时发送错误或仲裁失败时由 FDCAN 自动重传。前台轮询发现实时回执队头自入队满 100 ms 后，申请取消该帧的后续重传，避免断线期间积压旧反馈；ISO-TP 管理分片按 250 ms 回收，避免软件会话超时后仍占住发送队列。已在总线上的帧仍可能完成。取消仅作用于 FIFO 队头，逐个等待外设释放槽位，不阻塞命令处理。发送错误和帧过期仍累计到诊断计数，重传不会重新执行轴命令。[传输实现](../phasechord/src/communication/can.c)、[回归测试](../phasechord/tests/communication/can_transport_test.c)

发生 Bus-Off 后，固件每隔约 100 ms 尝试重新同步。若轴已因远程超时锁存，恢复通信后仍需显式清故障和启动。验证 CAN 负载、错误恢复和超时关桥的方法见[硬件验证](hardware-validation.md)。

### CAN 管理通道（ISO-TP）

经典 CAN 在同一总线上另设标准 ISO 15765-2（ISO-TP，Normal Addressing，8 字节标准帧，不足部分填 `0x00`）管理通道，承载与串口相同的 ASCII 命令与 JSON 应答。实时控制通道优先使用 `RX_FIFO0`（Filter 0 精确接收 `0x200 + node` 与 `0x100 + node`），管理通道使用 `RX_FIFO1`（Filter 1 仅收 `0x300 + node`），前台每轮优先处理最多三帧实时命令，再服务管理通道。

| 方向 | 标准 ID | 流控 / 容量约束 |
| --- | --- | --- |
| 主机到板卡 | `0x300 + node` | 单条 ASCII 命令不含换行，最长 127 字节；板卡接收配置 `BS = 2`、`STmin = 0 ms`，`N_Cr` 超时 `250 ms`。 |
| 板卡到主机 | `0x380 + node` | 返回单条不含换行的 JSON 应答（缓存上限 `1536` 字节），支持 `SF` 及多帧 `FF/CF` 传输，`N_Bs` 流控超时 `250 ms`。 |

- **互斥应答缓存**：串口与 CAN 管理通道共用同一块静态 `1536` 字节 JSON 应答缓存（`ReplyBuffer`）。串口正在发送应答时，收齐的 CAN 命令延后分派；CAN 命令执行或 ISO-TP 多帧应答发送期间，延后串口待处理命令与错误报告。
- **错误与溢出应答**：ISO-TP 接收到的命令行语法无效、非可打印 ASCII 或为空时返回 `{"ok":false,"error":"invalid command"}`；单条应答超过 `1536` 字节时返回 `{"ok":false,"error":"reply overflow"}`。
- **延迟切换节点地址**：通过 CAN 修改 `can_node_id` 时，固件先发送完当前节点下的配置应答并等待发送 FIFO 排空（或最长 `100 ms` 保护等待），随后再把 Filter 0/1 切换为新 `can_node_id`。
- **能力探测**：固件在 `info` 中返回 `"can_isotp": 1` 表示支持该管理通道。`FDCAN1` 启用自动重传并配置 2 组标准滤波器；发生 Bus-Off 时会同步复位 CAN ISO-TP 收发状态。
