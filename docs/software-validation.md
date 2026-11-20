# 验证软件改动

先构建改动涉及的工程，再从下表选择测试。CTest 报告所有选中的测试通过，表示本次主机检查通过。工具链、构建命令和全量测试见[构建、测试和调试 PhaseChord](build.md)。

## 固件主机测试

测试使用本机编译器，入口为 [`phasechord/tests/CMakeLists.txt`](../phasechord/tests/CMakeLists.txt)。例如，修改参数格式或分块传输后，从仓库根目录运行对应的两组测试。

```powershell
ctest --test-dir phasechord/build/host-tests -R '^(config|config_transfer)$' --output-on-failure --no-tests=error
```

| 改动范围 | CTest 名称 | 检查内容 |
| --- | --- | --- |
| 位置估计 | `position_estimator` | 跨圈、方向、编码器校正、无效输入、PLL 和双时刻预测 |
| 伺服数值 | `servo`、`servo_runtime` | 电流和位置控制、限幅、前馈、实际周期与死区补偿 |
| 校准 | `calibration` | R/L、换相、编码器、齿槽及失败退出 |
| 轴状态与运动 | `axis_controller` | 启动、超时、故障锁存、停机、轨迹、软限位和 Iq 斜坡 |
| 测量与时序 | `measurement`、`pwm_timing` | 电流线性窗、编码器解析、PWM 频率、死区及采样窗口计算 |
| 参数和录波 | `config`、`config_transfer`、`trace` | 配置格式、旧版迁移、模拟擦写中断、录波触发、分频和实时帧 |
| 通信 | `command`、`console`、`can_protocol`、`can_transport` | 命令解析、串口及 CAN 协议和传输 |
| 闭环模型 | `servo_plant` | 用控制器的 PWM 驱动电机模型，检查电流阶跃和正反定位 |

闭环模型包含绕组 R/L、反电势和转动惯量，向控制器提供模拟 ADC 和量化编码器反馈。电阻前馈和惯量前馈可以在相同模型下对照。导出并分析模型录波的步骤见[惯量与摩擦辨识](mechanics.md#用模型录波演练)。

## 工作台测试

测试入口为 [`desktop/CMakeLists.txt`](../desktop/CMakeLists.txt)。`bench_stages` 使用模拟串口和 CAN 执行 P0 至 P6，检查状态变化、超时和输出文件。`workbench_gui_wave` 在离屏 Qt 环境打开波形入口并截图。

| 改动范围 | CTest 名称 | 检查内容 |
| --- | --- | --- |
| 波形数据和界面 | `wave_data`、`wave_export`、`wave_plot`、`wave_page`、`workbench_gui_wave` | 实时帧解码、滚动示波、录波读写、时基和游标 |
| 自定义配色 | `appearance`、`workbench_gui_appearance`、`wave_plot` | 外观页入口、色轮、色阶、配色保存和换色后的波形视图 |
| CLI 和台架流程 | `workbench_cli`、`native_bench`、`bench_stages`、`cli_regressions` | 命令入口、阶段流程、模拟传输、停机和异常处理 |
| 配置和辨识 | `config_workflow`、`identify_mechanics` | 配置备份、恢复、应用后读回和离线辨识 |

要核对现场执行计划，可用 `phasechord.exe --cli run P0 --dry-run`。将 `P0` 替换为实际阶段。命令列出台架待取的证据，不连接设备。[分阶段验证驱动板](hardware-validation.md)

## 实板检查

改动涉及外设、采样时序、调试路径或保护时，用仪表检查实际电平、门极波形、采样窗口和关断延迟。闭环及补偿改动还需测量实际轴运动与电流。修改参数持久化时，按受控断电步骤验证 Flash 和启动状态。各阶段的实板检查仍待执行。[实板操作与验收](hardware-validation.md)
