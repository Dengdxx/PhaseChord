# UART 和 CAN 协议

当前固件的 `info` 应答包含 `"fw": 6`。`fw` 表示协议号，构建身份由 `build_revision` 和 `build_type` 给出。串口与 CAN ISO-TP 管理通道均支持命令应答、状态查询和配置传输；CAN 总线由持久参数 `can_fd` 选择轻量双模式——默认 CAN FD（`can_fd=1`）支持实时控制、原生 float32 阻抗控制与 64B ISO-TP，经典 CAN 2.0（`can_fd=0`）支持 8B 实时控制与 8B ISO-TP（不开放阻抗控制）。串口精简遥测由前台组帧，在显式开启后推送。固件不再提供板上或串口实时录波，电流环高频波形使用外部示波器测量。[连接板卡并查询固件](bringup.md)

## 串口命令

USART1 使用 921600 baud、8N1（启用 8 字节硬件 FIFO，配合 512 字节循环 DMA 接收缓冲）；由 [串口收发](../phasechord/src/communication/console.c) 直接读写 USART1 与 DMA1 通道 4/5 寄存器驱动，发送完成由前台轮询 DMA 完成标志释放缓冲，不产生发送中断。命令为一行可打印 ASCII，最多 127 个字符，以 CR 或 LF 结束。命令区分大小写，参数用空格分隔。每条命令返回一行 JSON，`ok` 表示命令是否被接受。普通命令应答期间等待回复后再发下一条命令；`!` 开头的音频流帧通过独立行缓冲绕过应答等待直接送入音频解码路径，开启 `stream on` 后固件在前台空闲时连续推送 `$` 开头的精简遥测帧，实时音频流激活期间另以 100 Hz 推送 `@` 水位反馈帧。[串口收发](../phasechord/src/communication/console.c)、[命令解析](../phasechord/src/communication/command.c)

工作台的 `--cli command` 屏蔽启动、运动、直接 PWM、带电校准、故障注入和音频注入。台架带电动作通过带超时和停机流程的试验命令执行。[校准](calibration.md)、[电流阶跃](developer-workflow.md)、[实板验证](hardware-validation.md)

下表的尖括号内是命令参数。

| 命令 | 行为 |
| --- | --- |
| `help`、`info`、`status` | 查看命令、固件信息或运行状态，含锁存的首个故障现场。 |
| `timing status`、`timing reset` | 只读查询诊断分段 DWT 最大值，或在 IDLE、关桥且未 armed 时清零统计。关闭分段计时的构建查询返回 `enabled=false`，复位返回 `timing_disabled`。详见[计时口径](fast-loop-experiments.md#分段计时)。 |
| `history status`、`history read <偏移> [条数]`、`history reset` | 诊断构建控制历史接口。`offset` 为 `[0, 65535]` 整数，`count` 可选且为 `[1, 6]` 整数（默认 `6`）。`status` 启用时返回 `capacity`(24)、`tick_hz`(170000000)、`count`、`total_written`、`dropped`、`frozen`、`freeze_axis_fault`、`freeze_board_fault`、`freeze_cycle`、`freeze_tick`、`generation`、`min_deadline_margin`（JSON 未暴露 `has_committed_margin`，无已提交样本时同为 `0`）、`crc32`（`"0x%08lx"`）与 16 项 `fields`；`read` 返回 `offset`/`count`/`total`/`total_written`/`frozen`/`generation` 与 16 元 `samples`（非有限浮点输出 `null`，`offset >= total` 返回 `ok:true`、`count:0`、`samples:[]`）；`flags` 位 0–7 依次为 `pwm_enabled`、`encoder_valid`、`current_valid`（仅 A/B 相）、`voltage_limited`、`current_limited`、`committed`、`tick_valid`、`prefetched`；`reset` 仅在 IDLE、关桥且未 armed 时清空并递增 `generation`（否则 `requires_idle_pwm_off`）。未启用时 `status` 返回 `enabled=false`，`read`/`reset` 返回 `history_disabled`；格式化溢出返回 `history_format`。`--via-gui` 允许 `status`/`read`，拦截 `reset`。详见[短时控制历史](fast-loop-experiments.md#短时控制历史)。 |
| `crash status`、`crash clear` | 读取或清除 `.noinit` RAM 中的跨复位异常记录（`ram_only=true`，不承诺断电保留）。`crash status` 读取启动期 `HAL_Init()` 后缓存并清除 `RCC->CSR` 的快照，无论是否有效均返回 `ok`、`valid`、`reset_reason`、`reset_flags`（位 0–6 依次为 `obl`/`pin`/`bor`/`soft`/`iwdg`/`wwdg`/`lpwr`；主原因优先级 `bor > lpwr > iwdg > wwdg > soft > obl > pin > unknown`；`flags==0` 即 `unknown` 与 `bor`/`lpwr` 均置 `ram_preserved=false` 并作废记录）、`ram_preserved`、`ram_only:true`。有效时另返回 `kind`（`nmi`/`hard_fault`/`mem_manage`/`bus_fault`/`usage_fault`/`error_handler`）、`frame_valid`（`error_handler` 或 `sp` 越界/未对齐时为 `false`）、十六进制字符串 `pc`/`lr`/`xpsr`/`sp`/`exc_return` 与故障寄存器（`cfsr`/`hfsr`/`dfsr`/`mmfar`/`bfar`/`afsr`/`shcsr`）、`bdtr_before`/`bdtr_after`/`outputs_disabled`（仅判 `(bdtr_after & (MOE\|AOE))==0`，`TIM1` 时钟未开时为 `true`）、`crash_reset_flags` 及 `build_revision`/`build_type`。`crash clear` 无状态限制，任意状态均清零记录并返回 `{"ok":true}`；`--via-gui` 允许 `status`，拦截 `clear`。 |
| `can_errors` | 只读查询上电以来的 CAN 错误计数及分类，任意状态可用。见[错误计数](#can-错误计数)。 |
| `ready <动作>` | 查询 `open_loop`、`current`、`position`、`impedance`、`pwm`、`tone`、`audio`、`r`、`l`、`commutation`、`encoder` 或 `cogging` 的就绪状态，返回 `ready` 和首个阻塞原因 `reason`。`ready open_loop` 不要求编码器及 R/L/换相标定，仅要求停机空闲、电压模式采样与门极故障正常。 |
| `zero` | 在 IDLE 且实际零电流时启动三相零偏采集。每相取 128 个连续有效点，C 相在无无效样本时约需 128 ms。 |
| `get <键>`、`set <键> <值>` | 读取或更新标量（含相电流增益 `gain_a`、`gain_b`、`gain_c`，单位 A/count）。写入限 IDLE，成功后应用到 RAM。写入 `inertia_kg_m2`、`friction_positive_nm`、`friction_negative_nm`、`friction_blend_turns_s` 或 `viscous_nm_s_per_turn` 时不重建控制器，写入成功或被拒绝都保留机械参考；`status.config_error` 为 1 时仍会整份重配。写入其余键后须重新建立机械参考。见[参数键和单位](config-format.md#标量顺序与单位)。 |
| `save`、`load`、`defaults` | 在 IDLE 保存 RAM 到 Flash、从 Flash 加载到 RAM 或把 RAM 恢复为默认参数。无有效页时 `load` 应用默认值并返回失败。 |
| `cfg <操作>` | 分块传输当前或默认的完整配置。见[串口配置传输](config-format.md#串口配置传输)。 |
| `start open_loop`、`open_loop <电压> <电频率Hz>` | 在满足 `ready open_loop` 前提后启动连续开环旋转电压矢量（`open_loop` 态，初始电压和电频率为 0，不强制编码器有效），再设置有符号 q 轴开环相电压（幅值受母线电压与 `min_duty` 约束）和带符号电频率 `elec_hz`。`elec_hz == 0` 静止开环下，`iq` 遥测发布 `2 ms` 全量快环样本的盒式均值，切换目标时清零重计。 |
| `start current`、`iq <安培>` | 启动零 Iq 目标的电流模式，再设置目标。 |
| `start position` | 启动配置选定的外环，速度参考取零。从当前位置建立位置目标。串联外环缺少有效位置增益或移动限速时，以零速直控启动。 |
| `start impedance` | 在机械参考与闭环前提满足后，显式进入零初始增益/前馈的阻抗模式；设定可通过串口 `impedance` 或 CAN FD `0x100 + node`（20 字节原生 float32）更新。 |
| `impedance <q> <omega> <kp> <kd> <tau_ff>` | 在 `impedance` 态下以 SI 浮点原子替换五字段目标并刷新看门狗；返回 JSON 回执（含 `ok`、状态、故障、`q`/`omega`/`iq` 与 `valid` 数组，拒收时由 `error` 给出原因）。详见[阻抗协议](impedance-control.md)。 |
| `move <圈数>`、`velocity <圈每秒>` | `move` 相对实测位置移动。串联位移要求移动限速大于零且低于硬超速阈值。串联定速直接给速度环设定目标，给定绝对值须低于硬超速阈值。单外环按规划速度推进位置参考，定速绝对值超过硬超速阈值时拒绝。启用正值 `position_filter_hz` 时，`move` 保持相对实测位置语义并经临界阻尼二阶参考滤波按实际 `dt` 平滑推进，且当 `trajectory_velocity_turns_s > 0` 时受该移动限速约束；未启用二阶滤波时按 `trajectory_accel_turns_s2` 加速，并按 `trajectory_decel_turns_s2`（为零时沿用 `trajectory_accel_turns_s2`）减速与计算制动距离，单位以电机轴为准。[外环选择与增益](servo-source.md#位置外环) |
| `ref <sine\|tri> <pos\|vel> <amp> <freq_hz> [bias] [ff=0\|1]`、`ref chirp <pos\|vel> <amp> <start_hz> <end_hz> <duration_s> [bias] [ff=0\|1]`、`ref ff <0\|1>`、`ref stop` | 在 `position` 运行态下启动或更新外环 1 kHz 参考曲线（正弦、梯形速度三角或末频连续保持的线性扫频；`bias` 仅在 `vel` 时接受，缺省 `ff` 默认 `1`；含 0.4 s C² 汉宁软起振并校验峰值速度与软行程）。`ref ff` 经 80 ms 线性斜坡在线开关速度、摩擦、粘滞与惯量前馈。`ref stop` 保持位置闭环减速退出：仅启用 `trajectory_accel_turns_s2` 时按 `trajectory_decel_turns_s2`（为 0 时沿用加速度）制动；仅启用正值 `position_filter_hz`（且非串联直控）时按 `delta = v0 / (2π · position_filter_hz)` 二阶滤波制动；两者同时配置时先按减速度算停距再走二阶滤波分支；都未配置时直接归零。详见[位置参考整形](servo-source.md#位置参考整形)。 |
| `reference <圈数>`、`motion` | 在 IDLE、关桥且编码器有效时，把当前实测位置赋为给定机械坐标。用 `motion` 读取机械参考、规划速度和加速度、跟随误差。 |
| `torque_ff <牛米>` | 写入位置模式的外部力矩前馈，受配置力矩上限和最终 Iq 限值约束。输入零取消。空闲时可预置，不会开桥；随后 `start position` 从首个外环拍起施加该力矩，用于带重力负载启动。执行 `stop`、发生故障、重建控制器的配置操作（如 `load`、`set pole_pairs`）或启动其他模式后清除，须重新预置；预置值没有超时。其余状态拒绝。[主控侧重力补偿接入](gravity-compensation.md) |
| `ping` | 刷新远程电流、位置或开环命令时限，默认 500 ms。 |
| `stop` | 按 `stop_ramp_a_s` 降低闭环 Iq 目标后关桥。重复发送会继续当前斜坡。直接 PWM 测试、开环运行和校准会立即取消并关桥。 |
| `estop`、`clear` | 立即关桥并锁存急停，或在故障源排除且采样有效后清故障回到 IDLE。 |
| `pwm <A占空比> <B占空比> <C占空比> <毫秒>` | 直接 PWM 测试。占空比取 `min_duty` 至 `1 - min_duty`，时长为 1 至 10000 ms 的整数，到期自动关桥。 |
| `cal <动作>`、`cal status` | 启动有时限的带电校准，或读取最近一次 R 的低、高两档窗口与本轮 R/L 测量阶段的运动诊断。标定动作见[单轴校准](calibration.md#执行单项校准)。 |
| `inject <故障>` | 输出运行时注入一次缺采样（`adc`）、缺编码器读数（`spi`）、计算超期（`overrun`）或软件 break（`break`）。 |
| `tone <通道> <赫兹> <伏特> <毫秒>`、`tone play <序列> <伏特>`、`tone stop` | 沿 q 轴叠加定时长正弦电压，让电机发声；空闲时会开桥。`tone play` 播放内置提示音，`tone stop` 让全部通道提前释放。见[音频注入](#音频注入)。 |
| `audio start <采样率Hz> <伏特> [q\|d] [最低频Hz]`、`audio stop`、`audio status` | 仅限 USART1：沿 `q` 轴（默认）或 `d` 轴开启/停止实时音频流播放，并查询当前缓冲与限制状态。`min_hz` 默认 `150.0`（范围 `100` 至 `pwm_hz / 4`）。见[音频注入](#音频注入)。 |
| `telemetry <status\|on\|off>` | 查询或开关 CAN `100 ms` 周期状态广播（`0x280 + node`，上电默认关闭；`status.can_telemetry` 同步报告当前状态）。 |
| `stream <status\|on [Hz [torque_ff]]\|off>` | 查询或开关 USART1 前台精简遥测推流（`on` 默认 200 Hz，范围 1 至 500 整数 Hz），开启后在前台空闲时推送 66 字节 `$` 帧，不占用快环中断；带 `torque_ff` 时改推 74 字节扩展帧，附带外部力矩前馈，须同时给出频率；状态枚举同步识别 `"impedance"` 与 `"tone"`。 |

UART 和 CAN 启动闭环时都启用远程命令超时。已接受的电流、运动和力矩设定，以及心跳，会刷新时限。查询状态期间时限照常递减。`tone`、`tone stop` 与 `audio` 命令均不刷新闭环远程命令时限，播放期间仍须按时发送心跳。校准和直接 PWM 测试分别使用校准总时限和指定时长。校零或校准结果应用完成后，轴才接受下一次启动。[轴请求实现](../phasechord/src/motor/axis.cpp)、[轴状态机](../phasechord/src/motor/axis_controller.cpp)

### 固件信息与就绪

`info` 保留设备/时钟标识，并给出以下协议版本与构建配置字段（`fw: 6` 在 `fw: 5` 基线之上升级为轻量 CAN FD / CAN 2.0 双模式，由 `can_fd` 控制：默认 `1` 为 CAN FD + BRS 1M/5M、64B ISO-TP 与 20B/16B 原生 float32 阻抗帧；`0` 为经典 CAN 2.0 1M、8B ISO-TP 与 8B 实时控制帧，不含阻抗帧；失败命令应答统一只返回 `"error"`，仅 `ready` 查询返回 `"reason"`）：

| 字段 | 含义 |
| --- | --- |
| `fw` | 协议版本号，当前为 `6`。 |
| `build_revision` | 每次构建查询 HEAD 得到的 12 位提交号；无法取得 Git 信息时为 `unknown`。未提交改动不会改变这个值。 |
| `build_type` | 构建类型，如 `Debug`、`Release`；当 `PHASECHORD_DIAGNOSTIC_BUILD`、`PHASECHORD_CONTROL_PROFILE` 或 `PHASECHORD_CONTROL_HISTORY` 任一为 `ON` 时追加 `-diagnostic`（如 `Debug-diagnostic`、`Release-diagnostic`）。 |
| `pwm_latch_mode` | `same_valley` 或 `next_peak`，表示本构建的 CCR 锁存边沿。 |
| `pwm_latch_offset_ticks`、`pwm_cutoff_offset_ticks` | 采样捕获到锁存、提交截止点的 TIM2 ticks；未成功配置时为 0。 |
| `defer_position_outer`、`cache_modulation`、`control_profile`、`control_history` | 本构建的外环后置、调制系数缓存、分段计时与短时控制历史开关，布尔值。 |
| `cordic_blocking_read` | 当前固件固定为 `true`（直接阻塞读取 CORDIC 结果）；保留该字段以区分可能报告 `false` 的旧版轮询固件。 |
| `encoder_async` | 本构建的编码器预取开关，布尔值，默认 `true`。本拍实际使用的采集方式见 `status.encoder_prefetched`。 |
| `audio` | 本构建的音频功能总开关（对应 `PHASECHORD_AUDIO`），布尔值，默认 `true`；为 `false` 时单音、提示音序列、`CAN_TONE` 与实时音频流全部编译裁剪。固件未省略该字段；旧版固件省略该字段时上位机按 `true` 处理。 |
| `cordic_precision_cycles` | CORDIC 精度周期数，5 或 6。 |

提交或切换源码版本后，增量构建会自动刷新提交身份，不需要仅为此重新运行 CMake 配置。身份未变化时不改写私有生成头。记录固件时同时保留协议号、构建提交与类型；`unknown` 不能当作可识别的版本，需补充实际烧录来源。[身份生成](../phasechord/cmake/build_revision.cmake)、[info 应答实现](../phasechord/src/motor/axis_observation.cpp)

`ready pwm` 不执行输出，不检查尚未提供的占空比与时长。Controller 查询复用原 PWM 请求的状态前提，不强加 R/L 或换相校准；前台还报告适用的板层开桥阻塞。原 PWM 请求的参数范围、受理回复及实际保护路径不变，因此请求可受理与当前实际可开桥是不同事实。[PWM 查询与受理回归](../phasechord/tests/motor/axis_pwm_ready_test.cpp)、[只读应答与容量回归](../phasechord/tests/communication/axis_observation_test.cpp)

就绪查询不会清故障、启动轴或刷新远程闭环时限。`ready=true` 不等于具体命令参数合法，也不代表供电、接线、采样增益、机械条件或保护已经实板验收；带电动作仍须具备相应台架条件与证据。[实板验证边界](hardware-validation.md)

### 音频注入

`tone` 把正弦电压加到电流环的 q 轴电压前馈上，电机绕组和转子充当扬声器。音频电压与其他前馈一起经过电压圆限幅和积分回算，限压时不会让电流环积分饱和。共 4 个通道（0 至 3），各自计时，输出求和。对正在发声的通道再发 `tone` 会改写它，相位和包络保持连续。起音和释放各约 2 ms。[发生器](../phasechord/src/motor/tone.hpp)、[受理条件](../phasechord/src/motor/axis_controller.cpp)

电流模式和位置模式下，音频叠加在正常控制上。轴空闲时收到 `tone`，固件按 `start current` 的全部前提开桥，进入 `tone` 状态，以 Iq = 0 的电流环发声，不加齿槽补偿；最后一个通道释放完后自动关桥回到空闲。`tone` 状态不接受 `iq`、`move` 等运动命令，也不受远程命令时限约束，时长上限 10 s 就是它的时限。`ready tone` 查询状态和空闲发声的开桥前提，不检查通道、频率、幅值和时长。

参数依次为通道、频率（Hz）、q 轴电压幅值（V）和时长（ms），通道和时长须为整数。固件按下表顺序检查，拒绝时 `error` 给出首个不满足的条件。限值全部由已装载的配置推导。

| 条件 | 拒绝原因 |
| --- | --- |
| 轴处于电流模式、位置模式或 `tone` 状态，或空闲且满足电流模式的启动前提 | 非空闲时为 `tone_state`；空闲时为 `ready current` 的阻塞原因 |
| 通道为 0 至 3 | `tone_channel` |
| 频率在 100 Hz 至 `pwm_hz / 4` 之间 | `tone_frequency` |
| 时长为 1 至 10000 ms | `tone_duration` |
| 电压大于 0，且全部活跃通道与音频流幅值之和不超过当前状态相压预算 | `tone_voltage` |
| 全部活跃通道与音频流电流纹波估计之和不超过当前状态纹波预算 | `tone_current` |

可用相电压幅值为 `((1 − 2·min_duty)·bus_voltage_v − 2·deadtime_comp_v) / √3`；安全预算由轴当前运行状态唯一决定（由固件与上位机共用实现推导）：
- **空闲独占（`idle`/`tone`，`Iq = 0`）**：全部通道（单音、和弦、提示音、实时流）共享可用相压的 **75%** 与 **`0.75 × min(current_limit_a, trip_current_a)`** 纹波上限（12 V 母线、默认 `min_duty` 0.15 时相压上限约 3.64 V）。
- **闭环叠加（`current`/`position`）**：共享可用相压的 **25%**（12 V 母线约 1.21 V）与 **`0.5 × (trip_current_a − current_limit_a)`** 过流余量。

受理后应答 `{"ok":true,"tone":{"channel":0,"hz":1000,"v":0.5,"ms":200,"ripple_a":0.0789}}`。`ripple_a` 是本通道按开环 RL 模型算出的电流纹波幅值 `V / √(R² + (2πf_eff·L)²)`，单位 A；其中旋转态按逆 Park 差频下边带取保守频率 `f_eff = max(0, f_tone − |f_elec|)`（静止时 `f_eff = f_tone`）。它是估计值，不是上界：闭环模型中，环路延时让 1 kHz 的纹波比估计高约 4%，因此闭环模式下只用一半过流余量来覆盖这类偏差。实际纹波须按[实板验证](hardware-validation.md#音频注入)测量。

`tone play <序列> <伏特>` 在通道 0 上依次播放内置序列 `startup`、`done` 或 `alert`，每个音用同一电压。开始前基于同一份通道/电角频率/状态快照在控制锁外检查全部音符，任一参数越限时返回该原因并保持原播放状态；未知序列返回 `tone_melody`。通过预检后，前台按时间逐个提交音符，每个音仍按上表受理，音符之间不关桥。已被受理的新 `tone`、`tone stop`，以及让音提前静音的 `stop` 或故障，都会结束序列；被拒绝的单音命令不会打断当前序列。固件不会自行播放提示音。[序列](../phasechord/src/motor/tone_sequence.hpp)、[预检](../phasechord/src/motor/axis_controller.cpp)

闭环中 `stop`、急停、故障和远程命令超时都会立即静音，不走释放；`tone` 状态下 `stop` 立即关桥，未及开桥即收到 `tone stop` 时直接退回空闲，不再请求使能。`tone stop` 对已起音通道走释放，`tone` 状态下释放完再关桥。低于 `current_bandwidth_hz` 的音会被电流环抵消一部分，音量下降。20 kHz 下占空比每格约为母线电压的 1/4250，12 V 时约 3 mV，幅值接近这个量级的音会被量化掉。

实时音频流（`audio start` / `audio stop` / `audio status`）仅通过 USART1 受理，支持 `q`（默认）或 `d` 轴注入，与 `tone` 共用上述按状态切换的安全预算，并额外叠加 `0.5 × current_limit_a` 持续 RMS 热限幅动态缩放增益（最低 `0.25` 倍）；输入采样率范围为 `4000..pwm_hz` Hz（当 `sample_hz == pwm_hz` 时走 1:1 零插值直出，上位机默认跟随当前 `pwm_hz`），高通估算频率 `min_hz` 范围为 `100..pwm_hz/4` Hz。SRAM 内置 1024 采样环形缓冲与 Q16 重采样器（256 采样预填充后起音，2 ms 起止包络，500 ms 无 `!` 帧看门狗自动停播）。921600 baud 串口安全带宽预检上限为线速的 85%（例如 20 kHz 下 PCM16 约占 68.6%，40 kHz 下仅支持 ADPCM/PCM8）。[实时音频播放](../phasechord/src/motor/audio_stream.hpp)

| 串口二进制帧 | 长度与封装 | 方向与频率 | 主要载荷 | 定义文件 |
| --- | --- | --- | --- | --- |
| `!` 音频数据帧 | 98 字节（`!` + 96 字符无填充 Base64 + `\n`，解码 72 字节 + CRC-16） | 上位机 -> 固件（连续推流） | 8 字节帧头（`codec`：`0=ADPCM`、`1=PCM8`、`2=PCM16`，`sample_count`、`seq`、ADPCM 初始状态、`flags`：`bit 0 = AUDIO_FRAME_FLAG_EOF`，末帧播完后自动 2 ms 淡出停播且不计欠载）+ 62 字节载荷（IMA-ADPCM 最多 125 采样，PCM8 最多 62 字节采样，PCM16 最多 31 个小端 `int16` 采样）；通过独立行缓冲接收，不等待指令应答 | [音频流线协议](../phasechord/src/communication/audio_stream_wire.h) |
| `@` 音频水位反馈 | 26 字节（`@` + 24 字符无填充 Base64 + `\n`，解码 18 字节，含 CRC-16） | 固件 -> 上位机（100 Hz，停播后补发收尾帧） | `buffered_samples`、`capacity_samples`（1024）、`last_seq`、`rx_packets`、`underruns`、`drops`、`state`、`flags`（激活/d轴/热限制/限压）与 `rms_gain_q12`；仅在串口应答与 `$` 帧空闲时发送 | [音频流线协议](../phasechord/src/communication/audio_stream_wire.h) |

使用 `-DPHASECHORD_AUDIO=OFF` 构建无音频固件时，上述单音、内置提示音序列、`CAN_TONE` 与 `!`/`@` 实时音频流及对应 SRAM 缓冲全部裁剪；此时 `info.audio` 返回 `false`，`ready tone`/`ready audio` 返回 `ready=false` 与 `reason="audio_disabled"`，串口 `tone`/`audio` 命令返回 `{"ok":false,"error":"audio_disabled"}`，`CAN_TONE` 拒绝受理。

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
| `tone` | `1` 表示任一 `tone` 通道或 `audio` 实时音频流正在发声或释放。 |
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

发送 `stream on`（或 `stream on <Hz>`，整数 1 至 500，默认 200 Hz；运行中重发会重置 `seq=0` 与节拍基准）后，固件在前台 `Console_Poll` 读取到串口 RX 环空闲、无待发命令回复且 UART TX DMA 空闲时，委托 `Axis_PollStreamFrame()` 按 `TIM2` 硬件节拍采样 `ObserveStream()` 16 B 投影快照（含短临界区补读优先级 0 故障与真实 MOE）并推送一行 66 字节精简帧，不触碰 20 kHz 快环中断也不占用串口/CAN 共用 `ReplyBuffer`。发送 `stream off` 即停止推流；`$` 帧由串口收发层自动分流，不影响同步 JSON 命令交互。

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

`stream on <Hz> torque_ff` 改推扩展帧：`$`、72 个 Base64 字符和 LF，共 74 字节，解码为 54 字节。偏移 0–45 与上表相同，其后为：

| 字节偏移 | 类型 | 字段与说明 |
| --- | --- | --- |
| 46 | `float32` | `torque_ff`，当前的外部力矩前馈设定（N·m），由串口 `torque_ff` 或 CAN 操作码 11 写入，在下一次外环计算时计入 Iq 目标。 |
| 50 | `uint16` | 保留，填零。 |
| 52 | `uint16` | 前 52 字节的 CRC-16/CCITT-FALSE。 |

不支持该选项的固件会拒绝命令，推流状态不变。再次发送不带 `torque_ff` 的 `stream on` 即恢复基本帧。

详见[帧定义](../phasechord/src/communication/stream_wire.h)。

### 实时录波与瞬态测量

当前固件（`fw: 6`）不提供板上录波缓存或串口实时示波器录波，`trace` 命令不受理；串口 `@` 帧现用于上报 `audio` 音频流的缓冲水位与增益限制遥测。`status` 仍可读取最近一次控制结果和故障统计；电流上升沿、纹波峰值与实际关断延迟须用外部示波器测量。[工作台波形分析](../desktop/README.md#查看并对照波形)

## CAN 协议

阻抗扩展使用 `0x100 + node`（20 字节原生 float32 五字段）与 `0x180 + node`（16 字节状态与三路测量反馈），仅在 `can_fd = 1`（CAN FD + BRS）模式下启用；实时命令与状态帧地址（`0x200 + node` / `0x280 + node`）和语义在 FD 与经典 2.0 两种模式下均可用。[CAN FD 单轴阻抗控制](impedance-control.md)

板卡通过配置项 `can_fd`（默认 `1`，Flash 配置 v5）切换两种互斥总线模式（同一总线上不可混用 2.0 与 FD 帧）：
- **CAN FD 模式（`can_fd = 1`，默认）**：ISO CAN FD（`FDCAN_FRAME_FD_BRS`），仲裁段 **1 Mbit/s**、数据段 **5 Mbit/s**（启用 BRS 与硬件 TDC），接收 `0x100+node` / `0x200+node` / `0x300+node` 标准 CAN FD 数据帧并拒绝经典 CAN 2.0 帧。
- **经典 CAN 2.0 模式（`can_fd = 0`）**：标准 CAN 2.0A（`FDCAN_FRAME_CLASSIC`），固定 **1 Mbit/s**（关闭 BRS 与 TDC），Filter 0 仅匹配 `0x200+node` 8B 实时帧并硬件过滤 `0x100+node` 阻抗帧，拒绝所有 FD 帧与大于 8B 的帧。

节点号取 `can_node_id`，默认 `1`，范围为 1 至 127。协议只接收本节点的 11 位标准 ID 数据帧，拒绝扩展帧、远程帧及与当前 `can_fd` 模式不匹配的帧。总线需要终端匹配。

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
| 5 | 启动电流模式 | 11 | 外部前馈力矩（N·m），受理条件同 `torque_ff` |
| 12 | 音频注入（Hz） | 13 | 启动阻抗模式 |

操作码 12 的字节 1 至 3 依次为通道、幅值和时长，float32 为频率。幅值每格 10 mV，时长每格 10 ms，最长 2.55 s；幅值为 0 表示停止全部通道，此时其余字段忽略。受理条件与串口 `tone` 相同，回执只有接受位，不带拒绝原因和纹波估计。它不刷新远程命令时限。轴状态字节的 `9` 表示 `tone` 状态、`8` 表示 `impedance` 状态、`7` 表示 `open_loop` 状态。

帧通过格式检查后，固件尝试发送命令应答。周期状态广播默认关闭；经 `telemetry on` 开启后（`status.can_telemetry` 为 `1`），无 ISO-TP 待发且未等待重配时约每 `100 ms` 另发一帧周期状态，断电/重启后恢复为关闭。周期状态和成功的状态查询应答的操作码均为 `0`，接受位均为 `1`。显式发往 `0x200 + node` 的实时命令回执始终开启。轴状态和故障字段分别使用 `AxisState` 和 `AxisFault` 的数值。发送 FIFO 满时丢弃待发送帧并累计错误。[帧解析](../phasechord/src/communication/can_protocol.c)、[总线收发](../phasechord/src/communication/can.c)、[轴状态枚举](../phasechord/src/motor/axis_controller.hpp)

反馈帧遇到瞬时发送错误或仲裁失败时由 FDCAN 自动重传。前台轮询发现实时回执队头自入队满 100 ms 后，申请取消该帧的后续重传，避免断线期间积压旧反馈；ISO-TP 管理分片按 250 ms 回收，避免软件会话超时后仍占住发送队列。已在总线上的帧仍可能完成。取消仅作用于 FIFO 队头，逐个等待外设释放槽位，不阻塞命令处理。发送错误和帧过期仍累计到诊断计数，重传不会重新执行轴命令。[传输实现](../phasechord/src/communication/can.c)、[回归测试](../phasechord/tests/communication/can_transport_test.c)

发生 Bus-Off 后，固件每隔约 100 ms 尝试重新同步。若轴已因远程超时锁存，恢复通信后仍需显式清故障和启动。验证 CAN 负载、错误恢复和超时关桥的方法见[硬件验证](hardware-validation.md)。

#### CAN 错误计数

`status.can_errors` 是上电以来的错误总数。`can_errors` 命令另按原因返回：

| 字段 | 含义 | 先检查 |
| --- | --- | --- |
| `total` | 错误总数，与 `status.can_errors` 相同 | — |
| `tx_expired` | 发送帧超过 100 ms（管理帧 250 ms）仍未送出，已申请取消 | 总线上是否有其他节点应答、终端匹配和波特率 |
| `tx_fifo_full` | 发送 FIFO 已满，丢弃了命令回执；命令可能已经执行 | 主机发送频率和总线占用 |
| `bus_off` | 进入 Bus-Off 的次数 | 接线、终端匹配和波特率 |
| `rx_invalid` | 帧格式与 `can_fd` 不符，或长度、内容、ISO-TP 分片序号无效 | 主机的 CAN 模式与帧编码 |
| `isotp_timeout` | 等待 ISO-TP 连续帧或流控帧超过 250 ms | 主机的分片与流控处理 |

各分类互不重叠。`total` 与各项之和的差额来自总线协议错误（如 CRC、位填充、无应答）、对端中止 ISO-TP 传输和外设调用失败。计数不能清零，排查时比较前后两次读数。

### CAN 管理通道（ISO-TP）

总线在同一物理通道上另设 ISO 15765-2:2016 ISO-TP（Normal Addressing，填充字节填 `0x00`）管理通道，承载与串口相同的 ASCII 命令与 JSON 应答：FD 模式下为最大 64 字节标准 FD 帧（带 BRS，长度按规范向上取整至合法 DLC），经典 2.0 模式下为固定 8 字节经典帧。实时控制通道优先使用 `RX_FIFO0`（FD 下 Filter 0 接收 `0x200 + node` 与 `0x100 + node`；2.0 下仅收 `0x200 + node`），管理通道使用 `RX_FIFO1`（Filter 1 仅收 `0x300 + node`），前台每轮优先处理最多三帧实时命令，再服务管理通道。

| 方向 | 标准 ID | 流控 / 容量约束 |
| --- | --- | --- |
| 主机到板卡 | `0x300 + node` | 单条 ASCII 命令不含换行，最长 127 字节（FD 下 `<= 62B` 走单帧 SF、`> 62B` 走 64B FF+CF；2.0 下 `<= 7B` 走单帧 SF、`> 7B` 走 8B FF+CF）；板卡接收配置 `BS = 2`、`STmin = 0 ms`，`N_Cr` 超时 `250 ms`。 |
| 板卡到主机 | `0x380 + node` | 返回单条不含换行的 JSON 应答（缓存上限 `1536` 字节），支持单帧 `SF` 及多帧 `FF/CF`（FD 64B / 2.0 8B）传输，`N_Bs` 流控超时 `250 ms`。 |

- 互斥应答缓存：串口与 CAN 管理通道共用同一块静态 `1536` 字节 JSON 应答缓存（`ReplyBuffer`）。串口正在发送应答时，收齐的 CAN 命令延后分派；CAN 命令执行或 ISO-TP 多帧应答发送期间，延后串口待处理命令与错误报告。
- 延迟切换节点地址与模式：通过 CAN 修改 `can_node_id` 或 `can_fd` 时，固件先按原节点与原帧格式发送完当前配置应答并等待发送 FIFO 排空（或最长 `100 ms` 保护等待），随后再切换 Filter 0/1 与 `FDCAN1` 帧格式；GUI 代理与 CAN `config --apply` 禁止在线改这两个传输参数以防链路失联。
- 能力探测：`info` 返回 `"fw": 6` 即表示支持本轻量 CAN FD / CAN 2.0 双模式与管理通道。`FDCAN1` 启用自动重传并配置 2 组标准滤波器；发生 Bus-Off 时会同步复位 CAN ISO-TP 收发状态。
