# 使用 PhaseChord 工作台

工作台可以查询单轴驱动板状态、下载板上录波和对照试验波形。图形界面用于诊断和回放。换机时更新配置、执行校准和开展电机试验，都使用同一程序的命令行入口。没有板卡时，可以试用模拟诊断和内置模型录波。安装或从源码构建见[构建和部署上位机](../docs/build.md#构建和部署上位机)。

## 检查设备和动作就绪状态

1. 启动工作台，打开 **设备诊断**。默认使用 **模拟 · 已标定**，查询结束后 **动作已就绪** 显示 `7 / 7`。选择 **模拟 · 换机待标定**，可看到 `3 / 7`，并查看动作缺少前置条件时的提示。
2. 检查实板时，在 **数据来源** 中选择 **真实串口**，从 **端口** 列表选择 CH343P 对应的串口，再点击 **连接**。如果列表中没有对应端口，检查设备供电、USB 数据线和驱动，再点 **重扫端口**。
3. 连接后，工作台查询一次板卡状态。检查 **轴状态**、**快环采样** 和 **保护状态**。在 **动作就绪** 中选择一项，在 **动作详情** 查看结果。还可以展开 **协议与原始数据**，查看 `info`、`status` 和 `ready` 的回复。
4. **已就绪** 表示固件当次查询通过。若显示 **待处理**，按首个阻塞原因处理，再点 **刷新状态**。旧固件拒绝 `ready` 查询时显示 **不支持**，需按对应动作的前置条件逐项核对。若超时或连接中断，检查串口和固件后重新连接。

串口由一个程序独占。使用命令行工具或其他串口程序前，在 **设备诊断** 中点击 **断开**。接线和串口设置见[固件操作说明](../docs/bringup.md)。

## 查看并对照波形

1. 切换到 **波形分析**。首次进入时会加载两份模型录波。选择 **正向 Iq 阶跃** 或 **反向 Iq 阶跃** 可观察电阻前馈的效果，选择 **正向定位** 或 **反向定位** 可观察惯量前馈的效果。点击 **模型演示** 可再次加载这组录波。
2. 点击 **打开基线** 选择 CSV。要打开含 `trace.csv` 的试验目录，从按钮右侧的菜单选择 **打开 CLI 试验目录…**。加载另一轮时使用 **叠加候选**，取消对照时从该按钮的菜单选择 **清除候选**。
3. 在 **动作** 中选一次采集，再勾选 **可见通道**。同单位、同类型的通道画在同一分图，所有分图共用时间轴。基线是实线，候选是虚线。
4. 在曲线上依次单击两次放置 A、B。按住 Shift 单击可重设 B。游标吸附到实际样点，读数表显示两轮的通道值和 B − A。若游标落在某轮的时间范围外，或最近样点缺测，该项显示 `—`。
5. 使用滚轮以鼠标位置为中心缩放时间轴，中键拖动可平移。点击 **复位视图** 查看整段，点击 **清除游标** 隐藏读数。

工作台按动作标签和同标签下的采集序号匹配两轮，分别以各自首个样点为零。比较前应核对命令幅值、载荷和采样分频。板上下载的录波缺少触发动作信息，无法自动参与叠加。

打开试验目录或其中的 `trace.csv` 时，工作台使用同目录 `result.json` 中的 `info.tick_hz`。如果没有时基元数据，按 G431 的 170 MHz 解释，并在界面上显示所用的缺省频率。占空比通道表示软件下发的指令，位置通道表示单圈机械位置，故障和限幅按离散值显示。

## 读取板上录波

1. 先在板卡上完成一次录波。可按[换机与试验流程](../docs/developer-workflow.md)执行限时电流阶跃，或使用[串口录波命令](../docs/bringup.md#读取采样与录波)。若命令行试验已保存 `trace.csv`，可直接在波形页打开试验目录。
2. 在 **设备诊断** 中连接真实串口，等待状态查询结束。点击 **读取板上录波**，选择一个已有的父目录。
3. 工作台检查板卡时基以及 `trace_ready=1`、`trace_count=64`，再逐点读出缓存。成功后会新建 `board-trace-*` 子目录，保存 `trace.csv` 和 `result.json`，并切换到 **波形分析**。若提示录波未完成，待固件报告采集完成后再读。读取中断时重新连接并重试。

下载只读取已完成的缓存。波形时间来自板上计数器。对 20 kHz 的 64 点记录，采样分频为 1 时，首末样点相距 3.15 ms，分频为 16 时相距 50.4 ms。测量门极死区、开关尖峰和比较器关断延迟需要示波器与合适的探头。见[硬件测量与验证](../docs/hardware-validation.md)。

## 从终端启动或运行试验

以下 PowerShell 命令在 `phasechord.exe` 所在目录执行。相对路径以运行命令的目录为准。截图命令会覆盖同名 PNG，需保留现有文件时请换一个文件名。

```powershell
.\phasechord.exe --gui device --demo replacement
.\phasechord.exe --gui wave --screenshot waveform.png
.\phasechord.exe --cli
.\phasechord.exe --cli trial cal --help
.\phasechord.exe --cli trial cal r --timeout-s 20 --dry-run
```

第二条命令将模型波形页保存到 `waveform.png` 后退出。要打开自己的录波，使用 `--trace PATH`（也可写作 `--baseline PATH`），需要对照时再加 `--candidate PATH`。路径可以是 CSV 或试验目录。已有的 `--wave` 仍可直接打开波形页。

`--cli` 必须是首个参数，单独使用会列出子命令。示例中的 `--dry-run` 会打印测阻试验的参数和 `No transport opened.`，不会连接设备。

| 任务 | 子命令 | 用法 |
| --- | --- | --- |
| 查找串口，读取设备和动作状态 | `ports`、`doctor` | [换机与试验流程](../docs/developer-workflow.md) |
| 备份、比较、恢复或为换机准备配置 | `config backup`、`config diff`、`config restore`、`config swap` | [换机与试验流程](../docs/developer-workflow.md) |
| 发送单条查询或配置命令 | `command` | [固件操作说明](../docs/bringup.md) |
| 执行单项校准或 Iq 阶跃 | `trial cal`、`trial iq-step` | [换机与试验流程](../docs/developer-workflow.md) |
| 查看或执行台架验收阶段 | `list`、`run` | [准备并运行阶段](../docs/hardware-validation.md#准备并运行阶段) |
| 在关桥状态下记录轴状态、计算电流采样增益 | `capture`、`gain` | [P1 电流采样与编码器](../docs/hardware-validation.md#p1-电流采样与编码器) |
| 计算录波指标 | `analyze` | [阅读结果和记录实测证据](../docs/hardware-validation.md#阅读结果和记录实测证据) |
| 比较两轮同一动作 | `compare` | [换机与试验流程](../docs/developer-workflow.md) |
| 从录波估算惯量与摩擦 | `identify-mechanics` | [机械辨识](../docs/mechanics.md) |

## 维护录波演示

[基线](demo/wave-demo.csv)和[候选](demo/wave-demo-candidate.csv)各含四次 64 点采集。模型的控制频率为 20 kHz，时基为 170 MHz。锁轴时进行 ±0.25 A 电流阶跃，采样间隔为 0.1 ms。轴可自由转动时使用 ±0.12 圈定位目标，采样间隔为 12.5 ms。候选仅在对应动作中开启电阻或惯量前馈。

要重新生成这两份 CSV，先配置[固件主机测试](../docs/build.md#运行固件主机测试)，再从仓库根目录运行以下命令。命令会覆盖演示 CSV，执行前确认已保存需要保留的修改。更新后重新构建上位机，将 CSV 编入程序。

```powershell
cmake --build phasechord/build/host-tests --target servo_plant_test
.\phasechord\build\host-tests\servo_plant_test.exe --wave-demo desktop/demo/wave-demo.csv desktop/demo/wave-demo-candidate.csv
```

[串口会话](serial_session.cpp)一次发送一个请求，按行解析回复。模拟场景复用相同的解析流程。[波形读取](wave_data.cpp)按板上计数还原时间，[波形页面](wave_page.cpp)负责匹配两轮动作和选择通道，[波形绘制](wave_plot.cpp)通过 Qwt 实现。修改页面或数据格式后，运行[工作台测试](../docs/software-validation.md#工作台测试)。
