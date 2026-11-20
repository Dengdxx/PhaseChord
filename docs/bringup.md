# 连接板卡并查询固件

板卡上电后进入空闲状态（IDLE），采样继续运行，六路 PWM 输出保持低电平。首次上板请先完成逻辑上电和被动采样检查。带电动作需要限流电源、牢固的夹具和独立断电手段。见[硬件验证](hardware-validation.md)。

## 查询设备状态

1. 用 USB 数据线将板卡的 CH343P 转串口接口接到电脑。
2. 打开工作台，在 **设备诊断** 的 **数据来源** 中选择 **真实串口**，选择端口后点击 **连接**。也可关闭工作台串口会话，在 PowerShell 中执行以下命令。将已部署的 `phasechord.exe` 所在目录加入 `PATH`，并将 `COM5` 换成 `ports` 列出的实际端口。见[工作台说明](../desktop/README.md)和[构建与部署](build.md)。

   ```powershell
   phasechord.exe --cli ports
   phasechord.exe --cli command --port COM5 info
   phasechord.exe --cli command --port COM5 status
   phasechord.exe --cli command --port COM5 "ready current"
   ```

3. `info` 返回板卡 UID、固件协议版本和时钟。当前固件返回 `fw: 3`。正常空闲时，`status` 显示 `state: "idle"`、`pwm: 0` 和 `armed: 0`。逻辑供电和采样就绪后，`fresh` 为 `1`。
4. 读取 `ready current` 的 `ready` 和 `reason`。如果 `ready` 为 `false`，`reason` 给出首个阻塞原因。用 `phasechord.exe --cli doctor --port COM5 --for current` 可同时查看板卡状态和处理提示。设置新电机或首次调电流环时，按换机流程完成配置和验证。见[从更换电机到第一次电流阶跃](developer-workflow.md)。

## 排查连接和故障

- 系统未列出串口时，检查 USB 数据线、CH343P 驱动和逻辑供电。
- 有端口却无法打开时，先关闭占用端口的软件。
- 收到 `ok:false` 时，查看回复的 `error`，结合 `status` 排查。
- 轴锁存故障时，先保存故障现场并排除故障源，等采样恢复后执行 `clear`。清除后输出仍关闭。

## 使用运动限位

开始前，先确认[设备状态](#查询设备状态)，并查阅[串口命令的发送方式](#串口命令)。

1. 根据台架测量设置速度、轨迹和软行程参数。参数应给机构留出实际停机距离，因为惯性、外载及已有的相电流可能让机构越过软端点。见[配置格式](config-format.md#标量顺序与单位)。
2. 将关桥的轴置于用独立测量确认的位置，发送 `reference <圈数>`。用 `motion` 检查 `reference_valid` 为 `1`，并核对 `referenced_position_turns`。上电、保存 Flash、重新配置或编码器连续性中断后，须在下次启动前重建参考。
3. 确认 `ready position` 返回 `ready:true` 后，再显式启动位置模式。启用轨迹时，`move` 仍以收到命令时的实测位置计算目的地，并从当前规划状态继续加减速。`velocity` 按配置斜坡改变目标速度。启用持续跟随误差检查时，实测位置或速度持续偏离规划参考会锁存故障码 `10`。排查时同时读取 `motion` 和 `status`。

启用软行程后，控制器会限制参考目标，并在到达边界时限制向外的 Iq，保留向内返回力矩。软速度阈值到硬超速值之间，同向可用电流线性减小。有软行程时，直接 PWM 和带电自动校准会被拒绝。电流模式可用独立的 Iq 指令斜坡。

电流 PI 按总电压限幅回算。惯量、摩擦和外部力矩前馈共用位置外环的力矩上限，齿槽补偿在最终电流限幅前加入。见[伺服模型与参数口径](servo-source.md)。

轨迹和故障判据参考了 [ODrive 的限速与限加减速定位](https://github.com/odriverobotics/ODrive/blob/3a2e4dd1bfbda9e4c534d5c7d8428a99c361e783/Firmware/MotorControl/trapTraj.cpp#L18-L88)与 [moteus 的跟随误差处理](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/fw/bldc_servo_control.h#L1343-L1357)。

## 协议参考

### 串口命令

固件在 USART1 上使用 115200 baud、8N1。直接连接串口时，每次发送一行 ASCII，以 CR 或 LF 结束，等待单行 JSON 应答后再发送下一条命令。普通命令区分大小写。下表中的尖括号表示需要替换的参数。

工作台的 `--cli command` 屏蔽启动、运动、直接 PWM、带电校准和故障注入等命令。用工作台执行校准、电流阶跃和硬件验收时，使用带超时和停机流程的试验命令。见[校准](calibration.md)、[电流阶跃](developer-workflow.md)和[硬件验证](hardware-validation.md)。

| 命令 | 行为 |
| --- | --- |
| `help`、`info`、`status` | 查看命令、固件信息或运行状态，含锁存的首个故障现场。 |
| `ready <动作>` | 查询能否启动 `current`、`position`、`r`、`l`、`commutation`、`encoder` 或 `cogging`，保持当前输出状态。 |
| `zero` | 在 IDLE 且实际零电流时启动三相零偏采集。每相取 128 个连续有效点，C 相在无无效样本时约需 128 ms。 |
| `gain <相> <增益>` | 写入带符号的增益，单位为 A/count。相名为 `a`、`b` 或 `c`。 |
| `get <键>`、`set <键> <值>` | 读取或更新标量。写入限 IDLE，成功后应用到 RAM。见[参数键和单位](config-format.md#标量顺序与单位)。 |
| `save`、`load`、`defaults` | 在 IDLE 保存 RAM 到 Flash、从 Flash 加载到 RAM 或把 RAM 恢复为默认参数。无有效页时 `load` 应用默认值并返回失败。 |
| `cfg <操作>` | 分块传输当前或默认的完整配置。见[串口配置传输](config-format.md#串口配置传输)。 |
| `start current`、`iq <安培>` | 启动零 Iq 目标的电流模式，再设置目标。 |
| `start position` | 以当前多圈位置建立保持目标，清零速度前馈。 |
| `move <圈数>`、`velocity <圈每秒>` | 位置模式下相对实测位置移动，或按给定速度推进位置目标。单位以电机轴为准。 |
| `reference <圈数>`、`motion` | 在 IDLE、关桥且编码器有效时，把当前实测位置赋为给定机械坐标。用 `motion` 读取机械参考、规划速度和加速度、跟随误差。 |
| `torque_ff <牛米>` | 写入位置模式的外部力矩前馈，受配置力矩上限和最终 Iq 限值约束。输入零取消。 |
| `ping` | 刷新远程闭环命令时限，默认 500 ms。 |
| `stop` | 按 `stop_ramp_a_s` 降低闭环 Iq 目标后关桥。重复发送会继续当前斜坡。直接 PWM 测试和校准会立即取消并关桥。 |
| `estop`、`clear` | 立即关桥并锁存急停，或在故障源排除且采样有效后清故障回到 IDLE。 |
| `pwm <A占空比> <B占空比> <C占空比> <毫秒>` | 直接 PWM 测试。占空比取 `min_duty` 至 `1 - min_duty`，时长为 1 至 10000 ms 的整数，到期自动关桥。 |
| `cal <动作>`、`cal status` | 启动有时限的带电校准，或读取最近一次 R 标定的低、高两档完整窗口。标定动作见[单轴校准](calibration.md#执行单项校准)。 |
| `inject <故障>` | 输出运行时注入一次缺采样（`adc`）、缺编码器读数（`spi`）、计算超期（`overrun`）或软件 break（`break`）。 |
| `trace arm <分频>`、`trace start <分频>` | 从下一次接受的运动或输出命令开始发送，或从下一拍开始发送。分频可请求 1 至 10000，实际值至少为 400。应答返回 `trace`、`decimation` 和 `tick_hz`。 |
| `trace stop` | 停止实时发送或取消等待触发的录波。可重复调用。 |
| `table <表名> <索引>` | 读取 `encoder` 或 `cogging` 表中 0 至 255 号量化节点及尺度。 |

UART 和 CAN 启动闭环时都启用远程命令超时。已接受的电流、运动和力矩设定，以及心跳，会刷新时限。单独查询状态时，时限照常递减。校准和直接 PWM 测试分别使用校准总时限和指定时长。校零或校准结果尚待应用时，等前台处理完再启动下一次动作。

#### 读取采样与录波

`info.trace_stream=1` 表示支持实时发送。UART 逐行返回数据，JSON 是命令应答，以 `@` 开头的行是录波样本。样本行由 `@`、88 个 Base64 字符及 LF 组成。解码后的前 64 字节含小端 `tick`、`cycle`、13 个 IEEE 754 单精度信号和 4 个单字节状态标志。后 2 字节是前 64 字节的 CRC-16/CCITT-FALSE，小端序。主机可用无符号时钟差恢复 `tick` 回绕，并用 `cycle` 差与实际分频比较来标记丢帧。

浮点信号依次为 `ia`、`ib`、`id`、`iq`、`iq_ref`、`da`、`db`、`dc`、`position`、`velocity`、`velocity_ref`、`acceleration_ref`、`position_error`。标志依次为 `state`、`fault`、`voltage_limited`、`current_limited`。

固件只保留最新待发样本，命令应答优先使用串口。收到 `trace stop` 后停止推送。旧固件的板上录波则在 `status.trace_ready=1` 后，通过 `trace get <索引>` 读取 0 至 63 号样本。

- `position_whole + position_turn` 是由单圈编码器展开的机械多圈位置，`velocity` 的单位为圈/s。编码器连续性中断或重新配置后，位置起点会重建。用 `position_valid` 和 `continuity_losses` 判断这一段多圈位置能否继续使用。
- `raw_valid` 表示原始转换有效，`current_valid` 表示标定后的电流可用，`adc_range` 是配置的 ADC 码线性窗。C 相原始数据只在关桥时更新。关桥与采样边界见[板卡与固件参考](hardware-reference.md#采样与-pwm-时序)。
- `trace` 的 `da`、`db`、`dc` 是该拍计算的待提交占空比。电流已在该拍开始时采到，比较波形时保留从采样到谷底更新的间隔。`position` 保存单圈小数部分，`velocity_ref`、`acceleration_ref` 和 `position_error` 分别为规划机械速度、规划加速度和实测减规划的位置误差。
- `voltage_limited` 和 `current_limited` 表示控制器正在限幅。轴故障看 `fault`，板层故障看 `board_fault`。

### CAN 协议

接入已终端匹配的经典 CAN 总线。板卡使用 500 kbit/s，节点号取 `can_node_id`，默认 `1`，范围为 1 至 127。协议只接收 11 位标准 ID、8 字节的数据帧。

| 方向 | 标准 ID | 字节 0–3 | 字节 4–7 |
| --- | --- | --- | --- |
| 主机到板卡 | `0x200 + node` | 操作码、`0`、`0`、`0` | 有限的 IEEE 754 小端 `float32` 参数。无参数时填零。 |
| 板卡到主机 | `0x280 + node` | 轴状态、轴故障、请求操作码、是否接受（`0` 或 `1`） | 当前测得的 Iq，小端 `float32`，单位为 A。 |

| 操作码 | 动作 | 操作码 | 动作 |
| ---: | --- | ---: | --- |
| 0 | 查询状态 | 6 | 启动位置模式 |
| 1 | 斜坡停机 | 7 | 清故障 |
| 2 | 急停 | 8 | 心跳 |
| 3 | Iq（A） | 9 | 速度（圈/s） |
| 4 | 相对位置（圈） | 10 | 将当前位置设为已知参考（圈） |
| 5 | 启动电流模式 | 11 | 外部前馈力矩（N·m） |

帧通过格式检查后，固件尝试发送命令应答，并约每 100 ms 另发一帧周期状态（操作码 `0`，接受位 `1`）。轴状态和故障字段分别使用 `AxisState` 和 `AxisFault` 的数值。发射 FIFO 满时丢弃应答并累计错误。见[帧解析](../phasechord/communication/can_protocol.c)、[总线收发](../phasechord/communication/can.c)和[轴状态枚举](../phasechord/app/axis_controller.hpp)。

发生 Bus-Off 后，固件每隔约 100 ms 尝试重新同步。若轴已因远程超时锁存，恢复通信后仍需显式清故障和启动。验证 CAN 负载、错误恢复和超时关桥的方法见[硬件验证](hardware-validation.md)。
