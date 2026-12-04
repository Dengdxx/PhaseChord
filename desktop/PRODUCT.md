# PhaseChord 电机调试工作台

<!-- impeccable:product-schema 1 -->

## 平台与使用场景

PhaseChord 是使用 C++、Qt Widgets 和 Qwt 的桌面工作台。台架调试人员通过 USB 串口或 500 kbit/s 经典 CAN（实时控制帧与 ISO-TP 管理通道）检查和调试 STM32G431 单轴驱动板，也可以用模拟设备和模型录波离线练习。

## 核心任务

日常调试从连接设备直接开始。新功能不得要求用户先建会话、选择记录目录或导入批准 JSON。标定、试转和保存只确认与本次操作有关的条件，设备身份和参数由工作台读回。

- **设备调试** 统一提供设备状态详情、**标定校准**（默认页签，含 **标定参数…** 弹窗、四项标定及保存/重启核对）、**电机试转**（开环/电流/外环目标控制、停机态 RAM 调参、急停及 `WavePlot` 三轨同步示波）和 **故障排查**（症状分组检索与只读工程板图定位）。设备状态详情可按动作就绪或阻塞原因直接跳转至对应功能区或工程板图。[标定校准](src/hardware_guide/guide_calibration_panel.cpp)、[电机试转面板](src/hardware_guide/guide_spin_panel.cpp)、[故障排查面板](src/hardware_guide/guide_library_panel.cpp)、[任务目录](assets/hardware_guide/tasks.json)
- **波形分析** 用于回放和对照模型、历史录波，并兼容旧固件的串口实时样点与上位机缓存。当前固件已移除快环串口录波，电流波形使用外部示波器测量。基线和候选按动作对齐。可以测量样点与游标间的差值，也可以用 X–Y 图、条形图、直方图和频谱分析所选时间窗。
- **电机档案** 保存厂家手册中的固有资料。每款电机独立增删原文字段，接受缺项、同名不同条件、文本范围和空单位；保留原始精度与单位，不补齐或推导控制参数。档案库保存在电脑上，通过独立窗口查看、编辑和 JSON 导入导出；选择档案不修改 MCU、装配标定或运行参数。[格式与边界](../docs/motor-profile-format.md)

## 操作边界

![状态详情只查询；任务页逐项确认后复用 CLI 执行器，允许白名单 RAM 与独立保存；波形页只控制旧固件录波起停，完整配置和其他参数走 CLI](../docs/artifacts/data-workbench-boundaries.drawio.svg)

[查看原图（SVG，可放大）](../docs/artifacts/data-workbench-boundaries.drawio.svg)

**状态详情** 查询板卡身份、采样、保护和七种动作的就绪原因，可读取当前 RAM 或导出备份。**故障排查** 与工程板图详情仅提供只读排查引导与触点定位，不提交审批表单；所有受控写 RAM、标定、试转和保存到 Flash 均直接面向设备状态确认执行。**波形分析** 可控制旧固件串口录波的起停。[测点配置](assets/hardware_guide/guide.json)、[板图与引导页](src/hardware_guide/hardware_guide_page.cpp)

GUI RAM 可在关桥空闲态编辑标定参数（`calibration_*` 6 项）、台架、电流环及外环调参字段，逐键 `set` 后立即 `get` 比对读回。配置保存另行确认执行。`pwm_hz`、`stop_ramp_a_s`、`command_timeout_ms` 等保护类参数及完整配置的备份/差异/恢复/换机走 CLI `config`；各类单向/对照 CLI 试验走 `run` / `trial`。

RAM 批量写入失败不回滚：已完成读回的键同步到界面，尚未确认的写入须重新读取 RAM 核对。试转启动预检期间停止或关闭窗口会取消后续启动；闭环正常停止的等待期依据设备限流和 `stop_ramp_a_s` 计算，期间仍可急停，停机触发的固件故障继续锁存显示。

`save` 是独立确认的操作，保存整份 RAM，不仅是白名单键；要求关桥，保留完整快照，人工重启后可直接在 **标定校准** 点 **重启读回核对** 比对全量标量与两张 256 点表。取消已确认关桥与输出未知分开；未知时独立断电，新连接只读核对并人工恢复，禁止自动清除、重发、续跑或保存。

诊断会话、调试任务与「电机试转」轮流独占当前选择的真实串口或 CAN 通道（`P6`、`can-load`、`can-watchdog` 在 CAN 连接模式下共用底层复用的实时与管理通道）；试转期间宿主自动交接端口并在停机收尾后重连刷新，运行期内锁定其余引导操作与连接切换。使用 CLI 或其他收发程序前，先在 GUI 断开连接。[页面与链路调度](src/main.cpp)、[实时会话](src/device/serial_session.cpp)、[CAN 传输层](src/device/can_transport.cpp)、[任务引导页](src/hardware_guide/hardware_guide_page.cpp)、[试转控制会话](src/hardware_guide/guide_spin_session.cpp)、[共用执行器](src/hardware_guide/task_execution.cpp)、[CLI 配置应用](src/cli/config.cpp)

操作步骤见[工作台说明](README.md)。
