# 从录波估算电机轴惯量与摩擦

`phasechord.exe --cli identify-mechanics` 从 `trace.csv` 估算电机轴惯量、两个方向的有效摩擦和拟合残差。拟合在本机运行，无需连接控制板。结果以 JSON 输出，由操作者评估后另行配置。

## 录制正反向运动

先验收电流环和位置控制。用独立力矩基准核对电机轴转矩常数 `Kt` 和转矩方向。`Kt` 的单位为 N·m/A，电流按幅值不变 Park 变换下的相电流峰值计。重复试验时保持负载、传动和安装姿态一致，记录温度与润滑状态。

1. 按 [P4 实板试验](hardware-validation.md#p4-位置与速度)准备台架，启用 `p4.move_trace_decimation`。使用适合夹具的速度和加速度，预留反转行程。
2. 分别记录正、反向位置移动，重复几轮并保存到不同目录。两个方向都要包含不同的实测加速度。检查编码器速度估计的延迟，避免掩盖加减速过程。
3. 按实测加减速时间选择分频，让每个拟合窗口有多个样点。实时串口录波在 20 kHz、分频 400 时相邻样点间隔为 20 ms。如果有效窗口不足，检查实测动作时长与 `trace_actions` 中的分频和丢样数据后再采集。

工具从 `trace.csv` 读取 `label`、`sample`、`tick`、`velocity`、`iq`、`state`、`fault`、`voltage_limited` 和 `current_limited`。`tick` 为 32 位板上计时器值，`velocity` 的单位为电机轴圈/s，`iq` 的单位为 A。`status.csv` 的串口轮询时间精度不足以用于拟合。

## 拟合并复核结果

先[部署工作台](build.md#构建和部署上位机)，并将 `phasechord.exe` 所在目录加入 `PATH`。以下命令从仓库根目录运行。将 CSV 路径和 `--kt` 的值替换为实测值。`--tick-hz` 使用各轮 `result.json` 中的 `info.tick_hz`，同一次拟合的录波须使用相同的计时频率。

```powershell
phasechord.exe --cli identify-mechanics run-a/trace.csv run-b/trace.csv `
  --kt 0.08 --tick-hz 170000000 --window-ms 20 --min-speed 0.05
```

默认选择 `position_forward` 和 `position_reverse`。使用其他标签时，对每个标签分别指定一次 `--label`。完整选项见 `phasechord.exe --cli identify-mechanics --help`。

拟合以 `tick` 计算实际时间间隔并处理 32 位回绕。每个窗口从 `velocity` 的端点变化求平均角加速度，以 `iq` 的时间加权均值求平均力矩。零速附近、限幅、故障、模式切换、方向反转或采样不连续时，工具重新开始窗口。相邻样点间距须在 `--window-ms` 的一半以内。

拟合成功时，用下面的字段检查结果。

| 字段 | 含义 |
| --- | --- |
| `inertia_kg_m2` | 折算到电机轴的惯量。 |
| `friction_positive_nm`、`friction_negative_nm` | 正向截距和负向截距的反号，单位为 N·m。 |
| `directions`、`rms_torque_residual_nm` | 两向的有效窗口数、截距及拟合残差 RMS。 |
| `compatible_parameter_signs` | `true` 表示惯量为正且摩擦幅值非负。为 `false` 时，检查方向、电流标定、负载偏置和激励。 |

出现 `Need at least two usable windows in each direction` 时，检查所选标签及限幅、速度、采样间隔，再补录有效数据。若报告加速度变化不足，增加同向试次中的加减速差异，并用静止噪声和速度估计误差评估 `--min-accel-spread`。该选项默认 0.5 rad/s²。残差偏高或重复试验结果不一致时，复核试验条件和拟合窗口。

模型为 `τ = J·α + b(direction)`。恒定外力（例如重力）与方向摩擦一起计入截距。需要估计摩擦时，可卸载或选择不受重力影响的姿态。带固定外力取得的结果可作为该工况的有效摩擦。速度相关摩擦、齿槽和随角度变化的外力也会影响残差。复核结果后，可单独设置并保存[惯量和摩擦参数](config-format.md)。

## 用模型录波演练

按[主机测试构建步骤](build.md#运行固件主机测试)构建 `servo_plant_test`。在 Windows 上从仓库根目录运行以下命令，`--trace` 将模型录波写入 CSV。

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
