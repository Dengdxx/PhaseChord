# PhaseChord 电机调试工作台

<!-- impeccable:product-schema 1 -->

## 平台与使用场景

PhaseChord 是使用 C++、Qt Widgets 和 Qwt 的桌面工作台。台架调试人员通过 USB 串口或 500 kbit/s 经典 CAN（实时控制帧与 ISO-TP 管理通道）检查和调试 STM32G431 单轴驱动板，也可以用模拟设备和模型录波离线练习。

## 核心任务

日常调试从连接设备直接开始。新功能不得要求用户先建会话、选择记录目录或导入批准 JSON。标定、试转和保存只确认与本次操作有关的条件，设备身份和参数由工作台读回。

- **设备调试** 提供设备状态、当前任务、电机试转、故障排查、板型验收、装配与算法及本次记录。当前任务按目标组织双向小电流或位置保持与小位移验证；电机试转支持开环旋转电压矢量、电流内环和位置/定速外环试转、独立断电确认、急停及 `WavePlot` 电流/转速/位置三轨同步示波。设备状态显示固件就绪应答，任务库和阻塞提示都进入同一测项。记录与重测按会话追加。[当前任务](src/hardware_guide/guide_daily_panel.cpp)、[电机试转面板](src/hardware_guide/guide_spin_panel.cpp)、[任务目录](assets/hardware_guide/tasks.json)
- **波形分析** 用于回放和对照模型、历史录波，并兼容旧固件的串口实时样点与上位机缓存。当前固件已移除快环串口录波，电流波形使用外部示波器测量。基线和候选按动作对齐。可以测量样点与游标间的差值，也可以用 X–Y 图、条形图、直方图和频谱分析所选时间窗。
- **电机档案** 保存厂家手册中的固有资料。每款电机独立增删原文字段，接受缺项、同名不同条件、文本范围和空单位；保留原始精度与单位，不补齐或推导控制参数。档案库保存在电脑上，通过独立窗口查看、编辑和 JSON 导入导出；选择档案不修改 MCU、装配标定或运行参数。[格式与边界](../docs/motor-profile-format.md)

## 操作边界

![状态详情只查询；任务页逐项确认后复用 CLI 执行器，允许白名单 RAM 与独立保存；波形页只控制旧固件录波起停，完整配置和其他参数走 CLI](../docs/artifacts/data-workbench-boundaries.drawio.svg)

[查看原图（SVG，可放大）](../docs/artifacts/data-workbench-boundaries.drawio.svg)

**状态详情** 查询板卡身份、采样、保护和七种动作的就绪原因，可读取当前 RAM 或导出备份。实板受控任务还需本次人工准备、适用的批准与依赖证据，以及当前身份、参数和关桥读回。确认后，GUI 通过共用执行器发起单项请求。人工供电、危险接线和 Flash 掉电试验由操作者执行并记录。工程板图尚未实物核对，只有可靠工程触点才显示精确位置。模拟记录单独标记。**波形分析** 可控制旧固件串口录波的起停。[测点配置](assets/hardware_guide/guide.json)、[会话与证据](src/hardware_guide/guide_session.cpp)

GUI RAM 编辑白名单扩展至 26 个调参键：台架/校准 10 键（母线电压、运行限流、过流跳闸、极对数及 6 个校准/采样键）、电流环 7 键（电流带宽、`iq_slew_a_s`、死区补偿与过渡及 R/L/反电势前馈使能）与位置外环 9 键（`position_kp/ki/kd`、轨迹速度与加速度、积分限幅、力矩/速度上限与 `Kt`）；向后兼容原有 14 键历史快照完整性核对。**电机试转** 不在运行或停机阶段调整 RAM 参数，所有参数修改仅限停机空闲且关桥态执行，逐键 `set` 后立即 `get` 比对读回，不自动 `save`。`pwm_hz`、`stop_ramp_a_s`、`command_timeout_ms`、PLL/延迟及完整配置应用/恢复仍走 CLI。`rate-step` 和 `compensation` 等仅 CLI 动作在 GUI 中只显示条件与记录，执行控件禁用；即使已完成准备，也在创建 attempt 前拒绝，不因零命令的拒绝而锁为输出未知。

RAM 批量写入失败不回滚：已完成读回的键同步到界面，尚未确认的写入须重新读取 RAM 核对。试转启动预检期间停止或关闭窗口会取消后续启动；闭环正常停止的等待期依据设备限流和 `stop_ramp_a_s` 计算，期间仍可急停，停机触发的固件故障继续锁存显示。

`save` 是独立确认的任务，保存整份 RAM，不仅是白名单键；要求关桥，保留完整快照，人工重启后另行全量读回。收到 save 成功不等于已跨重启验证。取消已确认关桥与输出未知分开；未知时独立断电，新连接只读核对并人工选择继续，禁止自动清除、重发、续跑或保存。[会话与证据契约](../docs/test-task-format.md)

诊断会话、调试任务与「电机试转」轮流独占当前选择的真实串口或 CAN 通道（`P6`、`can-load`、`can-watchdog` 在 CAN 连接模式下共用底层复用的实时与管理通道）；试转期间宿主自动交接端口并在停机收尾后重连刷新，运行期内锁定其余引导操作与连接切换。使用 CLI 或其他收发程序前，先在 GUI 断开连接。[页面与链路调度](src/main.cpp)、[实时会话](src/device/serial_session.cpp)、[CAN 传输层](src/device/can_transport.cpp)、[任务引导页](src/hardware_guide/hardware_guide_page.cpp)、[试转控制会话](src/hardware_guide/guide_spin_session.cpp)、[共用执行器](src/hardware_guide/task_execution.cpp)、[CLI 配置应用](src/cli/config.cpp)

操作步骤见[工作台说明](README.md)。
