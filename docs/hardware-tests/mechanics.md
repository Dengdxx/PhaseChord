# 从 P4 实测估算电机轴惯量与方向摩擦

`phasechord.exe --cli identify-mechanics` 只读取保存的 `trace.csv`，输出惯量、两向有效摩擦和拟合残差。运行无需连接驱动板，参数由操作者评估后另行配置。

## 取得有辨识度的记录

1. 按 [P4](P4.md) 用独立力矩基准校验电机轴转矩常数 `Kt`、正方向和 dq 电流约定。这里 `Kt` 的单位是 N·m/A，电流为幅值不变 Park 变换下的相电流峰值约定。保持负载、传动和安装姿态一致，记录温度与润滑状态。
2. 打开 `p4.move_trace_decimation`，使用电机轴可承受的速度和加速度，在正负两向分别记录多个不同加速水平。有同方向加速、减速和近恒速窗口时，结果更容易核对。重复几轮 P4 并保存不同输出目录。固定负载下做方向反转前，保留足够行程。以足够快的编码器 PLL 给出实测速度估计，并确认其延迟没有淹没有效运动。
3. 每次捕获 64 点，从运动命令触发起连续取样。20 kHz、分频 50 时点间隔约 2.5 ms，总跨度约 158 ms。按实际加减速持续时间选分频，保证每个分析窗口包含多个样点。记录落在静止或等待、始终限幅、方向单一，或缺少实际速度变化时，需要更换捕获参数。P4 默认关闭运动跟踪捕获，`status.csv` 的串口轮询时间精度也不足以代替 `trace.csv`。

```powershell
phasechord.exe --cli identify-mechanics run-a/trace.csv run-b/trace.csv `
  --kt 0.08 --tick-hz 170000000 --window-ms 20 --min-speed 0.05
```

`--kt` 的示例值须换成该电机的实测值。`--tick-hz` 来自这些运行的 `result.json` 中 `info.tick_hz`，同一拟合使用同一计时频率；PWM 频率和跟踪分频可以不同。默认选取 `position_forward` 和 `position_reverse`；可重复使用 `--label` 选取有合适激励的其它采集标签。

## 拟合与核对

用 `tick` 解开 32 位回绕，用 `velocity` 的窗口端点变化计算平均实测角加速度 `2π·Δvelocity/Δt`，并对 `iq` 做时间加权积分得到窗口平均扭矩 `Kt·∫iq·dt/Δt`。经过零速附近、饱和、故障、状态切换或时间断点的窗口会被切断；参考速度、参考加速度和指令电流不参与拟合。要求两向各至少两个有效窗口，且实测角加速度在方向内部有足够变化。`--min-accel-spread` 控制最低加速度离散度，默认 `0.5 rad/s²`；应按静止噪声和速度估计误差调整。

拟合模型为 `τ = J·α + b(direction)`。`inertia_kg_m2` 是折算到电机轴的惯量。`friction_positive_nm` 取正向截距，`friction_negative_nm` 取负向截距的反号。两向数据的恒定外力（例如重力）和两个未知方向摩擦共享截距，因此两者无法靠本工具单独分离。建议用卸载或不受重力的姿态估算摩擦，或固定姿态把结果解释为有效摩擦。速度相关的摩擦、齿槽和随角度变化的外力会推高残差，应比较不同速度与角位置的重复试验。

输出给出两向窗口数、平均拟合残差的 RMS 和截距。`compatible_parameter_signs` 为假表示惯量或摩擦符号与当前固件参数约定不符，检查方向、电流标定、负载偏置和激励。较高残差或跨试验不一致时，先检查实验条件和拟合窗口。

## 无硬件演练

使用主机测试中的平均化 PMSM 模型跑正反各 `0.12` 圈。显式传入 `--trace` 才会写出 CSV。模型沿用固件的 64 点跟踪记录，20 kHz 下分频 200，每段跨度 `0.63 s`。`iq` 和 `velocity` 来自闭环对模拟 ADC 与 14 位编码器数据的估计。

```powershell
cmake --build phasechord/build/host-tests --target servo_plant_test
./phasechord/build/host-tests/servo_plant_test.exe --trace phasechord/build/host-tests/model-trace.csv
phasechord.exe --cli analyze phasechord/build/host-tests/model-trace.csv
phasechord.exe --cli identify-mechanics phasechord/build/host-tests/model-trace.csv --kt 0.08
```

模型用 `Kt = 0.08 N·m/A`、电机轴惯量 `J = 0.002 kg·m²`、黏性阻尼 `0.00025 N·m/(rad/s)` 和两向干摩擦（正向 `0.0045 N·m`、负向 `0.0070 N·m`），在 `±0.08 rad/s` 内平滑过零。模型无外部扭矩。默认辨识每向接受 25 个窗口，扭矩残差 RMS 约 `0.000648 N·m`。

| 参数 | 模型值 | 辨识结果 | 相对偏差 |
| --- | ---: | ---: | ---: |
| `inertia_kg_m2` | 0.002000 | 0.002049 | +2.4% |
| `friction_positive_nm` | 0.004500 | 0.004067 | −9.6% |
| `friction_negative_nm` | 0.007000 | 0.006536 | −6.6% |

辨识模型只用两向常量表征摩擦，模拟数据仍含黏性阻尼、量化和 PLL 动态。结果用于核对采集格式、流程和误差量级，实物参数须用 P4 实测记录估算。
