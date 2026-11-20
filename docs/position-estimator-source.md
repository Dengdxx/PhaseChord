# 位置估计器

位置估计器将 MT6816 的单圈读数展开为机械多圈位置，再预测电流采样和 PWM 生效时刻的电角度。轴控制器在每次有效采样后调用它。[`position_estimator.hpp`](../phasechord/control/position_estimator.hpp)、[`position_estimator.cpp`](../phasechord/control/position_estimator.cpp)、[固件控制路径](architecture.md)

## 从编码器读数估计机械位置

1. `update` 对原始观测应用编码器方向，再在定向后的单圈坐标中查校正表。表节点位于 `i / 256` 圈，相邻项线性插值，末点与首点相连。修正量按 `scale / 127` 换算为机械圈。调用方需保持校正后节点在跨零处仍按原顺序递增。
2. 按最短路径展开校正后的观测，以更新累计圈数。相邻有效观测的实际位移必须少于半圈。
3. 锁相环（PLL）用相邻观测的实际间隔，将上一拍估计传播到本次观测时刻。PLL 位置取离展开后观测最近的一圈。机械速度来自积分项，位置传播使用积分项与比例项之和。两种速度都限幅，使其按本次间隔计算的位移最多为八分之一圈。

无效样本、零时间间隔、时间间隔达到计数半量程、`dt × kp ≥ 1` 或观测恰差半圈时，`update` 返回失败并清除估计。下一次有效观测从累计整圈数 0 开始，使用软行程限位时需重新建立机械参考。PLL 带宽设为 0 时，位置跟随观测，速度保持为 0。

## 预测两个时刻的电角度

`predict` 将电流采样时间和 PWM 生效区间中点分别减去最近一次编码器采样时间。时间戳均使用 TIM2 时基。计数差按模 2³² 处理，再换算为带符号的秒数，分别代入 `θ(t) = θ_angle + ω × Δt`。时间戳须属于当前控制周期，实际时差的绝对值须小于半个计数范围。极对数为 0 时仍可读机械位置，`predict` 返回无效电角度。

## 实现来源与验证

PLL 与校正表插值改写自 moteus `firmware/v1.2.0`。整定公式保留 `w_n = 2π × pll_filter_hz / 2.48`、`kp = 2 × w_n` 和 `ki = w_n²`，相位误差取半圈内的最短差值。双时刻预测参考 ODrive。移植保留上游版权及许可声明。[moteus 源码](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/fw/motor_position.h)、[Apache-2.0 许可](../phasechord/Drivers/CMSIS/LICENSE.txt)、[ODrive 源码](https://github.com/odriverobotics/ODrive/blob/3a2e4dd1bfbda9e4c534d5c7d8428a99c361e783/Firmware/MotorControl/foc.cpp)、[ODrive 许可](https://github.com/odriverobotics/ODrive/blob/3a2e4dd1bfbda9e4c534d5c7d8428a99c361e783/LICENSE.md)

修改展开、PLL 或时间差计算后，运行 `position_estimator` 和 `axis_controller` 主机测试。实板反馈还受编码器采样延迟和安装误差影响，需用独立角度基准验证。[`position_estimator_test.cpp`](../phasechord/tests/position_estimator_test.cpp)、[软件验证](software-validation.md)、[实板验证](hardware-validation.md)
