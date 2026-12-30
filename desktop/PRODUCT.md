# PhaseChord 电机调试工作台

<!-- impeccable:product-schema 1 -->

## 平台与使用场景

PhaseChord 是使用 C++ 和 Qt 6.12 Qt Quick（QML + Qt RHI 场景图）的桌面工作台。台架调试人员通过 USB 串口或 CAN FD（1 Mbit/s 仲裁 / 5 Mbit/s 数据，实时控制帧与 64B ISO-TP 管理通道）检查和调试 STM32G431 单轴驱动板，也可以用模拟设备和模型录波离线练习。

## 核心任务

日常调试从连接设备直接开始。新功能不得要求用户先建会话、选择记录目录或导入批准 JSON。标定、试转和保存只确认与本次操作有关的条件，设备身份和参数由工作台读回。

- **设备**（默认页面）负责连接板卡，并给出当前该做的 **下一步**、四个阶段的进度和固件返回的七项就绪结果，每项都能直接跳到处理它的页面。**状态详情** 弹窗提供原始应答、RAM 读回与备份。[设备页](qml/pages/DevicePage.qml)、[状态详情](qml/pages/DeviceStatusDialog.qml)
- **标定** 按工装顺序排好 7 步标定以及保存、重启核对两步收尾，每步只处理现场确认、本步限值、执行和结果。[标定页](qml/pages/GuideCalibrationView.qml)、[任务目录](assets/hardware_guide/tasks.json)
- **试转** 提供开环、电流内环、串联/单环外环与 1 kHz 参考曲线、单轴阻抗控制、停机态 RAM 调参及 `PcWavePlot` 多轨实时示波。[试转页](qml/pages/GuideSpinView.qml)
- **排查** 按症状检索检查步骤，并用只读工程板图定位测点。[排查页](qml/pages/GuideLibraryView.qml)
- **音频** 与设备共用串口、CAN ISO-TP 或模拟连接，展示允许频段、可用相压（25%）与过流纹波预算（50%），支持 4 通道即时单音、和弦与内置提示音测试，试转期间自动让出通道。当前在电流或位置闭环可叠加发声，纯阻抗模式按固件约束拒绝。[音频页](qml/pages/TonePage.qml)、[音频视图模型](src/tone/tone_view_model.cpp)、[音频控制器](src/tone/tone_controller.hpp)
- **波形** 用于回放和对照模型、历史录波，并兼容旧固件（`fw < 5`）的串口实时样点与上位机缓存。当前固件已移除快环串口录波，电流波形使用外部示波器测量。基线和候选按动作对齐，可测量样点与游标差值，并用 X–Y 图、条形图、直方图和频谱分析选定时窗。[波形页](qml/pages/WavePage.qml)、[波形视图模型](src/wave/wave_view_model.cpp)
- **档案** 保存厂家手册的固有资料，默认只读，编辑须显式进入。每款电机可独立增删原文字段，保留原始精度与单位，不补齐或推导控制参数；支持 JSON 导入导出。选择或修改档案不会改写 MCU 或运行参数。[档案页](qml/pages/MotorProfilePage.qml)、[档案视图模型](src/motor_profile/motor_profile_view_model.cpp)、[格式与边界](../docs/motor-profile-format.md)

## 操作边界

![状态详情只查询，标定与试转经确认写 31 键 RAM（执行器白名单 33 键）与独立保存，音频受预算限制，波形与档案本地处理，完整配置走 CLI](../docs/artifacts/data-workbench-boundaries.drawio.svg)

[查看原图（SVG，可放大）](../docs/artifacts/data-workbench-boundaries.drawio.svg)

**状态详情** 查询板卡身份、采样、保护和七项核心动作的就绪原因（连接刷新时一并核对 `impedance` 与 `tone` 就绪状态），可读取当前 RAM 或导出备份。**排查** 与工程板图详情仅提供只读排查引导与触点定位，不提交审批表单；所有受控写 RAM、标定、试转、音频测试和保存到 Flash 均直接面向设备状态执行。**波形** 保留对旧固件（`fw < 5`）串口录波起停的兼容。[测点配置](assets/hardware_guide/guide.json)、[测项详情页](qml/pages/GuideDetailView.qml)、[设备引导视图模型](src/hardware_guide/hardware_guide_view_model.cpp)

GUI 表单当前在关桥空闲态暴露 31 个键的编辑（`calibration_*` 6 项与试转 25 项，另有 `min_duty`、`stop_ramp_a_s`、`command_timeout_ms` 3 项只读保护键随读回展示）；共用执行器白名单 `guiWritableParamKeys` 共允许 39 个键（另含 `position_filter_hz`、`trajectory_decel_turns_s2`、`pll_filter_hz`，以及惯量、摩擦和粘滞前馈的 5 项参数），逐键 `set` 后立即 `get` 比对读回。配置保存另行确认执行。`pwm_hz`、`stop_ramp_a_s`、`command_timeout_ms` 等保护参数写入及完整配置的备份/差异/恢复/换机走 CLI `config`；各类单向/对照 CLI 试验走 `run` / `trial`。

RAM 批量写入失败不回滚：已完成读回的键同步到界面，尚未确认的写入须重新读取 RAM 核对。试转启动预检期间停止或关闭窗口会取消后续启动；闭环正常停止的等待期依据设备限流和 `stop_ramp_a_s` 计算，期间仍可急停，停机触发的固件故障继续锁存显示。

`save` 是独立确认的操作，保存整份 RAM，不仅是白名单键；要求关桥，保留完整快照，人工重启后在 **标定** 的 **重启读回核对** 比对全量标量与两张 256 点表。顶栏、设备页和标定页的保存入口走同一条路径：先处理界面上还没写入 RAM 的新值，再列出与上次保存相比的改动，确认后才写 Flash。“上次保存”指这台电脑记录的保存快照。取消已确认关桥与输出未知分开；未知时独立断电，新连接只读核对并人工恢复，禁止自动清除、重发、续跑或保存。

诊断会话、调试任务与试转轮流独占当前选择的真实串口或 CAN 通道（`P6`、`can-load`、`can-watchdog` 在 CAN 连接模式下共用底层复用的实时与管理通道）；试转期间宿主自动交接端口并在停机收尾后重连刷新，输出期间锁定其他页面与连接切换，急停始终可用。关闭窗口时若仍在输出，先停机并确认关桥再关闭；有改动只在 RAM 里时先询问是否保存。使用 CLI 或其他收发程序前，先在 GUI 断开连接。[页面与链路调度](src/shell/workbench_app.cpp)、[实时会话](src/device/serial_session.cpp)、[CAN 传输层](src/device/can_transport.cpp)、[标定、试转与排查页](qml/pages/HardwareGuidePage.qml)、[外壳流程](src/shell/workbench_app_shell.cpp)、[试转控制会话](src/hardware_guide/guide_spin_session.cpp)、[试转视图模型](src/hardware_guide/guide_spin_view_model.cpp)、[共用执行器](src/hardware_guide/task_execution.cpp)、[CLI 配置应用](src/cli/config.cpp)

操作步骤见[工作台说明](README.md)。
