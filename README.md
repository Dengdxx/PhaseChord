<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/artifacts/phasechord-logo-dark.svg">
  <img src="docs/artifacts/phasechord-logo.svg" alt="PhaseChord" width="360">
</picture>

# PhaseChord FOC

PhaseChord FOC 是运行在 STM32G431CBU6 上的单轴电机控制固件，支持电流、速度/位置（串联或单外环）和纯阻抗控制，通过 UART 或 CAN 通信。PhaseChord 工作台提供 **设备调试**（状态诊断、标定校准、电机试转与故障排查）、**电机音频**、**波形分析** 与 **电机档案** 视图，兼容旧固件的串口实时示波。当前固件（`fw: 6`）的电流环波形使用外部示波器测量，工作台在串口试转期间提供精简遥测（默认 200 Hz，可在 1–500 Hz 内配置并在线调整），命令行入口（`--cli`）同时支持串口和 CAN 链路下的配置、校准与台架试验。

![工作台通过 UART 或 CAN 访问板上固件，外部控制端通过 CAN 通信，固件在板上完成电流采样和三相控制](docs/artifacts/system-overview.drawio.svg)

[查看原图（SVG，可放大）](docs/artifacts/system-overview.drawio.svg)

工作台经 CH343P USB 转串口（921600 baud）或 CAN FD（默认 1 Mbit/s 仲裁 / 5 Mbit/s 数据，实时控制帧与 64B ISO-TP 管理通道；可经 `can_fd=0` 切换为 1 Mbit/s 经典 CAN 2.0）访问固件；外部控制端也可通过同一 CAN 总线下发轴与阻抗指令，Linux 板卡可直接使用 [SDK](sdk/README.md)。每拍控制在板上执行。图中电机与编码器合并表示机械侧，不表示安装位置或接线。[板卡接口](docs/hardware-reference.md#引脚对应)、[通信协议](docs/protocol.md)

项目已验证固件构建、主机闭环模型和工作台软件。实板验收仍待执行。[软件验证](docs/software-validation.md)、[实板验证](docs/hardware-validation.md)

## 使用设备

### 离线试用

- [用模拟设备检查动作就绪状态并对照波形](desktop/README.md#离线试用)
- [在设备调试页完成标定、试转与故障排查](desktop/README.md#查看硬件测试引导)
- [测试电机单音、和弦与内置提示音](desktop/README.md#电机音频)
- [用波形分析查看 X–Y 图、直方图和频谱](desktop/README.md#分析可见样点)
- [用模型录波演练惯量与摩擦辨识](docs/mechanics.md#用模型录波演练)

### 连接板卡与开展试验

- [连接板卡并查询固件](docs/bringup.md)
- [瞬态示波与历史 CSV（兼容旧固件实时示波）](desktop/README.md#瞬态示波与历史-csv)
- [按任务开展单板与板型验证](docs/hardware-validation.md)
- [测量电流零偏、相电阻、相电感和换相参数](docs/calibration.md)
- [备份配置、换机并记录正反向电流阶跃](docs/developer-workflow.md)
- [设置机械参考和运动限位](docs/bringup.md#使用运动限位)
- [从实测录波估算电机轴惯量与摩擦](docs/mechanics.md)
- [由主控辨识并补偿重力](docs/gravity-compensation.md)
- [在 Linux 板卡上用 C++ 或 C 控制驱动板](sdk/README.md)

### 查阅参数与通信协议

- [配置键和单位](docs/config-format.md#标量顺序与单位)、[Flash 记录布局](docs/config-format.md#flash-记录布局)
- [串口命令与历史录波协议](docs/protocol.md#串口命令)、[CAN 帧格式](docs/protocol.md#can-协议)

## 开发与维护

### 构建与验证

- [构建和调试固件、部署工作台](docs/build.md)
- [按改动选择软件测试](docs/software-validation.md)

### 查找实现与维护约定

- [固件控制路径](docs/architecture.md)、[位置估计](docs/position-estimator-source.md)、[伺服数值约定](docs/servo-source.md)、[校准原理](docs/calibration-source.md)
- [板卡引脚、采样时序、内存布局和原理图](docs/hardware-reference.md)
- [工作台的使用场景](desktop/PRODUCT.md)、[界面规范](desktop/DESIGN.md)
- [配图索引与编辑方法](docs/artifacts/README.md)

## 仓库结构

- STM32G431 固件、CubeMX 工程、主机测试和烧录工具见 [phasechord/](phasechord/)。
- 工作台 GUI、CLI、测试、运行资源和台架配置示例见 [desktop/](desktop/)。
- Linux 板卡使用的 CAN FD SDK、示例和测试见 [sdk/](sdk/)。
- 板卡工程源文件见 [hardware/](hardware/)。
- 操作、参考和验收文档见 [docs/](docs/)，配图与原理图阅读版在 [docs/artifacts/](docs/artifacts/)。

源码、测试和资源的具体归属见[仓库结构](docs/repository-structure.md)。
