# 文档配图与编辑源

本目录保存文档共用的技术示意图。每个 `.drawio.svg` 同时包含可显示的 SVG 和嵌入的 draw.io 编辑模型，无需另存一份 `.drawio` 源文件。

## 查找配图

| 配图 | 回答的问题 | 正文 |
| --- | --- | --- |
| [系统接口](system-overview.drawio.svg) | 工作台、板上固件、功率级和外部 CAN 控制端如何连接？ | [项目入口](../../README.md) |
| [固件控制路径](firmware-control-path.drawio.svg) | 哪些工作在前台、ADC/编码器采样中断、提交后外环和独立保护路径中执行？ | [固件控制路径](../architecture.md) |
| [编码器预取与后置外环](encoder-prefetch-timing.drawio.svg) | 异步构建下优先级 1 的 SPI/DMA/TIM3 如何与优先级 2 的 ADC FOC 及后置外环重叠？ | [编码器预取与后置外环](../architecture.md#编码器预取与后置外环) |
| [电流控制环](current-control-loop.drawio.svg) | 齿槽补偿、双时刻角度、负反馈和限压如何衔接？ | [伺服数值约定](../servo-source.md) |
| [串联位置外环](cascade-position-control-loop.drawio.svg) | 串联模式下 1 kHz 位置 P 限速与速度 PI、限幅/限压抗饱和及前馈如何生成 Iq_base？ | [串联外环](../servo-source.md#串联外环) |
| [单外环位置控制](position-control-loop.drawio.svg) | 单外环下 1 kHz 位置/速度误差 PD、限幅积分回算与前馈如何合成 Iq_base？ | [单外环](../servo-source.md#单外环)、[运动参考和限流](../architecture.md#运动参考和限流) |
| [单轴阻抗控制](impedance-control-loop.drawio.svg) | 纯 PD 刚度/阻尼与直接力矩前馈如何在 1 kHz 外环合成为限幅后的 Iq_base？ | [单轴阻抗控制 v1](../impedance-control.md) |
| [位置估计](position-estimation.drawio.svg) | 单圈编码器如何变成多圈位置与两种预测角度？ | [位置估计器](../position-estimator-source.md) |
| [采样与 PWM 时刻](sample-pwm-timing.drawio.svg) | 同步读取、同拍谷底对照中，采样、提交、生效和 PWM 区间中点有何区别？ | [采样与 PWM 时序](../hardware-reference.md#采样与-pwm-时序) |
| [逻辑相序对应](phase-mapping.drawio.svg) | 固件逻辑相、驱动输入与原理图端子如何对应？ | [引脚对应](../hardware-reference.md#引脚对应) |
| [电机使用与验证全流程](phasechord-motor-use-full-workflow.drawio.svg) | 首次上板、基础调试与可选算法对比之间有哪些安全门与范围边界？ | [按任务验证驱动板与电机](../hardware-validation.md#按目的选择任务) |
| [验收阶段边界](op-validation-stages.drawio.svg) | 各阶段对供电、隔离、锁轴和运动空间有何要求？ | [阶段与供电边界](../hardware-validation.md#阶段与供电边界) |
| [校准依赖](op-calibration-dependencies.drawio.svg) | R/L、换相、编码器和齿槽校准有哪些前置条件？ | [校准依赖](../calibration.md#校准依赖) |
| [校准结果生效](op-calibration-result-boundary.drawio.svg) | 单项校准何时更新 RAM，何时人工保存 Flash？ | [复核并保存结果](../calibration.md#复核并保存结果)、[快环与前台分工](../calibration-source.md#快环调用与采样约束) |
| [换机到首次阶跃](op-motor-swap-to-step.drawio.svg) | 备份、配置写入、断电换机与首次阶跃如何衔接？ | [流程与写入边界](../developer-workflow.md#流程与写入边界) |
| [机械辨识](op-mechanics-identification.drawio.svg) | 录波如何形成拟合窗口，并得到共享惯量和两向截距？ | [拟合并复核结果](../mechanics.md#拟合并复核结果) |
| [旧固件实时录波数据流](data-live-trace.drawio.svg) | 旧固件（fw < 5）的采样、发送与工作台接收缓存、显示之间如何分工？ | [实时录波与瞬态测量](../protocol.md#实时录波与瞬态测量)、[瞬态示波与历史 CSV](../../desktop/README.md#瞬态示波与历史-csv) |
| [完整配置应用](data-config-apply.drawio.svg) | 快照、分块上传、应用和读回何时改变生效配置？ | [串口配置传输](../config-format.md#串口配置传输) |
| [双页 Flash 提交](data-config-commit.drawio.svg) | 保存过程中如何保留旧页，加载时如何选择有效记录？ | [Flash 持久化](../config-format.md#flash-持久化) |
| [工作台操作边界](data-workbench-boundaries.drawio.svg) | 状态详情、设备调试、电机音频、波形档案与 CLI 各能执行哪些操作？ | [工作台操作边界](../../desktop/PRODUCT.md#操作边界) |

项目标志为 [`phasechord-logo.svg`](phasechord-logo.svg)，深色底用 [`phasechord-logo-dark.svg`](phasechord-logo-dark.svg)。两者是普通 SVG，文字已转为轮廓，不含 draw.io 模型。

原理图阅读版保存在 [`docs/artifacts/schematics/`](schematics/)，工程源文件在 [`hardware/`](../../hardware/)。工作台硬件引导的[测点配置](../../desktop/assets/hardware_guide/guide.json)和[元件与焊盘对应表](../../desktop/assets/hardware_guide/components.json)来自[无刷板工程](../../hardware/brushless.epro)。板图为二维工程重建，尚未实板核对，接线前须确认实物版本和引脚方向。[板图来源与投影说明](../../desktop/README.md#查看硬件测试引导)记录了对应版本和坐标约定。示意图的单位、范围、简化和操作条件在对应正文中说明。

## 修改配图

修改前，一起安排节点、端口、通道和标签，保留信号方向、分支条件和安全边界。不要用额外折点弥补拥挤布局。

1. 在 [diagrams.net](https://app.diagrams.net/) 或 draw.io 编辑器中打开 `.drawio.svg`，编辑嵌入的模型。也可编辑 SVG 根元素 `content` 属性里的 `mxfile`，但随后必须从模型重新导出可见图形。
2. 保存或导出为 SVG 时保留嵌入的图模型。只改可见 SVG 会使编辑源过时；只改模型会使显示内容过时。导出副本后再替换原文件，避免留下不可显示的草稿。
3. 同步修改引用页的说明和图片替代文本。正文负责解释约束和依据；图中保留模块名、信号、单位和必要条件。复用同一张图时，引用现有文件，不复制素材。

配图样式沿用工作台的[浅暖色工程图册](../../desktop/DESIGN.md#shapes)。普通架构节点使用 8 px 圆角（`arcSize=16`），外层分组容器使用 12 px 圆角（`arcSize=24`）；控制框图和流程矩形不圆角（`rounded=0`），判断、求和等符号保留语义形状。

保持原生 SVG 文字、明确换行和固定连接点，不引入远程字体、外部图片、脚本或 `foreignObject`。节点通常用一至两行，更多解释放在正文。以页面实际显示宽度审阅文字、箭头与留白，不用颜色作为唯一的区分手段。
