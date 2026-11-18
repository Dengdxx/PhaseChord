# 位置估计器来源与时间约定

位置估计器改写自 moteus `firmware/v1.2.0`（`c412a14f861bdb496618f00f515f25caa35e19ef`），保留原版权和 Apache-2.0 许可声明。移植保留 `w_n = 2π × pll_filter_hz / 2.48`、`kp = 2 × w_n`、`ki = w_n²`、半圈相位误差及每个采样周期八分之一圈的速度上限。机械输出速度取 PLL 积分项，位置传播使用积分加比例项。校正表沿用上游插值代码的 `i / 256` 节点和 `scale / 127` 幅值换算，末点与首点相连。[moteus motor_position.h](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/fw/motor_position.h) [Apache-2.0 许可全文](../phasechord/Drivers/CMSIS/LICENSE.txt)

用实际相邻采样 tick 将上次位置和速度传播到本次编码器采样时刻 `t_angle`，随后用当前观测更新速度。整数圈数来自按最短路径展开的校正后观测，PLL 单圈位置取最接近该观测的一圈。单圈传感器要求相邻有效观测的实际位移少于半圈。失效后首次有效观测建立新的累计圈原点，因此故障恢复时原累计圈参考需要重新建立。

`predict` 按 ODrive `3a2e4dd1bfbda9e4c534d5c7d8428a99c361e783` 的双时刻公式，将 `t_current` 和 `t_pwm` 分别减去 `t_angle`，用 TIM2 频率换算后各自应用 `θ(t) = θ_angle + ω × Δt`。TIM2 回绕按模 `2³²` 处理，预测接口供当前控制周期使用，时间差必须小于半个计数范围。极对数为零时机械测量仍有效，电角度保持无效。[ODrive foc.cpp](https://github.com/odriverobotics/ODrive/blob/3a2e4dd1bfbda9e4c534d5c7d8428a99c361e783/Firmware/MotorControl/foc.cpp) [ODrive 许可](https://github.com/odriverobotics/ODrive/blob/3a2e4dd1bfbda9e4c534d5c7d8428a99c361e783/LICENSE.md)
