# 位置估计器

位置估计器将 MT6816 的单圈读数展开为机械多圈位置，再预测电流采样时刻和 PWM 生效区间中点的电角度。轴控制器以首帧实际 CS 下降沿的时间戳为基准，补偿传感器延迟后提交观测。正常异步模式在上一拍 ADC 消费本拍编码器结果并完成保护检查后立即启动下一拍预取（SPI/DMA/TIM3 服务不抢占 ADC，在退出快环后立即 tail-chain 发布），遇到偶发偶校验坏帧时在原截止前执行一次有界重读。[`position_estimator.hpp`](../phasechord/src/motor/position_estimator.hpp)、[`position_estimator.cpp`](../phasechord/src/motor/position_estimator.cpp)、[固件控制路径](architecture.md)

![MT6816 观测先定向校正和展开，再经 PLL 输出机械位置与积分速度，并分别预测采样和 PWM 生效区间中点的电角度](artifacts/position-estimation.drawio.svg)

[查看原图（SVG，可放大）](artifacts/position-estimation.drawio.svg)

输入的 `angle_tick` 由轴控制器从第一帧 CS 起点减去 `angle_delay_us` 对应的计数值。图中的 `θ_sample` 和 `θ_pwm` 分别对应输出的 `current_rad` 和 `pwm_rad`。[观测时间戳与调用](../phasechord/src/motor/axis_controller.cpp)

## 从编码器读数估计机械位置

1. `update` 对原始观测应用编码器方向，再在定向后的单圈坐标中查校正表。表节点位于 `i / 256` 圈，相邻项线性插值，末点与首点相连。修正量按 `scale / 32767` 换算为机械圈。调用方需保持校正后节点在跨零处仍按原顺序递增。
2. 按最短路径展开校正后的观测，以更新累计圈数。相邻有效观测的实际位移必须少于半圈。
3. 锁相环（PLL）用相邻观测的实际间隔，将上一拍估计传播到本次观测时刻。PLL 位置取离展开后观测最近的一圈。机械速度来自积分项，位置传播使用积分项与比例项之和。两种速度都限幅，使其按本次间隔计算的位移最多为八分之一圈。

无效样本、零时间间隔、时间间隔达到或超过计数半量程、`dt × kp ≥ 1` 或观测恰差半圈时，`update` 返回失败并清除估计。下一次有效观测保留测得的单圈位置，累计整圈数从 0 开始。使用软行程限位时需重新建立机械参考。PLL 带宽设为 0 时，位置跟随观测，速度保持为 0。[建立机械参考](bringup.md#使用运动限位)

## 预测两个时刻的电角度

`predict` 分别计算两个时刻相对最近一次有效编码器观测的时间差。三个时间戳共用 TIM2 时基，计数差按模 2³² 换算为带符号的秒数。预测用 `θ(t) = θ_angle + ω × Δt`，其中电角速度 _ω_（图中的 `ωe`）由位置传播速度乘极对数和 2π 得到，包含 PLL 的比例修正。电压前馈在轴层另取 PLL 积分速度换算，避免把比例修正的波动带入前馈。两个目标时间戳须属于当前控制周期，与编码器观测的实际时差绝对值须小于半个计数范围。极对数为 0 时，机械位置仍有效，`predict` 返回无效电角度。

## 实现来源与验证

PLL 与校正表插值改写自 moteus `firmware/v1.2.0`，源码保留 moteus 版权及许可声明。整定公式为 `w_n = 2π × pll_filter_hz / 2.48`、`kp = 2 × w_n` 和 `ki = w_n²`，相位误差取半圈内的最短差值。[moteus 位置估计](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/fw/motor_position.h)、[moteus Apache-2.0 许可](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/LICENSE)

分别预测采样和 PWM 生效时刻的相位，可补偿两个时刻之间的转子位移。这里采用了 ODrive 的双时刻相位补偿思路。[ODrive 相位补偿](https://github.com/odriverobotics/ODrive/blob/3a2e4dd1bfbda9e4c534d5c7d8428a99c361e783/Firmware/MotorControl/foc.cpp#L100-L165)、[ODrive MIT 许可](https://github.com/odriverobotics/ODrive/blob/3a2e4dd1bfbda9e4c534d5c7d8428a99c361e783/LICENSE.md)

修改展开、PLL 或时间差计算后，运行 `position_estimator` 和 `axis_controller` 主机测试。实板反馈还受编码器采样延迟和安装误差影响，需用独立角度基准验证。[`position_estimator_test.cpp`](../phasechord/tests/motor/position_estimator_test.cpp)、[软件验证](software-validation.md)、[实板验证](hardware-validation.md)
