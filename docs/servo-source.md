# 伺服控制的数值约定

轴控制器将电流和位置反馈交给伺服模块，得到 Iq 目标和三相占空比。调用方负责检查输出有效性和控制功率级。[`servo.hpp`](../phasechord/control/servo.hpp)、[`servo.cpp`](../phasechord/control/servo.cpp)、[固件控制路径](architecture.md)

## 调用约定

- 按硬件实际周期调用 `StepCurrent(input, dt_s)`（默认 20 kHz，可测 30/40 kHz），以同一拍的 A/B 相电流计算 `Iα = Ia` 和 `Iβ = (Ia + 2 Ib) / √3`。采样时刻的正余弦用于 Park，PWM 生效区间中点的正余弦用于逆 Park。两个预测时刻的接口借鉴 ODrive。[ODrive 双时刻相位补偿](https://github.com/odriverobotics/ODrive/blob/3a2e4dd1bfbda9e4c534d5c7d8428a99c361e783/Firmware/MotorControl/foc.cpp#L100-L165)
- 位置模式平均 1 kHz 调用 `StepOuter(input, actual_dt_s)`，分频相位保留余数。误差传入电机轴实测减目标的 turns，速度传入电机轴 turns/s。力矩在配置范围内限幅后按实测电机 Kt 换算为 Iq，Kt 的电流约定须与本模块的相电流峰值一致。转换前的机械累计圈数由调用层保存。
- 电流目标的统一限幅点位于 `StepCurrent`，在 Q 轴齿槽补偿相加之后。调用层可按位置和速度收紧正反方向的电流限值。外环积分使用同一组限值和上一电流拍的齿槽补偿计算力矩余量。补偿值本身使电流与力矩限幅不存在交集时，积分只允许朝减轻削顶且仍有力矩余量的方向更新。D 轴目标固定为零。
- 电压限幅使用 `Vmax = ((1 − 2 min_duty) × Vbus − 2 × deadtime_comp_v) / √3`，先为死区相间补偿预留余量，再执行 PI 限幅和积分回算。死区补偿关闭时使用上游电压边界。没有剩余电压时返回无效输出。`min_duty` 应按实测采样窗口设置。PI 增益可直接配置，或以相电阻、电感和带宽 Hz 按 `Kp = L × 2πf`、`Ki = R × 2πf` 计算。电机参数由调用层配置。
- `SetMode` 在切换模式时清空积分和外环目标。`Reset` 同样清空数值状态并保留模式。非有限电流样本或命令会返回无效输出并清空状态，无效外环命令会返回 `false` 并清空状态。输出有效性和上电所需的硬件条件由板级和轴状态机处理。

电压前馈默认关闭。D 轴前馈为 `−ωe L Iq_meas`，Q 轴合并 `R Iq_target + ωe L Id_meas + Ke ωe`。`ωe` 为有符号电角速度（rad/s）。使用正弦永磁电机与幅值不变的 dq 变换时，若 `Kt` 以相电流峰值计，可用 `Ke = 2 Kt / (3 × 极对数)` 换算为每电角 rad/s 的相电压峰值系数。

位置外环将外部力矩、惯量前馈 `J × 2π × α_target` 和双向摩擦前馈相加，再与反馈力矩一并限幅。`α_target` 以机械圈/s² 输入。正、反向摩擦幅值独立配置，从零速到配置的过零宽度按目标速度线性增大。惯量与摩擦默认取零。

死区补偿默认关闭。实测后配置电压幅值，以 `Vcomp × I/(|I|+Iblend)` 在各相过零附近平滑施加，按真实母线电压转换到占空比。停止斜坡从已补偿的 Iq 目标开始，并关闭齿槽前馈，避免重复相加。

## 验证控制修改

运行 `servo` 检查双时刻角度、限压、积分回算、补偿限流和坏样本恢复。运行 `servo_runtime` 检查死区补偿，运行 `servo_plant` 检查模型闭环响应。实板上的电流、采样窗口和提交截止时间需在台架上测量。[`servo_test.cpp`](../phasechord/tests/servo_test.cpp)、[软件验证](software-validation.md)、[实板验证](hardware-validation.md)

## 上游来源

伺服模块基于 moteus `firmware/v1.2.0` 的 `c412a14f861bdb496618f00f515f25caa35e19ef`，保留 mjbots Robotic Systems, LLC 的版权声明。[Apache-2.0 许可](../phasechord/Drivers/CMSIS/LICENSE.txt)、[moteus 发布版本](https://github.com/mjbots/moteus/releases/tag/firmware/v1.2.0)

| 上游源码 | 本项目移植内容 |
| --- | --- |
| [`fw/simple_pi.h`](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/fw/simple_pi.h#L85-L108) | 以实测值减目标值计算误差，对积分项乘实际周期，控制输出取比例项与积分项之和的负值。 |
| [`fw/bldc_servo_control.h` 电流控制](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/fw/bldc_servo_control.h#L1111-L1200) | 先限制 D 轴，再以剩余电压限制 Q 轴。发生削顶的轴按实际电压、比例项和启用的前馈回算积分，随后将两轴积分限制在正负电压上限内。 |
| [ODrive `motor.cpp` 电压前馈](https://github.com/odriverobotics/ODrive/blob/3a2e4dd1bfbda9e4c534d5c7d8428a99c361e783/Firmware/MotorControl/motor.cpp#L565-L585) | 分别启用电阻压降、电感交叉耦合和反电动势。电阻项取齿槽及电流限幅后的 Iq 目标，交叉项使用实测 dq 电流。 |
| [`fw/foc.h`](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/fw/foc.h#L79-L143)、[`bldc_servo_control.h` PWM](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/fw/bldc_servo_control.h#L846-L864) | 使用幅值不变的 Clarke/Park 以及反变换。按实际母线电压归一化三相电压并注入 min/max 共模偏置。 |
| [`fw/pid.h`](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/fw/pid.h#L108-L161)、[`bldc_servo_control.h` 位置控制](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/fw/bldc_servo_control.h#L1322-L1411) | 位置误差、速度误差和有界积分产生力矩，再加力矩前馈。固定版本的实际运行路径包含 `pid.h`，由秒单位的周期推进。 |
