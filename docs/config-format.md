# 单轴参数与 Flash 格式

固件将有效配置保存在 RAM。标量修改、完整配置传输和校准结果在 RAM 中生效，执行 `save` 后才写入 Flash。备份、换机和同板恢复使用工作台的 `config` 命令。见[换机流程](developer-workflow.md#备份与换机)。

## 标量顺序与单位

键名除三相偏置和增益外与 `AxisConfig` 成员名一致。所有标量的名称、类型、规则（`rule`）、单位、范围、默认值、`since_version`、数组映射（`member`/`index`）与编码顺序由单一描述文件[配置字段描述](../phasechord/src/config/config_schema.json)维护；运行 `python tools/generate_config_tables.py`（加 `--check` 可检验漂移，不一致时打印 `OUT-OF-DATE` 并返回 1）同步生成 3 个头文件（勿手改）：[`phasechord/src/config/config_schema_generated.hpp`](../phasechord/src/config/config_schema_generated.hpp)、[`phasechord/src/config/config_firmware_fields_generated.hpp`](../phasechord/src/config/config_firmware_fields_generated.hpp) 和 [`desktop/src/cli/config_schema_generated.hpp`](../desktop/src/cli/config_schema_generated.hpp)。表中未标明类型的键为 `float32`，整数参数要求输入整数值。配置通过范围和组合约束检查后，仍需用 `ready` 查询本次动作的运行条件。[默认值](../phasechord/src/config/config.hpp)、[跨字段约束与写入规则](../phasechord/src/config/config.cpp)

修改方向、极对数或换相偏置会清除换相有效位并关闭齿槽补偿，避免继续使用旧相位标定。修改方向时，原坐标下的编码器误差表也会关闭。手工填写实测换相参数时，最后设置 `commutation_calibrated=1`。写入相同值时保留有效状态。

| 序号（从 0 起） | 参数键和类型 | 含义 |
| --- | --- | --- |
| 0–2 | `pwm_hz`、`deadtime_ns`、`deadline_margin_ns` (`uint32`) | PWM 与采样频率取 20、30 或 40 kHz，默认 20 kHz。死区默认 200 ns，提交保护余量默认 2000 ns。 |
| 3–4 | `sample_fraction`、`min_duty` (`float32`) | 采样比较值占 ARR 的比例、对称调制的最小占空比，默认 `0.9` 和 `0.15` |
| 5–6 | `pll_filter_hz`、`angle_delay_us` (`float32`) | 编码器 PLL 带宽，默认 400 Hz。取 0 时直接跟随测量角度，速度保持为零。回推角度时间戳的延迟范围为 0 至 25 µs，默认 0 µs。 |
| 7–9 | `pole_pairs` (`uint32`)、`direction` (`int32`)、`electrical_offset_rad` (`float32`) | 极对数、方向 `±1`、换相偏置 rad |
| 10–13 | `phase_resistance_ohm`、`phase_inductance_h`、`current_bandwidth_hz`、`torque_constant_nm_per_a` (`float32`) | 相电阻 Ω、相电感 H、电流环带宽 Hz、以 dq 电流为准的 Kt N·m/A |
| 14–16 | `current_limit_a`、`trip_current_a`、`bus_voltage_v` (`float32`) | 目标电流上限（A）、过流阈值（A）和实测母线值（V）。默认均为零，闭环和带电校准要求实测母线值为正，过流阈值高于电流上限。 |
| 17–23 | `position_kp`、`position_ki`、`position_kd`、`position_integral_limit_nm`、`torque_limit_nm`、`velocity_limit_turns_s`、`stop_ramp_a_s` (`float32`) | 位置 PID 增益分别为 N·m/turn、N·m/(turn·s)、N·m/(turn/s)，随后为积分力矩上限 N·m、力矩上限 N·m、硬超速阈值 turn/s、停机电流斜率 A/s。硬超速阈值为零时关闭超速检查，位置模式要求该值为正。 |
| 24–25 | `command_timeout_ms`、`commutation_calibrated` (`uint32`) | 远程命令超时范围为 1 至 10000 ms，默认 500 ms。换相有效状态为 0 或 1，默认 0。 |
| 26–31 | `offset_a`、`offset_b`、`offset_c`、`gain_a`、`gain_b`、`gain_c` (`float32`) | A/B/C 相零偏 counts 和带符号增益 A/count |
| 32 | `current_zero_valid_mask` (`uint32`) | 位 0、1、2 对应 A、B、C 相零偏有效，默认全清。该字段对 `set` 只读，校零会更新有效位，改动某相零偏会清除该相有效位。 |
| 33–36 | `calibration_voltage_v`、`calibration_current_a`、`calibration_speed_turns_s`、`calibration_settle_s` (`float32`) | 校准电压 V、电流 A（含齿槽标定伺服限流）、扫转及齿槽精调机械速度 turn/s、稳定等待 s |
| 37–38 | `deadtime_comp_v`、`deadtime_blend_a` (`float32`) | 死区补偿幅值 V、过零过渡宽度 A |
| 39–40 | `encoder_correction_enabled`、`cogging_enabled` (`uint32`) | 编码器校正与齿槽补偿的使能位，取 `0` 或 `1` |
| 41–42 | `encoder_correction_scale_turns`、`cogging_scale_a` (`float32`) | 编码器校正表与齿槽补偿表的满幅比例，单位分别为 turns 和 A |
| 43 | `can_node_id` (`uint32`) | CAN 节点地址，范围为 1 至 127，默认 1。 |
| 44–45 | `adc_min_counts`、`adc_max_counts` (`uint32`) | 三相共用的电流 ADC 有效闭区间，默认 `[1, 4094]`。以三相正反向线性范围的交集配置。见[硬件验证](hardware-validation.md)。 |
| 46–47 | `calibration_resistance_max_beta_ratio`、`calibration_resistance_target_a` | R 标定的正交电流比上限和第二档目标电流（A）。正交电流比上限为零时跳过该判据，目标电流为零时第二档使用固定电压。 |
| 48–49 | `trajectory_velocity_turns_s`、`trajectory_accel_turns_s2` | 移动限速（圈/s）和轨迹加速度（圈/s²）；`trajectory_decel_turns_s2` 为 `0` 时兼作减速度。串联位移要求移动限速大于零且低于硬超速阈值。未启用 `position_filter_hz` 时，两项均为正才规划位移；启用 `position_filter_hz` 后 `move` 优先走二阶滤波并仅复用 `trajectory_velocity_turns_s` 限速。定速按指令速度运行，加速度为正时按斜坡跟随，为零时直接更新速度参考。 |
| 50–52 | `following_position_turns`、`following_velocity_turns_s`、`following_timeout_ms`（最后一项 uint32） | 外环跟随误差门限和持续时间。各门限为零时跳过该项，时间为零时全部关闭。串联外环分别累计位置和速度的连续超限时间，定速时只累计速度项。 |
| 53–55 | `soft_min_turns`、`soft_max_turns`、`soft_velocity_turns_s` | 已建立参考的电机轴坐标边界，上下界均为零时关闭行程约束。软速度为正时须低于硬超速值。 |
| 56 | `iq_slew_a_s` | 电流模式指令变化率（A/s），为零时直接阶跃。`stop_ramp_a_s` 单独控制停机。 |
| 57–59 | `resistance_feedforward_enabled`、`inductance_feedforward_enabled`、`back_emf_feedforward_enabled`（uint32） | 三项 dq 电压前馈的独立开关，0 或 1。反电势前馈要求有效 Kt 和极对数。 |
| 60–63 | `inertia_kg_m2`、`friction_positive_nm`、`friction_negative_nm`、`friction_blend_turns_s` | 折算至电机轴的惯量、正反向摩擦力矩幅值、摩擦过零的特征速度。前三项默认零。特征速度默认 0.01 圈/s，目标速度达到该值时摩擦前馈约为幅值的 70.7%。 |
| 64–67 | `outer_loop_mode` (`uint32`)、`cascade_position_kp`、`velocity_kp`、`velocity_ki` | 外环模式 `0` 为单外环，`1` 为串联外环且是默认值。后三项分别为位置比例增益 s⁻¹、速度比例增益 N·m/(turn/s)、速度积分增益 N·m/turn，默认均为 0。 |
| 68 | `velocity_integral_limit_nm` | 串联速度积分上限（N·m），默认 0。设为 0 时沿用力矩上限，大于 0 时取它与力矩上限中较小者（v4 新增）。 |
| 69 | `can_fd` (`uint32`) | CAN 模式开关：`0` 为经典 CAN 2.0（1 Mbit/s，不支持阻抗帧），`1` 为 ISO CAN FD + BRS（1M/5M），默认 `1`（v5 新增）。 |
| 70 | `position_filter_hz` | 二阶位置输入滤波带宽（Hz），范围 `0–200`，默认 `0`。设为正值时，在串联或单环的位移追踪下（`tracking_move && !direct_velocity`）对 `move` 启用临界阻尼二阶参考滤波，按实际外环 dt 输出连续位置、速度与有限加速度（不承诺 jerk 有界；若 `trajectory_velocity_turns_s > 0` 则同时限制巡航与峰值参考速度）；`velocity` 模式不受影响，未启用轨迹加速度时 `ref stop` 也按 `delta = v0 / (2π · position_filter_hz)` 滤波减速退出（v6 新增）。 |
| 71 | `trajectory_decel_turns_s2` | 独立轨迹减速度（圈/s²），范围 `0–100000`，默认 `0`（沿用 `trajectory_accel_turns_s2`）。启用轨迹时用于制动距离、`ref stop` 制动及每拍减速约束；回馈吸收能力由台架单独保证（v7 新增）。 |
| 72 | `viscous_nm_s_per_turn` | 粘滞阻尼前馈系数（N·m/(turn/s)），范围 `0–10`，默认 `0`。位置模式按目标速度计算前馈力矩（v8 新增）。 |

轨迹、跟随误差、软限位和前馈默认关闭。应用配置会重建估计器，原有机械参考随之失效。例外是用 `set` 单独写入惯量、摩擦或粘滞前馈参数：此时不暂停采集，位置估计与机械参考保留，新参数从下次启动起生效。[设置软限位与机械参考](bringup.md#使用运动限位)

电流偏置的初值为 2048 counts，增益初值为 `3.3 / (4096 × 0.005 × 20)` A/count。编码器校正表按 `entry × encoder_correction_scale_turns / 32767` 还原为机械圈数，齿槽表按 `entry × cogging_scale_a / 32767` 还原为 Iq 补偿电流。两表的第 `i` 个节点均位于单圈 `i / 256` 处，末节点与首节点相邻插值。

## 串口配置传输

`cfg` 传输[版本 8 记录](#flash-记录布局)的头部与负载，共 1336 字节。固件生成的快照序号为 0。固件配置修订号由 `revision` 单独返回，用于检查快照取得后配置是否变动。

| 命令 | 行为 |
| --- | --- |
| `cfg snapshot`、`cfg defaults` | 暂存当前 RAM 配置或默认配置，返回 `version`、`size`、`chunk` 和 `revision`。上传期间拒绝这两项命令。 |
| `cfg read <偏移>` | 从偏移 0 顺序读取暂存记录，返回 `offset` 和小写十六进制 `data`。每块 48 个原始字节，最后一块 40 字节。 |
| `cfg begin <revision>` | 开始上传。要求已读完当前 RAM 快照、修订号仍相同、轴处于 IDLE 且没有待应用的校零或校准结果。 |
| `cfg write <偏移> <数据>` | 从偏移 0 顺序上传完整记录。分块与编码规则和读取相同，偏移以原始字节计。 |
| `cfg apply` | 校验完整记录的头部、CRC 和参数，检查轴仍可重配后应用到 RAM。重配失败时尝试恢复原配置，并通过应答报告恢复结果。重试需要重新上传完整记录。 |
| `cfg abort` | 放弃暂存记录或正在上传的数据。 |

![完整配置先读回 RAM 快照和 revision，再顺序暂存上传；apply 成功仅改变 RAM，全量读回确认后另行 save](artifacts/data-config-apply.drawio.svg)

[查看原图（SVG，可放大）](artifacts/data-config-apply.drawio.svg)

快照和上传共用传输暂存区，`cfg snapshot`、`cfg read` 和 `cfg write` 都不改变生效配置。`cfg begin` 要求完整读完当前 RAM 快照且 `revision` 未变；读取默认配置不能代替这份基线。`begin` 和 `apply` 都检查轴处于 IDLE，且校零或校准结果已应用。[传输状态与守卫](../phasechord/src/config/config_transfer.cpp)、[轴重配条件](../phasechord/src/motor/axis.cpp)

只有完整记录通过校验并重配成功后，新配置才在 RAM 生效。重配失败时固件尝试恢复原配置，应答会区分恢复成功和失败；再次尝试需重新快照并上传。`cfg abort` 只清暂存，不能撤销已应用的配置。[应用与回滚测试](../phasechord/tests/config/config_transfer_test.cpp)

CLI 的 `config restore` 和 `config swap` 未加 `--apply` 时只预览，加上后会上传并全量读回 RAM 核对。若应用应答或读回无法确认，先重新备份核对，不要保存。要保留到下次上电，读回确认后另行执行 `save`。[CLI 应用与读回](../desktop/src/cli/config.cpp)、[配置流程测试](../desktop/tests/cli/config_workflow_test.cpp)

## Flash 持久化

### 加载、保存与迁移

加载器逐页检查提交双字、版本、长度、CRC、参数范围和 PWM 时序组合约束。若两页均有效，用 32 位模减比较序号。差值介于 `1` 到 `0x7FFFFFFF` 时视为较新，因而 `0` 紧跟在 `0xFFFFFFFF` 之后。序号相同或恰差 `0x80000000` 时选择第 62 页。两页均不可加载时使用默认值。

版本 1–7 的负载依次为 944、1024、1040、1044、1048、1052 和 1056 字节，对应前 44、64、68、69、70、71 和 72 个标量，以及 `int8` 编码器校正表和 `int16` 齿槽表。固件解码版本 1–8；工作台与 CLI 的配置备份、恢复与换机仅支持版本 2–8，显式拒绝版本 1，恢复版本 2–7 备份时升级至版本 8。

迁移保留旧版已有参数和齿槽表，并按以下规则补齐：

- 旧编码器表项从 `±127` 满幅换算为 `±32767` 满幅并取整，`encoder_correction_scale_turns` 不变。
- 从版本 1/2 迁移时，外环选择串联，串联增益取 0；从版本 3 起保留已有串联配置。
- 来源版本没有的 `velocity_integral_limit_nm`、`position_filter_hz`、`trajectory_decel_turns_s2` 和 `viscous_nm_s_per_turn` 取 0，`can_fd` 取 `1`；其他新增字段也取默认值。

下一次执行 `save` 才向另一页写入版本 8。若需要回退到只支持旧记录的固件，应留存升级前的旧版配置备份。连续保存可能替换两页旧记录。

保存要求轴处于 IDLE，并且校准和校零结果已应用。固件关桥并暂停采集，先擦除目标页，再依次写入头部、负载和末尾的提交双字。每次擦除后，各双字只编程一次。若擦写被打断且上一页仍有效，启动时可加载上一份完整配置。擦写后重启采集，使用软行程时需重建机械参考。掉电测试见[硬件验证](hardware-validation.md)。

![save 擦写另一页并最后写提交双字，旧有效页保持不变；下次加载只有在目标页完整有效且较新时才选用它](artifacts/data-config-commit.drawio.svg)

[查看原图（SVG，可放大）](artifacts/data-config-commit.drawio.svg)

图中假定已有一份有效记录 `n`。旧页和目标页是本次保存的角色，不固定对应第 62 或 63 页。目标页写完提交双字后，仍须通过头部、CRC、参数及序号检查，下一次启动或 `load` 才会选用它；未提交或校验失败时继续加载旧有效页。虚线表示加载器读取的页数据。[双页提交与加载选择](../phasechord/src/config/config.cpp)、[擦写中断与回退测试](../phasechord/tests/config/config_test.cpp)

`save` 返回失败不保证目标页无效：最后一次编程回调可能报错，但提交标记已经写入。加载器始终以实际读取的完整记录和序号为准。板层拒绝在桥臂仍输出时擦写。[Flash 擦写实现](../phasechord/src/config/config_flash.c)

读取参数页时，板层从 SRAM 执行单次 Flash 字读取，并短暂屏蔽普通中断。在这次读取中收到 ECCD 且无时钟安全故障时，返回读失败并尝试另一页。断电可能使 ECC 地址信息失真，因此用正在进行的读取判断故障来源。见 [STM32G4 RM0440 §5.3.2 和 §5.3.7](https://www.st.com/resource/en/reference_manual/dm00355726.pdf)、[STM32G431 勘误 ES0431 §2.2.2](https://www.st.com/resource/en/errata_sheet/es0431-stm32g431xx441xx-device-errata-stmicroelectronics.pdf)及[板层 Flash 实现](../phasechord/src/config/config_flash.c)。

### Flash 记录布局

两个参数页各 2048 字节。下表为版本 8 的页内布局，地址见[内存布局](hardware-reference.md#内存布局)。多字节字段采用小端字节序，浮点使用 IEEE 754 binary32，带符号整数使用补码。

| 十进制偏移 | 长度（字节） | 内容 |
| --- | ---: | --- |
| 0 | 4 | 魔数，ASCII `KCFG` |
| 4 | 4 | 格式版本 `8` |
| 8 | 4 | 负载长度 `1316` |
| 12 | 4 | 无符号序号，首次为 `1` |
| 16 | 4 | CRC-32/ISO-HDLC |
| 20 | 292 | 73 个 32 位参数，顺序见[标量顺序与单位](#标量顺序与单位) |
| 312 | 512 | `encoder_correction`，256 个 `int16` |
| 824 | 512 | `cogging`，256 个 `int16` |
| 1336–2039 | 704 | `0xFF` 填充 |
| 2040 | 8 | 单独的提交双字，ASCII `KCOMMIT!` |

CRC 按顺序处理页偏移 `[0, 16)` 和该版本的完整负载（v8 为 `[20, 1336)`）的原始字节。反射多项式为 `0xEDB88320`，初值和最终异或值均为 `0xFFFFFFFF`。CRC 字段、对齐填充与提交双字在计算范围外。
