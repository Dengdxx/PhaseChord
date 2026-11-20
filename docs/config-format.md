# 单轴参数与 Flash 格式

固件将有效配置保存在 RAM。标量修改、完整配置传输和校准结果在 RAM 中生效，执行 `save` 后才写入 Flash。备份、换机和同板恢复使用工作台的 `config` 命令。见[换机流程](developer-workflow.md#备份与换机)。

## 标量顺序与单位

键名除三相偏置和增益外与 `AxisConfig` 成员名一致。表中未标明类型的键为 `float32`，整数参数要求输入整数值。所有默认值见 [AxisConfig](../phasechord/app/config.hpp)，各键范围及跨字段约束查 [config.cpp](../phasechord/app/config.cpp) 的 `kFields` 和 `ConfigValid`。配置合法只表示参数满足固件约束。启动前还需用 `ready` 查询本次动作的条件。

修改方向、极对数或换相偏置会清除换相有效位并关闭齿槽补偿，避免继续使用旧相位标定。修改方向时，原坐标下的编码器误差表也会关闭。手工填写实测换相参数时，最后设置 `commutation_calibrated=1`。写入相同值时保留有效状态。

| 序号（从 0 起） | 参数键和类型 | 含义 |
| --- | --- | --- |
| 0–2 | `pwm_hz`、`deadtime_ns`、`deadline_margin_ns` (`uint32`) | PWM 与采样频率取 20、30 或 40 kHz，默认 20 kHz。死区默认 200 ns，提交保护余量默认 2000 ns。 |
| 3–4 | `sample_fraction`、`min_duty` (`float32`) | 采样比较值占 ARR 的比例、对称调制的最小占空比，默认 `0.9` 和 `0.15` |
| 5–6 | `pll_filter_hz`、`angle_delay_us` (`float32`) | 编码器 PLL 带宽，默认 400 Hz。取 0 时直接跟随测量角度，速度保持为零。回推角度时间戳的延迟范围为 0 至 25 µs，默认 0 µs。 |
| 7–9 | `pole_pairs` (`uint32`)、`direction` (`int32`)、`electrical_offset_rad` (`float32`) | 极对数、方向 `±1`、换相偏置 rad |
| 10–13 | `phase_resistance_ohm`、`phase_inductance_h`、`current_bandwidth_hz`、`torque_constant_nm_per_a` (`float32`) | 相电阻 Ω、相电感 H、电流环带宽 Hz、以 dq 电流为准的 Kt N·m/A |
| 14–16 | `current_limit_a`、`trip_current_a`、`bus_voltage_v` (`float32`) | 目标电流上限（A）、过流阈值（A）和实测母线值（V）。默认均为零，闭环和带电校准要求实测母线值为正，过流阈值高于电流上限。 |
| 17–23 | `position_kp`、`position_ki`、`position_kd`、`position_integral_limit_nm`、`torque_limit_nm`、`velocity_limit_turns_s`、`stop_ramp_a_s` (`float32`) | 位置 PID 增益分别为 N·m/turn、N·m/(turn·s)、N·m/(turn/s)，随后为积分力矩上限 N·m、力矩上限 N·m、速度上限 turn/s、停机电流斜率 A/s |
| 24–25 | `command_timeout_ms`、`commutation_calibrated` (`uint32`) | 远程命令超时范围为 1 至 10000 ms，默认 500 ms。换相有效状态为 0 或 1，默认 0。 |
| 26–31 | `offset_a`、`offset_b`、`offset_c`、`gain_a`、`gain_b`、`gain_c` (`float32`) | A/B/C 相零偏 counts 和带符号增益 A/count |
| 32 | `current_zero_valid_mask` (`uint32`) | 位 0、1、2 对应 A、B、C 相零偏有效，默认全清。该字段对 `set` 只读，校零会更新有效位，改动某相零偏会清除该相有效位。 |
| 33–36 | `calibration_voltage_v`、`calibration_current_a`、`calibration_speed_turns_s`、`calibration_settle_s` (`float32`) | 校准电压 V、电流 A、机械速度 turn/s、稳定等待 s |
| 37–38 | `deadtime_comp_v`、`deadtime_blend_a` (`float32`) | 死区补偿幅值 V、过零过渡宽度 A |
| 39–40 | `encoder_correction_enabled`、`cogging_enabled` (`uint32`) | 编码器校正与齿槽补偿的使能位，取 `0` 或 `1` |
| 41–42 | `encoder_correction_scale_turns`、`cogging_scale_a` (`float32`) | 编码器校正表与齿槽补偿表的满幅比例，单位分别为 turns 和 A |
| 43 | `can_node_id` (`uint32`) | CAN 节点地址，范围为 1 至 127，默认 1。 |
| 44–45 | `adc_min_counts`、`adc_max_counts` (`uint32`) | 三相共用的电流 ADC 有效闭区间，默认 `[1, 4094]`。以三相正反向线性范围的交集配置。见[硬件验证](hardware-validation.md)。 |
| 46–47 | `calibration_resistance_max_beta_ratio`、`calibration_resistance_target_a` | R 标定正交电流比上限、高档目标电流 A，分别为零时关闭对应功能。 |
| 48–49 | `trajectory_velocity_turns_s`、`trajectory_accel_turns_s2` | 正常轨迹的最高机械速度和加减速度。两项均为正时生效。 |
| 50–52 | `following_position_turns`、`following_velocity_turns_s`、`following_timeout_ms`（最后一项 uint32） | 位置模式跟随误差门限和持续时间。各门限为零时跳过该项，时间为零时全部关闭。 |
| 53–55 | `soft_min_turns`、`soft_max_turns`、`soft_velocity_turns_s` | 已建立参考的电机轴坐标边界，上下界均为零时关闭行程约束。软速度为正时须低于硬超速值。 |
| 56 | `iq_slew_a_s` | 电流模式指令变化率（A/s），为零时直接阶跃。`stop_ramp_a_s` 单独控制停机。 |
| 57–59 | `resistance_feedforward_enabled`、`inductance_feedforward_enabled`、`back_emf_feedforward_enabled`（uint32） | 三项 dq 电压前馈的独立开关，0 或 1。反电势前馈要求有效 Kt 和极对数。 |
| 60–63 | `inertia_kg_m2`、`friction_positive_nm`、`friction_negative_nm`、`friction_blend_turns_s` | 折算至电机轴的惯量、正反向摩擦力矩幅值、摩擦平滑过零速度。前三项默认零，过零宽度默认 0.01 圈/s。 |

轨迹、跟随误差、软限位和前馈默认关闭。用 IDLE 下的 `set` 逐项设置运动参数时，先设硬速度限值，再设软速度和轨迹参数。从默认值录入完全为正的行程区间时先设上界，录入完全为负的区间时先设下界，避免中间值使区间倒置。参数修改会重建估计器。设定完成后再登记机械参考，见[使用运动限位](bringup.md#使用运动限位)。

电流偏置的初值为 2048 counts，增益初值为 `3.3 / (4096 × 0.005 × 20)` A/count。编码器校正表按 `entry × encoder_correction_scale_turns / 127` 还原为机械圈数，齿槽表按 `entry × cogging_scale_a / 32767` 还原为 Iq 补偿电流。两表的第 `i` 个节点均位于单圈 `i / 256` 处，末节点与首节点相邻插值。

## 串口配置传输

`cfg` 传输同一 v2 头部和负载，共 1044 字节。固件生成的快照序号为 0，传输省略页填充和提交双字。

1. 发 `cfg snapshot` 读取当前 RAM，或发 `cfg defaults` 读取默认参数。两者都返回 `version`、`size`、`chunk` 和 `revision`。
2. 用 `cfg read <偏移>` 从偏移 0 顺序读完记录。每块原始数据最多 48 字节，`data` 为小写十六进制。下一块的偏移按上一块的实际原始字节数增加。
3. 写入前先完整读取当前快照。确认轴处于 IDLE，校零和校准结果均已应用，再发 `cfg begin <revision>`。若配置已变化，重新读取快照。
4. 用 `cfg write <偏移> <数据>` 顺序上传完整的 v2 记录，每块大小和编码与读取时一致。发 `cfg apply` 后，固件检查记录的头部、CRC 和参数约束，并在可重新配置时应用到 RAM。应用失败时，固件尝试恢复原配置。
5. 若放弃本次传输，发 `cfg abort`。需持久化时，在读回确认后执行 `save`。

串口实现与主机验证见 [config_transfer.cpp](../phasechord/app/config_transfer.cpp)和 [config_transfer_test.cpp](../phasechord/tests/config_transfer_test.cpp)。

## Flash 持久化

### 加载、保存与迁移

加载器逐页检查提交双字、版本、长度、CRC、参数范围和 PWM 时序组合约束。若两页均有效，用 32 位模减比较序号。差值介于 `1` 到 `0x7FFFFFFF` 时视为较新，因而 `0` 紧跟在 `0xFFFFFFFF` 之后。序号相同或恰差 `0x80000000` 时选择第 62 页。两页均不可加载时使用默认值。

版本 1 的负载为 944 字节，由前 44 个标量和两张表组成。当前固件支持读取，新增字段取默认值。下一次显式 `save` 才在另一页写入 v2，旧固件仍只能读取 v1。

保存要求轴处于 IDLE，并且校准和校零结果已应用。固件关桥并暂停采集，先擦除目标页，再依次写入头部、负载和末尾的提交双字。每次擦除后，各双字只编程一次。若擦写被打断且上一页仍有效，启动时可加载上一份完整配置。擦写后重启采集，使用软行程时需重建机械参考。掉电测试见[硬件验证](hardware-validation.md)。

读取参数页时，板层从 SRAM 执行单次 Flash 字读取，并短暂屏蔽普通中断。在这次读取中收到 ECCD 且无时钟安全故障时，返回读失败并尝试另一页。断电可能使 ECC 地址信息失真，因此用正在进行的读取判断故障来源。见 [STM32G4 RM0440 §5.3.2 和 §5.3.7](https://www.st.com/resource/en/reference_manual/dm00355726.pdf)、[STM32G431 勘误 ES0431 §2.2.2](https://www.st.com/resource/en/errata_sheet/es0431-stm32g431xx441xx-device-errata-stmicroelectronics.pdf)及[板层 Flash 实现](../phasechord/board/config_flash.c)。

### Flash 记录布局

两个参数页各 2048 字节。下表为版本 2 的页内布局，地址见[内存布局](hardware-reference.md#内存布局)。多字节字段采用小端字节序，浮点使用 IEEE 754 binary32，带符号整数使用补码。

| 十进制偏移 | 长度（字节） | 内容 |
| --- | ---: | --- |
| 0 | 4 | 魔数，ASCII `KCFG` |
| 4 | 4 | 格式版本 `2` |
| 8 | 4 | 负载长度 `1024` |
| 12 | 4 | 无符号序号，首次为 `1` |
| 16 | 4 | CRC-32/ISO-HDLC |
| 20 | 256 | 64 个 32 位参数，顺序见[标量顺序与单位](#标量顺序与单位) |
| 276 | 256 | `encoder_correction`，256 个 `int8` |
| 532 | 512 | `cogging`，256 个 `int16` |
| 1044–2039 | 996 | `0xFF`，前四字节补齐最后一个数据双字 |
| 2040 | 8 | 单独的提交双字，ASCII `KCOMMIT!` |

CRC 按顺序处理页偏移 `[0, 16)` 和该版本的完整负载（v2 为 `[20, 1044)`）的原始字节。反射多项式为 `0xEDB88320`，初值和最终异或值均为 `0xFFFFFFFF`。CRC 字段、对齐填充与提交双字在计算范围外。
