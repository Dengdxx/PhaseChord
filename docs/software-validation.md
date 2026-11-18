# 软件验证记录

记录日期：2026-11-18。对象为 STM32G431CB 单轴完整软件路径；所有实机项目仍待硬件到手执行。

| 检查 | 结果与范围 |
| --- | --- |
| STArmClang 21.1.1 Debug/Release | C/C++17 编译、链接通过；应用位于 124 KiB Flash，配置区独立 |
| 固件主机 CTest（15 组） | 覆盖 ADC 线性窗、校准、前馈限幅回算、轨迹、跟随误差、配置传输及 UART/CAN。上位机工程另跑 11 组测试。 |
| PWM 闭环电机模型 | 合成 R/L、反电势和转动惯量，使用实际轴状态机的 PWM 和量化 ADC、14 位编码器反馈。相同模型下对照电阻前馈开关的 0.25 A 电流阶跃、惯量前馈开关的正反向低速定位。该模型未模拟真实放大器建立时间、栅极死区及芯片实时调度 |
| 配置中断写入 | v1 参数与两表按原布局恢复，新增项取默认值；模拟 v2 全部 133 个擦除/写入点的写前/部分写入故障、迁移中断、重试、CRC 与序号回绕 |
| 数值运行检查 | Windows 主机和 Linux Clang ASan/UBSan 的固件主机测试均为 15/15。模型不模拟功率器件、模拟前端与实时中断 |
| 离线记录与辨识 | 以 20 kHz 电机模型导出正反两个 64 点记录，走通与 P4 相同的记录分析和辨识工具。模型惯量 0.002 kg·m²，估计 0.002049 kg·m²；这组误差仅对应文档中的模型和采集条件。见[演练步骤](hardware-tests/mechanics.md) |
| 开发工具 | 按动作查询真实固件的就绪条件；通过原生 CLI 与固件配置传输实现验证全量备份、写入和读回。单动作标定和 Iq 阶跃的参数、超时、急停及记录用模拟串口验证。 |
| Qt 工作台 | Windows x64、Qt 6.12.0 Widgets、SerialPort、SerialBus 和 Qwt 6.3.0 实际构建并部署，验证设备诊断及波形演示。桌面 CTest 覆盖 CSV 时基、板上记录导出、游标/缩放以及动作匹配和基线/候选切换。真实 USB 通信待实板验证。 |
| 板层静态复核 | 截止检查独立于采集完成；BASEPRI 与字拷贝允许最高优先级抢占；三相 CCR 连续写，中性预装载后才使能 |
| Flash ECC | 单个参数字由 SRAM 读例程访问，不依赖勘误中可能失真的 ECC 地址；另一页有效时回退，实际 NMI/掉电待测 |
| 测试工具 | P0–P6 dry-run 不打开传输；模拟串口/CAN验证心跳、失败清理、记录、表导出与阶段流程 |

Debug 使用 Flash 99716 B、RAM 20824 B；Release 使用 Flash 84876 B、RAM 20936 B。RAM 含 6 KiB 栈和 512 B 链接堆预留；快环不使用动态分配。静态 `.su` 显示命令处理和配置页扫描的嵌套栈合计超过 4 KiB，已扩大为 6 KiB，最终栈水位仍需实测。

```powershell
Push-Location phasechord
cmake --preset Debug
cmake --build --preset Debug
cmake --preset Release
cmake --build --preset Release
Pop-Location
cmake -S phasechord/tests -B phasechord/build/host-tests -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Debug
cmake --build phasechord/build/host-tests
ctest --test-dir phasechord/build/host-tests --output-on-failure
# 上位机构建步骤见 desktop/README.md。
ctest --test-dir build/desktop --output-on-failure
phasechord.exe --cli list
```

[P0–P6 记录](hardware-tests/README.md) 包括上电低电平、时钟、ADC 噪声/增益/极性、SPI 时序、互补死区、PWM 更新边界、COMP 阈值、缺样本关断延迟、闭环动态、校准重复性、Flash 掉电、CAN 错误、频率余量、效率和温升。固件不会自动判定示波器波形或独立位置测量合格，套件将这些结果记为 pending。

配置母线电压不替代实时母线采集；两路向上越限 COMP 不等于全相双向保护。首次实测使用实际电机和台架参数，零值保留为未配置，不由示例推定。
