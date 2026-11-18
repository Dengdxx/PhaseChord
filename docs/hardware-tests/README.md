# G431 分阶段实板验收

P0–P6 的实板结果均为**待执行**。主机测试使用模拟传输检查命令、超时、停机和数据落盘。

| 阶段 | 自动采集与检查 | 台架记录 |
| --- | --- | --- |
| [P0](P0.md) | 器件 ID、时钟、20 kHz 采样、PWM 关闭 | SWD、时钟和六路上电电平 |
| [P1](P1.md) | 零偏、噪声、编码器跨圈及反转 | 相序、增益、温漂和错误注入 |
| [P2](P2.md) | 限时 PWM、丢 ADC/SPI、过期计算、软件 break | 死区、采样窗口和物理 COMP 关桥 |
| [P3](P3.md) | 正负 Iq 阶跃、限压恢复、斜坡停机 | 电流和门极波形 |
| [P4](P4.md) | 静止保持、正反位置/速度、模式切换 | Kt、独立位置基准和外扰 |
| [P5](P5.md) | R/L、换相、编码器、齿槽标定和补偿对照 | 失败退出、重复性、独立角度、持久化 |
| [P6](P6.md) | CAN 遥控超时和通信负载、20/30/40 kHz 同工况记录 | CAN 错误、Flash 掉电和热/效率对比 |

主机闭环模型、P4 实测轨迹和离线参数辨识的使用方法见[惯量与摩擦辨识](mechanics.md)。P3/P4 可用两轮相同动作对照开启前馈或轨迹前后的电流和位置误差，命令见各阶段说明。

需要只标定一项或只做一次小电流阶跃时，见[开发调试入口](../developer-workflow.md)。

## 运行

从仓库根目录执行，先将[已部署工作台](../../desktop/README.md)所在目录加入 `PATH`。USB 串口示例使用 COM5；P6 的可选 PCAN-USB 测试需要适配器驱动。

```powershell
phasechord.exe --cli list
phasechord.exe --cli run P3 --dry-run
Copy-Item host/bench-profile.example.json build/bench-profile.json
phasechord.exe --cli run P0 --port COM5 --profile build/bench-profile.json --out build/bench/P0-001
phasechord.exe --cli run P3 --port COM5 --profile build/bench-profile.json --out build/bench/P3-001 --power
```

为每次试验选择新的输出目录。在 `profile` 的 `bench` 中填写板号、固件版本、供电和夹具等信息。按阶段填写必需的测量阈值与目标，示例中未知电机参数保留为 `null`。配置文件中的 `bench` 随结果保存，驱动板参数通过 UART 单独写入，键和值见[参数格式](../config-format.md)。P2–P6 的 `--power` 表示本次允许输出 PWM 与运动。带电前使用限压限流电源、合适的夹具和可独立断开的电源。校零时确保各相实际电流为零。阶段可单独运行。

```powershell
phasechord.exe --cli command --port COM5 info
phasechord.exe --cli command --port COM5 "get pwm_hz"
phasechord.exe --cli capture --port COM5 --seconds 10 --out build/bench/passive-001
phasechord.exe --cli analyze build/bench/P3-001/trace.csv
```

UART 经 CH343P 使用 115200、8N1、ASCII 命令加换行，一条命令对应一条 JSON 回复。实板运行时独占 UART。闭环测试定期发 `ping`，CAN 遥控测试改用 CAN heartbeat。通信驱动、线缆或主机退出导致应急命令无法送达时，使用台架断电并确认桥关断。发出应急命令以及参数临时修改的记录在 `result.json` 中。

## 数据和判定

- `result.json` 保存固件信息、台架配置、时间戳、检查结果、测量摘要和写入命令。设备响应异常与失败检查返回退出码 1。自动检查通过且仍有实物记录待填时返回 `pending` 和退出码 0。
- `status.csv` 保存主机时标、工况标签和 UART 状态。它适合记录稳定值、累计错误和长行程。
- `trace.csv` 保存板上触发后的 64 点快环采样，`tick` 为 TIM2 的 32 位 tick，适合分析瞬态。实测采样间隔取相邻 tick 差或周期号差，允许回绕。表中 `position` 是单圈值，多圈位移用状态表的 `position_whole` 与 `position_turn`。
- `tables.csv` 保存编码器和齿槽表的量化值、尺度、节点位置和解码值。`can.csv` 保存 CAN 命令应答。与示波器和总线分析仪文件一同归档。

把每阶段的实物检查、测值和波形文件填到对应记录表。试验中止后读取状态和参数，对照结果中的写入记录恢复台架设置。P5 校准结果和 P6 扫频设置先在 RAM 生效，Flash 保存由对应记录步骤单独执行。
