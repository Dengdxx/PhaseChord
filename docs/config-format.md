# 单轴参数与 Flash 格式

STM32G431CB 的 Flash 页长为 2048 字节。参数区使用第 62 页 `0x0801F000` 和第 63 页 `0x0801F800`，应用链接区为从 `0x08000000` 起的 124 KiB。[STM32G4 RM0440，第 5 章](https://www.st.com/resource/en/reference_manual/dm00355726-stm32g4-series-advanced-arm-based-32-bit-mcus-stmicroelectronics.pdf)

上电从已提交且校验通过的页加载参数。两页均不可加载时使用默认值。电机 R/L、极对数、换相有效位、Kt、电流上限、过流阈值和台架母线值的默认值均为零，三相零偏有效位也默认为零。闭环和各带功率校准由轴状态机检查各自的运行条件。

## 版本 2 与版本 1 兼容

多字节整数和浮点字段采用小端字节序。浮点使用 IEEE 754 binary32，带符号整数使用补码。偏移均从配置页起点计数。

| 十进制偏移 | 长度（字节） | 内容 |
| --- | ---: | --- |
| 0 | 4 | 魔数，ASCII `KCFG` |
| 4 | 4 | 格式版本 `2` |
| 8 | 4 | 负载长度 `1024` |
| 12 | 4 | 无符号序号，首次为 `1` |
| 16 | 4 | CRC-32/ISO-HDLC |
| 20 | 256 | 64 个 32 位参数，顺序见下表 |
| 276 | 256 | `encoder_correction`，256 个 `int8` |
| 532 | 512 | `cogging`，256 个 `int16` |
| 1044–2039 | 996 | `0xFF`，头四字节补齐最后一个数据双字 |
| 2040 | 8 | 单独的提交双字，ASCII `KCOMMIT!` |

CRC 按顺序处理页偏移 `[0, 16)` 和该版本的完整负载（v2 为 `[20, 1044)`）的原始字节。反射多项式为 `0xEDB88320`，初值和最终异或值均为 `0xFFFFFFFF`。CRC 字段、对齐填充与提交双字在计算范围外。

两个有效记录按 32 位序号的模差比较，差值介于 `1` 到 `0x7FFFFFFF` 时视为较新，因而 `0` 紧跟在 `0xFFFFFFFF` 之后。序号相同或恰差 `0x80000000` 时选择第 62 页。读取提交双字后，加载器检查版本、长度、CRC、参数范围和 PWM 时序的组合约束。遇到未知格式时尝试另一页。版本 1 的负载为 944 字节，包括前 44 个标量和两张表。固件按原布局和长度校验并读取 v1，新增参数采用默认值。读取不改 Flash，下一次显式 `save` 把 v2 写到另一页。旧固件只认识 v1。

保存时，轴状态机确认处于 IDLE，关闭桥输出并暂停采集。先擦除非当前页，依次写入头部和负载，再写末尾的提交双字。每次擦除后的各个双字只编程一次。另一页保留到后续保存需要复用时。若擦写被打断，且上一页仍有效，启动时可从该页恢复。读取参数页时，从 SRAM 执行单次 Flash 字读取并短暂屏蔽普通中断。在这次读取中收到 ECCD 且无时钟安全故障时，板层返回读失败，加载器尝试另一页。断电可能使 ECC 地址信息失真，因此用正在执行的读取确定故障来源。擦写完成后重新启动采集，旧采样作废。[STM32G4 RM0440，§5.3.2、§5.3.7](https://www.st.com/resource/en/reference_manual/dm00355726-stm32g4-series-advanced-arm-based-32-bit-mcus-stmicroelectronics.pdf) [STM32G431 勘误 ES0431，§2.2.2](https://www.st.com/resource/en/errata_sheet/es0431-stm32g431xx441xx-device-errata-stmicroelectronics.pdf)

开发工具通过 UART 分块传输同一 v2 编码，读取的是当前 RAM。换机前的备份、同板整包恢复以及仅复用型号参数的步骤见[开发调试手册](developer-workflow.md)。

## 标量顺序与单位

键名除三相偏置和增益外与 `AxisConfig` 成员名一致。整数参数要求输入整数值。

修改方向、极对数或换相偏置会清除换相有效位并关闭齿槽补偿，避免继续使用旧相位标定；修改方向还会关闭原坐标下的编码器误差表。手工填写有测量依据的换相参数后，最后设置 `commutation_calibrated=1`。将参数写回相同值不改变有效状态。

| 序号（从 0 起） | 参数键和类型 | 含义 |
| --- | --- | --- |
| 0–2 | `pwm_hz`、`deadtime_ns`、`deadline_margin_ns` (`uint32`) | 20/30/40 kHz 的 PWM 与采样频率、死区 ns、提交保护余量 ns |
| 3–4 | `sample_fraction`、`min_duty` (`float32`) | 采样比较值占 ARR 的比例、对称调制的最小占空比，默认 `0.9` 和 `0.15` |
| 5–6 | `pll_filter_hz`、`angle_delay_us` (`float32`) | 编码器 PLL 带宽 Hz、回推角度时间戳的延迟 µs |
| 7–9 | `pole_pairs` (`uint32`)、`direction` (`int32`)、`electrical_offset_rad` (`float32`) | 极对数、方向 `±1`、换相偏置 rad |
| 10–13 | `phase_resistance_ohm`、`phase_inductance_h`、`current_bandwidth_hz`、`torque_constant_nm_per_a` (`float32`) | 相电阻 Ω、相电感 H、电流环带宽 Hz、以 dq 电流为准的 Kt N·m/A |
| 14–16 | `current_limit_a`、`trip_current_a`、`bus_voltage_v` (`float32`) | 目标电流上限 A、过流阈值 A、人工配置的台架母线值 V |
| 17–23 | `position_kp`、`position_ki`、`position_kd`、`position_integral_limit_nm`、`torque_limit_nm`、`velocity_limit_turns_s`、`stop_ramp_a_s` (`float32`) | 位置 PID 增益分别为 N·m/turn、N·m/(turn·s)、N·m/(turn/s)，随后为积分力矩上限 N·m、力矩上限 N·m、速度上限 turn/s、停机电流斜率 A/s |
| 24–25 | `command_timeout_ms`、`commutation_calibrated` (`uint32`) | 远程命令超时 ms，范围 1–10000，换相参数有效状态为 0 或 1 |
| 26–31 | `offset_a`、`offset_b`、`offset_c`、`gain_a`、`gain_b`、`gain_c` (`float32`) | A/B/C 相零偏 counts 和带符号增益 A/count |
| 32 | `current_zero_valid_mask` (`uint32`) | bit 0/1/2 对应 A/B/C 相零偏有效，改动某相零偏会清除该相有效位，校零流程更新有效位 |
| 33–36 | `calibration_voltage_v`、`calibration_current_a`、`calibration_speed_turns_s`、`calibration_settle_s` (`float32`) | 校准电压 V、电流 A、机械速度 turn/s、稳定等待 s |
| 37–38 | `deadtime_comp_v`、`deadtime_blend_a` (`float32`) | 死区补偿幅值 V、过零过渡宽度 A |
| 39–40 | `encoder_correction_enabled`、`cogging_enabled` (`uint32`) | 编码器校正与齿槽补偿的使能位，取 `0` 或 `1` |
| 41–42 | `encoder_correction_scale_turns`、`cogging_scale_a` (`float32`) | 编码器校正表与齿槽补偿表的满幅比例，单位分别为 turns 和 A |
| 43 | `can_node_id` (`uint32`) | CAN 节点地址，范围 1–127 |
| 44–45 | `adc_min_counts`、`adc_max_counts`（uint32） | 三相共用的电流 ADC 有效闭区间，默认 [1,4094]。以三相正反向线性范围的交集配置，见 P1。 |
| 46–47 | `calibration_resistance_max_beta_ratio`、`calibration_resistance_target_a` | R 标定正交电流比上限、高档目标电流 A，分别为零时关闭对应功能。 |
| 48–49 | `trajectory_velocity_turns_s`、`trajectory_accel_turns_s2` | 正常轨迹的最高机械速度和加减速度。两项均为正时生效。 |
| 50–52 | `following_position_turns`、`following_velocity_turns_s`、`following_timeout_ms`（最后一项 uint32） | 位置模式跟随误差门限和持续时间。各门限为零时跳过该项，时间为零时全部关闭。 |
| 53–55 | `soft_min_turns`、`soft_max_turns`、`soft_velocity_turns_s` | 已建立参考的电机轴坐标边界；0/0 关闭行程约束。软速度为正时须低于硬超速值。 |
| 56 | `iq_slew_a_s` | 电流模式指令变化率 A/s；零保留直接阶跃。`stop_ramp_a_s` 单独控制停机。 |
| 57–59 | `resistance_feedforward_enabled`、`inductance_feedforward_enabled`、`back_emf_feedforward_enabled`（uint32） | 三项 dq 电压前馈的独立开关，0 或 1。反电势前馈要求有效 Kt 和极对数。 |
| 60–63 | `inertia_kg_m2`、`friction_positive_nm`、`friction_negative_nm`、`friction_blend_turns_s` | 折算至电机轴的惯量、正反向摩擦力矩幅值、摩擦平滑过零速度。前三项默认零，过零宽度默认 0.01 圈/s。 |

新增速度、加速度、跟随误差、软限位和前馈系数默认为零。用 IDLE 下的 `set` 逐项设置；先设硬速度限值，再设软速度及轨迹参数。行程区间完全为正时先设上界，完全为负时先设下界，避免中间步骤出现倒置区间。修改参数会重建估计器，最后再用 `reference` 录入本次机械参考。`save` 只保存参数；保存期间会暂停编码器采集，保存后或重启后必须重新建立机械参考。

电流偏置的初值为 2048 counts，增益初值为 `3.3 / (4096 × 0.005 × 20)` A/count，零偏有效位单独保存。编码器校正表以 `entry × encoder_correction_scale_turns / 127` 还原为 turns，齿槽表以 `entry × cogging_scale_a / 32767` 还原为 Iq 补偿电流。两表的第 `i` 个节点均位于单圈 `i / 256` 处，首末相邻插值。
