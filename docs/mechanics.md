# 从录波估算电机轴惯量与摩擦

用 `phasechord.exe --cli identify-mechanics` 从 `trace.csv` 离线估算电机轴惯量和两向有效摩擦。命令输出 JSON，供复核后写入配置。

当前固件已移除快环串口录波，不生成此命令所需的同步数据。下述板上录制流程仅用于支持录波的旧固件；模型与历史 CSV 仍可离线分析。低频 `status.csv` 不能替代拟合所需的同步电流和速度样本。

对于 `fw >= 5` 的当前固件，在线辨识 `Kt`、正反向库仑摩擦与转动惯量 `J` 请改用基于 `500 Hz` 精简遥测流的 `phasechord.exe --cli identify-motor`（或工作台 **标定校准** 步骤 5），无需旧录波通道或预先填写 `Kt` / 速度环增益，详见[在线参数辨识](calibration.md#在线参数辨识identify-motor)。

## 录制正反向运动

先验收电流环和位置控制。用独立力矩基准核对电机轴转矩常数 `Kt` 和转矩方向。`Kt` 的单位为 N·m/A，电流按幅值不变 Park 变换下的相电流峰值计。重复试验时保持负载、传动和安装姿态一致，记录温度与润滑状态。

1. 按 [P4 实板试验](hardware-validation.md#p4-位置与速度)准备台架，启用 `p4.move_trace_decimation`。使用适合夹具的速度和加速度，预留反转行程。
2. 分别记录正、反向位置移动，重复几轮并保存到不同目录。两个方向都要包含不同的实测加速度。检查编码器速度估计的延迟，避免掩盖加减速过程。
3. 从每轮 `result.json` 的 `trace_actions` 核对实际分频和丢样。实时串口录波在 20 kHz 下按分频 400 采样时，每隔 20 ms 一个样点。显式请求分频 500 时，每隔 25 ms 一个样点。动作需持续足够长，让每个方向都有多个覆盖加减速的拟合窗口。

工具从 `trace.csv` 读取 `label`、`sample`、`tick`、`velocity`、`iq`、`state`、`fault`、`voltage_limited` 和 `current_limited`。`tick` 为 32 位板上计时器值，`velocity` 的单位为电机轴圈/s，`iq` 的单位为 A。`status.csv` 的串口轮询时间精度不足以用于拟合。

## 拟合并复核结果

部署工作台并将 `phasechord.exe` 所在目录加入 `PATH`。[构建和部署工作台](build.md#构建和部署工作台)

将 CSV 路径和 `--kt` 替换为实测值，`--tick-hz` 使用各轮 `result.json` 中的 `info.tick_hz`。同一次拟合的录波须使用相同的计时频率。`--window-ms` 至少取连续采样间隔的两倍。下例的 60 ms 适用于 20 kHz 下分频 400 或 500 的录波，仍须核对动作时长和有效样本数。

```powershell
phasechord.exe --cli identify-mechanics run-a/trace.csv run-b/trace.csv `
  --kt 0.08 --tick-hz 170000000 --window-ms 60 --min-speed 0.05
```

默认选择 `position_forward` 和 `position_reverse`。使用其他标签时，对每个标签分别指定一次 `--label`。完整选项见 `phasechord.exe --cli identify-mechanics --help`。

![trace.csv 先筛选无故障、未限幅且连续的样点，再从同一时间窗口估计角加速度和力矩；按实测速度分为正负两向，用共享惯量和两个独立截距输出 JSON，供人工复核](artifacts/op-mechanics-identification.drawio.svg)

[查看原图（SVG，可放大）](artifacts/op-mechanics-identification.drawio.svg)

拟合以 `tick` 计算实际时间间隔并处理 32 位回绕。每个窗口从 `velocity` 的端点变化求平均角加速度 `α = 2π·Δvelocity/Δt`，以 `iq` 的梯形积分均值乘 Kt 求平均力矩 `τ`。两者使用同一实际窗口时长。标签用于选动作，正负分组取实测速度符号，不取标签中的方向名称。

只取电流或位置模式中无故障、未限幅的样点。文件、标签或模式切换，速度低于门槛，方向反转、丢样、零时间间隔、时间差达到半个 32 位计数范围，或样点间距超过半个窗口时，工具重新开始窗口。各方向至少需要两个有效窗口，还须通过组内加速度变化检查，才会输出共享 J 和两个截距。[拟合实现](../desktop/src/cli/mechanics.cpp)、[不规则采样、分段和可辨识性测试](../desktop/tests/cli/mechanics_test.cpp)

拟合成功时，用下面的字段检查结果。

| 字段 | 含义 |
| --- | --- |
| `inertia_kg_m2` | 折算到电机轴的惯量。 |
| `friction_positive_nm`、`friction_negative_nm` | 正向截距和负向截距的反号，单位为 N·m。 |
| `directions`、`rms_torque_residual_nm` | 两向的有效窗口数、截距及拟合残差 RMS。 |
| `compatible_parameter_signs` | `true` 表示惯量为正且摩擦幅值非负。为 `false` 时，检查方向、电流标定、负载偏置和激励。 |

出现 `Need at least two usable windows in each direction` 时，检查所选标签及限幅、速度、采样间隔，再补录有效数据。若报告加速度变化不足，增加同向试次中的加减速差异，并用静止噪声和速度估计误差评估 `--min-accel-spread`。该选项默认 0.5 rad/s²。残差偏高或重复试验结果不一致时，复核试验条件和拟合窗口。

模型为 `τ = J·α + b(direction)`，两向共用一个惯量 J，各有独立截距。正向截距直接作为正向有效摩擦，负向截距取反后作为负向有效摩擦。恒定外力（例如重力）与方向摩擦一起计入截距。需要估计摩擦时，可卸载或选择不受重力影响的姿态。带固定外力取得的结果可作为该工况的有效摩擦。速度相关摩擦、齿槽和随角度变化的外力也会影响残差。

`compatible_parameter_signs` 只检查惯量和摩擦的符号，不证明拟合质量。命令只输出 JSON，不打开串口、不写 RAM，也不执行 `save`。核对 Kt、方向、残差和多轮重复性后，再人工写入并保存[惯量和摩擦参数](config-format.md)。

## 用模型录波演练

构建 `servo_plant_test` 后，在 Windows 上从仓库根目录运行以下命令。`--trace` 将模型录波写入 CSV，最后一条命令使用默认 20 ms 拟合窗口。[主机测试构建步骤](build.md#运行固件主机测试)

```powershell
./phasechord/build/host-tests/servo_plant_test.exe --trace phasechord/build/host-tests/model-trace.csv
phasechord.exe --cli analyze phasechord/build/host-tests/model-trace.csv
phasechord.exe --cli identify-mechanics phasechord/build/host-tests/model-trace.csv --kt 0.08
```

模型正反各移动 0.12 圈，在 20 kHz 控制周期上按分频 200 录波。`analyze` 应显示两段各 64 点，每段首末间隔 0.63 s。`iq` 与 `velocity` 来自模拟 ADC 和量化编码器反馈。

| 参数 | 模型值 | 默认选项下的拟合值（约） |
| --- | ---: | ---: |
| `inertia_kg_m2` | 0.002000 | 0.002049 |
| `friction_positive_nm` | 0.004500 | 0.004067 |
| `friction_negative_nm` | 0.007000 | 0.006536 |

模型使用 `Kt = 0.08 N·m/A`，并包含黏性阻尼和零速附近的摩擦平滑。默认选项下，每向有 25 个有效窗口，拟合残差 RMS 约为 0.000648 N·m。实物电机参数须以实测录波为准。
