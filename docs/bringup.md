# 连接板卡并查询固件

固件正常启动后进入空闲状态（IDLE）并持续采样；六路实际关断仍需本板检查。首次上板先核对断电状态、供电关系和批准的电压/限流，再人工上电测量供电及静态关桥，不按 P0–P6 连续运行。仅 SWD 供电须先验证供电能力、反灌和 VCCA 行为，不设为每板必经步骤。带电或运动动作须具备可信采样、适用保护证据、机械条件和独立断电手段。[任务与供电边界](hardware-validation.md#阶段与供电边界)

> [!CAUTION]
> 工程板图及候选测点尚未实物核对。接线前须确认本板版本、引脚方向、外露接触点和参考网络，不能仅凭同名位号套用其他板图。未确定的供电范围或缺少适用保护依据时，禁止相应带电试验；人工准备声明与模拟结果不能替代这些证据。[板卡参考与原理图](hardware-reference.md)、[工程板图与测点来源](../desktop/README.md#查看硬件测试引导)

## 查询设备状态

1. 用 USB 数据线将板卡的 CH343P 转串口接口接到电脑。
2. 打开工作台，在 **设备调试** 的 **数据来源** 中选择 **串口**，选择端口后点击 **连接**（CAN 接口选 **CAN** 并填写后端、通道与节点）。也可先断开工作台会话，在 PowerShell 中执行以下命令。将已部署的 `phasechord.exe` 所在目录加入 `PATH`，并将 `COM5` 换成 `ports` 列出的实际端口。见[工作台说明](../desktop/README.md)和[构建与部署](build.md)。

   ```powershell
   phasechord.exe --cli ports
   phasechord.exe --cli command --port COM5 info
   phasechord.exe --cli command --port COM5 status
   phasechord.exe --cli command --port COM5 "ready current"
   ```

3. `info` 返回板卡 UID、协议号、构建身份和时钟。当前固件返回 `"fw": 6`（默认包含 PWM/开环/音频/阻抗就绪查询、CAN FD ISO-TP 与串口 `$` 推流），并用 `build_revision`、`build_type` 记录构建来源。快环已移除串口录波，电流波形用外部示波器测量。正常空闲时，`status` 显示 `"state": "idle"`、`"pwm": 0` 和 `"armed": 0`。采样持续运行时，`fresh` 为 `1`。用 `current_valid` 和 `encoder_valid` 分别核对电流和编码器数据。[能力与状态回复实现](../phasechord/src/motor/axis.cpp)
4. 读取 `ready current` 的 `ready` 和 `reason`。查询只检查当次前置条件，不使能 PWM，也不代替台架验收。如果 `ready` 为 `false`，`reason` 给出首个阻塞原因。用 `phasechord.exe --cli doctor --port COM5 --for current` 可同时查看板卡状态和处理提示。`ready pwm` 也可同样查询，但此查询不检查具体占空比/时长，也不批准台架或接线安全。设置新电机或首次调电流环时，按换机流程完成配置和验证。见[从更换电机到第一次电流阶跃](developer-workflow.md)。

## 排查连接和故障

- 系统未列出串口时，检查 USB 数据线、CH343P 驱动和逻辑供电。
- 有端口却无法打开时，先关闭占用端口的软件。
- 收到 `"ok": false` 时，查看回复的 `error`，结合 `status` 排查。
- 轴锁存故障时，先保存故障现场并排除故障源，等采样恢复后执行 `clear`。清除后输出仍关闭。
- 若发生非断电异常复位，先通过 `crash status` 保存 `.noinit` RAM 现场（确认后可 `crash clear`）；启用 `PHASECHORD_CONTROL_HISTORY=ON` 的诊断固件另可用 `history status`、`history read` 读回首故障冻结窗口。

## 使用运动限位

先按上文查询设备，确认轴处于 IDLE。可通过工作台的 `--cli command` 发送 `set`、`reference`、`motion` 和 `ready position`。[查询设备状态](#查询设备状态)、[串口命令参考](protocol.md#串口命令)

1. 根据台架测量设置速度、轨迹和软行程，给机构留出实际停机距离。惯性、外载及已有的相电流可能让机构越过软端点。逐项设置时，先写硬超速值 `velocity_limit_turns_s`，再写软速度和轨迹参数。从默认值录入完全为正的行程区间时先写 `soft_max_turns`，录入完全为负的区间时先写 `soft_min_turns`，以保持暂时生效的区间有效。[参数键与单位](config-format.md#标量顺序与单位)
2. 将关桥的轴置于用独立测量确认的位置，发送 `reference <圈数>`。用 `motion` 检查 `reference_valid` 为 `1`，并核对 `referenced_position_turns`。上电、保存 Flash、重新配置或编码器连续性中断后，须在下次启动前重建参考；用 `set` 单独写入惯量、摩擦或粘滞前馈参数除外。
3. 确认 `ready position` 返回 `"ready": true` 后，按位置试验流程启动并检查正反向运动。启用跟随误差检查后，故障码 `10` 表示实测位置或速度持续偏离规划参考。排查时同时读取 `motion` 和 `status`。[位置与速度试验](hardware-validation.md#p4-位置与速度)

启用软行程后，电流模式也需要有效的机械参考。若台架任务需要直接 PWM 或带电校准，须先取消软行程配置。[运动参考和限流](architecture.md#运动参考和限流)

## 协议参考

- 串口命令行、状态与就绪查询、音频注入与精简遥测（默认 200 Hz，可在 1–500 Hz 内配置并在线调整）见[串口命令参考](protocol.md#串口命令)。
- 当前 `fw: 6` 已移除板上与 `@` 实时录波，改用外部示波器；历史兼容性见[实时录波与瞬态测量](protocol.md#实时录波与瞬态测量)。
- CAN 节点地址、实时控制帧、阻抗帧与 ISO-TP 管理通道见[CAN 协议参考](protocol.md#can-协议)。
