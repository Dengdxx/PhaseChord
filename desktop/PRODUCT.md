# PhaseChord 电机调试工作台

<!-- impeccable:product-schema 1 -->

## 平台与使用场景

PhaseChord 是使用 C++、Qt Widgets 和 Qwt 的桌面工作台。台架调试人员通过 USB 串口检查 STM32G431 单轴驱动板，也可以用模拟设备和模型录波离线练习。

## 核心任务

- **设备诊断** 的调试向导逐项处理板卡识别、备份、参数读回、校零和相电阻校准。状态详情显示轴状态、采样、保护以及固件报告的首个阻塞原因，可展开原始回复。
- **波形分析** 用于查看串口实时样点、回看上位机缓存和对照录波。基线和候选按动作对齐。可以测量样点与游标间的差值，也可以用 X–Y 图、条形图、直方图和频谱分析所选时间窗。
- **硬件测试引导** 离线展示工程板图与原理图测点，通过区域框选、局部放大和黑、红探头依次落点说明元件、引脚、网络与操作条件。正反面总览保持可见，支持四项场景切换、暂停、继续和重播。板图为工程重建，尚未实板核对；接线前须确认实物版本和引脚方向。[测点配置](assets/hardware_guide/guide.json)、[元件与焊盘对应表](assets/hardware_guide/components.json)

## 操作边界

![GUI 状态查询、校零与测 R、录波起停各有边界；配置写入、save 和其他校准在 CLI，硬件引导与板卡无通信](../docs/artifacts/data-workbench-boundaries.drawio.svg)

[查看原图（SVG，可放大）](../docs/artifacts/data-workbench-boundaries.drawio.svg)

**状态详情** 只查询，不因动作已就绪而启动轴。调试向导在操作者逐项确认后可启动校零和相电阻 R 校准，结果仅在 RAM 生效。配置写入、Flash 保存、其他带电校准和台架试验通过 CLI 执行。**波形分析** 只向板卡发出录波起停请求，不下发运动动作；**硬件测试引导** 只读内置素材，不连接硬件、不发起测试。界面应标明读数来自模拟设备、录波文件或实板。

诊断会话与调试任务轮流独占串口。使用 CLI 或其他串口程序前，先在 GUI 断开连接。[页面与串口调度](src/main.cpp)、[校零与测阻任务](src/commissioning/commissioning.cpp)、[实时会话](src/device/serial_session.cpp)、[离线引导页](src/hardware_guide/hardware_guide_page.cpp)、[CLI 配置应用](src/cli/config.cpp)

操作步骤见[工作台说明](README.md)。
