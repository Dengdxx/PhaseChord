# PhaseChord 单轴伺服工作台

顶部的「设备诊断」页用于检查板卡和动作就绪状态。「波形分析」页用于查看一次已经完成的快环试验。可以在没有板卡时直接加载内置电机模型，两个页面之间切换会保留已经打开的记录。实板逐项诊断需要固件支持 `ready` 查询，旧固件拒绝该查询时，对应动作显示「不支持」。

## 统一入口

双击 `phasechord.exe` 打开设备诊断。在 PowerShell 中可以指定图形页面，或直接运行台架命令：

```powershell
.\phasechord.exe --gui device
.\phasechord.exe --gui wave --trace ".\试验记录\trace.csv"
.\phasechord.exe --cli
.\phasechord.exe --cli list
.\phasechord.exe --cli run P3 --dry-run
.\phasechord.exe --cli identify-mechanics --help
```

`--cli` 单独使用时列出此版本的子命令。子命令的输出、错误和退出码直接返回终端，数据文件的相对路径以调用目录为准。`--gui` 单独使用时打开设备页，已有的 `--wave`、`--trace`、`--demo` 等调用方式继续可用。

P6 默认通过串口执行频率与电流阶跃检查，CAN 验收项记作待测。使用 PCAN-USB 时，在同一条 P6 命令中增加 `--can-interface pcan --can-channel PCAN_USBBUS1`。上位机通过 Qt PeakCAN 的 `usb0` 接口以 500 kbit/s 通信；Windows 实机需安装适配器驱动和 PCAN-Basic。P2–P6 的实机运行仍需提供 `--power`、串口、输出目录及已填写的台架配置。[Qt PeakCAN 接口说明](https://doc.qt.io/qt-6/qtserialbus-peakcan-overview.html)

## 查看或对照波形

1. 选择「波形分析」。第一次打开显示同一电机模型的两轮试验。正、负 0.25 A 阶跃对照电阻前馈关/开；正反定位对照惯量前馈关/开。这里的电流和速度来自固件控制器对模拟 ADC 和量化编码器的反馈。
2. 选择「打开基线」加载自己的 `trace.csv`，或用下拉菜单选择包含 `trace.csv` 的 CLI 试验目录。「叠加候选」可载入另一轮；菜单中也可清除候选。两轮分别读取各自 `result.json` 中的 `info.tick_hz`；裸 CSV 无时基元数据时按 G431 的 170 MHz 解释。
3. 在动作列表选择一次采集，再勾选可见通道。共享时间轴，同单位的信号叠放；占空比是软件命令，位置是单圈机械位置，限幅及故障用离散值显示。基线为实线，候选为虚线。两轮按动作标签和同标签下的采集序号匹配，把各自**首个样点**设为零。命令幅值、载荷和采样分频等条件仍需检查；触发来源未知的板上记录不自动当成相同动作。
4. 在曲线上依次单击两次放置 A、B，Shift + 单击可重新定位 B。游标吸附实际样点，读数表显示各通道、各轮的数值与 B−A；候选窗口外或缺测时显示 `—`。滚轮以鼠标位置缩放时间轴，中键拖动平移，「复位视图」显示整段，「清除游标」释放测量表空间。

已有的 CLI 试验可以直接打开。下列命令假定 Windows 可执行程序所在目录在 PATH 中：

```powershell
phasechord.exe --wave
phasechord.exe --trace build/bench/baseline --candidate build/bench/candidate
phasechord.exe --wave --screenshot waveform.png
```

`--trace`（亦可写作 `--baseline`）和 `--candidate` 均可接 CSV 或目录。既有的 `--demo calibrated|replacement` 选择设备诊断页的模拟场景。

## 板上录波

真实串口被一个会话独占。在「设备诊断」页选择串口、连接，点击「读取板上录波」，选择用于保存的父目录。工作台依次读取 `info`、`status`；当板卡报告 `trace_ready=1` 和 64 点时，再异步逐行读取 `trace get 0..63`。完整读回后创建新的子目录，保存 `trace.csv` 和记录实际时基的 `result.json`，并切到波形页。保留以前的记录；读取中断不会把半次采集作为成功结果显示。

这个入口只读板上的缓存。启动试验、设置记录分频及控制电机仍使用[台架试验工具](../docs/hardware-tests/README.md)。CLI 已经保存了试验时，直接打开其目录即可。默认 20 kHz 下，64 点原速采集首末相距 3.15 ms，分频 16 时为 50.4 ms。界面横轴采用板上触发计时器，不采用 USB 到达时刻。实体 PWM 死区、开关尖峰及比较器关断延迟仍按 [P2](../docs/hardware-tests/P2.md) 用探头测量。

## 构建、测试与部署

Windows 自动构建需要 CMake 3.25+、Ninja、x64 MSVC 开发环境和预装的 Qt **6.12.0** MSVC x64 SDK，需含 Widgets、PrintSupport、Concurrent、SerialPort 和 SerialBus 模块。在 x64 MSVC 开发者 PowerShell 中从仓库根目录执行，将 `$qtPrefix` 改为本机路径。

```powershell
$qtPrefix = "C:/Qt/6.12.0/msvc2022_64"
cmake -S desktop/superbuild -B build/desktop-superbuild -G Ninja "-DCMAKE_PREFIX_PATH=$qtPrefix"
cmake --build build/desktop-superbuild
ctest --test-dir build/desktop --output-on-failure
& "$qtPrefix/bin/windeployqt.exe" --release build/desktop/phasechord.exe
./build/desktop/phasechord.exe --wave
```

首次构建会下载并校验 Qwt **6.3.0** 源码，用该 Qt SDK 的 qmake 和 MSVC 构建 Release 动态库。Qwt 安装在 `build/desktop-superbuild` 下，随后 CMake 配置并构建 `build/desktop`。开发时可继续用 `cmake --build build/desktop-superbuild` 或直接构建 `build/desktop`。换 Qt SDK 时，更新 `$qtPrefix` 并在外层配置命令加 `--fresh`。同时保留多个外层构建时，分别传入 `-DPhaseChordDesktop_BINARY_DIR=<目录>`，为各套依赖使用独立的上位机构建目录。[Qwt 构建说明](https://qwt.sourceforge.io/qwtinstall.html)

已有用同一套 Qt 和编译器构建的 Qwt 6.3.0 时，也可用 `cmake -S desktop -B build/desktop-manual -G Ninja "-DCMAKE_PREFIX_PATH=$qtPrefix" "-DQwt_ROOT=$qwtPrefix" -DCMAKE_BUILD_TYPE=Release` 直接配置，其中 `$qwtPrefix` 为 Qwt 安装根。Windows 安装根应包含头文件、导入库和 DLL。移动或更换 Qt SDK 后重新配置时加 `--fresh`，更换 Qwt 安装根时更新 `Qwt_ROOT` 即可。

GUI 和 CLI 均由同一个 C++ 程序执行。随应用分发 Qt DLL、平台插件、Qwt 动态库以及用于 PCAN 的 canbus/qtpeakcanbus.dll。默认台架配置与中文就绪提示编入 EXE。工作台波形绘制基于 [Qwt 项目](https://qwt.sourceforge.io/)。

在 VS Code 打开仓库根目录后，先按上面的自动构建命令准备 `build/desktop`。然后在 CMake 面板的「项目状态 → 文件夹」选 `desktop`，使用 `Desktop Release` 预设构建 `phasechord`。固件调试请选择 `STM32G431CB Debug (OpenOCD)` 启动配置。

## 演示数据与实现

内置的 [基线](demo/wave-demo.csv) 和 [候选](demo/wave-demo-candidate.csv) 可由仓库现有的平均化 PMSM 模型重现：

```powershell
cmake --build phasechord/build/host-tests --target servo_plant_test
./phasechord/build/host-tests/servo_plant_test.exe --wave-demo desktop/demo/wave-demo.csv desktop/demo/wave-demo-candidate.csv
```

每份含四次 64 点捕获，使用 20 kHz 控制、170 MHz 时间戳。锁轴电流阶跃的采样间隔为 0.1 ms；自由轴的定位目标为 ±0.12 圈，采样间隔为 12.5 ms。候选在相应动作中仅开启电阻或惯量前馈。现有机械辨识 `--trace PATH` 导出演练保持原调用方式。

`SerialSession` 使用 Qt 事件循环按行重组串口数据，一次只发送一个请求；超时后结束会话，断开串口后保留真实串口来源。诊断的模拟设备与真设备复用 JSON 解析和中文原因说明。`wave_data` 负责读取和还原采样时间，`WavePage` 匹配动作并选择通道，`WavePlot` 使用 Qwt 绘图和测量；录波回放不依赖串口会话。
