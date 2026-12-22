# 单轴阻抗控制（CAN FD 与 921600 串口）

阻抗模式在每次外环更新中计算电机轴力矩：

```text
tau = Kp * (q_ref - q) + Kd * (omega_ref - omega) + tau_ff
Iq  = limited(tau) / Kt
```

`q`、`omega` 使用 `reference` 建立的电机轴机械坐标，单位为 rad、rad/s；力矩为 N·m。正方向沿用板上 `direction` 与换相标定。它们不是减速器输出轴坐标，主机负责减速比与输出轴单位换算。

五个设定在控制锁内一次替换，约 1 kHz 外环使用同一份设定，默认在本拍 PWM 成功提交后生成下一拍 Iq。两次外环之间收到多帧时采用最后一份完整设定；不混合不同帧的字段。原 20 kHz 电流环、力矩限幅、方向性 Iq 限幅、电压限幅、软行程、超速与跟随误差保护继续生效。[轴控制器](../phasechord/src/motor/axis_controller.cpp)、[伺服](../phasechord/src/motor/servo.cpp)

![1 kHz 单轴阻抗模式在控制锁内替换五字段 SI 目标，纯 PD 刚度/阻尼与直接前馈经力矩限幅后换算 Iq_base](artifacts/impedance-control-loop.drawio.svg)

[查看原图（SVG，可放大）](artifacts/impedance-control-loop.drawio.svg)

阻抗律不使用原位置 PID 的积分、轨迹规划、惯量、摩擦或齿槽补偿。电流环的 R/L 与反电势电压前馈仍按配置工作。`omega_ref` 只参与阻尼项，不会自动积分推进 `q_ref`；连续轨迹须由主机同时给出位置与速度。`Kp=Kd=0` 合法，用于纯前馈；全部为零时目标力矩精确为零。

## 启动与退出

1. 通过现有管理通道完成 R/L、换相、相电流峰值口径的 `torque_constant_nm_per_a`、正的力矩/速度/电流限值及适用保护配置。原 `position_kp` 可以为零，新模式增益来自每帧设定。
2. 在空闲关桥、编码器与位置有效时，用已有 `reference <圈数>` 或 CAN 操作码 `10` 建立已知机械坐标。这里的既有接口仍使用圈；所有配置重配完成后再建立参考，重配会使机械参考失效。
3. 查询 `info`，确认协议版本为 `fw >= 6`（CAN FD 原生 float32 帧），再查询 `ready impedance`。查询不启动、不清故障、不刷新控制时限。
4. 通过 `start impedance` 或实时 ID 的操作码 `13` 显式启动。初始位置取当前机械参考位置，Kp、Kd、速度与前馈均为零，先保持零力矩。随后通过 CAN FD 五字段帧（`0x100 + node`，20 字节）或串口 `impedance <q> <omega> <kp> <kd> <tau_ff>` 下发设定。
5. 正常停止用原 `stop`／操作码 `1`，按 `stop_ramp_a_s` 从实际限幅后的 Iq 降到零再关桥；急停沿用 `estop`／操作码 `2`。

阻抗模式始终受 `command_timeout_ms` 控制时限约束，配置仍为原来的 1–10000 ms。只有受理的完整五字段设定（CAN 帧或串口 `impedance`）刷新该时限；查询、拒绝输入及旧 `ping`／心跳不保活。模式内拒绝旧 `iq`、`move`、`velocity` 和 `torque_ff`；切换控制模式须先停止回到空闲，再显式启动。

超时或故障锁存后不会因收到设定或通信恢复而重新启动；须排除原因，再显式清故障、启动。仅收到五字段设定也不会从空闲开桥。Bus-Off 沿用现有恢复策略，本身不立即锁存轴故障；短于命令时限的通信中断期间保持最后设定，若在期限内恢复合法更新可继续原动作。

## 串口文本命令与遥测推流（921600 baud）

单轴通过 USART1（921600 baud，8N1）控制时，不需要问答绑定的高频二进制帧：

- 下行命令：`impedance <q_ref> <omega_ref> <Kp> <Kd> <tau_ff>`，单位依次为 `rad`、`rad/s`、`N·m/rad`、`N·m·s/rad`、`N·m`。参数按 SI 浮点解析，直接受板上 `torque_limit_nm`、`velocity_limit_turns_s` 与软行程约束。
- 命令回执：串口返回一行 JSON，含受理结果、`state`、`fault` 及当拍 `q`、`omega`、`iq` 与有效性标记 `valid:[q,omega,iq]`；被拒时附带原因字段（`impedance_state`、`impedance_parameter`、`velocity_limit`、`torque_limit`、`soft_travel`）。
- 解耦高速观测：配合已有 `stream on [Hz]`（最高 500 Hz），串口推流中的状态名正确报告 `"impedance"`，可实现低频按需调参或定时续期保活与高频状态回传分离。

Qt 工作台在 **设备调试 → 电机试转 → 外环 → 阻抗** 子模式下已接入串口（`impedance` + `stream`）、CAN 及模拟模式，默认 200 Hz，支持 1–500 Hz 配置与在线调整。CAN 下经管理通道（`0x300 + node` / `0x380 + node`）收发与串口相同的文本命令，以回执作反馈，不发 `0x100 + node` 阻抗帧；急停使用 `0x200 + node`。支持 SI 单位目标、回执状态与边界预检；实际功率级验收仍按[实板验证](hardware-validation.md#阻抗控制)执行。

## CAN FD 地址与帧定义

仅当板卡运行在 **CAN FD + BRS 模式（`can_fd = 1`，默认）** 时开放 `0x100 + node` / `0x180 + node` 阻抗扩展通道（仲裁段 1 Mbit/s，数据段 5 Mbit/s，标准 11 位 ID，节点范围 1–127）。若将板卡切换为经典 CAN 2.0 模式（`can_fd = 0`），Filter 0 仅接收 `0x200 + node` 实时控制帧并硬件拒绝 `0x100 + node` 阻抗帧，不恢复旧 8B 定点压缩：

| 消息 | ID | 负载 |
| --- | --- | --- |
| 阻抗设定 | `0x100 + node` | 20 字节，五个小端 IEEE 754 `float32` |
| 阻抗反馈 | `0x180 + node` | 16 字节，受理/状态/故障与实际 `q`、`omega`、`Iq`（小端 `float32`） |
| 实时命令 | `0x200 + node` | 8 字节 FD 帧；操作码 `13` 启动阻抗，参数填零 |
| 实时反馈 | `0x280 + node` | 8 字节 FD 帧；操作码 `13` 的启动回执仍在这里 |
| ISO-TP 管理 | `0x300/0x380 + node` | 64 字节 CAN FD ISO-TP ASCII/JSON 协议 |

原操作码 0–12 不变（12 为音频注入），13 为启动阻抗。轴状态 `impedance=8`、`tone=9`。协议自 `fw=6` 起切换为 CAN FD 原生浮点载荷，彻底去除旧 8B 定点压缩及量程天花板。

标准过滤器 0 使用 DUAL ID 匹配实时命令与阻抗设定，均进入 FIFO0；过滤器 1 和 FIFO1 管理通道保留。前台每轮最多处理三帧 FIFO0，再处理管理帧，避免无界循环。[传输层](../phasechord/src/communication/can.c)

## 五字段负载（20 字节）

按 `q_ref | omega_ref | Kp | Kd | tau_ff` 顺序排列，每字段占 4 字节小端 IEEE 754 单精度浮点（`-0.0f` 编码时规范化为 `+0.0f`），所有零值编码为 20 个 `00`：

| 字节偏移 | 字段 | 单位 | 约束 |
| --- | --- | --- | --- |
| 0–3 | `q_ref` | rad | 有限 `float32` |
| 4–7 | `omega_ref` | rad/s | 有限 `float32` |
| 8–11 | `Kp` | N·m/rad | 有限非负 `float32` |
| 12–15 | `Kd` | N·m·s/rad | 有限非负 `float32` |
| 16–19 | `tau_ff` | N·m | 有限 `float32` |

编码器与解码器拒绝任何 `NaN`/`Inf`（及编码侧负 `Kp`/`Kd`）。独立测试向量：

```text
q=12.5, omega=-35.25, Kp=4.75, Kd=0.125, tau_ff=-1.25
=> 00 00 48 41 00 00 0D C2 00 00 98 40 00 00 00 3E 00 00 A0 BF
```

接收后还要按本板配置检查：速度参考不得超过全局速度上限，前馈不得超过力矩上限，启用软行程时位置参考必须在行程内。拒绝整帧时保留上一份设定且不刷新时限；实际控制力矩再与全局力矩和方向性电流限值取交集。

启用跟随误差保护时，误差比较对象也是本帧位置和速度参考，即使对应增益为零；主机应为纯阻尼、纯前馈试验提供一致参考。[可移植 C 编解码与公开常量](../phasechord/src/communication/can_impedance.h)

## 反馈负载（16 字节）

每个格式正确的新设定帧（20 字节且全部字段有限）都尝试发送一次 16 字节反馈，包括模式或参数拒绝；非法类型、长度（非 20B）、节点或含 `NaN`/`Inf` 帧计错且不分派。`accepted` 只表示本次命令受理，不证明 PWM 已提交或实际运动已验收。

| 字节偏移 | 内容 |
| --- | --- |
| 0 | `state`（`uint8`，轴状态枚举） |
| 1 | `fault`（`uint8`，轴故障码） |
| 2 | `flags`（bit0 `accepted`、bit1 `position_valid`、bit2 `velocity_valid`、bit3 `iq_valid`；bit4–7 保留 0） |
| 3 | 保留 `0` |
| 4–7 | 机械参考位置 `q`（小端 `float32`，rad） |
| 8–11 | 实测机械速度 `omega`（小端 `float32`，rad/s） |
| 12–15 | 实测 `Iq`（小端 `float32`，A） |

独立反馈向量（`state=8, fault=5, accepted=true, valid=[1,1,1], q=12.5, omega=100.0, iq=-9.75`）：

```text
=> 08 05 0F 00 00 00 48 41 00 00 C8 42 00 00 1C C1
```

无效或非有限测量的对应有效位清零，线上值编码为 `0.0f`；接收端若发现保留位非零或任一测量为 `NaN`/`Inf` 时拒收该帧。

反馈反映受理时的一致性采样，位置还要求机械参考有效，Iq 要求电流和换相观测有效。发送 FIFO 满时仍处理设定，但丢反馈并计错；沿用实时回执 100 ms 过期取消机制。没有报文时间戳，接收时间不能代替精确采样时间，须实测往返时延、负载和拥塞条件后确定可用主机频率。

## 验证范围

主机测试覆盖 20B/16B 独立小端编码向量、`-0.0f` 规范化、大动态范围无损往返、非有限与负增益拒绝、保留位/非有限反馈拒收、串口 `impedance` 解析与 JSON 回执/拒因/`stream` `"impedance"` 状态名、单位换算、纯弹簧/阻尼/前馈、五字段替换、限矩限流、软行程、跟随/超速/超时、模式切换和停止恢复。CAN FD 传输测试使用假的轴回调，验证真实收发层的地址、FD+BRS 格式、FIFO、拒绝经典 2.0 帧与拒绝反馈。[codec 测试](../phasechord/tests/communication/can_impedance_test.c)、[命令测试](../phasechord/tests/communication/command_test.c)、[推流测试](../phasechord/tests/communication/stream_wire_test.c)、[控制器测试](../phasechord/tests/motor/axis_controller_test.cpp)、[反馈拼装测试](../phasechord/tests/communication/axis_observation_test.cpp)

主机测试与 Release 链接检查不能证明实际 ISR 时间、控制锁持续时间、CAN 往返延迟、负载响应或硬件关断。实板验收由用户按[硬件验证](hardware-validation.md#阻抗控制)执行；验收前不把这份固件视为已验证的关节驱动。
