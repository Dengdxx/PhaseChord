<a name="固件架构与维护"></a>

# 固件控制路径

固件在前台解析 UART 和 CAN 命令。采样驱动的控制循环读取轴请求，将电流和编码器反馈换算为三相 PWM。板层负责输出使能、更新时序和关桥保护。时钟和引脚见[板卡与固件参考](hardware-reference.md)。

## 从电流指令到 PWM

![前台在控制锁内受理轴请求，采样中断完成位置估计与电流环并提交输出，提交后按需推进 1 kHz 外环，独立保护路径可直接关桥](artifacts/firmware-control-path.drawio.svg)

[查看原图（SVG，可放大）](artifacts/firmware-control-path.drawio.svg)

图按执行上下文分组，箭头表示调用或数据交付，双向箭头表示观测与估计结果的交换。虚线为独立保护路径。默认异步构建中 ADC 采样中断优先级为 1，不再被编码器完成中断抢占；SPI/DMA/TIM3 编码器预取服务优先级为 2，退出快环后立即 tail-chain 发布结果并在原截止内触发重读；1 kHz 位置外环计算在优先级 3 的 `PendSV` 中执行，可被 ADC、编码器与保护中断抢占；通信中断（UART/DMA/FDCAN）为优先级 4；TIM2 截止检查和硬件 break 维持优先级 0，无需等待下拍即可清除 MOE。直接 PWM 测试和电压式校准绕过图中的伺服计算，开桥、关桥和三相提交仍由板层检查。[采样钩子](../phasechord/src/motor/axis.cpp)、[板层时序与保护](../phasechord/src/board/g431_io.c)

1. 上电后，`main` 初始化外设并调用 `Axis_Init`，再在主循环中调用 `Axis_Poll`。串口接收器组装出完整的一行后，调用 `Axis_Command` 解析命令。CAN 路径经 `Axis_CanCommand` 进入同一个轴控制器。[`main.c`](../phasechord/Core/Src/main.c)、[`console.c`](../phasechord/src/communication/console.c)、[`command.c`](../phasechord/src/communication/command.c)、[`can.c`](../phasechord/src/communication/can.c)
2. 串口命令 `iq` 转为 `kCurrentTarget` 请求。运行期命令（`iq`、`move`、`velocity`、`ref`、`tone`、阻抗目标等）先在 `G431_AxisLock()` 外通过 seqlock 读取板层快照，并在锁外完成参考曲线派生参数预计算（`ReferenceCurveGenerator::Prepare`）及单音预算/步进预计算（`AxisController::PrepareTone`），仅在短暂持有轴锁时复核并提交状态更新；启动、清障、PWM 测试与急停仍在轴锁内抓取快照，启动电流模式由轴和板层共同检查。[`axis.cpp`](../phasechord/src/motor/axis.cpp)、[`axis_controller.cpp`](../phasechord/src/motor/axis_controller.cpp)
3. TIM1 触发 A、B 相电流采样，TIM2 捕获采样时刻。ADC 中断取上一拍预取且分配给本拍的完整编码器结果，更新板层快照，经过 `EncoderReady` 的样本与开桥检查后，统一启动下一拍预取，再调用 `G431_IO_OnSample` 执行快环。编码器时间戳为所用包首帧的实际 CS 时刻。[板层采样](../phasechord/src/board/g431_io.c)、[采样与 PWM 时序](hardware-reference.md#采样与-pwm-时序)
4. `AxisController::Step` 更新最近一次编码器观测时刻的位置估计，检查采样和故障，再按 `iq_slew_a_s` 推进电流目标并计算方向性电流限值。`Servo::StepCurrent` 使用分别外推到电流采样时刻和 PWM 生效区间中点的电角度做 Park 变换和逆变换，得到占空比。[位置估计器](position-estimator-source.md)、[伺服模块](servo-source.md)
5. `G431_IO_OnSample` 请求板层使能、提交 PWM 或关桥。如果板层拒绝使能或提交，轴控制器锁存故障并关桥。TIM2 的截止检查独立于下一次采样，硬件 break 可直接关断 PWM。[`axis.cpp`](../phasechord/src/motor/axis.cpp)、[`g431_io.c`](../phasechord/src/board/g431_io.c)
6. 连续开环电压矢量模式（`AxisState::kOpenLoop`，`start open_loop` / `open_loop <volts> <elec_hz>`）允许在无编码器或未完成闭环标定时按开环电频率积分电角度并用逆 Park 调制输出三相电压，同时保留 A/B 相采样检查、硬件 break、软件过流跳闸与远程命令超时关桥；收到 `stop` 后直接关桥返回空闲。

异步采样有有效触发时间戳时，每拍只请求一次预取。`TIM3` 比较与更新事件经 `DMA2` 与 `DMA1 CH1` 硬件链自动推进两次独立片选与双字接收，并在末帧片选拉高后触发单次完成中断（偶校验无错时无中间 CPU 中断）。ADC 对每个结果只取一次，要求拍号匹配、首帧时间距本拍采样少于一个周期，且结果在本拍采样沿前就绪。首次偶校验失败的包丢弃并计数，原截止前预算允许时通过 `TIM3` 定时后完整重读一次，通过校验的新包才交给 ADC，时间戳取重读首帧的实际 CS。桥已使能或正在等待使能时，传输超时、错误或缺帧会锁存 SPI 故障；重读仍坏、预算不足或校验有效的缺磁帧锁存编码器故障。重读沿用原截止，同步读取仍首错失败。[编码器驱动](../phasechord/src/board/encoder_spi.c)

首次启动、恢复采集和结束电压式校准后，先同步读取一拍再排入预取。电压式校准（`r`、`l`、`commutation`、`encoder`）期间使用同拍同步读取，闭环齿槽校准与常规位置模式一致，继续保持异步预取。由预取切到同步时，先向位置估计器补交上一拍未消费的有效观测，避免两次更新间隔接近两个 PWM 周期。以 20 kHz、`pll_filter_hz=3000` 为例，这个间隔可能触发 PLL 的 `dt × kp ≥ 1` 失效条件。桥接观测缺失、无效或被估计器拒绝时，本拍按无效位置处理。[`axis.cpp`](../phasechord/src/motor/axis.cpp)、[PLL 连续性条件](position-estimator-source.md#从编码器读数估计机械位置)

轴配置时预构造禁用态的 `startup_servo_`，包含当前 R/L、PI 增益和全局电流限值。电流、位置、阻抗或空闲发声启动时，在轴锁内复位驱动状态、复制模板并切换模式，位置目标仍从实测位置起步，减少屏蔽 ADC 期间的构造计算。齿槽校准使用专用限流；取消后再次启动闭环会恢复模板中的全局限值，重新配置则刷新模板。[启动与重配实现](../phasechord/src/motor/axis_controller.cpp)、[启动回归](../phasechord/tests/motor/axis_controller_test.cpp)

运行期命令在 `G431_AxisLock()` 内通过 `G431_IO_GetRequestSnapshot()` 读取 20 B 请求投影，再提交控制器请求并生成阻抗反馈。投影包含采样时刻、周期、故障、A/B 电流与编码器有效位，以及运行、开桥和校零状态；同一锁覆盖板层读取、请求时限更新和轴状态读取，避免锁前取样与锁内状态跨拍。优先级 0 仍可关桥，故障与真实 MOE 另在短临界区补读。启动、校准、清障、直接 PWM 与急停保留完整快照；快照的零初始化和阻抗反馈编码留在锁外。[请求入口](../phasechord/src/motor/axis.cpp)、[跨拍回归](../phasechord/tests/communication/axis_request_test.cpp)

默认在成功提交 PWM 后经 `ScheduleOuterAfterPwmCommit` 调度 1 kHz 外环与参考生成：非 1 kHz 节拍仅在 CCM 内累加相位并返回；1 kHz 到拍时快照输入并挂起可被 ADC 抢占的 `PendSV`，由 `ComputeScheduledOuter` 在无锁上下文完成外环计算，再在短 `G431_AxisLock()` 内经 `CommitScheduledOuter` 以 `outer_epoch_` 校验原子提交（期间停机、故障或重设目标则丢弃旧结果；跨整 1 ms 未完成则锁存 `kControl` 故障自保）。齿槽校准与逐拍无整形速度参考保持同步推进；新的 `Iq` 目标供下一拍使用，跟随误差保护仍在提交前检查当前已发布的参考。电流和开环模式不调用后置外环。默认采用下一峰值锁存，同拍谷底保留为可选构建；诊断分段计时另行开启。具体时刻、开关和实板对照见[快环提交余量](fast-loop-experiments.md)。

### 编码器预取与后置外环

![ADC 取本拍帧并检查后启动下拍预取，SPI、DMA 与 TIM3 可在 FOC 和可选后置外环期间推进，下一采样沿为完成截止点](artifacts/encoder-prefetch-timing.drawio.svg)

[查看原图（SVG，可放大）](artifacts/encoder-prefetch-timing.drawio.svg)

图表示执行顺序与重叠关系，条带宽度按示意绘制。异步构建中，SPI、DMA 和 TIM3 服务优先级为 2，低于优先级 1 的 ADC（不抢占 PWM 提交），高于优先级 3 的 `PendSV` 外环；当前由 `TIM3 + DMA2` 硬件自动推进片选与发字，常态仅在末帧拉高片选后进入一次 CCM 完成中断，并在 ADC 退出后立即 tail-chain 发布或触发有预算的重读。TIM2 截止和硬件 break 的中断优先级维持为 0。判断是否满足截止还需计入传输仲裁和中断服务时间。[启动位置](../phasechord/src/board/g431_io.c)、[预取与截止](../phasechord/src/board/encoder_spi.c)、[时间预算与实测口径](fast-loop-experiments.md#编码器预取预算)

轴首次进入故障时记录采样现场、取消运行中的校准并重置驱动。已锁存的故障保留首个原因，ADC 继续更新编码器观测。前台仅在发现新板层故障、失样需要作废位置或零偏采集结束时复制板层快照。若故障态随后失样，仍作废位置估计和机械参考；清障后再次触发会保存新的现场。[轴故障处理](../phasechord/src/motor/axis_controller.cpp)、[前台轮询](../phasechord/src/motor/axis.cpp)

采样中断负责 ADC、编码器反馈、控制状态更新和保护。前台收到 `status` 或 `cal status` 时读取现有状态并应答，`stream on` 则启用前台精简遥测。串口发送空闲且无待发回复时，`Console_Poll` 委托 `Axis_PollStreamFrame()` 经 `ObserveStream()` 取得投影快照，编码为独立的 `$` 帧并经 DMA 发送（默认 200 Hz，支持 `1–500` 整数 Hz）。工作台试转用它展示电流、速度和位置。电流环高频波形与实际保护关断时间由外部示波器测量。[采样钩子](../phasechord/src/motor/axis.cpp)、[串口收发](../phasechord/src/communication/console.c)、[精简遥测协议](protocol.md#精简串口遥测推流)、[实板验证](hardware-validation.md#p3-电流阶跃限压与停机)

## 运动参考和限流

电流环随 PWM 采样运行，外环平均每 1 ms 运行一次并按实际间隔积分。默认串联外环依次计算位置 P、速度 PI 和 Iq 目标。串联模式的 `velocity` 直接给速度 PI 提供经过加速度（远离零）与 `TrajectoryDecel()`（趋近零，为 0 时沿用加速度）限制的速度参考，跟随误差保护检查实测与参考速度。单外环的 `velocity` 同时按规划速度推进位置参考，跟随误差保护检查速度和位置。两种外环的 `move` 都以接收命令时的实测位置计算终点；启用 `position_filter_hz > 0`（且非串联直控）时优先走 1 kHz 临界阻尼二阶位置输入滤波（`trajectory_velocity_turns_s > 0` 时限速），未启用时按 `trajectory_accel_turns_s2` 加速、`TrajectoryDecel()` 减速与计算制动距离。[外环选择与参数](servo-source.md#位置外环)、[位置参考整形](servo-source.md#位置参考整形)

启用软行程后，轴限制位置参考的行程，并在边界禁止向外的 Iq，保留向内返回力矩。启用软速度时，速度从软阈值升至硬超速值的过程中，同向可用电流线性减小。惯量、摩擦和外部力矩前馈共用位置外环的力矩上限。电流环叠加齿槽补偿后应用最终 Iq 限值，电流 PI 按总电压限幅回算。[轴控制器](../phasechord/src/motor/axis_controller.cpp)、[伺服模型与参数口径](servo-source.md)

轨迹和跟随误差判据参考了 ODrive 和 moteus 的实现。[ODrive 的限速与限加减速定位](https://github.com/odriverobotics/ODrive/blob/3a2e4dd1bfbda9e4c534d5c7d8428a99c361e783/Firmware/MotorControl/trapTraj.cpp#L18-L88)、[moteus 的跟随误差处理](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/fw/bldc_servo_control.h#L1343-L1357)

<a name="修改-iq-指令斜坡"></a>

### Iq 指令斜坡

在电流模式下，`AxisController::Step` 每拍按 `iq_slew_a_s × dt` 限制 Iq 目标的变化量，参数为零时当拍更新到指令值。停机斜坡从已限幅的 Iq 目标开始，使用独立的 `stop_ramp_a_s`。方向性限流和伺服模块的最终限幅仍在斜坡之后执行。[轴控制器](../phasechord/src/motor/axis_controller.cpp)、[参数参考](config-format.md#标量顺序与单位)

主机测试覆盖斜坡、限位、停机、齿槽补偿限幅、二阶位置输入滤波（含限速与模式切换）及不对称轨迹减速度，闭环模型用于检查电流阶跃。实际 Iq 响应、PWM 波形和保护时间由实板试验测量。[位置滤波测试](../phasechord/tests/motor/position_filter_test.cpp)、[轴控制器测试](../phasechord/tests/motor/axis_controller_test.cpp)、[伺服测试](../phasechord/tests/motor/servo_test.cpp)、[闭环模型测试](../phasechord/tests/motor/servo_plant_test.cpp)、[实板验证](hardware-validation.md)

## 配置和持久化

`Axis_Init` 从 Flash 加载 `AxisConfig`。`Axis_Poll` 在轴空闲时应用标定结果。分块上传只更新配置暂存区，收到应用请求后才重配板层。标定结果和配置修改先在 RAM 生效，`save` 才写入 Flash。重新配置和保存需要暂停采集。单圈编码器无法恢复暂停期间经过的圈数，因此原有机械参考会失效。`set` 惯量、摩擦和粘滞前馈参数时只更新伺服模板，不暂停采集，机械参考保留。[串口配置传输](config-format.md#串口配置传输)、[Flash 持久化](config-format.md#flash-持久化)
