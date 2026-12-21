# Issue 24 性能优化与验证

本页记录 [Issue 24](https://github.com/Dengdxx/PhaseChord/issues/24) 的实现、同条件对照和尚未完成的验收。各切片独立提交；勾选软件项表示行为回归和对应主机测量已完成，不表示板卡时序验收通过。

实施起点为 `474e249`；各切片比较自身改动前后的同条件产物。Issue 24 历史基线测量环境为 Linux AArch64、GCC 11.4、Qt 6.12.0、Qwt 6.3.0，`Release`、`PHASECHORD_RELEASE=OFF`；画布使用 Qt offscreen 栅格后端。固件使用 ATfE 23.1.0 Release；主机回归按仓库规定使用 Debug。后续 Issue 32 已将上位机迁移至 Qt 6.12.0 Qt Quick + Qt RHI（`QSGGeometryNode` 与软件栅格回退），并行构建会影响耗时，重复工作计数与耗时分别记录。

## 条目状态

| ID | 当前状态 | 验证或剩余工作 |
| --- | --- | --- |
| D01 | 已实现并验证 | 同源同窗复用配对；两轮 COW 修改、主题、手动量程和测量点淘汰回归通过。 |
| D02 | 已实现并验证 | 共用逐行 CSV 解析；类型、复杂引号、跨行、整数精度及错误优先级差分一致。 |
| D03 | 已实现并验证 | 33 ms 合并停机拖动，释放/编辑结束冲刷；即时写回、故障和保留录波回归通过。 |
| D05 | 已实现并验证 | 移动有效游标复用行与单元格；缺测、A/B 差值和 tooltip 回归通过。 |
| D06 | 已实现并验证 | 相同属性/样式短路；主题、新曲线、轴标题及最新值标签字体和颜色回归通过。 |
| D07 | 已实现并验证 | 复用当前 FFT 点数的 Hann 系数和旋转因子；频点、幅值和连续段回归及数值对照通过。 |
| D08 | 已实现并验证 | 同源同窗同参数直方图去重；全通道自动范围、常量、NaN、两轮和来源修改回归通过。 |
| D09 | 已实现并验证 | 裁剪运行窗并保留线宽 padding、前邻点、NaN 和完整历史纵轴；5/10/30 s、停机回看及 DPR1/2 像素对照通过。 |
| D10 | 已实现并验证 | 整数 DPR 缓存当前视口板图；非整数 DPR 沿用直接绘制。DPR1/1.25/1.5/1.75/2、翻面、1280×800 与 720×650 尺寸变化、(0,0) 等父页偏移和定位回归通过；分数 DPR 相位缓存实验因多处 1 像素级严格差分未达全像素一致而撤回。 |
| D11 | 已实现并验证 | 每轮采集复用列访问；表头变化、缺列、分组、回绕和间隙回归通过。 |
| D12 | 已实现并验证 | 一次刷新共用快照和公共预检；每次刷新仍更新真实输入及倒计时。 |
| D13 | 已实现并验证 | 缓存正间隔中位数；保持两轮独立时基，COW 失效与更换录波行为。 |
| D14 | 已实现并验证 | 中位数选择、可选指标共享扫描及 CSV 导出经 `keyView()` 按 UTF-16 有序二分判重；无效类型整项跳过，非有限值按原指标顺序报错，混合 UTF-8/UTF-16 键与 Unicode 列顺序回归通过。 |
| F01 | 已实现并实板对照 | 随 PR #28 原生 CCM 快环将 `PositionEstimator::update`（与 `CommitWindowOpen`）强制内联进 `G431_IO_OnSample`（`.ccmfunc`）；STArmClang 20 kHz `next_peak` 实板 `slot2_estimator`（DWT）由 `1543`（`main`）降至 `754`（CCM 基线）再降至 `532` 周期（较 CCM 基线降 `29.4%`），CCMRAM 占 `9,628 / 10,240 B`（`94.02%`），不占用额外普通 RAM。 |
| F02 | 软件验证通过，待实板 | 空轮询跳过锁；接收、重同步和旋律回归通过，实际中断起始抖动未测。 |
| F03 | 软件验证通过，待实板 | 恰好一周期跳过除法/取余；目标 ELF 确认比较分支绕过 UDIV，调度/回绕/失样回归通过，实际周期及 WCET 未测。 |
| F04 | 软件验证通过，待实板 | `Position::Advance` 对 `[-1, 2)` 增加小步快路径并绕过 `floorf`/`__aeabi_f2lz`；保留 `-1e-10f` roundoff 补偿、有符号零、宽输入/NaN 回退及无轨迹每拍推进，逐位回归与目标反汇编通过，实板外环槽 5 周期未测。 |
| F05 | 软件验证通过，待实板 | 固定配置派生值前移启动；解析导数、起振、相位和扫频终点回归通过，零起振与大幅值速度模式不计算未使用的异常派生值。 |
| F06 | 软件验证通过，待实板 | 32 B 半字节表；全部长度差分、标准 CRC 向量及编解码回归通过，目标周期未测。 |
| F07 | 软件验证通过，待实板 | 推流改用 16 B `G431_StreamSnapshot` 与 `ObserveStream` 投影读取，保留 64 位整圈逐字重试、优先级 0 故障与真实 MOE 补读及完整状态快照；主机对照与 Release ELF 检查通过，实板重试率与总线流量未测。 |
| F08 | 已重构，待 RX 压力基线 | [`console.c`](../phasechord/src/communication/console.c) 已切换为直接寄存器驱动（921600 baud、8 字节 FIFO、`DMA1_Channel4` 512 B 循环 RX 与零中断轮询 `DMA1_Channel5` TX）；仍待实板量化 RX 压力占用、错误恢复与快环余量（历史评估见[HAL 与 LL 使用评估](hal-ll-assessment.md)）。 |
| F09 | 待 Flash 分段基线 | 保存属停机服务（暂停采样且擦写拒绝 MOE 开启）；分开量化擦除、编程等待与软件锁成本后再改会话，保留提交标记及掉电/ECC 恢复。 |
| P01 | 已实现并验证 | 每显示周期计算一次指标，共用谐波基底；完整模型状态、保留样本和最终指标一致。 |
| T01 | 已实现并验证 | 修改源码共用一份 Git patch；新增、重命名、特殊文件名和排除行为回归通过。 |

D04 已撤回，不计入 24 项。用户确认暂时没有台架，先完成软件部分；待实板项保持未验收，本机未连接板卡。F07 推流已由每次尝试整块拷贝 308 B（172 B 板层快照 + 136 B 轴状态）改为 16 B `G431_StreamSnapshot` 加投影字段（含 8 B 整圈逐字读取）；完整 `status` 查询仍保留原快照读取路径，实板重试率与总线流量仍待测量。

15 项桌面、CLI、原型与工具切片的软件分项验证已完成；F01 已随原生 CCM 快环内联完成实板 ABCCBA 对照；F02/F03/F04/F05/F06/F07 共 6 项固件切片的软件回归及 Release ELF 检查已完成，仍待对应专项实板验收；F08/F09 共 2 项需要台架基线后再决定实现。Issue 24 的全部完成条件尚未满足。

## 已取得的同条件结果

| 切片与输入 | 基线 → 优化 | 证据边界 |
| --- | --- | --- |
| D01：每通道 20 万点，1 X × 5 Y，双轮，30 次同窗刷新 | 关闭绘制的接口 p95：24.832 → 0.001 ms；显示视图 p95：991.625 → 0.003 ms，重复画布绘制 30 → 0 次 | 1100 × 720、DPR 1。输入未变时跳过工作；变化窗仍更新和绘制。不是 XY 滚轮手势耗时。 |
| D02：10 万行、20 信号列，独立进程 3 次 | CLI 导入中位：2329.356 → 1700.082 ms；峰值 RSS：308.066 → 186.781 MiB | 同一 CSV，计时止于返回结果析构前；RSS 为探针进程，不是完整工作台。4532 行兼容差分摘要一致。 |
| D03：80 次、25 ms 间隔拖动，30 s 正弦预览窗，3 轮 | 生成次数：80 → 40；累计生成中位：15.903 → 8.101 ms；累计输入处理：151.679 → 56.384 ms | 临时副本计数真实预览构建；不是屏幕呈现或电机响应时间。 |
| D05：8 通道双轮、每轮 1 万点，60 次有效游标更新 | 新插入表格行：960 → 0 | 1000 × 720、DPR 1。绘制耗时受其他负载影响，不以单轮绘制差值宣称稳定收益。 |
| D06：1000 次同数据分析刷新；同状态试转页刷新 | 分析外观计算：1000 → 0 次，169.2 → 47.4 ms；试转属性抛光：9000 → 0 次 | 分析面板探针包含数据更新；试转端到端约 85 ms，未测得稳定耗时收益。最新值标签更新保留既有字体与颜色。 |
| D07：4096 点 × 300 次、512/32 点各 × 2000 次 | 141.94 → 100.10 ms、105.29 → 67.50 ms、5.23 → 3.35 ms；每组系数构建降至 1 次 | 全部频点最大绝对差为 2.22e-16。仅缓存当前 N，载荷为 24N−16 B（4096 点为 98,288 B）；容器容量可能保留曾用最大 N。 |
| D08：4 通道 × 2 轮 × 4096 点、64 分箱、1000 次同源刷新 | 631.5 → 57.5 ms；预热后直方图计算 8000 → 0 次，自动范围扫描 1000 → 0 次 | 缓存最多 8 组；64 分箱约 16.6 KiB，512 分箱约 131 KiB。来源变更清空缓存，窗口或分箱变化重新计算。 |
| D09：30 帧、5 s 运行窗、30.5 s/200 Hz 历史 | 展开点 183,025 → 30,180；Qwt 元数据点 1,098,150 → 181,080；通道生成最低 21.47 → 6.49 ms，元数据最低 4.99 → 0.90 ms | 实际绘制最低 308.3 → 302.1 ms，未宣称绘制收益。每帧仍遍历完整历史求纵轴范围；临时通道点约 585.7 → 96.6 KB，另有 112 B 范围载荷。最终版本与干净 bb98c50 对照：7 种运行/停机/回看状态 × 4 画布 × DPR1/2，共 56 对 PNG 逐像素一致。 |
| D10：100 次/进程 × 7 进程交替取中位数 | 正面局部板图区：DPR1 为 3.67 → 1.09 ms，DPR2 为 6.99 → 2.86 ms | 宽页 64 帧零差异；扩展 5 DPR × 7 状态 × 4 父偏移（140 帧）对比发现分数 DPR 84 帧零差异，但整数 DPR 缓存在窄页局部背面偏移 (2,3)/(3,2) 最右一列存在 246/492 像素差（最大通道差 2）。当前底图缓存增加 888 KiB（DPR1）或 3.47 MiB（DPR2）；非整数 DPR 保持原绘制成本。仅验证 offscreen 栅格后端，真实屏幕/GPU 未测。 |
| D11：10 万行、20 信号列，独立进程 6 轮交替 | GUI 录波加载中位：466.3 → 378.5 ms；峰值 RSS：67.996 → 67.996 MiB | 只包含 wave::load，不含控件或 Qwt 绘制；每轮采集重建栈上固定列访问表。 |
| D12：999 次有效频率编辑刷新，5 轮交替运行 | 快照：6993 → 999 次；公共预检：3996 → 999 次；累计输入处理中位：123.371 → 99.143 ms | 真实音频页面同步刷新，关闭绘制；不包含屏幕呈现。每次刷新重新读取快照，未跨刷新缓存动态状态。 |
| D13：20 万时间戳，200 次同 capture 的手动时基换算 | 累计换算：547.731 → 2.518 ms；重复/缺失间隔和 COW 修改对照一致 | 直接调用生产换算函数，优化值包含首次未命中扫描；不是完整换通道或绘制耗时。 |
| D14：10 万行指标计算与 CSV 导出、10 万个正采样间隔 | 指标计算中位：872.9 → 418.5 ms；中位数选择：1.99 → 0.40 ms；CSV 导出（12/20/60 列稳定序）：1039.0 → 977.5 / 1711.0 → 1597.8 / 6513.5 → 5529.7 ms；12 列变序：1225.2 → 1181.1 ms | 同轮交替对照，结果一致。20 列变序且含中文 UTF-8 键由 1879.2 变为 1912.2 ms（统一转 UTF-16 以保证二分查找顺序一致）。错误兼容回归覆盖内存 Row 中的非有限 Double，混合 UTF-8/UTF-16 键回归覆盖不重复列导出。 |
| F04：5000 万步主机 -O2（steady_small / cross_zero / wide_fallback） | steady_small 480.501 → 301.686 ms；cross_zero 480.902 → 301.667 ms；wide_fallback 481.387 → 573.975 ms；状态位逐位一致 | Linux AArch64、Clang `-O2` 5 轮交替中位数（noinline 边界，不是 STM32 周期）。ATfE 23.1.0 Release（默认峰值锁存）反汇编确认 `[-1, 2)` 绕过 `floorf` 与 `__aeabi_f2lz`；RAM 29352 B 不变，FLASH 113816 → 114240 B。 |
| F05：每场景 200 万步、主机 9 轮交替 | 扫频稳态 32.71 → 30.76 ns/步；速度三角稳态 12.08 → 10.77 ns/步 | 修复零起振及未使用参数溢出后，六组完整校验和仍与基线精确一致。ATfE Release FLASH 113444 → 113728 B，RAM 29296 → 29352 B；这些不是实板周期或动态栈余量。 |
| F06：50 万帧、46 B 载荷 | 主机逐位/半字节/字节表：260.220 / 139.939 / 59.393 ms；表大小：0 / 32 / 512 B；校验和一致 | Linux AArch64、GCC `-O2` 单轮。选用半字节表；这些不是 STM32 目标周期。 |
| F07：20 万次推流采集 | 单次拷贝载荷 308 B → 16 B `G431_StreamSnapshot` + 投影字段（含 8 B 整圈逐字读取）；主机 Debug 92.416 → 15.026 ms | Linux AArch64、主机 Debug（`axis_stream_test --benchmark`）5 轮交替中位数，报文编码逐字节一致。ATfE 23.1.0 Release（默认峰值锁存）RAM 29352 B 不变，FLASH 113728 → 113816 B；不是实板重试率或总线流量。 |
| P01：1500 个模拟显示周期 | 指标调用：3000 → 1500；最终保留 1500 个样本，完整模型状态及指标一致 | Chromium，逐帧让出事件循环，记录脚本累计耗时及 long task；不同轮次耗时单列于日志，不作为板卡证据。 |
| T01：200 个修改源码、5 次 | Git 范围读取中位：1341.700 → 42.657 ms；Git diff 进程：201 → 2 | 只测范围提取，不包括 clang-format 执行；两版返回范围逐项一致。 |
| PR #28 + F01：20 kHz CCM 快环实板对照 | `position-hold` 中位 `isr_cycles`：5268 → 5220 → 4202 → 3933（23.14 µs，-25.3%）；`velocity` 中位：5218 → 5175 → 4157 → 3888（-25.5%）；`deadline_margin` 中位：3722 → 3749 → 4738 → 5000（+34.3%）；全局最小余量均值：2617.0 → 4118.5（+57.4%）；DWT `slot2_estimator`（`hold`）：1543 → 1552 → 754 → 532；`max_irq_cycles`：6385 → 6466 → 5393 → 5137（-19.5%） | STArmClang 21.1.1+st.7、170 MHz、`next_peak`、`encoder_async=true`、板卡 UID `00200059534b500920323932`，按 `main`（`423e3cd`）→ 冷路径剥离（`db4bc0b`）→ 原生 CCM（`3f3e324`）→ F01 + `CommitWindowOpen` 内联四版本 ABCCBA 各测 2 轮 Release（每轮 `hold` 3 s + `velocity` 3 rev/s 3 s，零超期/零故障）+ 1 轮 `Release-profile` DWT（`3f3e324` 与终版 `velocity` DWT 各自触发 1 次校验重读 `par=1`，`spi=0`/`ov=0`）。`FLASH` 终版 `114,820 B / 124 KiB（90.43%）`、`CCMRAM` `9,628 / 10,240 B（94.02%）`、`RAM` `18,272 B / 22 KiB（81.11%）`；尚未完成外部示波器波形与运行时栈水位实测。 |
| `hwchain_ccm`：`TIM3 + DMA2` 硬件链 + 完成中断进 CCM | `position-hold` 中位 `isr_cycles`：3933 → 3135（18.44 µs，较 `main` `-40.49%`）；`velocity` 中位：3888 → 3090（18.18 µs，较 `main` `-40.78%`）；全局峰值 `max_isr_cycles`：5005 → 4192（24.66 µs，较 `main` `-32.86%`）；`deadline_margin` 中位：5000 → 5799（34.11 µs，较 `main` `+55.80%`）；全局最小余量均值 `4041.0`；DWT `max_to_pwm_cycles`（`hold`）：3702 → 2813（16.55 µs）；`max_irq_cycles`：5137 → 4196（24.68 µs） | 同上台架、STArmClang 21.1.1+st.7 与 2 轮 Release + 1 轮 `Release-profile` 同条件扩展第 5/6 阶段实板对照（含 OpenOCD CCM `probe` 2454 字全匹配，Release 与 DWT 全程 `overruns=0`、`spi_errors=0`、`parity_errors=0`）。`Release` 终版 `CCMRAM` `9,816 / 10,240 B（95.86%）`、`RAM` `18,288 B / 22 KiB（81.18%）`、`FLASH` `115,448 B / 124 KiB（90.92%）`；尚未完成外部示波器波形、运行时栈水位与该硬件链版本的 `P2` 故障注入复测。 |

## 复测入口

构建和 SDK 配置见[构建与部署](build.md)。完整输出通过 `tools/run_logged.py` 落盘；本次日志位于本机忽略目录 `build/issue24/logs/`，不随源码发布。

- XY 行为：[wave_xy_plot_test.cpp](../desktop/tests/wave/wave_xy_plot_test.cpp)、[wave_page_test.cpp](../desktop/tests/wave/wave_page_test.cpp)。
- CSV 行为：[native_bench_test.cpp](../desktop/tests/cli/native_bench_test.cpp)、[wave_data_test.cpp](../desktop/tests/wave/wave_data_test.cpp)，以及 `identify_mechanics`、`cli_regressions`。
- 停机预览：[guide_spin_test.cpp](../desktop/tests/hardware_guide/guide_spin_test.cpp)，分项入口 `guide_spin_test --idle-preview -platform offscreen`。
- 游标行为与测量：[wave_plot_test.cpp](../desktop/tests/wave/wave_plot_test.cpp)、[gpu_wave_plot_item.cpp](../desktop/src/wave/gpu_wave_plot_item.cpp)、[measure_live_frame.cpp](../desktop/tools/measure_live_frame.cpp)。构建 `measure_live_frame` 后用 `-platform offscreen` 运行可复测百万点实时帧预算。
- 音频快照与录波时基：[tone_controller_test.cpp](../desktop/tests/tone/tone_controller_test.cpp)、[tone_page_test.cpp](../desktop/tests/tone/tone_page_test.cpp)、[wave_page_test.cpp](../desktop/tests/wave/wave_page_test.cpp)。
- 分析缓存与主题：[wave_analysis_test.cpp](../desktop/tests/wave/wave_analysis_test.cpp)；板图 DPR、翻面与像素对照：[hardware_guide_test.cpp](../desktop/tests/hardware_guide/hardware_guide_test.cpp)。
- 运行窗口：[guide_spin_test.cpp](../desktop/tests/hardware_guide/guide_spin_test.cpp)，分项入口 `guide_spin_test --live-window -platform offscreen`；统计与导出：[cli_regression_test.cpp](../desktop/tests/cli/cli_regression_test.cpp)。
- 参考曲线与位置推进：[reference_curve_test.cpp](../phasechord/tests/motor/reference_curve_test.cpp)、[axis_controller_test.cpp](../phasechord/tests/motor/axis_controller_test.cpp)，包括配置重用、解析导数、连续性、浮点异常检查，以及 `Position::Advance` 逐位对照与无轨迹每拍推进。
- 推流快照：[axis_stream_test.cpp](../phasechord/tests/communication/axis_stream_test.cpp)，覆盖编码等价、跨拍与半字撕裂重试、优先级 0 故障补读和真实 MOE 读取；`--benchmark` 可重现主机采集对照。
- QML 静态检查与布局回归：`workbench_qml_qmllint` 目标与 [workbench_layout_test.cpp](../desktop/tests/shell/workbench_layout_test.cpp)。
- 格式工具：[check_format_test.py](../tools/tests/check_format_test.py)、[format_base_test.py](../tools/tests/format_base_test.py)。

复跑固件主机 Debug 全部 31 项回归、ATfE Release（默认峰值锁存）的[快环 ELF 检查](../phasechord/tools/check_fast_loop.py)以及工具单测 17/17 均通过；仅修改自有 `axis_stream.hpp` 与上位机 [cli.hpp](../desktop/src/cli/cli.hpp) 的增量重编译检查通过。ELF 检查只能证明链接与调用约束，不能证明实际提交余量。时序、采样、保护和 Flash 掉电验收按[实板验证](hardware-validation.md)由用户执行。

Issue 24 阶段桌面全量回归为 52/54。`guide_spin` 和 `workbench_layout` 在干净 `bb98c50` 基线同样失败，分别涉及默认试转窗口和宽屏阻抗页布局；本机 Microsoft YaHei UI 回退为其他字体。停机预览、运行窗口、分析缓存、CSV 回归和板图（含 1.75 DPR 与多尺寸）分项验证通过，未改布局或弱化断言。

## Issue 32 Qt Quick + RHI 架构迁移与实测

[Issue 32](https://github.com/Dengdxx/PhaseChord/issues/32) 将上位机从 Qt Widgets / Qwt / QSS / HTML 原型全量迁移为 Qt 6.12.0 Qt Quick（QML + Qt RHI `QSGGeometryNode` 场景图 + `Software` 栅格回退），保持相同 LGPLv3 Qt 模块边界（`qtbase`、`qtdeclarative`、`qtserialport`、`qtserialbus`）：

- **百万点实时帧基准（Windows Release，`measure_live_frame`，1,000,000 历史样点，`batch=6666`，120 帧）**：
  - 原生 GPU（`api=D3D11`，默认窗口 `1100x720`，`switching=0`，连续 3 轮）：`first-full-frame = 8.467..8.915 ms`，`refresh and paint: p50 = 5.089..5.254 ms / p95 = 6.333..6.729 ms / max = 6.700..14.340 ms`，`ingest through paint: p50 = 16.924..17.303 ms / p95 = 18.448..18.959 ms / max = 19.463..28.031 ms`。
  - 原生 GPU（`api=D3D11`，全屏双源切换 `2240x1051`，`switching=1`）：`first-full-frame = 11.197 ms`，`refresh and paint: p50 = 8.267 ms / p95 = 10.101 ms / max = 11.786 ms`，`ingest through paint: p50 = 20.203 ms / p95 = 22.290 ms / max = 23.561 ms`。
  - 软件栅格回退（`-platform offscreen`，`api=Software`，默认窗口 `1100x720`，`switching=0`）：`first-full-frame = 6.946 ms`，`refresh and paint: p50 = 10.545 ms / p95 = 11.904 ms / max = 12.402 ms`，`ingest through paint: p50 = 22.929 ms / p95 = 24.437 ms / max = 25.552 ms`。
  - 软件栅格回退（`-platform offscreen`，`api=Software`，全屏双源切换 `1920x1080`，`switching=1`）：`first-full-frame = 12.934 ms`，`refresh and paint: p50 = 14.738 ms / p95 = 16.332 ms / max = 18.738 ms`，`ingest through paint: p50 = 27.069 ms / p95 = 29.207 ms / max = 31.147 ms`。
- **整窗交互性能探针（Windows Release，`workbench_layout_test --performance`，均 0 条 QML 警告）**：
  - Software offscreen（3 轮）：`startup-construct: construct = 142..148 ms / ready = 216..220 ms`、`read-only-refresh: 33..35 ms`、`wave-channel-toggle: 13..14 ms`、`spin-button-clicks: 12 ms`、`spin-slider-drag: 15 ms`、`other-tabs-first-open: 82..84 ms`、`all-tabs-roundtrip: 1..2 ms`、`appearance-wheel-drag: 7..9 ms`。
  - 原生 GPU（D3D11）：`startup-construct: construct = 721 ms / ready = 851 ms`、`read-only-refresh: 94 ms`、`wave-channel-toggle: 15 ms`、`spin-button-clicks: 17 ms`、`spin-slider-drag: 60 ms`、`other-tabs-first-open: 121 ms`、`all-tabs-roundtrip: 22 ms`、`appearance-wheel-drag: 33 ms`。
- **Release 专项与门禁回归**：Release `guide_spin_test --idle-preview` / `--live-window`（`-platform offscreen`）及 `phasechord --cli list` / `--gui wave --screenshot` 均通过；Windows `Desktop Debug` 52 项 CTest（Linux 53 项，`workbench_proxy_estop` 仅在 Linux 注册）、`workbench_qml_qmllint`、`build/release-check`（`PHASECHORD_RELEASE=OFF`、`BUILD_TESTING=OFF`）下仅修改 [cli.hpp](../desktop/src/cli/cli.hpp) 的 `check-incremental-build.py` 检查及 `tools/tests` 17 项工具单测均通过（跳过 1 项环境条件用例；以上为 Issue 32 结项时点基线，当前测试清单见[软件验证](software-validation.md)）。
