# 固件操作与上板入口

固件默认进入 IDLE：TIM1 计数、ADC 与编码器观察运行，MOE=0，六路输出由定时器驱动 low idle。上电不会执行对齐、开环或闭环。实机逐阶段步骤和记录模板在 [P0–P6 套件](hardware-tests/README.md)。本次完成软件构建与模型验证，未连接、烧录或运行真机。

## 运行链与时间

TIM1 CH4 PWM1 的 OC4REF 上升沿触发双 ADC 注入采样，同时通过 TRGO→ITR0/TRC 捕获到 TIM2 CC1，时间戳不使用 ISR 入口时间。逻辑 A/B 同步，C 为单独调度的 1 kHz regular 诊断，不把异时三相和用于保护。SPI1 使用独立的 0x83/0x84 两帧 16-bit 事务，保留偶校验、缺磁和超时状态。

采样完整后依次运行估计、双时刻 CORDIC、控制和三相 CCR 预装载提交。TIM2 CC2 截止点独立按绝对周期递推，ADC/SPI 回调或整个触发流缺失时仍能关桥。启动先提交中性比较值，在确认谷底生效后使能 MOE；故障不会通过下一次 UEV 自动使能。

默认 20 kHz，可选 30/40 kHz。实际周期由整数 ARR 决定，`status.pwm_hz/pwm_dt` 和控制器使用同一周期。外环平均 1 kHz，传入实际执行间隔。30/40 kHz 的完整执行余量由 P6 测量确定。

TIM2/break/启动更新优先级为 0，控制为 1。前台状态拷贝使用 BASEPRI 和字访问，允许截止检查抢占；修改 MOE、截止状态和三相 CCR 使用短 PRIMASK 区。`max_isr_cycles` 包含采集处理、估计、控制和提交，但不包括进入板层函数前的异常入栈，不能代替示波器测得的完整延迟。

ADC 使用 PLLP 42.5 MHz、异步分频 1，落实 [ES0431 Rev 10 §2.5.11](https://www.st.com/resource/en/errata_sheet/es0431-stm32g431xx441xx-device-errata-stmicroelectronics.pdf) 的并行转换配置；校准后的首轮注入丢弃，C 转换在注入结束后安排。时序路由见 [RM0440](https://www.st.com/resource/en/reference_manual/rm0440-stm32g4-series-advanced-armbased-32bit-mcus-stmicroelectronics.pdf) Table 291，SPI 语义见 [MT6816 Rev 2.1](https://www.magntek.com.cn/upload/pdf/202312/MT6816_Rev.2.1_%E4%B8%AD%E6%96%87%E7%89%88.pdf) §8.6。

## 命令

USART1 经 CH343P，115200、8N1。发送 ASCII 行，CR/LF 结束；返回单行 JSON，`ok:false` 表示命令、状态、数据或参数不满足要求。解析、格式化及 Flash 操作在前台执行。

| 命令 | 行为 |
| --- | --- |
| `help` / `info` / `status` | 查看接口、芯片/时钟、状态和故障现场 |
| `ready current/position/r/l/commutation/encoder/cogging` | 在动作名中选一个，例如 `ready r`。查询该动作是否可启动，并返回当前的首个阻塞原因。查询时不会使能 PWM。 |
| `zero` | IDLE 且实际零电流时启动 128 点逐相零偏，C 相采完约需 128 ms |
| `gain a 数值` | 设置 A 相有符号 A/count；B/C 同理 |
| `get 名称` / `set 名称 数值` | 读取参数、IDLE 下更新并应用参数，名称见[配置说明](config-format.md) |
| `save` / `load` / `defaults` | IDLE 保存、加载或恢复默认；无有效页时 load 返回失败并采用默认值 |
| `start current` / `iq 安培` | 进入零 Iq 电流模式，然后更新目标 |
| `start position` | 以当前多圈位置建立保持目标，前馈速度归零 |
| `move 圈数` | 相对本次实际位置移动，单位为电机机械圈 |
| `velocity 圈每秒` | 沿给定速度推进位置目标，使用同一位置/速度误差控制器 |
| `reference 圈数` / `motion` | 在 IDLE、关桥且编码器有效时把**当前位置**赋为已知机械坐标；查询参考有效性、机械坐标、规划速度/加速度及跟随误差。 |
| `torque_ff 牛米` | 位置模式外部力矩前馈，受配置力矩和最终 Iq 限值约束；输入零取消。 |
| `ping` | 刷新闭环远程命令时限；默认超时 500 ms |
| `stop` | 闭环 Iq 按 stop_ramp_a_s 降零后关桥；重复 stop 不截断斜坡。PWM 测试或校准直接取消关桥 |
| `estop` / `clear` | 急停锁存；原因消失后清故障回 IDLE，不重新启动 |
| `pwm A占空比 B占空比 C占空比 毫秒` | 最长 10000 ms 直接 PWM 测试，然后自动关桥 |
| `cal r/l/commutation/encoder/cogging` | 执行对应有超时的校准；关桥后应用 RAM 结果，显式 save 才持久化 |
| `cal status` | 查看最近一次 R 标定低/高档完整窗口的有符号 Iα、Iβ 和平均施加 Vα，valid 表示该档完成过采样。可在标定结束或失败后读取。 |
| `inject adc/spi/overrun/break` | 输出运行时注入一次缺采样、缺编码器、计算超期或软件 break |
| `trace arm 分频数` | 等下一次成功 iq/move/velocity/stop/estop/pwm/cal 命令，再捕获 64 个快环样本 |
| `trace start 分频数` / `trace get 索引` | 立即采集；完成后读 0–63 号记录 |
| `table encoder/cogging 索引` | 读取 0–255 号量化表项及尺度 |

UART 和 CAN 的闭环启动都启用远程超时。查询 status 不刷新时限，测试工具会周期性 ping。校准具有独立总时限，PWM 测试具有指定时长。参数修改、Flash 擦写和校准结果应用只在输出关闭时执行；配置变更会重建估计起点。校准结果尚未应用时拒绝新的启动请求。

## 可选运动功能

限速轨迹启用后，`move` 仍以本次命令到达时的实测位置为起点计算目的地，途中更新指令时从当前规划状态继续加减速；`velocity` 经斜坡改变目标速度。速度单位为电机机械圈/s。持续跟随误差检查只用于位置模式，比较实际与当前规划的参考位置和速度。故障码 10 表示跟随误差，需查看 `motion` 和 `status` 后清除。电流模式可单独使用 Iq 斜坡。所有模式中的急停仍立即关输出。

启用软行程前，操作者须在独立确认的机械位置记录 `reference`，再显式启动。控制器限制参考目标和越界后的向外 Iq，保留向内返回力矩。保存 Flash 暂停采集、重新配置、上电或编码器连续性丢失时，需要重新建立参考。软行程启用期间拒绝直接 PWM 测试与需通电的自动标定。软速度上限在接近硬超速值时逐步减小同方向可用电流。惯性、外载或已有的相电流仍可使机构越过设定位置；可用行程和停止距离需要测量。

轨迹和故障判据参考了 [ODrive 的限速/限加减速定位](https://github.com/odriverobotics/ODrive/blob/3a2e4dd1bfbda9e4c534d5c7d8428a99c361e783/Firmware/MotorControl/trapTraj.cpp#L18-L88)与 [moteus 的跟随误差处理](https://github.com/mjbots/moteus/blob/c412a14f861bdb496618f00f515f25caa35e19ef/fw/bldc_servo_control.h#L1343-L1357)，本板的持续时间和参考坐标由轴状态机管理。

各项前馈独立配置。电流 PI 按总电压限幅回算，惯量/摩擦/外部力矩前馈共用位置外环的力矩上限，齿槽补偿在最终电流限幅之前加入。配置键、单位和默认值见[配置格式](config-format.md)，模型及电机参数口径见[伺服数值说明](servo-source.md)。

## 数据与保护边界

- `position_whole + position_turn` 是上电后的机械多圈坐标，速度为 turns/s；失效或重新配置后起点重建，`continuity_losses` 记录连续性丢失。
- 电流/电压为 A/V，力矩为 N·m。极对数、R/L、方向、换相偏置、Kt 和电流上限由校准/实测配置，没有继承其他电机默认值。标称电流刻度 `3.3/(4096×0.005×20)` A/count 需逐相验证。
- `bus_voltage_v` 是实测供电的配置值，目前没有已确认的实时母线/温度前端，不能据此声称有实时过压、回馈或温升保护。
- A/B 的 COMP1/COMP3 使用 DAC3_CH1/DAC1_CH1 设置**模拟电压向上越限**阈值并路由到 TIM1 break。若电流增益为负，它保护负物理电流一侧。它不是三相双向全覆盖；软件另检查 A/B 和重建 C 的绝对电流。UART 状态中的 `raw_valid` 和 `current_valid` 分别表示原始转换有效和标定换算有效；`adc_range` 以 ADC 码给出配置的线性窗。
- 无效 ADC/编码器、超期提交、过流、超速、远程超时及控制错误锁存首个现场并清 MOE。`voltage_limited/current_limited` 限幅诊断本身不等同故障。
- `angle_delay_us` 从第一帧 CS 起点向前补偿实际编码器延迟，需用 P1/P3 测量确定。固定采样点和死区需通过六路波形及模拟建立时间验证。
- trace 占空比是该拍计算的待提交命令，电流是该拍已采样值；分析时保留采样到谷底更新的时间关系。抓取不持续占用串口，完成后才能读取。轨迹字段 `velocity_ref`、`acceleration_ref` 和 `position_error` 分别表示规划机械速度、加速度及实测减参考的位置误差。

## 模块

`phasechord/board/g431_io.c` 唯一写 PWM；`phasechord/app/axis_controller.cpp` 统一运行状态；`phasechord/control/servo.cpp` 提供 PI/外环与调制；`phasechord/control/calibration.cpp` 提供分步校准；`phasechord/app/config.cpp` 处理可在主机故障注入的两页记录；`phasechord/communication/` 仅提交命令。

来源与数值语义见 [位置估计](position-estimator-source.md)、[伺服](servo-source.md)、[校准](calibration.md)。固件和测试套件不依赖本地 reference、tmp。
