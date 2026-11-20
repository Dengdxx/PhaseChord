# PhaseChord FOC

PhaseChord 的 FOC 固件运行在 STM32G431CBU6 上，支持单台电机的电流、位置和速度控制，可通过 UART 或 CAN 通信。Qt 工作台用于设备诊断、实时示波和录波回放，命令行工具用于配置、标定和台架试验。

当前的验证覆盖固件构建、主机模型和工作台测试。实板验证仍待执行。

## 使用设备

### 离线试用

- [使用工作台检查设备和对照波形](desktop/README.md)，也可用内置模拟设备离线练习。
- [用模型录波演练惯量和摩擦辨识](docs/mechanics.md#用模型录波演练)，对照模型给出的波形和拟合值。

### 连接板卡与开展试验

- [连接板卡并查询固件](docs/bringup.md)，确认空闲状态、采样和动作就绪情况。
- [分阶段验证驱动板](docs/hardware-validation.md)，按 P0 到 P6 检查采样、保护和运动并记录实测结果。
- [校准单轴电机](docs/calibration.md)，测量电流零偏、R/L 和换相参数，按需生成补偿表。
- [从更换电机到第一次电流阶跃](docs/developer-workflow.md)，备份配置并记录正、负方向的试验。
- [设置机械参考和运动限位](docs/bringup.md#使用运动限位)，检查位置模式就绪状态和跟随误差。
- [从实测录波估算电机轴惯量与摩擦](docs/mechanics.md)，录制正反向运动并复核拟合结果。

### 查阅参数与通信协议

- [查询配置键和单位](docs/config-format.md#标量顺序与单位)和 [Flash 记录布局](docs/config-format.md#flash-记录布局)。
- [查阅串口命令](docs/bringup.md#串口命令)和 [CAN 帧格式](docs/bringup.md#can-协议)。

## 开发与维护

### 构建与验证

- [构建、测试和调试 PhaseChord](docs/build.md)，包括固件烧录、上位机部署和 VS Code 配置。
- [按改动选择软件测试](docs/software-validation.md)，查找固件、通信和工作台的验证方法。

### 查找实现与维护约定

- [从电流指令追踪固件控制路径](docs/architecture.md)，查找 Iq 指令斜坡的修改点和测试。
- [查阅板卡配置和原理图](docs/hardware-reference.md)，包括引脚、采样时序、内存布局和 CubeMX 再生成。
- [了解工作台的使用场景](desktop/PRODUCT.md)和[界面规范](desktop/DESIGN.md)。

## 仓库结构

- STM32G431 固件、CubeMX 工程、主机测试和烧录脚本见 [phasechord/](phasechord/)。
- 工作台 GUI、CLI 和测试见 [desktop/](desktop/)。
- 台架配置示例和中文诊断提示见 [host/](host/)。
- 操作、参考和验收文档见 [docs/](docs/)。
