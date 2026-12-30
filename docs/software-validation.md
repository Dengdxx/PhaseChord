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
| 伺服数值 | `servo`、`servo_runtime` | 电流环、单外环、串联外环及定速旁路，限幅、积分恢复、前馈、实际周期、死区补偿和变化母线输入下的缓存更新；q 轴电压注入的限压与积分回算 |
| 音频注入 | `tone`、`tone_sequence`、`audio_stream`、`audio_budget`、`axis_controller`、`axis_no_audio`、`servo_plant`、`command`、`console`、`console_no_audio`、`can_protocol` | 发生器的频率、幅值、包络、到期、清零和多通道求和；提示音序列的到点、回绕和取消；实时音频流的 1024 采样环形缓冲与 256 采样预填充、Q16 重采样及 1:1 对齐直出、2 ms 包络与连续 RMS² 热限制、500 ms 超时停播、`!` / `@` 线协议编解码（ADPCM/PCM8/PCM16）与 CRC-16、q/d 轴共享电压与纹波预算（含非有限与边界输入）、拒绝原因、各状态下的受理、空闲发声的开桥与自动关桥、停机与故障静音、播放不刷新远程时限；`PHASECHORD_AUDIO=OFF` 下轴控与串口裁剪回归；闭环模型中的电流纹波与估计值相符；命令、串口直通与 CAN 帧解析 |
| 校准 | `calibration` | R/L、换相、编码器、齿槽及失败退出。R/L 覆盖锁轴时一码抖动、跨零、驻留及换档期间移轴；编码器覆盖低阶谐波投影重构与异常 `sincos` 退出；齿槽覆盖双向空间迭代收敛、堵转冻结及跨零插值逐位核对 |
| 轴状态与运动 | `axis_controller`、`axis_pwm_ready` | 启动、超时、故障锁存、停机、轨迹、二阶位置输入滤波（含限速与模式切换）、不对称轨迹减速度、软限位、Iq 斜坡、PWM 请求边界、空闲预置力矩前馈的生效与清除、提交后外环和失败关桥，以及高带宽 PLL 校准切换、闭环齿槽仿真与硬卡滞冻结和重配后齿槽系数更新 |
| 位置输入滤波 | `position_filter` | 临界阻尼二阶滤波的 `ExpNeg`、非法输入守卫、解析阶跃与收尾、ZOH/细步长泰勒斜坡滞后、变步长与掉帧、单调制动恒等式，以及移动限速与跨界切换 |
| 外环参考曲线 | `reference_curve`、`servo`、`axis_controller`、`command`、`axis_observation` | 正弦/梯形速度三角/末频连续保持扫频及 0.4 s C² 汉宁软起振，80 ms 在线前馈斜坡、平滑减速退出（遵守软限位），峰值速度与软行程阻塞、`move`/`velocity`/`stop` 状态重置及命令解析；未验证实板跟踪延迟与闭环带宽 |
| 阻抗控制 | `can_impedance`、`can_transport`、`command`、`stream_wire`、`axis_observation`、`axis_controller`、`servo` | CAN FD 原生 float32 与串口浮点五字段、端点/精确零、串口回执与拒因、`stream` 状态 `"impedance"`、反馈单位与有效性、整帧替换、纯弹簧/阻尼/前馈、限流限矩及超时停止；未验证实板时序与通信往返延迟 |
| 测量与时序 | `measurement`、`pwm_timing` | 电流线性窗、编码器解析、PWM 频率、死区、采样窗口、同谷底/下一峰值预算及预测时刻 |
| 编码器预取 | `encoder_pipeline`、`encoder_schedule`、`encoder_spi` | 拍号、首帧和完成时间的接收边界；ADC 本拍取帧、校准切换、开桥故障与下拍请求顺序；寄存器模型中的中断优先级、截止、传输错误和有界重读 |
| 分段计时 | `control_profile_enabled`、`control_profile_disabled` | 完整/缺段帧、可选外环、DWT 回绕、复位，以及关闭宏无参数求值、打点或读计数副作用 |
| 短时控制历史 | `control_history_enabled`、`control_history_disabled` | 空指针守卫、环形回绕、最小已提交截止余量、首故障冻结、CRC32、分页读取，以及关闭宏零副作用 |
| 跨复位异常 | `crash_record` | 记录布局/魔数/CRC 校验、复位掩码优先级、非断电保留与 `bor`/`lpwr`/`unknown` 作废、身份截断与 `NUL` 终止 |
| 参数 | `config`、`config_transfer` | schema 冻结基线（v1–v4 CRC、v5–v7 解码与 v8 布局）、v1–v7 迁移至 v8、配置格式与模拟擦写中断 |
| 通信 | `command`、`console`、`console_no_audio`、`audio_stream`、`isotp`、`can_protocol`、`can_transport`、`axis_observation`、`axis_stream`、`axis_request_*` | 命令解析（含 `crash`/`history`）、直接寄存器驱动的 USART1 与 DMA1 通道 4/5 收发（512 字节循环接收环覆盖与无中断轮询 TX、优先级 3 `BASEPRI` 锁、UART 错误不断开 RX DMA）及无音频裁剪、`!` / `@` 音频流帧与 CAN 协议/传输、ISO 15765-2 分片流控及 `N_Bs`/`N_Cr` 超时回绕、精简推流投影快照与优先级补读、推流帧附带外部力矩前馈的开关与回读、`dispatch`/`can`/`serial` 请求时间戳与非法编码器/电流输入回归、逐键 `set` 后机械参考的保留或失效及写入失败回滚、CAN 满 FIFO 丢帧、过期反馈取消及 Bus-Off 恢复，`info`/`ready`/`calibration`/`timing`/`crash`/`history`/`impedance` 应答、构建身份和输出容量（含 1536 B 最坏页及非有限浮点转 `null`）；当前固件拒绝 trace 命令，仅在 `stream on` 或音频流激活期间发送对应推流/反馈帧 |
| 构建身份 | `build_revision`（安装 Git 时） | 独立 Git 夹具中提交后仅增量构建，核对 info 身份更新；覆盖打包引用，不修改当前仓库 HEAD |
| Release 链接形态 | `fast_loop_artifacts`（Python 3；实际 ARM 反例需要 Clang 和 objdump） | ADC 向量与原生 CCM SRAM 入口、启动复制与 22 KiB DMA-SRAM 边界、采集到提交调用链、Flash 远跳 thunk、符号边界截断、热函数内联（含软限值和齿槽插值）、诊断身份及反汇编归档 |
| OpenOCD 入口 | `openocd_tools`（安装 PowerShell 7 时） | 模拟默认 Release/显式 ELF、Tcl 路径、非零退出码、只读命令和 SRAM/CCM 范围；不连接板卡 |
| 闭环模型 | `servo_plant` | 用控制器的 PWM 驱动电机模型，检查电流阶跃、正反定位、串联定速及限压后的速度积分恢复 |
| 工具链选择 | `toolchain_selection` | ST 优先、不可运行和不完整时 fallback、普通 Clang 拒绝、显式选择、跨次配置固定缓存及编译失败不切换 |

闭环模型包含绕组电阻、电感、反电势和转动惯量，向控制器提供模拟 ADC 和量化编码器反馈。可用相同的模型对照启用前馈前后的电流阶跃和定位响应。[闭环模型测试](../phasechord/tests/motor/servo_plant_test.cpp)、[用模型录波演练惯量与摩擦辨识](mechanics.md#用模型录波演练)

`axis_controller` 还覆盖取消齿槽校准后启动恢复全局限流，以及重新配置后首拍使用新的 R/L 增益、限流和零积分状态。主机回归检查启动行为；控制锁持续时间及首次提交余量仍需实板测量。[启动回归](../phasechord/tests/motor/axis_controller_test.cpp)

轴测试还核对故障期间失样会作废位置、保留首次故障，清障后再次触发会记录新现场。实板仍需测量 DMA 请求、片选间隔、优先级抢占、有界重读、PWM 提交和首次开桥余量，以及超时关断延迟。覆盖电流与阻抗模式，并在故障态核对采样和首故障锁存。[调度回归](../phasechord/tests/board/encoder_schedule_test.c)、[SPI 回归](../phasechord/tests/board/encoder_spi_test.c)、[快环实板对照](fast-loop-experiments.md#上板顺序)

## 工作台测试

修改试转、历史固件录波兼容、离线解析或波形显示后，从仓库根目录运行相关测试。支持精简串口推流的固件在试转时默认按 200 Hz（可在 1–500 Hz 内配置并在线切换）发送遥测。依赖快环波形的 CLI 试验检查仍按外测判据补充示波器证据。`workbench_gui_wave` 在 Qt 离屏环境打开 **波形** 页并截图。[工作台测试定义](../desktop/CMakeLists.txt)、[精简串口遥测推流](protocol.md#精简串口遥测推流)

```powershell
ctest --test-dir desktop/build/desktop -R '^(guide_spin|wave_data|wave_export|wave_plot|wave_analysis|wave_xy_plot|wave_page|native_bench|workbench_gui_wave)$' --output-on-failure --no-tests=error
```

| 改动范围 | CTest 名称 | 检查内容 |
| --- | --- | --- |
| 波形数据和界面 | `wave_data`、`wave_export`、`wave_plot`、`wave_analysis`、`wave_xy_plot`、`wave_page`、`workbench_gui_wave` | 实时帧解码、缓存回看、录波读写、时基和测量、X–Y 配对、直方计数和 FFT 频点及幅值 |
| 波形绘制 | `wave_plot`、`wave_analysis`、`wave_xy_plot`、`wave_page` | 实时窗刷新保留手动纵轴设置，按单位及自定义分组键（`trackGroup`）分轨显示，游标与样点测量，密集曲线的峰谷、断线和虚线，`QSGGeometryNode` 合批绘制与离屏 `Software` 光栅回退（`DrawDenseSolidRaster` + `DrawRasterPolyline`） |
| 自定义配色与页面入口 | `appearance`、`workbench_gui_appearance`、`workbench_gui_tone`、`workbench_gui_guide`、`wave_plot` | 外观页入口、色轮、`ThemeManager` 色阶、配色保存、音频页与设备页离屏截图入口及换色后的波形视图 |
| 窗口布局与响应式 | `workbench_layout`、`workbench_layout_performance`、`native_file_dialog`、`win_frameless_helper` | 主窗口自适应断点与页面布局切换、QML 无警告加载、交互缩放与切页刷新耗时预算，原生文件对话框封装，以及无边框窗口原生消息与最大化状态回归 |
| 外壳流程 | `workbench_shell`、`workbench_proxy_estop`、`commissioning` | 输出期间锁页与停止入口、关窗先停机、保存前处理未写入的新值并列出改动、故障提示与清除、输出未知后断电重连的只读核对、保存前核对 UID、关桥与整份 RAM |
| 音频处理与发声页面 | `audio_processor`、`tone_controller`、`tone_page`、`workbench_gui_tone` | WAV 及流式 `0xFFFFFFFF` 管道头解析、`.m4a`（Windows Media Foundation / Linux 非 Release 构建 `PHASECHORD_RELEASE=OFF` 可选 `libav` / `ffmpeg` 回退，发布版 AppImage 回退系统 `ffmpeg`）解码及损坏 `.m4a` 拒绝、单声道化与带限 sinc 重采样（含 PWM 对齐 20 kHz）、HPF/RL 预加重与有界电流环带宽低架补偿/LPF、采样峰值预视限幅、单音/双音失真、通带/阻带、曲内动态和短素材/极端采样率边界回归、IMA-ADPCM/TPDF+噪声整形 PCM8/无损 PCM16 分包、`@` 水位限流、串口 921600 baud 带宽预检与写队列背压、预检和逐通道预算共享、后台异步预处理与取消/缓存复用、流式播放起停及掉线锁未知、失联状态恢复、页面控件锁定、宽窄布局、CAN 禁用提示与离屏截图布局 |
| CLI 和台架流程 | `workbench_cli`、`native_bench`、`bench_stages`、`bench_trial_*`、`cli_regressions`、`can_isotp`、`gui_proxy` | 命令入口、模拟串口与 CAN、ISO-TP 管理通道、GUI 本机 IPC 代理（`--via-gui`）、P0 至 P6 兼容流程、单项动作、`audio-stream`（`--dry-run`、CAN 拒绝、`--sample-hz pwm`、ADPCM/PCM8/PCM16、带宽预检、串口 `!` / `@` 推流回环与 `doctor --for audio`）、停机和异常处理 |
| 调试单步接口 | `commissioning` | 单步接口的模拟结果、板卡 UID 与参数核对、校准取消及失联处理 |
| 任务目录与快照核对 | `guide_model` | 任务/场景/PCB/网络引用校验，以及全量配置快照比较 |
| 单项执行边界 | `task_execution` | 当前 UID/参数复核、float32 写后读回、准备拒绝、流式采集委托、取消与失步、限时及停机证据 |
| 录波事件覆盖 | `bench_trace_events_pwm`、`bench_trace_events_position-move` | 实际 PWM/运动覆盖、缺起始/终止观察不通过、活动输出前的空闲不是随后关断 |
| 标定与限值 | `guide_calibration`、`hardware_guide_recovery` | 逐步标定与现场确认、`calibration_*` 本步限值写回与重置、取消/失败停机后自动重读并保留 RAM 快照、恢复与新操作清除提示条、保存/重启核对、状态详情路由、CAN 控件与 `--via-gui` 拒绝 |
| 试转参数与就绪 | `guide_spin`、`hardware_guide_recovery` | 未配置零值、具体固件原因、读回保留草稿、同设备查询保留参数标记 |
| 试转停机与推流 | `guide_spin` | 停机被拒后的故障读回、急停回执与状态分流、输出未知保留，1–500 Hz 可配推流帧时间/数值与运行中在线切换、`500 Hz × 30 s` 窗口容量、故障退出关流、小写故障状态及停机时末样点可见 |
| 试转参考曲线 | `guide_spin` | 曲线计算与正弦 3×3 最小二乘滞后/幅比解调、1280×694 下 1×4 共用参数行与曲线控件零溢出、独立误差第 4 轨、`REFERENCE_VALID=0` 时外环推流参考还原、在线 `ref ff 0` 切换与前馈对照仿真；未验证实板在线带电跟踪效果 |
| 工程板图 | `hardware_guide` | PNG 板框、透明区域、XT30 处理、144 个元件与 506 个焊盘、八个工程触点、候选区域、正反面静态投影与只读详情页 |
| 配置和辨识 | `config_workflow`、`identify_mechanics` | `config_schema` 一致性、`config-v2.hex` 与 v2–v7 至 v8 迁移、配置备份、恢复、应用后读回和离线辨识 |
| 标定质量摘要 | `calibration_quality`、`bench_stages` | 已知绕组与补偿表的质量指标、各类标定失败的原因区分、跨 ±π 换相偏置与表间重复性、残缺归档拒绝，以及模拟 P5 归档可直接读取；不证明这些指标能解释实板失败 |
| 上位机参数辨识 | `parameter_identification` | 死区、`Kt` 与空载机械参数的拟合及在线流程隔离恢复；带载 J、B、正反向摩擦拟合的精确还原与加噪容差、齿槽电流与外部力矩前馈扣除、无效与跨换向窗口作废、各项失败判据 |
| 带载辨识流程 | `load_identification`、`cli_regressions` | 固件轴控制器驱动刚体负载，经 CLI 跑完整流程：J 与摩擦误差、按力矩计的 B 误差、写入后机械参考与跟随误差；随转角变化的重力由外部 `torque_ff` 抵消时的同等误差；预检拒绝，以及限幅、故障、断连、越界和取消时停机且不写参数。`load_identification` 仅在非 MSVC 平台构建；`cli_regressions` 检查命令选项与 dry-run。不证明实板精度 |
| 电机手册资料库 | `motor_profile` | 异构原文字段、缺项与重名、重启读取、独立导入导出、写入失败与多实例合并；不访问 MCU 或真实用户资料目录 |
| 档案页 | `motor_profile_page` | 默认只读与编辑切换，临时资料库中的编辑、保存和重新打开，原文参数及缺项保留、活动单元格提交、离开页面保存确认与子模态窗口保护；离屏验证嵌入页面布局 |
| 头文件增量构建 | `desktop_incremental_build` | 真实 Release Ninja 对象的头文件修改重编译、丢依赖反例、允许生成源零头依赖、失败恢复；Windows 覆盖中文/空格路径、936 与 UTF-8、无控制台进程及多编译选项 |
| 候选固件复测 | `firmware_retest` | 模拟完整参数/表恢复、部分应用和动作失败、超时/中断、关桥未知、预检拒绝只读，以及身份与结果归档保留 |

硬件引导测试核对工程数据中的元件、引脚、网络和图片投影，以及静态定位与当前测项的对应关系，不构成实板测点或探头接法的验证。接线前仍须核对实物版本和引脚方向。[引导测试实现](../desktop/tests/hardware_guide/hardware_guide_test.cpp)、[工程板图与使用边界](../desktop/README.md#查看硬件测试引导)

需要离线查看兼容阶段或单项动作时，运行 `--dry-run`；默认不打开传输，也不创建试验目录。[准备并运行阶段](hardware-validation.md#准备并运行阶段)

`guide_model` 校验共用任务目录、工程映射引用约束与完整配置快照比较，`task_execution` 在外部 Console 替身处注入取消、迟到应答、断联和读回差异，不以私有实现作为通过依据。模拟板成功、软件自动检查通过、单板模式基本运行和板型实测通过是不同结论；主机测试不能提供后两者的实测证据。

修改 `Console` 虚接口或共用头文件后，确认依赖该头的目标已重编译。MSVC 的 include 前缀探测与编译使用统一 UTF-8 入口；曾漏记依赖的目录须以 `--fresh` 重新配置并完整构建。Windows CI 另外编译实际 Release CLI 对象并检查仅修改 `cli.hpp` 后的增量构建。[Windows 构建环境](build.md#构建开发版)、[Release 增量检查](build.md#构建发布版)

跨项目日志、格式与配置 schema 工具用 `python -m unittest discover -s tools/tests -p '*_test.py'` 回归，CI 的格式任务直接执行。测试涵盖 `config_schema_test.py`（调用 `generate_config_tables.py --check` 校验生成头漂移、非法 schema 变体与 `config-v2.hex` 核对），以及使用真实 Git/clang-format 与子进程覆盖新增文件、改动行、存量/第三方排除、强制彩色 Git 输出、退出码、信号和完整日志摘要，不检查全仓存量格式。

### 复测工作台交互性能

Issue 24 各切片的输入、同条件对照及未完成验收见[性能优化与验证](performance-optimization.md)。

从仓库根目录运行下列命令。`workbench_layout_performance` 输出窗口缩放、切页和刷新耗时。`device_refresh` 通过模拟会话执行四轮查询，每轮十一条应答（含阻抗与音频就绪查询），检查隐藏的原始 JSON 写入次数、重新展开后的内容，以及收到故障应答时的即时提示和操作锁。

同一组回归还会在 1280 和 800 像素宽的窗口内刷新设备、写入试转参数，在查询期间核对按钮和波形的位置。核对故障提示时，先锁存板级故障，再分别发送缺字段、未确认和完整的健康应答，并验证更换板卡 UID 会清空旧状态。Linux 的 `workbench_proxy_estop` 使用伪终端覆盖真实串口会话交接、读取失败和急停写出。[工作台布局测试](../desktop/tests/shell/workbench_layout_test.cpp)、[设备读回与恢复测试](../desktop/tests/hardware_guide/hardware_guide_recovery_test.cpp)

```powershell
ctest --test-dir desktop/build/desktop -V -R '^(workbench_layout_performance|device_refresh)$' --no-tests=error
```

比较两个版本时固定 Qt 版本、构建模式、窗口尺寸和绘制后端。冷启动单独开进程，记录默认设备页首次绘制、首屏稳定后的进程工作集，以及首次打开试转页、PCB 正面和背面的等待。板图在构建时由 PNG 无损打包，首次显示某一面时才还原其像素。分别记录首开、首次翻面和缓存后翻面的绘制完成时间。`hardware_guide` 将两面像素逐字节与原 PNG 对照，并核对测点叠加位置。[板图打包](../desktop/tools/pack_pcb_image.cpp)、[板图回归](../desktop/tests/hardware_guide/hardware_guide_test.cpp)

| 负载 | 计量方式和数据核对 |
| --- | --- |
| 实时试转 | 预填 30 秒、200 Hz 的遥测，继续推流并以 40 Hz 拖动电压滑条。分别记录鼠标事件入队到目标更新、到滑条下一次绘制的中位数和 95 分位，核对样本数、停机末帧和拖动期间的急停。 |
| 大录波 | 用同一份 20 万行、8 个信号的 CSV 在新进程中导入，记录耗时和峰值工作集。基线和候选每隔 50 点插入缺测值，单独测量时域曲线的建立耗时，检查断线、孤立点和图例。 |
| 档案与外观 | 分别用 40 行和 250 行档案执行 60 次单元格提交及连续缩放，宽度停止变化后核对换行。外观预览分别输入不同颜色和同一 RGB 的大小写写法，核对最终预览、校验提示及已保存的设置。 |

自动回归覆盖样本、状态和控件行为。比较鼠标响应时，Qt 绘制事件、屏幕实际呈现和电机响应各有独立的计时终点。[布局](../desktop/tests/shell/workbench_layout_test.cpp)、[试转](../desktop/tests/hardware_guide/guide_spin_test.cpp)、[设备读回](../desktop/tests/hardware_guide/hardware_guide_recovery_test.cpp)、[录波解析](../desktop/tests/wave/wave_data_test.cpp)、[时域绘图](../desktop/tests/wave/wave_plot_test.cpp)

#### 百万点实时帧预算

在配置好的 Windows Desktop Release 构建目录中编译性能工具（可复用 `Desktop Release` 静态目录 `build/release` 或 CI 使用的动态 Release 检查目录 `build/release-check`）。从仓库根目录运行以下命令，程序在 `-platform offscreen` 下于 `QGuiApplication` 构造前切换至 `QSGRendererInterface::Software` 光栅后端（窗口实机运行使用 Qt RHI `D3D11`/`OpenGL` `QSGGeometryNode` 三角网格合批）。第一组使用 1100 × 720 窗口，显示一个锯齿信号和两个恒定信号。第二组使用 1920 × 1080 窗口，三个通道逐点满幅翻转。[测量程序](../desktop/tools/measure_live_frame.cpp)

```powershell
cmake --build desktop/build/release --target measure_live_frame
./desktop/build/release/measure_live_frame.exe -platform offscreen
./desktop/build/release/measure_live_frame.exe --switching -platform offscreen
```

两组均先填满 5 秒时窗，每通道 100 万点，随后连续测量 120 帧，每帧追加 6,666 个样本。工具停止后台自动定时器，同步调用 `WaveViewModel::flushLiveRefresh()` 并等待 `QQuickWindow::afterRendering`/`frameSwapped`，核对滚动时窗已前进、场景图已完成绘制且原始 100 万样本仍完整可读，分别输出收样、刷新与绘制、收样至绘制完成的耗时。首次满窗绘制单列。首次满窗或后续任一帧的刷新与绘制超过 33 ms 时退出码为 2。使用同一机器对比中位数、95 分位和最大值。

### 用模型录波检查波形图

1. 在 **波形** 页点击 **打开… → 电机模型演示**，选择 **正向 Iq 阶跃**。基线应显示实线，候选应显示虚线。
2. 在 **分析** 中选 **频谱**，将 **FFT 点数** 设为 32。保持整段时间窗，应看到频率轴及幅值曲线。切换到 **直方图**，调整 **分箱数**，检查计数分布是否随设置变化。
3. 在 **横轴** 中选 **Id 电流**，保留 **Iq 电流** 作为可见通道。双击同一 X–Y 分图中的两个样点，检查 ΔX 和 ΔY，随后切回 **时间**，检查原时轴上的两轮波形。

试转曲线保留显示窗口内收到的样点，并将轨内读数与曲线合并重绘。`guide_spin` 检查节流刷新后的末样点及推流状态，`wave_plot` 检查实时窗更新、游标和测量。改写 `desktop/qml/` 后可单独运行 `cmake --build desktop/build/desktop --target workbench_qml_qmllint` 确认 QML 静态检查零警告。[试转回归](../desktop/tests/hardware_guide/guide_spin_test.cpp)、[波形回归](../desktop/tests/wave/wave_plot_test.cpp)、[绘图工具](../desktop/src/wave/gpu_plot_utils.cpp)

## Linux SDK 测试

修改 `sdk/`、固件的 CAN 协议、ISO-TP、命令应答或轴状态机后，在 Linux 上运行 SDK 测试。

```sh
cmake -S sdk -B build/sdk -G Ninja
cmake --build build/sdk
ctest --test-dir build/sdk --output-on-failure --no-tests=error
```

| CTest 名称 | 检查内容 |
| --- | --- |
| `sdk_wire` | 实时帧布局与单位换算、反馈解码、枚举与固件定义一致、多轴分派与过滤器、发送队列满、接口断开与 Bus-Off |
| `sdk_realtime` | 实时调用不分配内存、不加锁，每次只做约定次数的系统调用 |
| `sdk_board_*` | 与假板进程对接：连接、参数读写、三种闭环模式、启动被拒、命令超时、急停、板子失联与复位、丢帧与重复帧、停机超时、析构停机 |

假板原样编译固件的命令解析、轴状态机、CAN 传输和控制代码，外设和电机由模型代替，以墙钟推进。测试不经过内核 CAN 驱动，不能证明总线时序、控制器配置或实际电机的行为。[假板](../sdk/tests/fake_board.cpp)

`build/sdk/tests/benchmark` 输出库自身的调用耗时，不设通过门槛，也不注册为测试。

## 维护录波演示

[基线](../desktop/assets/wave/wave-demo.csv)和[候选](../desktop/assets/wave/wave-demo-candidate.csv)各含四次 64 点采集，共用 20 kHz 的模型控制频率和 170 MHz 的计时时基。锁轴的 ±0.25 A 电流阶跃每 0.1 ms 采样一次。轴可自由转动时的 ±0.12 圈定位每 12.5 ms 采样一次。候选在电流阶跃中开启电阻前馈，在定位中开启惯量前馈。

1. 配置[固件主机测试](build.md#运行固件主机测试)。
2. 从仓库根目录运行以下 PowerShell 命令。生成器会覆盖两份演示 CSV。

   ```powershell
   cmake --build phasechord/build/host-tests --target servo_plant_test
   ./phasechord/build/host-tests/servo_plant_test.exe --wave-demo desktop/assets/wave/wave-demo.csv desktop/assets/wave/wave-demo-candidate.csv
   ```

3. 重新构建工作台以嵌入新的 CSV。打开 **波形** 页，点击 **打开… → 电机模型演示**，检查正反向电流阶跃和定位录波。[构建工作台](build.md#构建开发版)

## 实板检查

改动涉及外设、采样时序、调试路径或保护时，用仪表检查实际电平、门极波形、采样窗口和关断延迟。闭环及补偿改动还需测量实际轴运动与电流。修改参数持久化时，按受控断电步骤验证 Flash 和启动状态。[实板操作与验收](hardware-validation.md)
