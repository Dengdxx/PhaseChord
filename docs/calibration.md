# 校准单轴电机

校准前先完成采样、保护和相序检查。带电校准使用限压限流电源、牢固的夹具和独立断电手段。启用软行程时，固件会拒绝带电校准。[实板验证](hardware-validation.md)

以下步骤使用已部署的工作台命令行。将可执行程序所在目录加入 `PATH`，从仓库根目录执行命令，并把 `COM5` 换成实际端口。运行命令前，先断开工作台图形界面或其他程序的串口会话。见[构建与部署](build.md)。

## 准备参数和零偏

1. 先检查串口和板卡状态。若板上已有需要保留的配置，停机后先备份。见[换机流程](developer-workflow.md#备份与换机)。

   ```powershell
   phasechord.exe --cli ports
   phasechord.exe --cli command --port COM5 status
   ```

   确认 `state` 为 `"idle"`，`pwm` 和 `armed` 均为 `0`。

2. 根据实测供电、电机和夹具填写 `bus_voltage_v`、`current_limit_a`、`trip_current_a` 和 `pole_pairs`，并按本次动作设置 `calibration_voltage_v`、`calibration_current_a`、`calibration_speed_turns_s` 和 `calibration_settle_s`。逐项用 `phasechord.exe --cli command --port COM5 "set <参数名> <数值>"` 写入，再将串口命令替换为 `get <参数名>` 读回。用台架测得的增益、ADC 线性窗和保护阈值限制试验激励。见[参数键与单位](config-format.md#标量顺序与单位)。

3. 确认三相实际电流均为零后执行零偏校准。

   ```powershell
   phasechord.exe --cli command --port COM5 zero
   phasechord.exe --cli command --port COM5 status
   ```

   重复查询 `status`，直到 `zero_active` 为 `0`。确认 `zero` 三项均为 `1` 且 `fresh` 为 `1`。未完成或某相无效时，检查实际电流和 ADC 线性窗后重新校零。`zero` 保持输出关闭，但开始时会清除板层三相旧零偏有效位；超时或取消不会恢复未完成相的旧有效位。零偏先在 RAM 生效，不能按带电校准失败保留旧结果的规则处理。[板层校零](../phasechord/src/board/g431_io.c)

   用 `status.raw` 和 `raw_valid` 核对校零前的 ADC 偏置；原始码可读不等于 `current_valid` 已有效。ADC 原始码实时示波仅适用于支持该能力的旧固件。[被动采样复核](hardware-validation.md#p1-电流采样与编码器)

4. 运行 `phasechord.exe --cli doctor --port COM5 --for r` 查询电阻校准是否就绪。做其他校准时，把 `r` 换成 `l`、`commutation`、`encoder` 或 `cogging`。未就绪时先处理返回的首个阻塞原因。

## 校准依赖

![共用关桥校零、有效采样和台架保护条件后，相电阻是 l 标定的前置结果；换相或编码器校准独立建立方向和偏置，结合 R/L 验证电流环，再以实测 Kt 和运动参数验证位置保持，最后校准齿槽](artifacts/op-calibration-dependencies.drawio.svg)

[查看原图（SVG，可放大）](artifacts/op-calibration-dependencies.drawio.svg)

箭头表示前置依赖，包含本流程要求的实板复核，不是工具自动执行的校准顺序。相电阻和相电感也可来自同口径的外部测量。`r` 不依赖极对数或换相结果；R 到 L 的箭头指 `l` 标定必须使用已生效的 R。已知极对数后，`commutation` 和 `encoder` 均可直接建立方向与偏置，无须先做 `commutation` 再做 `encoder`。齿槽校准使用位置保持，还需要实测 Kt、位置增益和运动限值。

各带电校准共用新鲜且有效的电流、编码器和位置反馈，以及母线和限流配置；软行程须关闭，台架仍须限压限流、固定并能独立断电。逐项以 `doctor --for <动作>` 确认固件就绪，实板重复性另行复核。[就绪与校准依赖实现](../phasechord/src/motor/axis_controller.cpp)、[依赖拒绝测试](../phasechord/tests/motor/axis_controller_test.cpp)

## 执行单项校准

先离线检查电阻校准命令的参数。输出 `No transport opened.` 和本次动作设置表示参数解析成功。

```powershell
phasechord.exe --cli trial cal r --timeout-s 20 --dry-run
```

满足台架要求及就绪条件后，用 `--power` 允许本次试验使能输出，`--out` 指定新目录。

```powershell
phasechord.exe --cli trial cal r --timeout-s 20 --port COM5 --power --out build/calibration/r-001
```

工具查询动作就绪状态，启动校准，等待停机并记录结果。`--timeout-s` 是主机等待上限，允许 0.5 至 1800 秒。按本次动作和配置选择等待时间，固件仍按自身的校准总时限运行。

将上面命令的 `r` 换成所需动作，为每次运行指定新的输出目录和等待时间。动作有前置依赖时，先完成对应校准。

| 动作 | 台架条件 | 结果 |
| --- | --- | --- |
| `r`，再 `l` | 保持电机轴静止。电感校准使用已生效的相电阻。 | 核对 `phase_resistance_ohm` 和 `phase_inductance_h` 为正，并与同口径的外部测量比较。 |
| `commutation` 或 `encoder` | 留出自由转动空间。 | 两项均更新方向和换相偏置并关闭旧齿槽补偿。`commutation` 关闭旧编码器误差表，`encoder` 应用新表。用独立测量和重复试验核对方向。 |
| `encoder_refine` | 先完成换相与闭环验证（需要 `pll_filter_hz > 0`），卸除外载并留足高速双向滑行空间。 | 正反向闭环拉速后关桥自由滑行，直接按原始码过 64 码格边测 `dt_b`，以锁相 8 点均匀起跳环与动能加权保留低阶 `1–4×` 并无偏精修 `≥ 5×` 高阶及局部锐跳；保留原有方向与换相偏置，启用新表并停用旧齿槽补偿。 |
| `cogging` | 先验证电流环与位置/速度闭环，卸除周期性外负载。确保校准扫转速度 `calibration_speed_turns_s` 为正且低于 `velocity_limit_turns_s`，留足双向多圈自由旋转时间。 | 对照补偿前后的低速转速纹波、保持电流或误差。 |

终端输出 `PASS trial` 表示本次校准通过自动检查。打开输出目录中的 `result.json`，在 `checks` 的 `cal_<动作>_complete` 核对 `cal_progress >= 0.999` 且 `cal_failure = 0`。`metrics` 保存本次读回参数，测阻低、高两档见 `metrics.r_windows`。编码器和齿槽表保存在 `tables.csv`。

若显示 `FAIL trial`，查看 `result.json` 中的 `error`、`checks` 和 `metrics.readiness`，并读取 `status`。测阻时还可用 `phasechord.exe --cli command --port COM5 "cal status"` 读取最近的低、高两档完整窗口。单项校准失败或取消不发布该项新结果；连续运行 P5 时，之前成功项仍在 RAM，整轮不会回滚。关桥后读回参数和使能位，核对当前有效结果。工具在异常退出时尝试急停。确认关桥并排除故障后再重试。通信中断且无法确认关桥时，使用独立断电手段。

## 标定质量摘要（cal-quality）

`cal-quality` 读取 `trial cal` 或 P5 的结果目录，把质量指标、失败原因和多轮重复性输出为 JSON。它不连接设备，也不判定合格与否。

```powershell
phasechord.exe --cli cal-quality build/bench/cal-001 build/bench/cal-002 build/bench/cal-003
```

| 字段 | 含义 |
| --- | --- |
| `calibrations.r.quality` | 测阻两档的电流差、直线外推到零电流的电压 `offset_v`、各档 V/I、`\|Iβ\|/\|Iα\|`，以及转子移动范围与上限。各档 V/I 含死区压降，电流越小偏离越大，相电阻以差分结果为准。 |
| `calibrations.<编码器或齿槽>.quality` | 补偿表的有效值和峰峰值，编码器表单位为圈，齿槽表为 A。`min_spacing_ratio` 是校正后相邻节点最小间距与理想间距之比，越接近 0，校正表越接近不单调。 |
| `calibrations.<动作>.cause` | 失败原因。固件的“意外移动”和“响应不足”各对应多种情况，这里按标定动作、进度和测阻窗口细分。 |
| `compensation_ratio` | P5 补偿对照中，正反向各自开启补偿后的速度误差和电流有效值与关闭时之比，小于 1 表示改善。 |
| `repeatability` | 同一动作至少成功 2 次时，各参数的均值与最大差、补偿表的逐点离散。比较前确认各轮的板卡、负载和温度相同。 |

电感拟合残差、编码器与齿槽扫转的正反差异及各节点的采样数只存在于固件标定过程中，不在归档内，摘要不包含这些量。

## 在线参数辨识（identify-motor）

工作台 **标定校准** 页与 CLI 将上述单项校准与两项上位机在线辨识编排为 **3 个工装阶段 × 7 步解耦流程**，避免重复装夹与重复补偿：

| 工装阶段 | 步骤 | 执行方 | 说明与隔离 |
| --- | --- | --- | --- |
| 阶段 1 · 关桥静态 | 1. 三相电流校零 | 固件内置 | PWM 全关，建立 A/B/C 三相 ADC 零偏基准。 |
| 阶段 2 · 锁轴电气（只锁一次轴） | 2. 相电阻与相电感 | 固件内置 | 依次执行 `cal r` → `cal l`；重跑会提示复测步骤 3、5。 |
| 阶段 2 · 锁轴电气（只锁一次轴） | 3. 死区电压辨识（可选） | 上位机 | `500 Hz` 推流配合固件 `2 ms` 全量盒式均值，按端点加权 `±6` 档交错扫频（共 12 档，不依赖换相），以无噪声电压回归电流并自动抵消电流零偏与静态电压偏置；执行前暂置 `deadtime_comp_v = 0`，位移 > `0.004` 圈或拟合值 `≤ 2 mV` 时拒绝并恢复原值。 |
| 阶段 3 · 松轴空载旋转 | 4. 换相与低阶编码器 | 固件内置 | 已知相电阻时自动提升高刚度首趟电压并执行双刚度正反向开环扫转，按 ADC 实测电流做 `1/I → 0` 零力矩外推（低档静摩擦堵转时自动降级回高刚度单趟），生成 `1×–4×` 256 点表；重跑会使步骤 6、7 失效。 |
| 阶段 3 · 松轴空载旋转 | 5. 电磁与机械参数辨识 | 上位机 | `start current` 下跑 8 轮 `±Iq` 脉冲与 `Iq = 0` 主动滑行（`500 Hz` 推流，不依赖旧 `Kt` 或速度环），一次拟合 `Kt`、正反向库仑摩擦、转动惯量 `J` 与粘滞阻尼（写入 `viscous_nm_s_per_turn`）；执行前暂关 `cogging_enabled = 0` 并于退出时恢复。 |
| 阶段 3 · 松轴空载旋转 | 6. 编码器高阶滑行精修 | 固件内置 | 关桥零电流滑行保留步骤 4 低阶 `1–4×` 并无偏精修 `≥ 5×` 高阶及局部锐跳，生成 256 点非参数表；重跑会使步骤 7 失效。 |
| 阶段 3 · 松轴空载旋转 | 7. 齿槽力矩标定 | 固件内置 | 在最终机械坐标系下学习 256 点齿槽补偿表。 |

CLI 命令默认**只读评估**（仅输出 JSON 拟合结果，不写 RAM 或 Flash）；确认无误后加 `--apply` 写入 RAM：

```powershell
# 锁轴：死区电压辨识（500 Hz 推流 + 固件 2 ms 盒式均值 + ±6 档端点加权双向扫频，≤ 2 mV 拒收）
phasechord.exe --cli identify-motor --port COM5 --power --deadtime

# 松轴空载：电磁与机械参数辨识（可指定 --vel-bw-hz 3..80；已有手调速度环时加 --no-loop-init）
phasechord.exe --cli identify-motor --port COM5 --power --apply --vel-bw-hz 28.5
```

- **速度环初值与防覆盖**：未指定 `--vel-bw-hz` 时，上位机按 `clamp(min(current_bandwidth_hz / 7, pll_filter_hz / 10), 10, 35) Hz`（`0.5 Hz` 取整）自动推荐目标带宽，并按积分转角 `fv / 5` 推导初值；GUI 步骤 5 仅在板上 `velocity_kp == 0` 时默认勾选「同步写入速度环初值」，避免重跑覆盖已调参数。
- **使用边界**：步骤 3 须刚性锁轴；步骤 5 须空载且无恒定重力偏载（外载会混入摩擦截距）；两者均不自动写 Flash，母线无 ADC 采样时须在标定前对齐实测 `bus_voltage_v`。[在线辨识实现](../desktop/src/commissioning/parameter_identification.cpp)、[辨识单元测试](../desktop/tests/commissioning/parameter_identification_test.cpp)

## 带载标定（identify-load）

装上负载后，用 `identify-load` 重新测量折算到电机轴的转动惯量 `J`、粘滞系数 `B` 和正反向摩擦，供位置模式的模型前馈使用。先完成 `identify-motor`（`Kt` 直接取自板上配置），并调好位置环，使负载能平稳往复。命令只支持直连串口。

上位机以当前位置为起点，在位置模式下依次执行两个频率的正弦往复，每个频率 8.25 个周期，期间关闭模型前馈。每段结束后回到起点，全部完成并停机后才拟合。

```powershell
# 只查看参数，不连接设备
phasechord.exe --cli identify-load --amplitude-turns 0.1 --dry-run

# 只评估：输出 JSON 并归档，不改 RAM
phasechord.exe --cli identify-load --port COM5 --power --amplitude-turns 0.1 --out build/bench/load-eval

# 拟合成功后写入 RAM 并逐项读回
phasechord.exe --cli identify-load --port COM5 --power --apply --amplitude-turns 0.1 --out build/bench/load-apply
```

| 选项 | 含义 |
| --- | --- |
| `--amplitude-turns` | 相对起点的往复幅值，单位为电机轴圈，必填。 |
| `--low-hz`、`--high-hz` | 两个激励频率，默认 1 Hz 和 2 Hz，范围 0.2–5 Hz。高频须至少为低频的 1.5 倍，否则与转角成正比的外力矩会混入惯量。 |

**运行前准备**

1. 需要软行程时，先[建立机械参考](bringup.md#使用运动限位)，再把负载移到行程中部。起点两侧各需留出幅值的 1.25 倍；余量不足时命令在使能输出前拒绝。
2. 峰值速度 `2π × 高频 × 幅值` 须低于 `trajectory_velocity_turns_s`（单外环时为 `velocity_limit_turns_s`）。
3. 配平重力，或由主控按姿态持续下发 `torque_ff` 抵消，并在运行命令前开始下发；辨识期间主控不向该轴发送运动命令。命令从遥测中回读该前馈，拟合时从电机力矩中扣除；固件不支持回读时在使能输出前拒绝。未被抵消的恒定外力矩会混入正反向摩擦；超过摩擦时拟合得到负摩擦，命令报错且不写入。[主控侧重力补偿接入](gravity-compensation.md)
4. 受重力的轴停机后会下坠。命令正常结束、出错或取消都会关桥，全程须扶持负载或装好限位。

**停机条件**：故障、退出位置模式、偏离起点超过幅值的 1.25 倍、连续限幅超过 20 ms、遥测中断超过 250 ms，或 5 s 内未停稳、未回到起点。命令先按 `stop_ramp_a_s` 受控停机，不能确认停机时再急停；`Ctrl+C` 直接急停。这些情况都不写入参数。串口断开后命令无法送达，由板上看门狗停机。

主控持续下发 `torque_ff` 时，每次受理都会刷新远程命令时限，串口断开后看门狗不再触发，轴会继续往复。此时须由主控发送停机或急停，或停止下发前馈，等待看门狗超时。

前馈更新滞后会使 `B` 产生偏差，对 `J` 和摩擦影响很小。仿真中重力矩为 6–20 mN·m，更新率不低于 100 Hz 时 `B` 的力矩误差在 7% 以内，降到 20 Hz 时达 17%。

**查看结果**：`--out` 目录中的 `result.json` 在 `metrics` 下记录四个参数、残差 `torque_rms_nm` 和正反向有效窗口数，`trace.csv` 保存激励波形，可在工作台 **波形分析** 页打开。`B` 在低速时占总力矩的比例很小，相对误差会偏大，按 `B × 峰值速度` 折算的力矩误差判断。

`--apply` 不清除已建立的机械参考。逐项写入中途失败时，先前写入的参数保留在 RAM 中，重新运行或重启即可恢复一致。复核跟随误差后，按下一节保存到 Flash。[流程实现](../desktop/src/cli/load_identification.cpp)、[仿真回归](../desktop/tests/cli/load_identification_test.cpp)

## 复核并保存结果

![单项校准终止后，只有 kComplete 的结果会在关桥回 IDLE 后由前台应用到 RAM；取消或失败不发布新结果，实板复核通过后才人工 save 到 Flash，并在重启后读回](artifacts/op-calibration-result-boundary.drawio.svg)

[查看原图（SVG，可放大）](artifacts/op-calibration-result-boundary.drawio.svg)

这是单项带电校准的结果路径，`zero` 不走这条状态机。成功时先关桥，前台再消费结果、重配板层和控制器；不能仅凭 IDLE 或进度条断言新配置已生效。`trial cal` 会核对完成状态并读回结果，P5 也逐项读回，但两者均不自动写 Flash。[前台应用与保存](../phasechord/src/motor/axis.cpp)、[单项与 P5 试验](../desktop/src/cli/stages.cpp)

记录外部测得的 R/L、方向、换相结果、转速、负载与温度，用 [`cal-quality`](#标定质量摘要cal-quality) 比较多次校准结果。保护时序和校准重复性需要实板复核。重新建立方向或换相偏置会停用旧齿槽表；`commutation` 还会停用旧编码器校正表，`encoder` 则启用新表。复核时一起读回这些使能位。[结果应用规则](../phasechord/src/motor/axis_controller.cpp)

确认轴处于 `idle`、`pwm=0`、`armed=0` 后，执行 `phasechord.exe --cli command --port COM5 save`，将本次 RAM 配置写入 Flash。重启后读回关键参数和表项，核对保存结果。使用软行程时，重新建立机械参考。[使用运动限位](bringup.md#使用运动限位)

## 校准原理与维护验证

- <a name="校准算法与调用约束"></a>[快环调用与采样约束](calibration-source.md#快环调用与采样约束)
- <a name="电气参数"></a>[电气参数](calibration-source.md#电气参数)
- <a name="编码器与换相"></a>[编码器与换相](calibration-source.md#编码器与换相)
- <a name="齿槽补偿"></a>[齿槽补偿](calibration-source.md#齿槽补偿)
- <a name="验证"></a>[校准的主机验证](calibration-source.md#验证)
