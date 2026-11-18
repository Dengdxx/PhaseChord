# 从更换电机到第一次电流阶跃

日常换机从这里开始。工具直接读取板上 RAM 中的有效配置。`bench-profile.example.json` 描述台架与验收动作，修改它不会把参数写入板卡。固件协议 v3 支持按动作查询和完整配置往返，Flash 仍使用兼容旧数据的 v2 记录。串口由一个工具独占，使用命令行前先断开工作台的串口会话。

## 看清当前状态

将[工作台](../desktop/README.md)所在目录加入 `PATH` 后，从仓库根目录运行以下命令。示例串口 COM5 请替换为 `ports` 实际列出的端口。

```powershell
phasechord.exe --cli ports
phasechord.exe --cli doctor --port COM5
phasechord.exe --cli doctor --port COM5 --for current --json
```

`ports` 列举系统串口，不打开设备。`doctor` 显示板卡 UID、输出状态、故障号与七种动作的就绪结果。每个动作显示固件当时判定的**第一个阻塞原因**。例如电流模式可用、位置模式提示 `torque_constant`，说明可以先调电流环，待测得峰值相电流口径的 Kt 后再调位置。查询本身不启动动作，也不向运行中的轴发送心跳。指定单个动作时，未就绪的退出码为 1。旧固件仍可读取基本状态，工具会告知动作诊断不可用。

## 备份与换机

1. 停机时读取当前板卡，再预览更换后的配置。备份包含 64 个标量、两张 256 点表、板卡 UID 和可选的电机/装配备注。文件名请选尚不存在的路径。

   ```powershell
   phasechord.exe --cli config backup before.json --port COM5 --motor "原电机"
   phasechord.exe --cli config swap --port COM5 --motor "新电机"
   ```

2. 如有同型号、同单位口径的备份，可增加 `--motor-from known-motor.json`，仅复用极对数、相电阻、相电感和 Kt；也可仅指定 `--pole-pairs`。换机保留本板电流标定、ADC 窗口和 PWM 等板级值。原来的 `bus_voltage_v` 只有在供电条件相同且读数仍适用时才有意义。旧的换相有效位、两张补偿表、限流和运动参数回到默认，换成相同极对数也会如此处理。

3. 确认预览后再整体应用。下面的 `swap` 会把**写入前的真实配置**另外保存到 `swap-backup.json`。结果通过读回核对，先在 RAM 生效。要让换机基线在下次上电继续有效，在 IDLE 下执行 `save`；断电前若未保存，旧 Flash 配置会在重启时加载。保存暂停编码器采集，使用软行程限位时需重设本次机械参考。

   ```powershell
   phasechord.exe --cli config swap --port COM5 --motor "新电机" --backup swap-backup.json --apply
   phasechord.exe --cli command --port COM5 save
   ```

回到先前装配时，`phasechord.exe --cli config restore before.json --port COM5` 预览整板差异，加 `--apply` 才写回 RAM；完整恢复要求同一板卡 UID。恢复前确认机械装配确实与备份对应，UID 不能识别电机或编码器安装位置。两份备份也可不连板直接运行 `phasechord.exe --cli config diff before.json after.json`。使用原有 `cfg` 传输命令的串口会话若在上传途中被强制终止，可在重连后用 `phasechord.exe --cli command --port COM5 "cfg abort"` 丢弃未应用的暂存记录并重新读取。

## 按需要做一次试验

同一块已验收的驱动板保留原板级测量结果。新板、改过采样电路或改变接线时，先按 [P0–P2](hardware-tests/README.md) 核实采样、保护与相序。在新电机上确认实际零电流后执行 `zero`，填写实测母线值、适合该电机及夹具的电流与过流限值、校准激励和极对数。每项可查 `phasechord.exe --cli doctor --port COM5 --for <动作>`。

| 本次目标 | 使用的动作 | 得到的结果 |
| --- | --- | --- |
| 获得相参数 | `trial cal r`，再 `trial cal l` | R、L；测阻的两档 Iα、Iβ、Vα 可用 `cal status` 回读 |
| 建立新装配的换相关系 | 允许机械轴自由扫转时运行 `trial cal commutation`；需要周期修正表时选 `trial cal encoder` | 方向、换相偏置及对应校准结果；等待 RAM 应用完成 |
| 核对电流闭环 | `trial iq-step` 正、负方向各运行一次 | 起始零电流检查、Iq 目标和反馈、Id 峰值、限幅与截止余量 |
| 调位置和补偿 | 测得 Kt，整定位置增益、力矩和速度限值后进入 [P4](hardware-tests/P4.md)；电流环及位置保持均可信后再执行 `trial cal cogging` | 正反运动误差、惯量/摩擦辨识和齿槽补偿对照 |

下面的**离线演练**不打开设备。数值用于说明参数格式，带电试验的值按实测电机和夹具选取。真实动作将 `--dry-run` 换成 `--port COM5 --power --out <新的运行目录>`。测阻和阶跃的超时含义不同：前者是等待标定结束的上限，后者是受控停机的上限。齿槽标定正反向共 512 次驻留，要据此选择足够的标定时间。

```powershell
phasechord.exe --cli trial cal r --timeout-s 20 --dry-run
phasechord.exe --cli trial iq-step --amps -0.1 --hold-s 0.5 --timeout-s 2 --max-iq-error-a 0.02 --max-id-a 0.03 --dry-run
```

真实试验会保存当时的运行参数、检查结果和相应记录。Iq 阶跃在零电流基线检查后触发 64 点采样；保持期间由工具维护心跳，完成后请求停机。上升时间用同一记录中跨过 10% 和 90% 的两对样本插值；观测不到完整上升沿时返回空值。进入容差带的时间以抓取首个采样点为起点，且要求至少三个尾部样本保持在带内。报告中的时间只覆盖这次抓取窗口。比较两次同向单动作试验，例如：

```powershell
phasechord.exe --cli compare build/bench/baseline build/bench/candidate --action-label iq_negative
```

在工作台的「波形分析」页分别打开两个试验目录，可按同一动作对齐，查看 Iq、Id、限幅与跟随误差，并用 A/B 游标读取各轮的时间和幅值差。

用 `config backup` 留下候选配置，用 `save` 明确选择断电后要恢复的状态。模型离线试跑见[机械辨识演练](hardware-tests/mechanics.md)，桌面界面见[Qt 工作台](../desktop/README.md)。
