# 单轴校准的算法与实现

操作步骤和各动作的台架条件见[校准单轴电机](calibration.md)。

## 快环调用与采样约束

校准期间，轴控制器在每个快环周期向 `Calibration` 提供样本和实际采样间隔，并执行返回的关桥、αβ 电压或位置保持指令。校准进入 `kComplete` 后才可读取结果。取消、超时、电流越界、样本无效或响应不足会终止校准并请求关桥。板层处理硬件 break，轴状态机处理停机和故障锁存。[校准算法](../phasechord/src/motor/calibration.cpp)、[轴状态机](../phasechord/src/motor/axis_controller.cpp)

![校准成功后先关桥，再由前台消费结果并应用到 RAM；取消或失败不发布新结果，Flash 保存必须经过实板复核和人工 save](artifacts/op-calibration-result-boundary.drawio.svg)

[查看原图（SVG，可放大）](artifacts/op-calibration-result-boundary.drawio.svg)

`AxisController::Step` 在完成时关桥并置 `calibration_pending`，`Axis_Poll` 再调用 `ConsumeCalibration` 和 `ApplyConfig`。结果待消费时，新的启动、校准和保存请求会被拒绝。编码器和齿槽表收尾期间已经返回关桥指令，但仍未完成，须继续调用快环，不能以 `kOff` 代替 `kComplete`。[前台调度](../phasechord/src/motor/axis.cpp)、[关桥收尾及结果消费测试](../phasechord/tests/motor/axis_controller_test.cpp)

零偏累加、增益标定和运行时电流换算都要求原始码处于 ADC 线性窗内。窗外原始码保留用于诊断，对应电流标为无效。每相校零需要 128 个连续有效样本，无效样本会使该相重新累计。500 ms 内未完成校零的相保留无效标记。`zero` 会先清除板层旧零偏有效位，取消或超时后只采纳已完成相的结果；它是关桥测量，不是 `Calibration` 的带电动作。[测量实现](../phasechord/src/board/measurement.c)、[板层校零调度](../phasechord/src/board/g431_io.c)、[零偏与线性窗测试](../phasechord/tests/board/measurement_test.c)、[线性窗测量](hardware-validation.md#p1-电流采样与编码器)

## 电气参数

### 锁轴判据

R/L 在施加差模电压前，以中性 PWM 采满约 1 ms 的编码器位置基准。固件逐拍展开原始编码器计数，按 20、30 或 40 个样本计算约 1 ms 的滑动均值。从首个完整窗口起，跟踪滤波位置的最大值和最小值，驻留、采集和电阻换档共用同一范围。范围达到 4 码（约 0.088°）时中止并关桥。判据与校准扫转转速、编码器校正表和 PLL 估速独立。[锁轴检查](../phasechord/src/motor/calibration.cpp)

### 相电阻

默认在同一 α 轴施加半幅和全幅正电压。每档先等待稳定，再对电压、电流作时间加权平均。两档均值之差给出相电阻 `ΔV / ΔI`，可以消去两档共有的常量偏差。锁轴可减少反电势对结果的影响，台架复核时应记录绕组温度并使用同口径的电阻测量。

`calibration_resistance_target_a` 默认 `0`，使用半幅和全幅电压。设置正值后，`cal r` 查找半目标和全目标电流对应的两档电压。每次更改电压后重新等待并取稳态均值，电压受 `calibration_voltage_v` 限制。最后仍用两档实际电压、电流均值的差计算电阻。有效校准电流上限取 `calibration_current_a` 和 `current_limit_a` 的较小值，目标须大于该上限的 20%，并小于该上限。达到电压上限仍达不到目标，或两档电流差不足，都会以响应不足结束。搜寻过程计入校准总时限，配置电压和等待时间时应考虑绕组及台架的实际响应。

`calibration_resistance_max_beta_ratio` 大于 `0` 时，在 `cal r` 两个最终测量平台分别检查 `|mean(Iβ)| / |mean(Iα)|`。超过阈值或平均 `Iα` 为零时以响应不足结束。该值默认 `0`，应依据正确相序、增益及台架测得的稳态偏差配置。`cal status` 提供低档和高档最近完整窗口的带符号 `Iα`、`Iβ`、`Vα` 均值及有效位，即使门限禁用也会记录。自适应搜寻中的新窗口会更新对应档位，因响应不足而退出时仍可读取最后完整窗口。开始新的电阻标定会清空记录，其他标定和取消操作保留已经完成的窗口。

`cal status.motion` 记录 R/L 从基准采样起的样本数、原始编码器首末码、展开计数及其范围，以及末拍和峰值估算速度（圈/s）。`position_span_counts` 是滤波后的位置范围，向下取整为整码，`position_limit_counts` 是触发门限。触发样本计入，摘要在完成或失败后保留，成功启动下一轮时刷新。读取时由控制锁取得一致快照。[运动诊断](../phasechord/src/motor/calibration.cpp)、[串口回复](../phasechord/src/motor/axis_observation.cpp)

目标电流和正交响应检查借鉴 ODrive 的测阻实现。[ODrive 定电流测阻与相不平衡检查](https://github.com/odriverobotics/ODrive/blob/3a2e4dd1bfbda9e4c534d5c7d8428a99c361e783/Firmware/MotorControl/motor.cpp#L416-L454)

### 相电感

先在半幅电压下建立电流，再以 0.5 ms 半周期在全幅和半幅之间切换，适用于 20、30 和 40 kHz 载波。算法将相邻样点的电流差与同一时段的平均电压配对，拟合 `Vα − R·Iα = L·dIα/dt`。`R` 取已生效的相电阻，`Iα` 取区间两端的梯形均值。固件检查电流变化量、施加的电压和锁轴位移范围。台架可在限流内调整激励电压，使固定脉宽下的电流变化可分辨。[相电感拟合实现](../phasechord/src/motor/calibration.cpp)

### 施加电压的估算

`applied_alpha_v` 表示前次与本次电流采样之间的平均电压。区间跨越 PWM 预装载生效点时，按两侧持续时间加权。由已生效的 A/B/C 相占空比和母线电压估算的理想 α 电压为 `Vbus·(2·Da − Db − Dc)/3`。实际死区、驱动压降及采样时序会影响估算，需用波形和限流电源复核。配置的电压幅值限制校准激励，取值受供电、电机和功率级额定值约束。[快环电压估算](../phasechord/src/motor/axis_controller.cpp)

## 编码器与换相

目标板扫转复用轴控制的 CORDIC 正余弦接口。电压校准独立于 dq 伺服计算，显示进度在 PWM 输出动作之后更新，以缩短提交前路径。启动时只重置结果标量，两张结果表在完成前逐拍覆盖，避免控制锁内的批量清零阻塞采样。[校准实现](../phasechord/src/motor/calibration.cpp)、[轴控制实现](../phasechord/src/motor/axis_controller.cpp)

固件用极对数乘以机械转速 `calibration_speed_turns_s`，得到电气转速。静止磁场建立后，电压矢量带动转子正向扫过 1.125 个机械圈，在终点等待，再按原路径反向。每个方向扫转前留出 1/16 机械圈建立跟随，末端也留出 1/16 圈。固件由原始计数的连续展开确定方向，并在定向后的原始编码器坐标上对 256 个等距位置插值获取电压矢量相位。正反向的同位置残差取均值，其整圈平均值用于换相偏置。

周期校正将上述残差扣除整圈平均值，并在关桥后经由 `SinCosFunction`（目标板复用 CORDIC）按每拍一项执行低阶傅里叶投影与重构，仅保留自适应低阶机械谐波（`clamp(pole_pairs - 2, 2, 4)` 阶：覆盖径向磁铁偏心与倾斜的 1–2 次及逆映射产生的 3–4 次分量，同时滤除极对与齿槽造成的高阶摆动以免测速求导放大尖峰），再缩放到 256 个 `int8_t` 表项并以 `entry · encoder_correction_scale_turns / 127` 解码，和估算器的索引、插值及符号约定一致。方向、换相偏置和校正表应当一起使用。换相校准可单独产出方向和偏置。更新测角基准后要重新验证依赖该位置坐标的齿槽表。

扫转应在低负载且允许轴自由旋转的条件下进行。算法要求完成两圈有效位置采样，实际行程与磁场给定行程的差异以及同位置的正反向残差差异均不得超过 1/4 电气圈。采集阶段单拍原始位移必须小于 1/256 机械圈，校正后的位置必须保持递增。条件不满足时终止。静摩擦、恒定负载和电机随角度变化的力矩会影响开环跟随，正反采样只能减弱其中随方向反号的部分。台架用至少两组低速与激励条件检查重复性，并用独立角度基准或可测的低速误差指标比较补偿前后。

### 高阶自由滑行精修（`encoder_refine`）

低速开环扫转容易受到齿槽与极对磁阻扰动（如 7 极对电机的 `12×`、`14×` 分量），因此 `cal encoder` 将保留谐波限制在 `1×–4×`。如需消除 `5×–16×` 无源编码器角度误差，可在换相与速度闭环就绪后执行 `cal encoder_refine`：固件在正反向各自重复闭环拉速后立即关桥进入零电流自由滑行（`pwm = 0, iq = 0`），以 `1 kHz` 采样并将 12 阶谐波投影分摊到 `20 kHz` 拍逐阶执行（复用 `SinCosFunction`，零样点缓冲），经归一化 `3×3` 二次趋势消除与精确 PLL 速度传函 $H_v(j\Omega) = j\Omega / (1 + j\Omega/\omega_n)^2$ 反演无源角度误差；仅保留幅值 `>= 0.015°` 且正反向相位差 `< 60°` 的阶次，按运行态校正坐标叠加到既有 `encoder_correction` 表并复用 `kReduce`/`kQuantize` 校验严格单调。精修保留原有 `direction` 与 `electrical_offset_rad`，启用新表并停用旧齿槽补偿，须在精修后重跑 `cogging` 标定。

## 齿槽补偿

换相与电流环、闭环控制验证后，关闭运行中的静态齿槽表；轴须允许自由旋转且 `calibration_speed_turns_s` 位于 `(0, velocity_limit_turns_s)` 内。标定沿用同一校正机械坐标，先在保持零速的同时逐拍清空工作表，再分别沿正、反两个方向执行三段变速闭环扫转：

1. **斜坡起转**：加速至粗调初速 `min(5 × calibration_speed_turns_s, 1, 0.5 × velocity_limit_turns_s)` 并短暂稳定，借助惯性跨过静摩擦与深齿槽谷。
2. **粗调降速**：按平滑曲线从初速降至 `calibration_speed_turns_s`，并在 `1 kHz` 后置外环节拍实时把当前工作表注入 `Iq` 前馈，同时用外环比例反馈电流 `outer_iq_a` 经无量纲归一化高斯核（核宽随速度自适应收窄至 `0.512` 格）按相邻外环节拍的真实正向角位移加权更新邻近表项，并在堵转、反转或超调倍速区间冻结学习以防原地堆出虚拟刚度墙。
3. **精调收敛**：在 `calibration_speed_turns_s` 恒速下继续按转数以 Robbins-Monro 衰减学习率收敛，抑噪并收紧各次空间谐波，单向粗精调合计须转过至少 1 整圈。

正转完成后，将工作表归一化暂存到结果缓冲区并清零工作表，短暂停稳后沿反方向重跑同一过程。双向完成后关桥并分拍执行合并与量化：正反向同位置取均值抵消方向摩擦与环路相位滞后，扣除整圈均值去掉恒定外负载，再缩放到 `int16_t` 满幅与 `cogging_scale_a`。独立验证时卸掉周期性外负载，比较补偿前后的低速转速纹波与误差，记录姿态、负载和温度。

表项采用 256 个 `int16_t`，以 `entry · cogging_scale_a / 32767` 解码。`CoggingCurrent` 按校正后的单圈位置在线插值，末点连接零点。该信号在伺服电流限幅前注入一次。

编码器和齿槽采集结束后先关输出，再分拍扫描、量化工作表。轴应继续提供样本，直到校准完成并取走结果。超时覆盖完整过程；对齿槽，总时限覆盖正反向起转、稳定、粗精调及固定收尾余量。

## 验证

主机测试使用解析 RL 模型、带已知偏置与周期误差的编码器模型，以及同时驱动 `Calibration`、`AxisController` 与 `PositionEstimator` 的刚体动力学闭环仿真模型（含多谐波齿槽、库仑与粘滞摩擦、恒定负载及编码器量化延迟）。检查电气拟合、采样间隔中的电压切换、方向和偏置符号、校正表量化与跨零、齿槽空间迭代收敛与去摩擦/去直流偏置效果，以及取消、超时、无效采样、过流、堵转和扫转失步。运行方法见[软件验证](software-validation.md)，测试用例见 [calibration_test.cpp](../phasechord/tests/motor/calibration_test.cpp) 与 [axis_controller_test.cpp](../phasechord/tests/motor/axis_controller_test.cpp)。
