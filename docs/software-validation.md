# 验证软件改动

构建改动涉及的工程，再按改动范围选择 CTest 测试。修改固件工具链、启动代码或链接脚本时，分别构建 STArmClang 与 ATfE 的 Debug/Release，检查内存占用、初始化数组和 SRAM 快环布局，再运行主机测试。CI 在 x86-64 上验证 STArmClang，在 ARM64 上验证原生 ATfE，并在两种主机上运行固件主机测试。工具链要求、构建步骤和全量测试命令见[构建、测试和调试 PhaseChord](build.md)。

## 固件主机测试

修改参数格式或分块传输后，从仓库根目录运行对应的两项测试。[固件主机测试定义](../phasechord/tests/CMakeLists.txt)

```powershell
ctest --test-dir phasechord/build/host-tests -R '^(config|config_transfer)$' --output-on-failure --no-tests=error
```

| 改动范围 | CTest 名称 | 检查内容 |
| --- | --- | --- |
| 位置估计 | `position_estimator` | 跨圈、方向、编码器校正、无效输入、PLL 和双时刻预测 |
| 伺服数值 | `servo`、`servo_runtime` | 电流环、单外环、串联外环及定速旁路，限幅、积分恢复、前馈、实际周期、死区补偿和变化母线输入下的缓存更新 |
| 校准 | `calibration` | R/L、换相、编码器、齿槽及失败退出。R/L 覆盖锁轴时一码抖动、跨零、驻留及换档期间移轴。齿槽预计算插值在边界和跨零节点与原计算逐位比较 |
| 轴状态与运动 | `axis_controller`、`axis_pwm_ready` | 启动、超时、故障锁存、停机、轨迹、软限位、Iq 斜坡、PWM 请求边界、提交后外环和失败关桥，以及高带宽 PLL 校准切换和重配后齿槽系数更新 |
| 测量与时序 | `measurement`、`pwm_timing` | 电流线性窗、编码器解析、PWM 频率、死区、采样窗口、同谷底/下一峰值预算及预测时刻 |
| 编码器预取 | `encoder_pipeline` | 预取拍号及首帧、完成时间的接收边界，过期和迟到结果拒绝，TIM2 与拍号回绕 |
| 分段计时 | `control_profile_enabled`、`control_profile_disabled` | 完整/缺段帧、可选外环、DWT 回绕、复位，以及关闭宏无参数求值、打点或读计数副作用 |
| 参数 | `config`、`config_transfer` | 配置格式、旧版迁移和模拟擦写中断 |
| 通信 | `command`、`console`、`can_protocol`、`can_transport`、`axis_observation` | 命令解析、串口及 CAN 协议和传输，CAN 满 FIFO 丢帧、过期反馈取消及 Bus-Off 恢复，info/ready 只读回复、构建身份和输出容量；当前固件拒绝 trace 命令且空闲时不主动发送录波 |
| 构建身份 | `build_revision`（安装 Git 时） | 独立 Git 夹具中提交后仅增量构建，核对 info 身份更新；覆盖打包引用，不修改当前仓库 HEAD |
| Release 链接形态 | `fast_loop_artifacts`（Python 3；实际 ARM 反例需要 Clang 和 objdump） | ADC 向量与 SRAM 入口、采集到提交调用链、Flash 远跳 thunk、热函数内联（含软限值和齿槽插值）、诊断身份及反汇编归档 |
| OpenOCD 入口 | `openocd_tools`（安装 PowerShell 7 时） | 模拟默认 Release/显式 ELF、Tcl 路径、非零退出码、只读命令和 SRAM/CCM 范围；不连接板卡 |
| 闭环模型 | `servo_plant` | 用控制器的 PWM 驱动电机模型，检查电流阶跃、正反定位、串联定速及限压后的速度积分恢复 |
| 工具链选择 | `toolchain_selection` | ST 优先、不可运行和不完整时 fallback、普通 Clang 拒绝、显式选择、跨次配置固定缓存及编译失败不切换 |

闭环模型包含绕组电阻、电感、反电势和转动惯量，向控制器提供模拟 ADC 和量化编码器反馈。可用相同的模型对照启用前馈前后的电流阶跃和定位响应。[闭环模型测试](../phasechord/tests/motor/servo_plant_test.cpp)、[用模型录波演练惯量与摩擦辨识](mechanics.md#用模型录波演练)

`axis_controller` 还覆盖取消齿槽校准后启动恢复全局限流，以及重新配置后首拍使用新的 R/L 增益、限流和零积分状态。主机回归检查启动行为；控制锁持续时间及首次提交余量仍需实板测量。[启动回归](../phasechord/tests/motor/axis_controller_test.cpp)

预取单元测试覆盖采样端接受结果的条件。DMA 请求、片选间隔、优先级抢占、有界重读的实际预算、提交余量和超时关断延迟按实板步骤测量。[预取测试](../phasechord/tests/board/encoder_pipeline_test.c)、[快环实板对照](fast-loop-experiments.md#上板顺序)

## 工作台测试

修改试转、历史固件录波兼容、离线解析或波形显示后，从仓库根目录运行相关测试。支持精简串口推流的固件在试转时按 200 Hz 发送遥测。依赖快环波形的 CLI 试验检查仍按外测判据补充示波器证据。`workbench_gui_wave` 在 Qt 离屏环境打开 **波形分析** 页并截图。[工作台测试定义](../desktop/CMakeLists.txt)、[精简串口遥测推流](protocol.md#精简串口遥测推流)

```powershell
ctest --test-dir desktop/build/desktop -R '^(guide_spin|wave_data|wave_export|wave_plot|wave_analysis|wave_xy_plot|wave_page|wave_render_fallback|wave_render_startup_budget|native_bench|workbench_gui_wave)$' --output-on-failure --no-tests=error
```

| 改动范围 | CTest 名称 | 检查内容 |
| --- | --- | --- |
| 波形数据和界面 | `wave_data`、`wave_export`、`wave_plot`、`wave_analysis`、`wave_xy_plot`、`wave_page`、`workbench_gui_wave` | 实时帧解码、缓存回看、录波读写、时基和测量、X–Y 配对、直方计数和 FFT 频点及幅值 |
| 波形绘制 | `wave_plot`、`wave_render_fallback`、`wave_render_startup_budget`（后两项为 Windows） | 实时窗刷新保留手动纵轴设置，游标与样点测量，密集曲线的峰谷、断线和虚线，慢帧触发的自动减点及缩放恢复，原生 OpenGL 失败后的栅格绘制，以及基线子进程初始化预算 |
| 自定义配色 | `appearance`、`workbench_gui_appearance`、`wave_plot` | 外观页入口、色轮、色阶、配色保存和换色后的波形视图 |
| 数值调节控件 | `spin_control_render` | 浅深主题下，实际箭头像素、点击增减和负数文本宽度；防止小字号步进按钮空白 |
| CLI 和台架流程 | `workbench_cli`、`native_bench`、`bench_stages`、`bench_trial_*`、`cli_regressions` | 命令入口、模拟串口与 CAN、P0 至 P6 兼容流程、单项动作、停机和异常处理 |
| 调试单步接口 | `commissioning` | 单步接口的模拟结果、板卡 UID 与参数核对、校准取消及失联处理 |
| 任务目录与证据 | `guide_model` | 任务/场景/PCB/网络引用校验、依赖与状态、单项重测、模拟/实测隔离、缺判据或分辨率、证据失效和恢复 |
| 单项执行边界 | `task_execution`、`guide_workflow` | 当前 UID/参数复核、float32 写后读回、准备拒绝、流式采集委托、取消与失步、限时、停机及原始自动证据关联 |
| 外测/软件采样分离 | `bench_external_trace_evidence` | 独立软件批准与仪表要求、实际软件执行加外测完成、软件批准撤销不放行 |
| 录波事件覆盖 | `bench_trace_events_pwm`、`bench_trace_events_position-move` | 实际 PWM/运动覆盖、缺起始/终止观察不通过、活动输出前的空闲不是随后关断 |
| 状态采样证据 | `guide_workflow_status-evidence` | 实际 status 窗口、设备时间戳回绕、迟到首样本、采样来源隔离，以及无录波的基础校准/故障完成 |
| 目录型 CLI | `guide_commands` | 离线计划、会话创建、人工记录/重测、来源隔离、准备与批准拒绝、单项执行和恢复 |
| 当前任务 | `guide_daily_panel` | 小电流和位置目标、双向电流基线、首个阻塞原因、逐项准备及独立确认 |
| 试转参数与就绪 | `guide_spin`、`hardware_guide_recovery` | 未配置零值、具体固件原因、读回保留草稿、同设备查询保留参数标记；显式刷新仍作废任务准备 |
| 试转停机与推流 | `guide_spin` | 停机被拒后的故障读回、急停回执与状态分流、输出未知保留，200 Hz 帧时间与数值、故障退出关流、小写故障状态及停机时末样点可见 |
| 任务入口与设备状态 | `hardware_guide_flow`、`hardware_guide_confirmation`、`hardware_guide_recovery`、`workbench_gui_guide` | 页面入口、供电读数和追加重测、来源隔离、主窗口七项就绪及 RAM 读回、输出未知锁止和人工恢复 |
| 工程板图 | `hardware_guide` | PNG 板框、透明区域、XT30 处理、144 个元件与 506 个焊盘、八个工程触点、候选区域和正反面静态投影 |
| 配置和辨识 | `config_workflow`、`identify_mechanics` | 配置备份、恢复、应用后读回和离线辨识 |
| 电机手册资料库 | `motor_profile` | 异构原文字段、缺项与重名、重启读取、独立导入导出、写入失败与多实例合并；不访问 MCU 或真实用户资料目录 |
| 电机档案页 | `motor_profile_page` | 临时资料库中的编辑、保存和重新打开，原文参数及缺项保留、活动单元格提交、离开页签保存确认与子模态窗口保护；离屏验证嵌入页面布局 |
| 头文件增量构建 | `desktop_incremental_build` | 真实 Release Ninja 对象的头文件修改重编译、丢依赖反例、允许生成源零头依赖、失败恢复；Windows 覆盖中文/空格路径、936 与 UTF-8、无控制台进程及多编译选项 |
| 候选固件复测 | `firmware_retest` | 模拟完整参数/表恢复、部分应用和动作失败、超时/中断、关桥未知、预检拒绝只读，以及身份与结果归档保留 |

硬件引导测试核对工程数据中的元件、引脚、网络和图片投影，以及静态定位与当前测项的对应关系，不构成实板测点或探头接法的验证。接线前仍须核对实物版本和引脚方向。[引导测试实现](../desktop/tests/hardware_guide/hardware_guide_test.cpp)、[工程板图与使用边界](../desktop/README.md#查看硬件测试引导)

需要离线查看兼容阶段或单项动作时，运行 `--dry-run`；默认不打开传输，也不创建试验目录。[准备并运行阶段](hardware-validation.md#准备并运行阶段)

`guide_model` 用真实目录和临时会话文件检验证据约束，`task_execution` 在外部 Console 替身处注入取消、迟到应答、断联和读回差异，不以私有实现作为通过依据。模拟板成功、软件自动检查通过、单板模式基本运行和板型实测通过是不同结论；主机测试不能提供后两者的实测证据。

修改 `Console` 虚接口或共用头文件后，确认依赖该头的目标已重编译。MSVC 的 include 前缀探测与编译使用统一 UTF-8 入口；曾漏记依赖的目录须以 `--fresh` 重新配置并完整构建。Windows CI 另外编译实际 Release CLI 对象并检查仅修改 `cli.hpp` 后的增量构建。[Windows 构建环境](build.md#构建开发版)、[Release 增量检查](build.md#构建发布版)

跨项目日志与格式工具用 `python -m unittest discover -s tools/tests -p '*_test.py'` 回归，CI 的格式任务直接执行。测试使用真实 Git/clang-format 与子进程，覆盖新增文件、改动行、存量/第三方排除、强制彩色 Git 输出、退出码、信号和完整日志摘要，不检查全仓存量格式。

### 用模型录波检查波形图

1. 在 **波形分析** 中点击 **模型演示**，选择 **正向 Iq 阶跃**。基线应显示实线，候选应显示虚线。
2. 在 **分析** 中选 **频谱**，将 **FFT 点数** 设为 32。保持整段时间窗，应看到频率轴及幅值曲线。切换到 **直方图**，调整 **分箱数**，检查计数分布是否随设置变化。
3. 在 **横轴** 中选 **Id 电流**，保留 **Iq 电流** 作为可见通道。双击同一 X–Y 分图中的两个样点，检查 ΔX 和 ΔY，随后切回 **时间轴**，检查原时轴上的两轮波形。

试转曲线保留显示窗口内收到的样点，并将轨内读数与曲线合并重绘。`guide_spin` 检查节流刷新后的末样点及推流状态，`wave_plot` 检查实时窗更新、游标和测量。[试转回归](../desktop/tests/hardware_guide/guide_spin_test.cpp)、[波形回归](../desktop/tests/wave/wave_plot_test.cpp)

离屏测试和 `--screenshot` 使用栅格画布。Windows 上的 `wave_render_fallback` 先确认原生 OpenGL 能绘制，再强制使用 D3D11 合成，检查画布回退到栅格后能绘制波形和读取游标。环境无法使用原生 OpenGL 时，该测试跳过；CTest 的 `Skipped` 不代表回退路径已验证。Windows GUI 日志会写入 stderr，失败时记录画布、绘制状态、基线进程耗时和游标读数。[回退测试](../desktop/tests/wave/wave_render_test.cpp)

基线子进程最多等待 15 秒，每次绘制轮询最多等待 5 秒，CTest 用 35 秒覆盖完整流程。`wave_render_startup_budget` 单独模拟子进程耗时 6 秒初始化，不需要原生 OpenGL，验证父进程不会过早终止正常子进程。这些时限为 Qt、驱动和事件循环初始化留出预算，不是性能合格阈值。测量 GPU 绘制性能时，另行记录点数、通道数和绘制耗时。[测试注册](../desktop/CMakeLists.txt)、[绘图后端](../desktop/src/wave/wave_render.cpp)

## 维护录波演示

[基线](../desktop/assets/wave/wave-demo.csv)和[候选](../desktop/assets/wave/wave-demo-candidate.csv)各含四次 64 点采集，共用 20 kHz 的模型控制频率和 170 MHz 的计时时基。锁轴的 ±0.25 A 电流阶跃每 0.1 ms 采样一次。轴可自由转动时的 ±0.12 圈定位每 12.5 ms 采样一次。候选在电流阶跃中开启电阻前馈，在定位中开启惯量前馈。

1. 配置[固件主机测试](build.md#运行固件主机测试)。
2. 从仓库根目录运行以下 PowerShell 命令。生成器会覆盖两份演示 CSV。

   ```powershell
   cmake --build phasechord/build/host-tests --target servo_plant_test
   ./phasechord/build/host-tests/servo_plant_test.exe --wave-demo desktop/assets/wave/wave-demo.csv desktop/assets/wave/wave-demo-candidate.csv
   ```

3. 重新构建工作台以嵌入新的 CSV。打开 **波形分析**，点击 **模型演示**，检查正反向电流阶跃和定位录波。[构建工作台](build.md#构建开发版)

## 实板检查

改动涉及外设、采样时序、调试路径或保护时，用仪表检查实际电平、门极波形、采样窗口和关断延迟。闭环及补偿改动还需测量实际轴运动与电流。修改参数持久化时，按受控断电步骤验证 Flash 和启动状态。[实板操作与验收](hardware-validation.md)
