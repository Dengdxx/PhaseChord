/* 硬件引导原型的离线目录与工作区。任务和测项 ID 对应 assets/hardware_guide/tasks.json。 */
(() => {
  'use strict';

  const setups = {
    "unpowered": "断开所有电源，核对板卡修订、短路、连线及地参考。",
    "phases-open": "限压限流供电，三相线断开；电机/编码器装在板上时仍登记装配身份。",
    "free": "限压限流供电，接好三相线，轴可自由转动并有防护。",
    "known-current": "PWM 关闭，外部已知电流基准注入；记录逻辑相与连接器相的映射。",
    "locked": "限压限流供电，接好三相线，用适合预期力矩的夹具锁轴。",
    "travel": "限压限流供电，接好三相线，留出经确认的安全行程。",
    "power-cut": "主功率断开，可控逻辑电源；保存整份 RAM 后由人工重启。",
  };

  const catalog = [
    {
      id: "board.unpowered", title: "断电检查：版本、短路、接线与地参考",
      scope: "bringup", kind: "passive", bench: "unpowered",
      requires: [],
      measurements: [
        {id: "result", description: "记录独立测量、实际采样分辨率、事件覆盖及附件；判据须有维护者批准的外部依据。"},
      ],
    },
    {
      id: "fw.flash", title: "固件准备与烧录核对（来源可选）",
      scope: "bringup", kind: "passive", bench: "unpowered",
      requires: ["board.unpowered"],
      measurements: [
        {id: "result", description: "人工记录固件提交、Debug/Release 构建及烧录校验；不强制由 SWD 供电。"},
      ],
    },
    {
      id: "power.first-dcbus", title: "首次供电：五轨、静态电流、六 Vgs 与安全结束",
      scope: "bringup", kind: "manual-hazard", bench: "phases-open",
      requires: ["board.unpowered"],
      measurements: [
        {id: "dcbus", unit: "V", scene: "power-dcbus", description: "DCBUS 对 PGND；不得用 GND 兜底。"},
        {id: "5v", unit: "V", scene: "power-5v", description: "5V 对 GND。"},
        {id: "vcc", unit: "V", scene: "logic-power", description: "VCC 对 GND，与 VCCA 分开。"},
        {id: "vcca", unit: "V", scene: "analog-reference", description: "VCCA 对 GND。"},
        {id: "vgs-supply", unit: "V", scene: "power-vgs", description: "VGS 驱动电源对 GND，不是六个晶体管 Vgs。"},
        {id: "static-current", unit: "A", description: "记录限压限流电源的静态电流。"},
        {id: "vgs-low-a", unit: "V", description: "A 相低侧 Vgs 静态人工测量：红端原理图网络/接触点不齐全，待补可靠映射；高侧浮动参考仅差分/隔离探头，禁止普通接地示波器地夹。"},
        {id: "vgs-low-b", unit: "V", description: "B 相低侧 Vgs 静态人工测量：红端原理图网络/接触点不齐全，待补可靠映射；高侧浮动参考仅差分/隔离探头，禁止普通接地示波器地夹。"},
        {id: "vgs-low-c", unit: "V", description: "C 相低侧 Vgs 静态人工测量：红端原理图网络/接触点不齐全，待补可靠映射；高侧浮动参考仅差分/隔离探头，禁止普通接地示波器地夹。"},
        {id: "vgs-high-a", unit: "V", description: "A 相高侧 Vgs 静态人工测量：红端原理图网络/接触点不齐全，待补可靠映射；高侧浮动参考仅差分/隔离探头，禁止普通接地示波器地夹。"},
        {id: "vgs-high-b", unit: "V", description: "B 相高侧 Vgs 静态人工测量：红端原理图网络/接触点不齐全，待补可靠映射；高侧浮动参考仅差分/隔离探头，禁止普通接地示波器地夹。"},
        {id: "vgs-high-c", unit: "V", description: "C 相高侧 Vgs 静态人工测量：红端原理图网络/接触点不齐全，待补可靠映射；高侧浮动参考仅差分/隔离探头，禁止普通接地示波器地夹。"},
        {id: "safe-end", description: "人工安全结束，确认断电/静态关桥并附证明；不是软件自动上电或停机。"},
      ],
    },
    {
      id: "link.identify", title: "只读身份与静态状态识别",
      scope: "bringup", kind: "passive", bench: "phases-open",
      requires: ["power.first-dcbus"],
      trial: "identify", maxDuration: 30,
      measurements: [
        {id: "result", description: "器件 UID/修订、固件构建、时钟、采样频率和错误计数；短期静态状态不代替实测时钟。"},
      ],
    },
    {
      id: "sense.static", title: "ADC 静态采样检查",
      scope: "bringup", kind: "passive", bench: "phases-open",
      requires: ["link.identify"],
      trial: "zero-noise", maxDuration: 30,
      measurements: [
        {id: "result", description: "确认三相实际电流为零，PWM 关闭；记录偏置、噪声、实际间隔/丢样。"},
      ],
    },
    {
      id: "config.bench-params", title: "台架与校准十键 RAM 写入读回",
      scope: "bringup", kind: "controlled", bench: "phases-open",
      requires: ["link.identify"],
      trial: "parameters", maxDuration: 30,
      measurements: [
        {id: "result", description: "记录独立测量、实际采样分辨率、事件覆盖及附件；判据须有维护者批准的外部依据。"},
      ],
    },
    {
      id: "sense.zero", title: "零电流校零与噪声",
      scope: "bringup", kind: "controlled", bench: "phases-open",
      requires: ["sense.static"],
      trial: "zero-noise", maxDuration: 30,
      measurements: [
        {id: "result", description: "记录独立测量、实际采样分辨率、事件覆盖及附件；判据须有维护者批准的外部依据。"},
      ],
    },
    {
      id: "encoder.handturn", title: "人工转轴：编码器连续性与行程",
      scope: "bringup", kind: "passive", bench: "free",
      requires: ["link.identify"],
      trial: "handturn", maxDuration: 20,
      measurements: [
        {id: "result", description: "人工转轴，记录有效帧、行程、圈数及编码器故障；软件不启动运动。"},
      ],
    },
    {
      id: "sense.trust", title: "采样可信性与电流基准证据",
      scope: "bringup", kind: "passive", bench: "known-current",
      requires: ["sense.zero", "encoder.handturn"],
      measurements: [
        {id: "result", description: "外部已知电流/增益/极性与三相逻辑映射，采样可信性须维护者批准。"},
      ],
    },
    {
      id: "protection.prepare", title: "保护与限流适用证据准备",
      scope: "bringup", kind: "passive", bench: "phases-open",
      requires: ["sense.trust", "config.bench-params"],
      measurements: [
        {id: "result", description: "真实过流阈值和关断证据或维护者批准的限定风险依据；软件故障注入不能证明实际比较器。"},
      ],
    },
    {
      id: "pwm.single-duty", title: "三相独立占空比：断开相线单次限时",
      scope: "bringup", kind: "controlled", bench: "phases-open",
      requires: ["protection.prepare"],
      trial: "pwm", maxDuration: 10,
      measurements: [
        {id: "result", description: "只执行本次占空比；记录相对 PGND 的独立仪表读数。平均电压不能证明互补时序或 Vgs。"},
      ],
    },
    {
      id: "fault.inject-adc", title: "软件故障注入：adc",
      scope: "bringup", kind: "controlled", bench: "phases-open",
      requires: ["pwm.single-duty"],
      trial: "fault", maxDuration: 10, parameters: {"fault": "adc"},
      measurements: [
        {id: "result", description: "记录故障锁存、真实停机边界和明确恢复；桥关不代表允许开始下一项。"},
      ],
    },
    {
      id: "fault.inject-spi", title: "软件故障注入：spi",
      scope: "bringup", kind: "controlled", bench: "phases-open",
      requires: ["pwm.single-duty"],
      trial: "fault", maxDuration: 10, parameters: {"fault": "spi"},
      measurements: [
        {id: "result", description: "记录故障锁存、真实停机边界和明确恢复；桥关不代表允许开始下一项。"},
      ],
    },
    {
      id: "fault.inject-overrun", title: "软件故障注入：overrun",
      scope: "bringup", kind: "controlled", bench: "phases-open",
      requires: ["pwm.single-duty"],
      trial: "fault", maxDuration: 10, parameters: {"fault": "overrun"},
      measurements: [
        {id: "result", description: "记录故障锁存、真实停机边界和明确恢复；桥关不代表允许开始下一项。"},
      ],
    },
    {
      id: "fault.inject-break", title: "软件故障注入：break",
      scope: "bringup", kind: "controlled", bench: "phases-open",
      requires: ["pwm.single-duty"],
      trial: "fault", maxDuration: 10, parameters: {"fault": "break"},
      measurements: [
        {id: "result", description: "记录故障锁存、真实停机边界和明确恢复；桥关不代表允许开始下一项。"},
      ],
    },
    {
      id: "cal.r", title: "电阻辨识",
      scope: "bringup", kind: "controlled", bench: "locked",
      requires: ["fault.inject-adc", "fault.inject-spi", "fault.inject-overrun", "fault.inject-break", "config.bench-params"],
      trial: "cal", maxDuration: 1800, actionKind: "r",
      measurements: [
        {id: "result", description: "保存本次校准原始结果与发布的 RAM 值；失败不回滚之前成功校准，不自动 save。"},
      ],
    },
    {
      id: "cal.l", title: "电感辨识",
      scope: "bringup", kind: "controlled", bench: "locked",
      requires: ["fault.inject-adc", "fault.inject-spi", "fault.inject-overrun", "fault.inject-break", "config.bench-params", "cal.r"],
      trial: "cal", maxDuration: 1800, actionKind: "l",
      measurements: [
        {id: "result", description: "保存本次校准原始结果与发布的 RAM 值；失败不回滚之前成功校准，不自动 save。"},
      ],
    },
    {
      id: "cal.commutation", title: "换相方向与偏置",
      scope: "bringup", kind: "controlled", bench: "free",
      requires: ["fault.inject-adc", "fault.inject-spi", "fault.inject-overrun", "fault.inject-break", "config.bench-params"],
      trial: "cal", maxDuration: 1800, actionKind: "commutation",
      measurements: [
        {id: "result", description: "保存本次校准原始结果与发布的 RAM 值；失败不回滚之前成功校准，不自动 save。"},
      ],
    },
    {
      id: "cal.encoder-basic", title: "编码器周期校准与换相建立",
      scope: "bringup", kind: "controlled", bench: "free",
      requires: ["fault.inject-adc", "fault.inject-spi", "fault.inject-overrun", "fault.inject-break", "config.bench-params"],
      trial: "cal", maxDuration: 1800, actionKind: "encoder",
      measurements: [
        {id: "result", description: "保存本次校准原始结果与发布的 RAM 值；失败不回滚之前成功校准，不自动 save。"},
      ],
    },
    {
      id: "current.step", title: "基础小电流阶跃",
      scope: "bringup", kind: "controlled", bench: "locked",
      requires: ["cal.r", "cal.l"], requiresAny: ["cal.commutation", "cal.encoder-basic"],
      trial: "iq-step", maxDuration: 30,
      measurements: [
        {id: "positive", description: "独立正向小电流：显式填写 amps > 0，记录跟踪、Id、停机和实际采样；只运行这一项。"},
        {id: "negative", description: "独立负向小电流：显式填写 amps < 0，使用同等幅值和工况；未测负向不能形成完整电流模式结论。"},
      ],
    },
    {
      id: "config.position-params", title: "位置四键准备与就绪读回",
      scope: "bringup", kind: "controlled", bench: "travel",
      requires: ["current.step"],
      trial: "parameters", maxDuration: 30,
      measurements: [
        {id: "result", description: "Kt 数据手册值标注未实测，只支持受限初次位置验证，不能作为板型 Kt 验收。"},
      ],
    },
    {
      id: "position.hold", title: "基础位置保持",
      scope: "bringup", kind: "controlled", bench: "travel",
      requires: ["config.position-params"],
      trial: "position-hold", maxDuration: 30,
      measurements: [
        {id: "result", description: "记录独立测量、实际采样分辨率、事件覆盖及附件；判据须有维护者批准的外部依据。"},
      ],
    },
    {
      id: "position.small-move", title: "基础小行程定位",
      scope: "bringup", kind: "controlled", bench: "travel",
      requires: ["position.hold"],
      trial: "position-move", maxDuration: 30,
      measurements: [
        {id: "result", description: "记录独立测量、实际采样分辨率、事件覆盖及附件；判据须有维护者批准的外部依据。"},
      ],
    },
    {
      id: "config.save", title: "独立保存整份 RAM、人工重启与全量读回",
      scope: "bringup", kind: "controlled", bench: "power-cut",
      requires: ["current.step"],
      trial: "save", maxDuration: 30,
      measurements: [
        {id: "result", description: "保存前完整快照及前值，记录保存应答；跨重启读回附件齐备才通过，不自动重启。"},
      ],
    },
    {
      id: "power.sequence", title: "上电时序与 NRST 瞬态",
      scope: "acceptance", kind: "passive", bench: "phases-open",
      requires: ["power.first-dcbus"],
      measurements: [
        {id: "result", description: "独立示波器，供电/复位事件覆盖"},
      ],
    },
    {
      id: "clock.hse", title: "HSE 与系统时钟实测",
      scope: "acceptance", kind: "passive", bench: "phases-open",
      requires: ["power.first-dcbus"],
      measurements: [
        {id: "result", description: "示波器或时钟输出；info 标称值不是实测"},
      ],
    },
    {
      id: "driver.inputs-idle", title: "上电/复位/IDLE 六 HIN/LIN 为低",
      scope: "acceptance", kind: "passive", bench: "phases-open",
      requires: ["power.first-dcbus"],
      measurements: [
        {id: "channel-1", description: "六独立测项，可靠测点映射待补"},
        {id: "channel-2", description: "六独立测项，可靠测点映射待补"},
        {id: "channel-3", description: "六独立测项，可靠测点映射待补"},
        {id: "channel-4", description: "六独立测项，可靠测点映射待补"},
        {id: "channel-5", description: "六独立测项，可靠测点映射待补"},
        {id: "channel-6", description: "六独立测项，可靠测点映射待补"},
      ],
    },
    {
      id: "sense.adc-window", title: "ADC 有效范围与共模窗口",
      scope: "acceptance", kind: "passive", bench: "known-current",
      requires: ["power.first-dcbus"],
      measurements: [
        {id: "result", description: "已知电流基准与仪器"},
      ],
    },
    {
      id: "encoder.spi-timing", title: "SPI 帧时序、丢帧与失锁恢复",
      scope: "acceptance", kind: "passive", bench: "phases-open",
      requires: ["power.first-dcbus"],
      measurements: [
        {id: "result", description: "独立逻辑分析仪"},
      ],
    },
    {
      id: "sense.gain", title: "三相采样增益及极性",
      scope: "acceptance", kind: "passive", bench: "known-current",
      requires: ["power.first-dcbus"],
      measurements: [
        {id: "channel-1", description: "A/B/C 基准与物理相映射，不伪造匿名网映射"},
        {id: "channel-2", description: "A/B/C 基准与物理相映射，不伪造匿名网映射"},
        {id: "channel-3", description: "A/B/C 基准与物理相映射，不伪造匿名网映射"},
      ],
    },
    {
      id: "pwm.complementary", title: "六路互补、死区与同谷底更新",
      scope: "acceptance", kind: "controlled", bench: "phases-open",
      requires: ["protection.prepare"],
      trial: "pwm", maxDuration: 10,
      measurements: [
        {id: "channel-1", description: "六 Vgs，高侧浮动差分/隔离，时序实测"},
        {id: "channel-2", description: "六 Vgs，高侧浮动差分/隔离，时序实测"},
        {id: "channel-3", description: "六 Vgs，高侧浮动差分/隔离，时序实测"},
        {id: "channel-4", description: "六 Vgs，高侧浮动差分/隔离，时序实测"},
        {id: "channel-5", description: "六 Vgs，高侧浮动差分/隔离，时序实测"},
        {id: "channel-6", description: "六 Vgs，高侧浮动差分/隔离，时序实测"},
      ],
    },
    {
      id: "pwm.sample-timing", title: "ADC 触发、模拟建立与提交余量",
      scope: "acceptance", kind: "controlled", bench: "phases-open",
      requires: ["protection.prepare"],
      trial: "pwm", maxDuration: 10,
      measurements: [
        {id: "result", description: "独立示波器事件覆盖，不提高 ISR 带宽凑判据"},
      ],
    },
    {
      id: "fault.shutdown-delay", title: "软件故障至实际关断延迟",
      scope: "acceptance", kind: "passive", bench: "phases-open",
      requires: ["protection.prepare"],
      measurements: [
        {id: "adc", description: "独立 adc 注入至实际关断时序；保留独立仪器/探头、夹具、供电准备，不能由叶任务默认准备代替。"},
        {id: "spi", description: "独立 spi 注入至实际关断时序；保留独立仪器/探头、夹具、供电准备，不能由叶任务默认准备代替。"},
        {id: "overrun", description: "独立 overrun 注入至实际关断时序；保留独立仪器/探头、夹具、供电准备，不能由叶任务默认准备代替。"},
        {id: "break", description: "独立 break 注入至实际关断时序；保留独立仪器/探头、夹具、供电准备，不能由叶任务默认准备代替。"},
      ],
    },
    {
      id: "protect.comparator", title: "COMP1/COMP3 阈值与关断延迟",
      scope: "acceptance", kind: "manual-hazard", bench: "phases-open",
      requires: ["power.first-dcbus"],
      measurements: [
        {id: "channel-1", description: "人工高风险模拟激励，批准配置/隔离示波器"},
        {id: "channel-2", description: "人工高风险模拟激励，批准配置/隔离示波器"},
      ],
    },
    {
      id: "protect.hardfault", title: "HardFault/BusFault 清除 MOE 与锁存",
      scope: "acceptance", kind: "manual-hazard", bench: "phases-open",
      requires: ["power.first-dcbus"],
      measurements: [
        {id: "result", description: "人工调试器，独立关断证据；不自动制造异常"},
      ],
    },
    {
      id: "cal.rl-reference", title: "R/L 外部基准对照及重复性",
      scope: "acceptance", kind: "passive", bench: "locked",
      requires: ["current.step"],
      measurements: [
        {id: "r", description: "四线电阻基准与独立 cal r 结果；保留独立仪器/探头、夹具、供电准备，不能由叶任务默认准备代替。"},
        {id: "l", description: "LCR 基准与独立 cal l 结果；保留独立仪器/探头、夹具、供电准备，不能由叶任务默认准备代替。"},
      ],
    },
    {
      id: "cal.encoder", title: "编码器非线性与绝对角度参考",
      scope: "acceptance", kind: "controlled", bench: "free",
      requires: ["current.step"],
      trial: "cal", maxDuration: 1800, actionKind: "encoder",
      measurements: [
        {id: "result", description: "角度基准；原始节点与拟合残差"},
      ],
    },
    {
      id: "current.step-probe", title: "Iq 阶跃上升、超调与稳态误差",
      scope: "acceptance", kind: "controlled", bench: "locked",
      requires: ["current.step"],
      trial: "iq-step", maxDuration: 30,
      measurements: [
        {id: "result", description: "外部电流探头"},
      ],
    },
    {
      id: "current.saturation", title: "电压饱和与恢复",
      scope: "acceptance", kind: "controlled", bench: "locked",
      requires: ["current.step"],
      trial: "saturation", maxDuration: 30,
      measurements: [
        {id: "result", description: "外部电流探头"},
      ],
    },
    {
      id: "current.controlled-stop", title: "受控停机/急停与关断延迟",
      scope: "acceptance", kind: "controlled", bench: "locked",
      requires: ["current.step"],
      trial: "controlled-stop", maxDuration: 30,
      measurements: [
        {id: "result", description: "外部电流探头与示波器"},
      ],
    },
    {
      id: "current.rate-sweep", title: "载波频率对照、纹波、功率及温升",
      scope: "acceptance", kind: "controlled", bench: "locked",
      requires: ["current.step"],
      trial: "rate-step", maxDuration: 30,
      measurements: [
        {id: "result", description: "20/30/40 kHz 候选，频率实际读回、功率计/温度计；恢复走 CLI"},
      ],
    },
    {
      id: "torque.kt", title: "Kt 实测",
      scope: "acceptance", kind: "controlled", bench: "locked",
      requires: ["current.step"],
      trial: "torque-ff", maxDuration: 30,
      measurements: [
        {id: "result", description: "转矩基准；数据手册值不能算实测"},
      ],
    },
    {
      id: "can.watchdog", title: "CAN 负载、超时、断线与 Bus-Off",
      scope: "acceptance", kind: "controlled", bench: "locked",
      requires: ["current.step"],
      trial: "can-watchdog", maxDuration: 30,
      measurements: [
        {id: "result", description: "CAN 适配器、总线分析仪及外部关断时序"},
      ],
    },
    {
      id: "motion.limits", title: "机械参考、软限位与越界拒绝",
      scope: "acceptance", kind: "controlled", bench: "travel",
      requires: ["current.step"],
      trial: "position-move", maxDuration: 30,
      measurements: [
        {id: "result", description: "角度基准和安全行程"},
      ],
    },
    {
      id: "motion.velocity", title: "正反转速度、失锁恢复和模式切换",
      scope: "acceptance", kind: "passive", bench: "travel",
      requires: ["current.step"],
      measurements: [
        {id: "positive", description: "正向速度基准；实际有符号参数和独立 attempt；保留独立仪器/探头、夹具、供电准备，不能由叶任务默认准备代替。"},
        {id: "negative", description: "反向速度基准；不同于正向的独立 attempt；保留独立仪器/探头、夹具、供电准备，不能由叶任务默认准备代替。"},
        {id: "mode-switch", description: "模式切换及失锁恢复；保留独立仪器/探头、夹具、供电准备，不能由叶任务默认准备代替。"},
      ],
    },
    {
      id: "comp.cogging", title: "齿槽校准与补偿同工况对照",
      scope: "acceptance", kind: "passive", bench: "travel",
      requires: ["current.step"],
      measurements: [
        {id: "calibration", description: "独立齿槽校准原始结果；保留独立仪器/探头、夹具、供电准备，不能由叶任务默认准备代替。"},
        {id: "comparison", description: "补偿基线/候选同工况独立结果；保留独立仪器/探头、夹具、供电准备，不能由叶任务默认准备代替。"},
      ],
    },
    {
      id: "flash.power-fail", title: "Flash 擦除/写入/提交掉电恢复",
      scope: "acceptance", kind: "manual-hazard", bench: "power-cut",
      requires: ["power.first-dcbus"],
      measurements: [
        {id: "result", description: "人工高风险逻辑供电切断，记录窗口与跨重启完整快照"},
      ],
    },
    {
      id: "algorithm.current-bandwidth", title: "电流带宽与同工况频域对照",
      scope: "algorithm", kind: "controlled", bench: "locked",
      requires: ["current.step"],
      trial: "iq-step", maxDuration: 30,
      measurements: [
        {id: "result", description: "同板卡/固件/装配/供电/机械基线与候选，记录真实采样和外部判据引用；白名单外参数应用与恢复仅 CLI 步骤。"},
      ],
    },
    {
      id: "algorithm.angle-delay", title: "角度延迟与 PLL",
      scope: "algorithm", kind: "controlled", bench: "locked",
      requires: ["current.step"],
      trial: "iq-step", maxDuration: 30,
      measurements: [
        {id: "result", description: "同板卡/固件/装配/供电/机械基线与候选，记录真实采样和外部判据引用；白名单外参数应用与恢复仅 CLI 步骤。"},
      ],
    },
    {
      id: "algorithm.iq-ramp", title: "Iq 斜坡与停机",
      scope: "algorithm", kind: "controlled", bench: "locked",
      requires: ["current.step"],
      trial: "controlled-stop", maxDuration: 30,
      measurements: [
        {id: "result", description: "同板卡/固件/装配/供电/机械基线与候选，记录真实采样和外部判据引用；白名单外参数应用与恢复仅 CLI 步骤。"},
      ],
    },
    {
      id: "algorithm.voltage-feedforward", title: "电阻电压前馈：锁轴阶跃对照",
      scope: "algorithm", kind: "controlled", bench: "locked",
      requires: ["current.step"],
      trial: "iq-step", maxDuration: 30,
      measurements: [
        {id: "result", description: "只改变电阻电压前馈；同供电、绕组温度、夹具与正负 Iq 阶跃对照。锁轴结果不能验证电感或反电势前馈。"},
      ],
    },
    {
      id: "algorithm.inductance-feedforward", title: "电感交叉前馈：运动工况对照",
      scope: "algorithm", kind: "controlled", bench: "travel", setup: "接好三相线、解除锁轴并预留批准行程；使用有加减速的定位轨迹。",
      requires: ["current.step", "position.small-move"],
      trial: "position-move", maxDuration: 30, defaults: {"move_trace_decimation": 400},
      measurements: [
        {id: "result", description: "本轮只改变一个研究变量；多轮正反定位，核对实际速度、加速度、非零电流、行程及采样覆盖。静止保持或外加 torque_ff 不能验证惯量/摩擦或速度相关前馈。"},
      ],
    },
    {
      id: "algorithm.back-emf-feedforward", title: "反电势前馈：运动工况对照",
      scope: "algorithm", kind: "controlled", bench: "travel", setup: "接好三相线、解除锁轴并预留批准行程；使用有加减速的定位轨迹。",
      requires: ["current.step", "position.small-move"],
      trial: "position-move", maxDuration: 30, defaults: {"move_trace_decimation": 400},
      measurements: [
        {id: "result", description: "本轮只改变一个研究变量；多轮正反定位，核对实际速度、加速度、非零电流、行程及采样覆盖。静止保持或外加 torque_ff 不能验证惯量/摩擦或速度相关前馈。"},
      ],
    },
    {
      id: "algorithm.deadtime", title: "死区补偿对照",
      scope: "algorithm", kind: "controlled", bench: "travel", setup: "限压限流供电，接好三相线；解除锁轴夹具，确认正反运动的安全行程与防护。",
      requires: ["current.step", "position.small-move"],
      trial: "compensation", maxDuration: 30, defaults: {"comparison_s": 2}, parameters: {"key": "deadtime_comp_v"},
      measurements: [
        {id: "result", description: "同板卡/固件/装配/供电/机械基线与候选，记录真实采样和外部判据引用；白名单外参数应用与恢复仅 CLI 步骤。"},
      ],
    },
    {
      id: "algorithm.encoder-compensation", title: "编码器校准与补偿对照",
      scope: "algorithm", kind: "controlled", bench: "free",
      requires: ["current.step"],
      trial: "cal", maxDuration: 1800, actionKind: "encoder",
      measurements: [
        {id: "result", description: "同板卡/固件/装配/供电/机械基线与候选，记录真实采样和外部判据引用；白名单外参数应用与恢复仅 CLI 步骤。"},
      ],
    },
    {
      id: "algorithm.cogging-calibration", title: "齿槽辨识",
      scope: "algorithm", kind: "controlled", bench: "travel",
      requires: ["current.step", "position.small-move"],
      trial: "cal", maxDuration: 1800, actionKind: "cogging",
      measurements: [
        {id: "result", description: "同板卡/固件/装配/供电/机械基线与候选，记录真实采样和外部判据引用；白名单外参数应用与恢复仅 CLI 步骤。"},
      ],
    },
    {
      id: "algorithm.cogging-comparison", title: "齿槽补偿对照",
      scope: "algorithm", kind: "controlled", bench: "travel",
      requires: ["current.step", "position.small-move"],
      trial: "compensation", maxDuration: 30, defaults: {"comparison_s": 2}, parameters: {"key": "cogging_enabled"},
      measurements: [
        {id: "result", description: "同板卡/固件/装配/供电/机械基线与候选，记录真实采样和外部判据引用；白名单外参数应用与恢复仅 CLI 步骤。"},
      ],
    },
    {
      id: "algorithm.position", title: "位置增益与保持",
      scope: "algorithm", kind: "controlled", bench: "travel",
      requires: ["current.step", "position.small-move"],
      trial: "position-hold", maxDuration: 30,
      measurements: [
        {id: "result", description: "同板卡/固件/装配/供电/机械基线与候选，记录真实采样和外部判据引用；白名单外参数应用与恢复仅 CLI 步骤。"},
      ],
    },
    {
      id: "algorithm.trajectory", title: "轨迹与小行程跟随",
      scope: "algorithm", kind: "controlled", bench: "travel",
      requires: ["current.step", "position.small-move"],
      trial: "position-move", maxDuration: 30,
      measurements: [
        {id: "result", description: "同板卡/固件/装配/供电/机械基线与候选，记录真实采样和外部判据引用；白名单外参数应用与恢复仅 CLI 步骤。"},
      ],
    },
    {
      id: "algorithm.velocity", title: "速度跟踪与模式切换",
      scope: "algorithm", kind: "controlled", bench: "travel",
      requires: ["current.step", "position.small-move"],
      trial: "velocity", maxDuration: 30,
      measurements: [
        {id: "result", description: "同板卡/固件/装配/供电/机械基线与候选，记录真实采样和外部判据引用；白名单外参数应用与恢复仅 CLI 步骤。"},
      ],
    },
    {
      id: "algorithm.mechanics", title: "机械辨识：多轮正反轨迹",
      scope: "algorithm", kind: "controlled", bench: "travel", setup: "接好三相线、解除锁轴并预留批准行程；使用有加减速的定位轨迹。",
      requires: ["current.step", "position.small-move"],
      trial: "position-move", maxDuration: 30, defaults: {"move_trace_decimation": 400},
      measurements: [
        {id: "result", description: "本轮只改变一个研究变量；多轮正反定位，核对实际速度、加速度、非零电流、行程及采样覆盖。静止保持或外加 torque_ff 不能验证惯量/摩擦或速度相关前馈。"},
      ],
    },
    {
      id: "algorithm.torque-feedforward", title: "惯量/摩擦前馈：有加减速的定位",
      scope: "algorithm", kind: "controlled", bench: "travel", setup: "接好三相线、解除锁轴并预留批准行程；使用有加减速的定位轨迹。",
      requires: ["current.step", "position.small-move"],
      trial: "position-move", maxDuration: 30, defaults: {"move_trace_decimation": 400},
      measurements: [
        {id: "result", description: "本轮只改变一个研究变量；多轮正反定位，核对实际速度、加速度、非零电流、行程及采样覆盖。静止保持或外加 torque_ff 不能验证惯量/摩擦或速度相关前馈。"},
      ],
    },
    {
      id: "algorithm.rate", title: "载波频率同工况对照",
      scope: "algorithm", kind: "controlled", bench: "locked",
      requires: ["current.step"],
      trial: "rate-step", maxDuration: 30,
      measurements: [
        {id: "result", description: "同板卡/固件/装配/供电/机械基线与候选，记录真实采样和外部判据引用；白名单外参数应用与恢复仅 CLI 步骤。"},
      ],
    },
    {
      id: "algorithm.can-load", title: "CAN 负载影响",
      scope: "algorithm", kind: "controlled", bench: "locked",
      requires: ["current.step"],
      trial: "can-load", maxDuration: 30,
      measurements: [
        {id: "result", description: "同板卡/固件/装配/供电/机械基线与候选，记录真实采样和外部判据引用；白名单外参数应用与恢复仅 CLI 步骤。"},
      ],
    },
    {
      id: "algorithm.cal-cancel", title: "校准取消与原值边界",
      scope: "algorithm", kind: "controlled", bench: "free",
      requires: ["current.step"],
      trial: "cal-cancel", maxDuration: 30,
      measurements: [
        {id: "result", description: "同板卡/固件/装配/供电/机械基线与候选，记录真实采样和外部判据引用；白名单外参数应用与恢复仅 CLI 步骤。"},
      ],
    },
    {
      id: "algorithm.recover", title: "异常后只读核对和人工恢复",
      scope: "algorithm", kind: "controlled", bench: "phases-open",
      requires: ["current.step"],
      trial: "recover", maxDuration: 30,
      measurements: [
        {id: "result", description: "同板卡/固件/装配/供电/机械基线与候选，记录真实采样和外部判据引用；白名单外参数应用与恢复仅 CLI 步骤。"},
      ],
    },
    {
      id: "algorithm.analyze", title: "录波 analyze 与实际 tick/间隔证据",
      scope: "algorithm", kind: "passive", bench: "locked",
      requires: ["current.step"],
      measurements: [
        {id: "result", description: "离线 analyze/compare，关联原始任务/测项/attempt 及实际 tick_hz、参数差异和分析产物；不同工况不可直接作算法优劣结论。"},
      ],
    },
    {
      id: "algorithm.compare", title: "同工况基线/候选 compare",
      scope: "algorithm", kind: "passive", bench: "locked",
      requires: ["current.step"],
      measurements: [
        {id: "result", description: "离线 analyze/compare，关联原始任务/测项/attempt 及实际 tick_hz、参数差异和分析产物；不同工况不可直接作算法优劣结论。"},
      ],
    },
    {
      id: "algorithm.mode-switch", title: "模式切换与受控停机",
      scope: "algorithm", kind: "controlled", bench: "travel",
      requires: ["current.step", "position.small-move"],
      trial: "mode-switch", maxDuration: 30,
      measurements: [
        {id: "result", description: "同板卡/固件/装配/供电/机械基线与候选，记录真实采样和外部判据引用；白名单外参数应用与恢复仅 CLI 步骤。"},
      ],
    },
  ];

  const powerSignals = {
    dcbus: ['DCBUS 母线电压', 'PGND C1 MT2492'],
    '5v': ['5V 供电', 'GND C20 U20'],
    vcc: ['VCC 数字供电', 'GND C27 U3 3.3V'],
    vcca: ['VCCA 模拟供电', 'GND C21 U7 VDDA VREF+'],
    'vgs-supply': ['VGS 驱动电源', 'GND C72 U20'],
    'static-current': ['静态母线电流', 'I_BUS'],
    'vgs-low-a': ['A 相低侧 Vgs（Q10）', 'C47 D10 PGND'],
    'vgs-low-b': ['B 相低侧 Vgs（Q11）', 'C43 D5 PGND'],
    'vgs-low-c': ['C 相低侧 Vgs（Q12）', 'C29 D2 PGND'],
    'vgs-high-a': ['A 相高侧 Vgs（Q7）', 'C45 D9 IC+'],
    'vgs-high-b': ['B 相高侧 Vgs（Q8）', 'C44 D8 IB+'],
    'vgs-high-c': ['C 相高侧 Vgs（Q9）', 'C28 D1 IA+'],
    'safe-end': ['断电与安全结束', 'OFF'],
  };

  const measureNames = {
    adc: 'ADC 注入关断时序', spi: 'SPI 注入关断时序', overrun: '超时注入关断时序',
    break: 'Break 注入关断时序', r: '电阻外部基准', l: '电感外部基准',
    calibration: '齿槽校准', comparison: '补偿对照', 'mode-switch': '模式切换与恢复',
  };

  function measureTitle(task, measure) {
    if (task.id === 'power.first-dcbus') return powerSignals[measure.id][0];
    if (measure.id === 'result') return task.title;
    if (measureNames[measure.id]) return measureNames[measure.id];
    if (measure.id.startsWith('channel-')) return '通道 ' + measure.id.slice(8);
    const direction = measure.id === 'positive' ? '正向' : '负向';
    return direction + (task.id === 'current.step' ? '小电流阶跃' : '速度基准');
  }

  const tasks = catalog.map(task => ({
    trial: '', actionKind: '', defaults: {}, parameters: {}, requiresAny: [],
    setup: setups[task.bench], ...task,
    measurements: task.measurements.map(measure => ({
      unit: '', scene: '', ...measure, title: measureTitle(task, measure),
    })),
  }));
  const byId = new Map(tasks.map(task => [task.id, task]));
  const benches = {
    unpowered: '断电', 'phases-open': '相线断开', 'known-current': '已知电流基准',
    locked: '锁轴', free: '轴可自由转动', travel: '留出运动行程', 'power-cut': '可控逻辑供电',
  };

  // 分组只改变浏览顺序，同一测项在故障、验收与专项入口共享记录。
  const boardGroups = [
    ['供电与启动', ['board.unpowered', 'power.first-dcbus', 'link.identify', 'power.sequence', 'clock.hse', 'driver.inputs-idle']],
    ['电流采样与编码器', ['sense.adc-window', 'sense.gain', 'encoder.spi-timing']],
    ['PWM 与保护', ['pwm.complementary', 'pwm.sample-timing', 'fault.shutdown-delay', 'protect.comparator', 'protect.hardfault']],
    ['Flash 掉电恢复', ['flash.power-fail']],
  ];
  const assemblyGroups = [
    ['电机与角度基准', ['cal.rl-reference', 'cal.encoder', 'torque.kt']],
    ['电流响应与停机', ['current.step-probe', 'current.saturation', 'current.controlled-stop', 'current.rate-sweep']],
    ['运动与通信', ['motion.limits', 'motion.velocity', 'comp.cogging', 'can.watchdog']],
  ];
  const algorithmGroups = [
    ['电流环与前馈', ['algorithm.current-bandwidth', 'algorithm.angle-delay', 'algorithm.iq-ramp', 'algorithm.voltage-feedforward', 'algorithm.inductance-feedforward', 'algorithm.back-emf-feedforward', 'algorithm.deadtime']],
    ['编码器与齿槽补偿', ['algorithm.encoder-compensation', 'algorithm.cogging-calibration', 'algorithm.cogging-comparison']],
    ['位置、轨迹与机械', ['algorithm.position', 'algorithm.trajectory', 'algorithm.velocity', 'algorithm.mechanics', 'algorithm.torque-feedforward', 'algorithm.mode-switch']],
    ['载波、CAN 与恢复', ['algorithm.rate', 'algorithm.can-load', 'algorithm.cal-cancel', 'algorithm.recover']],
    ['录波分析与对照', ['algorithm.analyze', 'algorithm.compare']],
  ];
  const scopes = { bringup: '基础调试', acceptance: '板型与装配验收', algorithm: '算法调试' };
  const allGroups = Object.entries(scopes).map(([scope, label]) =>
    [label, tasks.filter(task => task.scope === scope).map(task => task.id)]);

  const symptoms = [
    { title: '无法连接或识别板卡', keywords: '串口 SWD 固件 端口 身份 无响应 board_not_running',
      checks: [
        ['查端口并只读识别', '选择实际串口，关闭占用它的程序。若端口列表为空，检查 USB 数据线和 CH343P 驱动。连接后用板上已知固件读取身份和静态状态。', ['link.identify']],
        ['仍无响应或仅由下载器供电', '核对固件来源与板卡的供电方式。只接 SWD 时须先确认供电能力和反灌条件，再查数字与模拟供电。', ['fw.flash', 'power.first-dcbus/vcc', 'power.first-dcbus/vcca']],
        ['供电稳定仍反复复位', '观察上电时序和 NRST，再核对 HSE 与系统时钟。', ['power.sequence', 'clock.hse']],
      ] },
    { title: '上电异常或母线读数不对', keywords: '电压 过流 静态电流 电源 VCC VCCA DCBUS bus_voltage',
      checks: [
        ['先核对接线与供电范围', '断电检查极性、短路和地参考，对照当前电源的批准范围。', ['board.unpowered']],
        ['定位异常电源轨', '对照母线、数字与模拟供电的实测读数，随后核对静态电流。', ['power.first-dcbus/dcbus', 'power.first-dcbus/vcc', 'power.first-dcbus/vcca', 'power.first-dcbus/static-current']],
        ['检查瞬态与关断', '稳态读数正常而复位时异常，再查上电时序和驱动输入。', ['power.sequence', 'driver.inputs-idle']],
      ] },
    { title: '电流漂移、方向或幅值异常', keywords: '零偏 增益 ADC 采样 符号 current_zero current_sample sample_stale',
      checks: [
        ['确认静态采样', '先观察原始 ADC 是否更新、是否落在线性窗内，再核对零电流时的噪声。', ['sense.static', 'sense.zero']],
        ['对照独立电流基准', '在已知电流工况核对逻辑相、实际相、增益和极性。', ['sense.trust', 'sense.gain']],
        ['查看采样窗与触发余量', '异常只在开关动作中出现时，核对 ADC 窗口与触发时序。', ['sense.adc-window', 'pwm.sample-timing']],
      ] },
    { title: '编码器跳变或校准失败', keywords: 'SPI 失锁 角度 换相 极对数 磁铁 encoder_sample commutation pole_pairs',
      checks: [
        ['手转检查角度连续性', '观察手转角度、方向及错误计数，确认编码器与电机装配。', ['encoder.handturn']],
        ['追查采样与极对数', '核对 SPI 帧错误、极对数和台架参数。', ['encoder.spi-timing', 'config.bench-params']],
        ['复核换相或绝对角', '按症状选择换相、基础编码器校准或独立角度基准。', ['cal.commutation', 'cal.encoder-basic', 'cal.encoder']],
      ] },
    { title: '过流、故障锁存或未关桥', keywords: 'break 短路 急停 保护 board_fault axis_fault overcurrent outputs_active',
      checks: [
        ['确认输出状态', '关桥状态未知时先独立断电，新连接只读核对后人工恢复。', ['link.identify']],
        ['核对保护与采样依据', '检查实际电流、零偏、增益和板卡保护条件。', ['protection.prepare', 'sense.zero', 'sense.trust']],
        ['按故障来源取证', '在专用验收工况对照独立关断波形、比较器或处理器异常。', ['fault.shutdown-delay', 'protect.comparator', 'protect.hardfault']],
      ] },
    { title: '电机不动、抖动或定位超差', keywords: '速度 力矩 电阻 电感 位置 position_reference position_kp torque_constant phase_resistance phase_inductance',
      checks: [
        ['检查基础就绪条件', '先核对板卡状态、装配与台架参数，识别阻塞原因。', ['link.identify', 'config.bench-params']],
        ['复核电机常数与电流方向', '按当前装配核对 R/L 和换相关系，再看已记录的正负电流响应。', ['cal.r', 'cal.l', 'cal.commutation', 'current.step']],
        ['检查机械参考和位置响应', '核对位置参数、机械参考和行程，再选保持或小幅定位。', ['config.position-params', 'motion.limits', 'position.hold', 'position.small-move']],
      ] },
    { title: '重启后配置丢失', keywords: 'Flash 保存 参数 掉电 RAM config_error',
      checks: [
        ['核对当前板卡与 RAM', '读取设备身份，确认写入的是当前装配的参数。', ['link.identify', 'config.bench-params']],
        ['复核保存和重启读回', '查本次保存前的快照与人工重启后的全量读回差异。', ['config.save']],
        ['定位掉电窗口', '确需检查擦写中断时，在备份完备的受控逻辑供电台架独立验证。', ['flash.power-fail']],
      ] },
  ];

  const headings = { diagnose: '故障排查', acceptance: '板卡电气验收', special: '装配与算法专项' };
  const expandedChecks = symptoms.map(() => new Set([0]));
  const views = {
    diagnose: { choice: 0, query: '' },
    acceptance: { choice: 0, query: '' },
    special: { tab: 'assembly', choice: 0, query: '' },
  };
  const tabs = { assembly: '装配验收', algorithm: '算法试验', all: '全部任务' };
  const tabGroups = { assembly: assemblyGroups, algorithm: algorithmGroups, all: allGroups };
  const statusText = { passed: '已通过', 'in-range': '读数在范围内', pending: '待补证', failed: '未通过', unmeasured: '未测' };

  function escape(text) {
    return String(text).replace(/[&<>"']/g, ch => ({'&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'})[ch]);
  }

  function resultState(task, measure) {
    return window.guideUI?.measureStatus?.(task.id, measure?.id)
      || (window.guideUI?.completed?.(task.id) ? 'passed' : 'unmeasured');
  }

  function status(task, measure) {
    const state = resultState(task, measure);
    return `<span class="gl-status gl-${state}"><i aria-hidden="true"></i>${statusText[state] || '未测'}</span>`;
  }

  function taskRow(id, measurement) {
    const task = byId.get(id);
    const measure = measurement && task.measurements.find(item => item.id === measurement);
    const subtitle = measure ? task.title : benches[task.bench];
    return `<button type="button" class="gl-task" data-gl-task="${id}" ${measure ? 'data-gl-measure="' + measure.id + '"' : ''}>
      <span class="gl-task-label"><strong>${escape(measure ? measure.title : task.title)}</strong>
      <small>${escape(subtitle)}${!measure && task.measurements.length > 1 ? ' · ' + task.measurements.length + ' 个测项' : ''}</small></span>
      ${status(task, measure)}<span class="gl-arrow" aria-hidden="true">›</span></button>`;
  }

  function groupPane(section) {
    const view = views[section];
    const groups = section === 'acceptance' ? boardGroups : tabGroups[view.tab];
    const [title, ids] = groups[view.choice];
    const done = ids.filter(id => window.guideUI?.completed?.(id)).length;
    return `<div class="gl-columns">
      <nav class="gl-index" aria-label="任务分组">${groups.map(([name, items], i) =>
        `<button type="button" data-gl-choice="${i}" class="gl-choice" aria-pressed="${i === view.choice}"><span>${name}</span><small>${items.length}</small></button>`).join('')}</nav>
      <section class="gl-group"><header class="gl-group-head"><h3>${title}</h3><span>${done} / ${ids.length} 已通过</span></header>
      <div class="gl-task-list">${ids.map(id => taskRow(id)).join('')}</div></section></div>`;
  }

  function diagnosisPane() {
    const choice = views.diagnose.choice;
    const symptom = symptoms[choice];
    return `<div class="gl-columns"><nav class="gl-index" aria-label="按症状选择">
      ${symptoms.map((item, i) => `<button type="button" data-gl-choice="${i}" class="gl-choice" aria-pressed="${choice === i}"><span>${item.title}</span><span class="gl-arrow" aria-hidden="true">›</span></button>`).join('')}</nav>
      <section class="gl-group"><header class="gl-group-head"><h3>${symptom.title}</h3></header>
        <ol class="gl-checks">${symptom.checks.map(([name, hint, ids], step) =>
          `<li><details data-gl-symptom="${choice}" data-gl-step="${step}" ${expandedChecks[choice].has(step) ? 'open' : ''}>
          <summary>${name}</summary><p>${hint}</p><div class="gl-check-tasks">
          ${choice === 0 && step === 0 ? '<button type="button" data-gh-status>查看连接状态 <span aria-hidden="true">›</span></button>' : ''}${ids.map(ref => {
            const [id, measurement] = ref.split('/');
            const task = byId.get(id);
            const measure = measurement && task.measurements.find(item => item.id === measurement);
            return `<button type="button" data-gl-task="${id}" ${measure ? 'data-gl-measure="' + measure.id + '"' : ''}>${escape(measure ? measure.title : task.title)} <span aria-hidden="true">›</span></button>`;
          }).join('')}</div></details></li>`).join('')}</ol>
      </section></div>`;
  }

  function searchPane(section, query) {
    const words = query.trim().toLocaleLowerCase().split(/\s+/);
    const matches = text => words.every(word => text.toLocaleLowerCase().includes(word));
    const groups = section === 'acceptance' ? boardGroups : section === 'special' ? tabGroups[views.special.tab] : allGroups;
    const rows = [];
    for (const [, ids] of groups) {
      for (const id of ids) {
        const task = byId.get(id);
        const searchable = task.title + ' ' + id;
        if (matches(searchable)) {
          rows.push(taskRow(id));
          continue;
        }
        for (const m of task.measurements) {
          const pins = id === 'power.first-dcbus' ? powerSignals[m.id][1] : '';
          if (matches([searchable, m.id, m.title, m.scene, pins, m.description].join(' ')))
            rows.push(taskRow(id, task.measurements.length > 1 ? m.id : undefined));
        }
      }
    }
    const suggestions = section === 'diagnose' ? symptoms.flatMap((item, i) =>
      matches(item.title + ' ' + item.keywords) ? [`<button type="button" data-gl-choice="${i}">${item.title} <span aria-hidden="true">›</span></button>`] : []) : [];
    return `<div class="gl-results" aria-label="搜索结果">
      ${suggestions.length ? `<div class="gl-check-tasks">${suggestions.join('')}</div>` : ''}
      ${rows.length ? `<header class="gl-group-head"><h3>匹配任务与测项</h3><span>${rows.length} 项</span></header>${rows.join('')}`
        : !suggestions.length ? '<p class="gl-empty">没有匹配的任务或测项。可换用任务名、测项 ID 或元件位号查询。</p>' : ''}
      </div>`;
  }

  function pane(section) {
    const query = views[section].query.trim();
    if (query) return searchPane(section, query);
    return section === 'diagnose' ? diagnosisPane() : groupPane(section);
  }

  /** 返回指定工作区的离线 HTML。宿主页负责展示详情及保管本地演练记录。 */
  function renderLibrary(section) {
    const view = views[section];
    const placeholder = section === 'diagnose' ? '搜索症状或测点' : '搜索任务或测项';
    return `<section class="gl-library" data-gl-section="${section}" aria-label="${headings[section]}">
      <div class="gl-header"><h2>${headings[section]}</h2><label class="gl-search">
        <svg viewBox="0 0 20 20" fill="none" stroke="currentColor" stroke-width="1.6" aria-hidden="true"><circle cx="8.2" cy="8.2" r="5.6"/><path d="m12.5 12.5 4 4"/></svg>
        <input type="search" data-gl-search aria-label="${placeholder}" placeholder="${placeholder}" value="${escape(view.query)}"></label></div>
      ${section === 'special' ? `<div class="gl-tabs" role="group" aria-label="专项目标">${Object.entries(tabs).map(([id, label]) =>
        `<button type="button" aria-pressed="${view.tab === id}" data-gl-tab="${id}">${label}</button>`).join('')}</div>` : ''}
      <div class="gl-pane">${pane(section)}</div></section>`;
  }

  document.addEventListener('click', event => {
    const node = event.target.closest?.('[data-gl-task], [data-gl-choice], [data-gl-tab]');
    const root = node?.closest('[data-gl-section]');
    if (!root) return;
    const data = node.dataset;
    if (data.glTask) {
      window.guideUI.openTask(data.glTask, data.glMeasure);
      return;
    }
    const section = root.dataset.glSection;
    const view = views[section];
    if (data.glTab) {
      view.tab = data.glTab;
      view.choice = 0;
      for (const tab of root.querySelectorAll('[data-gl-tab]'))
        tab.setAttribute('aria-pressed', String(tab === node));
    } else {
      view.choice = Number(data.glChoice);
    }
    view.query = '';
    root.querySelector('[data-gl-search]').value = '';
    root.querySelector('.gl-pane').innerHTML = pane(section);
    if (data.glChoice !== undefined)
      root.querySelector(`[data-gl-choice="${view.choice}"]`)?.focus({preventScroll: true});
  });

  document.addEventListener('input', event => {
    const search = event.target.closest?.('[data-gl-search]');
    if (!search) return;
    const root = search.closest('[data-gl-section]');
    const section = root.dataset.glSection;
    views[section].query = search.value;
    root.querySelector('.gl-pane').innerHTML = pane(section);
  });

  document.addEventListener('toggle', event => {
    const step = event.target;
    if (!step.matches?.('details[data-gl-step]') || !step.isConnected) return;
    const open = expandedChecks[Number(step.dataset.glSymptom)];
    if (step.open) open.add(Number(step.dataset.glStep));
    else open.delete(Number(step.dataset.glStep));
  }, true);

  window.GuideLibrary = { render: renderLibrary, task: id => byId.get(id), tasks };
})();
