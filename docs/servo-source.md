# 伺服控制的数值约定

轴控制器将电流和位置反馈交给伺服模块，由伺服模块计算 Iq 目标和三相占空比。轴控制器检查输出有效性，板级代码负责驱动功率级。[`servo.hpp`](../phasechord/src/motor/servo.hpp)、[`servo.cpp`](../phasechord/src/motor/servo.cpp)、[固件控制路径](architecture.md)

![Iq 基础目标先叠加齿槽补偿并限幅，实测电流用采样角变换，负 PI 与电压前馈经 dq 限压后用 PWM 中点角调制三相输出](artifacts/current-control-loop.drawio.svg)

[查看原图（SVG，可放大）](artifacts/current-control-loop.drawio.svg)

图合并 D/Q 两轴，电流单位为 A，电压为 V，角度为 rad。`Iq_base` 来自电流指令或位置外环，先加 `Iq_cog` 再限幅。误差 `e` 为实测减目标，负 PI 形成负反馈。电机电流反馈沿底部返回，积分状态回算使用独立虚线通道；回算只跟踪 dq 限压后的电压，不包括后级死区补偿与最终占空比削顶。功率级与电机为闭环示意，实际输出仍由板层提交或关桥。

## 位置外环

默认使用串联外环（`outer_loop_mode = 1`）。轴空闲并关桥时，发送 `set outer_loop_mode 1` 选择串联外环，或发送 `set outer_loop_mode 0` 选择单外环。配置先在 RAM 生效，需要跨掉电保留时执行 `save`。切换外环会重配轴控制器，原有机械参考随之失效。若需纯 PD 刚度/阻尼控制（无位置积分），可在建好参考后以独立状态进入单轴阻抗模式（`StepImpedance`，`start impedance`）。[配置字段与迁移](config-format.md#标量顺序与单位) · [重新建立机械参考](bringup.md#使用运动限位) · [单轴阻抗控制 v1](impedance-control.md)

### 串联外环

![串联外环（outer_loop_mode = 1）依次计算位置 P 限速和速度 PI，叠加力矩前馈后限幅并除以 Kt 生成 Iq_base，受限或 Q 轴限压时暂停速度积分](artifacts/cascade-position-control-loop.drawio.svg)

[查看原图（SVG，可放大）](artifacts/cascade-position-control-loop.drawio.svg)

位置 P 将位置误差换算为速度修正，叠加轨迹速度后按移动限速约束速度目标。位置控制要求移动限速大于零且低于硬超速阈值。速度 PI 将速度误差换算为力矩，再叠加力矩前馈、限幅和除以 `Kt`，得到电流环的 `Iq_base`。位置 P 和速度 PI 在同一个平均 1 kHz 的外环节拍内依次计算，电流 PI 随 PWM 采样运行。[轴控制器](../phasechord/src/motor/axis_controller.cpp) · [伺服实现](../phasechord/src/motor/servo.cpp)

| 参数 | 单位 | 用途 |
| --- | --- | --- |
| `velocity_kp` | N·m/(圈/s) | 速度比例增益。启动 `start position` 时必须大于零，且 `pll_filter_hz` 必须大于零。 |
| `velocity_ki` | N·m/圈 | 速度积分增益。设为零时使用速度比例反馈。 |
| `cascade_position_kp` | 1/s | 位置比例增益。`move` 和齿槽标定要求大于零。 |
| `velocity_integral_limit_nm` | N·m | 串联速度积分上限。设为 0 时沿用力矩上限，大于 0 时取它与力矩上限中较小者。 |

从旧配置迁移后，三个串联增益的初值均为零。调试时先通过速度 PI 验证定速跟随，再整定位置 P。固件入口继续使用 `start position`。缺少位置 P 或有效移动限速时，串联模式以零速启动，等待 `velocity <圈每秒>`。位置条件具备后可用 `move <圈数>` 设置相对位移。定速给定的绝对值须低于硬超速阈值，从位移切到定速时，加速度斜坡衔接上一拍速度 PI 的实际给定。

串联模式分别累计位置和速度的连续跟随超限时间。包括 `velocity 0` 在内的定速指令只检查速度跟随误差，软行程制动使用实测位置。切换位移和定速时，持续超限的速度计时接续计算。[命令与就绪查询](protocol.md#串口命令)

### 单外环

![单外环（outer_loop_mode = 0）将位置比例、位置积分和速度误差项合成为反馈力矩，再与前馈叠加并换算为 Iq 基础目标](artifacts/position-control-loop.drawio.svg)

[查看原图（SVG，可放大）](artifacts/position-control-loop.drawio.svg)

单外环在平均 1 kHz 下用 `position_kp`、`position_ki`、`position_kd` 调节位置与速度误差。误差均取实测值减目标值，`position_kd` 乘以速度误差。反馈与前馈合成为 `τ_cmd = τ_ff − (Kp·e_θ + I + Kd·e_ω)`。接受 `velocity` 命令后按规划速度推进位置参考。

两种模式的外环基础力矩受 `±torque_limit_nm` 约束，基础 Iq 叠加齿槽补偿后受方向性 Iq 限值约束。积分计算为上一拍齿槽补偿预留电流余量。串联外环默认用 `torque_limit_nm` 限制速度积分，当 `velocity_integral_limit_nm` 大于零时取它与 `torque_limit_nm` 中较小者；电流环 Q 轴限压且仍有同向电流误差时，速度积分暂停增加该方向的力矩，允许反向调整。单外环用 `position_integral_limit_nm` 限制位置积分。过流、硬超速、急停和电流环使用同一套实现。[轴控制器](../phasechord/src/motor/axis_controller.cpp) · [伺服实现](../phasechord/src/motor/servo.cpp)

### 位置参考整形

位置外环按以下规则推进 `move`、`velocity` 与 `ref stop` 的参考轨迹：

- **临界阻尼二阶位置输入滤波（`position_filter_hz`）**：由 [`PositionInputFilter`](../phasechord/src/motor/position_filter.hpp) 实现（`ζ = 1`，纯 `float32`，内联多项式 `ExpNeg` 且在 `λ < 0.1` 时走泰勒展开消除丢精，无 `libm expf` 调用）。当 `tracking_move_ && !direct_velocity_ && position_filter_hz > 0` 时，`UpdateReference()` 优先于梯形加减速分支执行滤波（`velocity` 模式及缺少位置增益或限速的串联直控不受影响）。传入 `trajectory_velocity_turns_s > 0` 时启用一阶速率饱和解析推演（`|remaining_turns| > 2·vmax/ω`），跨界步长按位移比例分段切回未限幅解析解。滤波器不承诺 jerk 有界，阶跃首拍允许有限加速度跳变并直接送入惯量前馈；非有限输入、`bandwidth_hz <= 0`、`dt <= 0` 或 `max_speed_turns_s < 0` 返回全零且 `settled=false`；残余位置/速度/加速度低于 `(1e-6, 1e-5, 1e-3)` 时吸附归零并置 `settled=true`。`Step()` 本身不钳位 `kMaxBandwidthHz`（`200.0f`），范围由配置 schema `[0, 200]` 校验。
- **独立轨迹减速度（`trajectory_decel_turns_s2`）**：`TrajectoryDecel()` 在该值大于 0 时取独立减速度，为 0 时沿用 `trajectory_accel_turns_s2`。`StepBoundedVelocity()` 对远离零的速度变化用加速度、趋近零用减速度，单拍跨零分两段积分，并用于制动距离反解与 `velocity` 软限位制动。`kStop` 仍按 `stop_ramp_a_s` 降流，`kEmergencyStop` 直接关桥，两者不受 `trajectory_decel_turns_s2` 控制。
- **`ref stop` 交互边界**：未启用 `trajectory_accel_turns_s2` 但启用 `position_filter_hz > 0 && !direct_velocity_` 时，按 `delta = v0 / (2π · position_filter_hz)` 置入 `tracking_move_` 并走二阶滤波单调制动；若 `trajectory_accel_turns_s2 > 0` 与 `position_filter_hz > 0` 同时配置，当前实现先按 `TrajectoryDecel()` 计算 `delta`，但下一拍 `UpdateReference()` 因 `PositionFilterEnabled()` 为真而转入二阶滤波分支。

## 调用约定

- 轴控制器按实际控制周期调用 `StepCurrent(input, dt_s)`，默认频率为 20 kHz。伺服模块用同一拍的 A/B 相电流计算 `Iα = Ia` 和 `Iβ = (Ia + 2 Ib) / √3`，再用采样时刻的电角度做 Park 变换，用 PWM 生效区间中点的电角度做逆 Park 变换。[电角度预测](position-estimator-source.md#预测两个时刻的电角度)、[可选 PWM 频率](hardware-reference.md)
- 位置模式平均 1 kHz 调用 `StepOuter(input, actual_dt_s)`，分频相位保留余数。误差传入电机轴实测减目标的 turns，速度传入电机轴 turns/s。力矩在配置范围内限幅后按实测电机 Kt 换算为 Iq，Kt 的电流约定须与本模块的相电流峰值一致。转换前的机械累计圈数由调用层保存。
- 电流目标的统一限幅点位于 `StepCurrent`，在 Q 轴齿槽补偿相加之后。调用层可按位置和速度收紧正反方向的电流限值。外环积分使用同一组限值和上一电流拍的齿槽补偿计算力矩余量。补偿值本身使电流与力矩限幅不存在交集时，积分只允许朝减轻削顶且仍有力矩余量的方向更新。D 轴目标固定为零。
- 电流环用 `Vmax = ((1 − 2 min_duty) × Vbus − 2 × deadtime_comp_v) / √3` 限制 dq 电压，再用限幅后的电压回算积分。公式为两相死区补偿预留最坏情况下的电压余量。剩余电压不足时，`StepCurrent` 清空状态并返回无效输出。调用方按实测采样窗口设置 `min_duty`，可直接提供 PI 增益，或用相电阻、电感和带宽 _f_（Hz）按 `Kp = L × 2πf`、`Ki = R × 2πf` 计算。
- `SetMode` 切换模式时调用 `Reset`，清空积分和保持的电流目标。`Reset` 保留当前模式。`StepCurrent` 不逐拍复查输入有限性与周期，由调用方保证；轴层依靠配置字段范围校验、命令入口校验与固定 PWM 时基。位置模式中的周期或输入无效时，`StepOuter` 清空状态并返回 `false`。

电压前馈默认关闭。D 轴前馈为 `−ωe L Iq_meas`，Q 轴合并 `R Iq_target + ωe L Id_meas + Ke ωe`。`ωe` 为有符号电角速度（rad/s）。使用正弦永磁电机与幅值不变的 dq 变换时，若 `Kt` 以相电流峰值计，可用 `Ke = 2 Kt / (3 × 极对数)` 换算为每电角 rad/s 的相电压峰值系数。

位置外环将外部力矩、惯量前馈 `J × 2π × α_target`、双向摩擦前馈和粘滞前馈 `viscous_nm_s_per_turn × ω_target` 相加，再与反馈力矩一并限幅。`α_target` 和 `ω_target` 分别以机械圈/s² 和机械圈/s 输入。正、反向摩擦幅值独立配置，按目标速度方向选取并乘以 `u / √(u² + 1)` 平滑过零，其中 `u = ω_target / friction_blend_turns_s`；惯量、摩擦与粘滞默认取零。运行参考曲线时，前馈比例因子 `feedforward_scale`（`[0, 1]`）经 80 ms 线性斜坡同步缩放速度、摩擦、粘滞与惯量前馈；齿槽标定和编码器高阶精修期间自动清零摩擦、粘滞与惯量前馈，仅保留纯反馈外环。

死区补偿默认关闭。实测后配置电压幅值，以 `Vcomp × I/(|I|+Iblend)` 在各相过零附近平滑施加，按真实母线电压转换到占空比。停止斜坡从已补偿的 Iq 目标开始，并关闭齿槽前馈，避免重复相加。

## 验证控制修改

运行 `servo` 检查双时刻角度、限压、积分回算、补偿限流、串联位置及定速反馈。运行 `position_filter` 检查二阶滤波的 `ExpNeg`、解析阶跃、泰勒小步长、限速与跨界切换，运行 `axis_controller` 检查指令切换、就绪条件、闭环滤波与不对称减速度，运行 `servo_runtime` 检查死区补偿，运行 `servo_plant` 检查模型闭环响应。实板上的电流、采样窗口和提交截止时间需在台架上测量。[`position_filter_test.cpp`](../phasechord/tests/motor/position_filter_test.cpp) · [`servo_test.cpp`](../phasechord/tests/motor/servo_test.cpp) · [软件验证](software-validation.md) · [实板验证](hardware-validation.md)

## 上游来源

伺服模块基于 moteus `firmware/v1.2.0` 的 `c412a14f861bdb496618f00f515f25caa35e19ef`，源码保留 mjbots Robotic Systems, LLC 的版权声明。[moteus 发布版本](https://github.com/mjbots/moteus/releases/tag/firmware/v1.2.0)、[moteus Apache-2.0 许可](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/LICENSE)

| 上游源码 | 本项目移植内容 |
| --- | --- |
| [`fw/simple_pi.h`](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/fw/simple_pi.h#L85-L108) | 以实测值减目标值计算误差，对积分项乘实际周期，控制输出取比例项与积分项之和的负值。 |
| [`fw/bldc_servo_control.h` 电流控制](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/fw/bldc_servo_control.h#L1111-L1200) | 先限制 D 轴，再以剩余电压限制 Q 轴。发生削顶的轴按实际电压、比例项和启用的前馈回算积分，随后将两轴积分限制在正负电压上限内。 |
| [ODrive `motor.cpp` 电压前馈](https://github.com/odriverobotics/ODrive/blob/3a2e4dd1bfbda9e4c534d5c7d8428a99c361e783/Firmware/MotorControl/motor.cpp#L565-L585) | 分别启用电阻压降、电感交叉耦合和反电动势。电阻项取齿槽及电流限幅后的 Iq 目标，交叉项使用实测 dq 电流。 |
| [`fw/foc.h`](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/fw/foc.h#L79-L143)、[`bldc_servo_control.h` PWM](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/fw/bldc_servo_control.h#L846-L864) | 使用幅值不变的 Clarke/Park 以及反变换。按实际母线电压归一化三相电压并注入 min/max 共模偏置。 |
| [`fw/pid.h`](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/fw/pid.h#L108-L161)、[`bldc_servo_control.h` 位置控制](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/fw/bldc_servo_control.h#L1322-L1411) | 位置误差、速度误差和有界积分产生力矩，再加力矩前馈。固定版本的实际运行路径包含 `pid.h`，由秒单位的周期推进。 |
