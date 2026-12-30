# 从更换电机到第一次电流阶跃

本流程从一块已验收的驱动板和可读取的旧配置开始。新板或改过的采样电路需先检查上电电平、采样和保护。更改相线或编码器装配后，重新核对相序和换相关系。[实板验证](hardware-validation.md)

示例用 PowerShell，从仓库根目录运行。将 `phasechord.exe` 所在目录加入 `PATH`，并关闭其他程序中的串口会话。发现端口后，把后续命令中的 `COM5` 换成实际端口。[构建和部署工作台](build.md#构建和部署工作台)

## 流程与写入边界

![旧装配关桥后先备份并预览换机配置，apply 到 RAM 并全量读回，再 save 和物理断电；更换装配后配置限值、确认零电流并校零，按依赖校准，current 就绪后锁轴执行正负阶跃并复核](artifacts/op-motor-swap-to-step.drawio.svg)

[查看原图（SVG，可放大）](artifacts/op-motor-swap-to-step.drawio.svg)

这些是人工执行的步骤。换机配置只写 RAM，要让它在断电后保留，必须确认 `save` 成功再断电更换装配。新装配的 `zero` 是关桥零电流测量；带电校准和电流阶跃分别用有界 `trial` 加 `--power` 执行。校准扫转需要可自由转动的空间，首次电流阶跃则必须锁轴；更换夹具前先确认停机并切断主功率。各带电动作均须使用限压限流电源、固定装置和独立断电手段。

配置传输和换机规则见[配置实现](../desktop/src/cli/config.cpp)及[换机与回读测试](../desktop/tests/cli/config_workflow_test.cpp)。校准前置条件和结果保存分别见[校准依赖图](calibration.md#校准依赖)与[结果边界图](calibration.md#复核并保存结果)。

## 单项动作与对照边界

需要换探头、补抓波形或重测一项时，使用单项入口，不启动整段 P0–P6 批次。新增单项共用既有 `Experiment` 的动作与记录；GUI 和目录型流程使用严格执行边界，旧阶段及既有 `trial cal`、`trial iq-step` 保留脚本和旧固件兼容口径。[单项实现](../desktop/src/cli/stages.cpp)、[执行边界](../desktop/src/hardware_guide/task_execution.cpp)

下面两条命令只检查计划，不打开串口或创建结果目录，示例占空比和时长不是某块板的安全批准值：

```powershell
phasechord.exe --cli trial pwm --pwm-duration-ms 500 --duty-a 0.5 --duty-b 0.5 --duty-c 0.5 --dry-run
phasechord.exe --cli trial fault --fault adc --injection-duration-ms 1000 --dry-run
```

`fault` 每次只选择 `adc`、`spi`、`overrun` 或 `break` 中的一项。结果不会触发下一项；软件 break 注入也不能证明实际比较器阈值。执行实机单项 CLI 时，指定新结果目录 `--out` 与明确带电确认 `--power`（可选附带预检捕获的 `--uid` / `--firmware` 由执行器在启动时与板卡 `info` 核对），运行时由固件 `ready` 检查与硬件保护负责拦阻未就绪输出。

| 目的 | 单项入口 |
| --- | --- |
| 分开校零/噪声与手转采集 | `trial zero-noise`、`trial handturn` |
| 补抓占空比与单类故障 | `trial pwm`、`trial fault` |
| 电流限压恢复、停机斜坡 | `trial saturation`、`trial controlled-stop` |
| 一次保持、一个方向定位或低速 | `trial position-hold`、`trial position-move`、`trial velocity` |
| 模式切换或力矩前馈 | `trial mode-switch`、`trial torque-ff` |
| 一项补偿或一个频率工况 | `trial compensation`、`trial rate-step` |
| CAN 正常负载或停心跳超时 | `trial can-load`、`trial can-watchdog` |

`trial velocity` 的 `--hold-s` 为 0.5 至 60 秒。采集结束后先给定零速度，等待规划速度归零且实测速度连续三点低于 0.05 圈/秒，再请求停机并确认关桥；减速与关桥共用 `--stop-timeout-s` 的预算。`--max-duration-s` 还须覆盖预检、启动和采集时间。

具体参数通过对应 `--help` 查询。带输出动作的主机限时不是硬实时断电保证，仍保留固件 PWM 到时、校准总时限及闭环看门狗；参数或传输状态未知时不自动重发、保存或续跑。确认关桥后才切换探头、供电、夹具或行程条件。

算法调试先保存基线，逐项改变研究变量，并记录方向、激励、载荷、温度、实际采样间隔和观测量。GUI 表单当前暴露 **标定** 的本步限值（6 项）与 **试转** 的参数表（25 项）共 31 个键的 RAM 编辑（另有 `min_duty`、`stop_ramp_a_s`、`command_timeout_ms` 仅随读回展示）；共用执行器白名单 `guiWritableParamKeys` 共允许 39 个键（另含 `position_filter_hz`、`trajectory_decel_turns_s2`、`pll_filter_hz`，以及惯量、摩擦和粘滞前馈的 5 项参数）。试转运行及停机过程中禁止调参，关桥空闲后逐键写入并读回。批量写入失败不回滚，已确认生效的键同步到界面，其余结果须重新读取 RAM 核对。PLL/延迟、PWM 频率、停机斜坡、看门狗、手动设置惯量/摩擦/粘滞及完整配置的应用或恢复仍走 CLI，再重新读回。对照可以显示差值，但未采集的参数、其他工况差异或证据不足时不能自动断言候选更好。[GUI 写入边界](../desktop/PRODUCT.md#操作边界)、[机械辨识](mechanics.md)

## 读取设备和就绪状态

```powershell
phasechord.exe --cli ports
phasechord.exe --cli doctor --port COM5
phasechord.exe --cli doctor --port COM5 --for current --json
```

`ports` 列举系统串口（CAN 链路使用 `can-channels` 与 `--can-interface` / `--can-channel`）。`doctor` 显示板卡 UID、输出状态、故障号和动作的就绪结果，`--for` 支持 `current`、`position`、`r`、`l`、`commutation`、`encoder`、`cogging` 与 `impedance`。查询期间，轴的命令看门狗继续计时。固件报告首个阻塞原因，处理后可重查。例如，电流模式就绪而位置模式报告 `torque_constant` 时，可以先调电流环，再测量峰值相电流口径的 Kt。指定 `--for` 后，动作未就绪或固件不支持按动作查询时命令返回 1。逐动作查询和完整配置传输需要固件协议 v3 或更新版本，`impedance` 需要 v5。

试转触发保护后，先保存首次故障，再清除锁存或重启。等待工作台交还设备连接后，可用下面的命令只读取得完整现场。直接使用 `--port COM5` 时，须先在工作台断开串口。[故障码](protocol.md#故障码)、[现场记录与计数判读](hardware-validation.md#保留试转的首次故障)

```powershell
phasechord.exe --cli command --via-gui status
```

## 备份与换机

1. 在轴空闲、关桥时备份板上 RAM 的有效配置，并预览换机后的差异。备份含板卡 UID、该配置版本的全部标量和两张 256 点表，也可附电机与装配备注。用新的文件名保存备份。CLI 与工作台备份/恢复/换机支持版本 2–8（拒绝版本 1；恢复版本 2–7 备份时补齐默认值、换算编码器校正表并升级至版本 8；固件本身解码版本 1–8）。

   ```powershell
   phasechord.exe --cli config backup before.json --port COM5 --motor "原电机"
   phasechord.exe --cli config swap --port COM5 --motor "新电机"
   ```

2. 核对预览。换机配置保留本板的电流标定、ADC 窗口和 PWM 等板级值，换相有效位、补偿表、限流和运动参数回到默认值。供电条件变更后，应重新测量并填写 `bus_voltage_v`。若已知极对数，用 `--pole-pairs` 指定。若有同型号、同单位口径的备份，用 `--motor-from KNOWN_MOTOR.json` 复用极对数、相电阻、相电感和 Kt，两种方式任选其一。
3. 加 `--apply` 写入 RAM。`--backup` 指定另一个新文件，保存写入前的配置。等输出中 `applied` 和 `readback_verified` 均为 `true` 后，在空闲、关桥时执行 `save`。收到 `"ok": true` 后切断电源，再更换电机或编码器。未保存时重启会加载 Flash 中的配置。保存会中断编码器跟踪，使用软行程限位时需重新建立机械参考。

   ```powershell
   phasechord.exe --cli config swap --port COM5 --motor "新电机" --backup swap-backup.json --apply
   phasechord.exe --cli command --port COM5 save
   ```

回到原装配时，用 `phasechord.exe --cli config restore before.json --port COM5` 预览差异，确认电机与编码器安装位置都对应这份备份，再加 `--apply` 写回。恢复要求板卡 UID 一致。只比较两个文件时，执行 `phasechord.exe --cli config diff before.json after.json`。如果上传中断，在恢复连接后发送 `cfg abort` 清除未应用的暂存数据，重新备份以核对当前生效的配置。`cfg abort` 不能撤销已经应用的配置；若 `cfg apply` 的应答或全量读回无法确认，不要直接 `save`，先用新备份核对 RAM。

## 校准新装配

1. 按校准流程填写实测母线电压、限流和极对数，在功率级关桥且三相实际零电流时校零。[准备参数和零偏](calibration.md#准备参数和零偏)
2. 相参数未知时先测电阻，再测电感。随后用换相校准建立方向和偏置；需要周期修正表时可直接选编码器校准，它同时建立换相关系，无须先执行换相校准。[校准依赖](calibration.md#校准依赖)、[执行单项校准](calibration.md#执行单项校准)
3. 校准结果在 RAM 生效后，运行 `phasechord.exe --cli doctor --port COM5 --for current`，确认电流模式就绪。

## 记录正、负方向的电流阶跃

实机试验前，用适合预期力矩的夹具锁住电机轴，并准备独立切断功率级电源的装置。可以用以下命令检查参数格式，输出应包含 `No transport opened.`。

```powershell
phasechord.exe --cli trial iq-step --amps -0.1 --hold-s 0.5 --timeout-s 2 --max-iq-error-a 0.02 --max-id-a 0.03 --dry-run
```

1. 按本次装配实测值设置 `--amps`、`--hold-s`、Iq 误差上限 `--max-iq-error-a` 和 Id 峰值上限 `--max-id-a`。`--timeout-s` 是等待受控停机的上限。`--trace-decimation` 只用于兼容旧固件，可请求 1 至 500 的整数分频，默认为 16。旧实时流将小于 400 的请求提升到 400；v3 缓存要求 `--hold-s` 覆盖 64 点的采集窗口（63 个采样间隔）。[历史录波协议](protocol.md#实时录波与瞬态测量)
2. 将 `--dry-run` 换成 `--port COM5 --power --out RUN_DIR`，每轮使用一个新目录，分别执行正、负阶跃。工具先检查零电流基线，再触发阶跃，保持期间发送心跳，最后请求停机。当前固件不发送快环录波，工具保留状态轮询与有界动作。确认轴回到 `idle` 且已关桥，查看 `result.json` 中的稳态电流误差、限幅及截止余量。
3. 用外部示波器和适用的电流探头捕获电流变化、上升沿、过冲和停机斜坡，将波形、测量条件与本轮目录一起归档。状态轮询只能核对已观察到的读数，不能证明高频峰值或瞬态指标；这些波形检查在 CLI 中保持 `pending`，由外测补足。

兼容旧固件时，还可在工作台的 **波形** 页中打开试验目录的 `trace.csv`。`iq_rise_10_90_s` 按跨过两个阈值的样本线性插值，`iq_settled_in_capture_s` 从首样点起算且要求末尾至少三个样点保持在容差带内。未捕获对应区间时该值为 `null`。串口分频被提升或检测到丢样时，这两项均为 `null`，通过阈值的 Id 峰值检查也标为 `pending`。即使 `resolution_limited=false`，实际样点间隔或激励首末覆盖仍可能不足；不能把未观察到的尖峰记为合格。实际分频、丢样及采集记录见 `result.json` 的 `trace_actions`。

正、负方向电流阶跃使用 `trial iq-step --amps <带符号电流>`（或 `trial saturation`、`trial controlled-stop`）分别采集并归档到各自 `--out` 目录。只测一种符号不能完成电流模式验证，比较两轮同一动作时保持正负方向与测试条件一致。

比较时保持方向和测试条件一致。下面以负向动作为例，正向动作用 `iq_positive`。输出的 `condition_differences`、`unrecorded` 和 `changed_parameters` 可用于核对两轮的试验条件和参数差异。

```powershell
phasechord.exe --cli compare build/bench/baseline build/bench/candidate --action-label iq_negative
```

重复比较候选 ELF 时，可使用[参数化电流环复测](hardware-validation.md#按候选固件复测电流环)。它复用上述 CLI 入口，自动保留每轮 ELF SHA、参数和动作结果，并在已确认关桥且 idle 后恢复开始前的 RAM 配置；烧录与外部示波器验证仍由操作者执行。

需将当前配置保留到下次上电时，在空闲、关桥后执行 `save`。接下来若要调位置环，先测量 Kt 并设置力矩和速度限值，再进行正反向位置验证。电流模式基本验证可作为该模式的流程终点，不要求全部位置或性能研究；按需完成位置保持和小幅定位后，才开展对应运动、齿槽补偿或定位录波辨识。单板模式、板型和算法版本结论分别记录。[位置与速度验证](hardware-validation.md#p4-位置与速度)、[机械辨识](mechanics.md)
