# 固件架构与维护

固件在前台解析 UART 和 CAN 命令。采样驱动的控制循环读取轴请求，将电流和编码器反馈换算为三相 PWM。板层负责输出使能、更新时序和关桥保护。时钟和引脚见[板卡与固件参考](hardware-reference.md)。

## 从电流指令到 PWM

1. 上电后，`main` 初始化外设并调用 `Axis_Init`，再在主循环中调用 `Axis_Poll`。串口接收器组装出完整的一行后，调用 `Axis_Command` 解析命令。CAN 路径经 `Axis_CanCommand` 进入同一个轴控制器。[`main.c`](../phasechord/Core/Src/main.c)、[`console.c`](../phasechord/communication/console.c)、[`command.c`](../phasechord/communication/command.c)、[`can.c`](../phasechord/communication/can.c)
2. 串口命令 `iq` 转为 `kCurrentTarget` 请求。`Dispatch` 在控制锁内取得板层快照，再调用 `AxisController::Request`。轴需已进入电流模式，目标绝对值不得超过 `current_limit_a`。启动电流模式由轴和板层共同检查。[`axis.cpp`](../phasechord/app/axis.cpp)、[`axis_controller.cpp`](../phasechord/app/axis_controller.cpp)
3. TIM1 触发 A、B 相电流采样，TIM2 捕获采样时刻。ADC 中断路径读取电流和编码器，生成板层快照并调用 `G431_IO_OnSample`。[`g431_io.c`](../phasechord/board/g431_io.c)、[采样与 PWM 时序](hardware-reference.md#采样与-pwm-时序)
4. `AxisController::Step` 更新位置估计，检查采样和故障，再按 `iq_slew_a_s` 推进电流目标并计算方向性电流限值。`Servo::StepCurrent` 使用采样时刻的角度做 Park 变换，使用 PWM 生效区间中点的角度做逆变换，得到占空比。[位置估计器](position-estimator-source.md)、[伺服模块](servo-source.md)
5. `G431_IO_OnSample` 请求板层使能或提交 PWM。如果板层拒绝，轴控制器锁存故障并关桥。启用录波时，在板层处理后按分频发布本拍状态，最多保留一个待发样本。UART 在前台编码并通过 DMA 发送，命令回复优先。TIM2 的截止检查独立于下一次采样，硬件 break 可直接关断 PWM。[`axis.cpp`](../phasechord/app/axis.cpp)、[`g431_io.c`](../phasechord/board/g431_io.c)、[`console.c`](../phasechord/communication/console.c)

电流环随 PWM 采样运行。在位置模式中，外环平均每 1 ms 运行一次，按实际间隔积分。速度指令复用位置外环，推进位置目标。电流以 A 表示，机械位置和速度分别以电机轴圈和圈/s 表示。参数单位和边界见[配置格式](config-format.md)。

## 配置和持久化

`Axis_Init` 从 Flash 加载 `AxisConfig`。`Axis_Poll` 在轴空闲时应用标定结果。完整配置传输由 `config_transfer.cpp` 暂存，收到应用请求后才重配板层。标定和配置修改先在 RAM 生效，`save` 才写入 Flash。重新配置或保存会暂停采集，使机械参考失效。配置校验、编码和 Flash 页面逻辑见 [`config.cpp`](../phasechord/app/config.cpp)、[`config_transfer.cpp`](../phasechord/app/config_transfer.cpp) 和 [`config_flash.c`](../phasechord/board/config_flash.c)。

## 修改 Iq 指令斜坡

在 `AxisController::Step` 中修改 `iq_slew_a_s` 的推进逻辑。斜坡以实际采样周期计算，当前语义下 0 表示直接切换到目标。检查 `UpdateCurrentLimits` 的方向性限流，并确保 `Servo::StepCurrent` 在叠加齿槽补偿后继续限制电流。若修改参数语义或默认值，同步检查 [`AxisConfig`](../phasechord/app/config.hpp)、`ConfigValid` 和[参数参考](config-format.md)。

按[固件主机测试](build.md#运行固件主机测试)配置环境，再从仓库根目录执行以下命令。

```powershell
cmake --build phasechord/build/host-tests
ctest --test-dir phasechord/build/host-tests -R '^(axis_controller|servo|servo_plant)$' --output-on-failure --no-tests=error
```

确认三项测试均通过。分别查看 `axis_controller` 中的斜坡、限位和停机测试，`servo` 中的齿槽补偿限幅，以及 `servo_plant` 中的闭环仿真。到台架上再核对实际 Iq 响应、PWM 波形和保护时间。[`axis_controller_test.cpp`](../phasechord/tests/axis_controller_test.cpp)、[`servo_test.cpp`](../phasechord/tests/servo_test.cpp)、[`servo_plant_test.cpp`](../phasechord/tests/servo_plant_test.cpp)、[实板验证](hardware-validation.md)
