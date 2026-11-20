# 从更换电机到第一次电流阶跃

本流程从一块已验收的驱动板和可读取的旧配置开始。新板或改过的采样电路需先检查上电电平、采样和保护。更改相线或编码器装配后，重新核对相序和换相关系。[实板验证](hardware-validation.md)

示例用 PowerShell，从仓库根目录运行。将 `phasechord.exe` 所在目录加入 `PATH`，并关闭其他程序中的串口会话。发现端口后，把后续命令中的 `COM5` 换成实际端口。[构建和部署上位机](build.md#构建和部署上位机)

## 读取设备和就绪状态

```powershell
phasechord.exe --cli ports
phasechord.exe --cli doctor --port COM5
phasechord.exe --cli doctor --port COM5 --for current --json
```

`ports` 只列举系统串口。`doctor` 显示板卡 UID、输出状态、故障号和各动作的就绪结果。固件每次报告第一个阻塞原因，处理后可重查。例如，电流模式就绪、位置模式报告 `torque_constant` 时，可以先调电流环，再测量峰值相电流口径的 Kt。查询期间工具不向轴发心跳。指定 `--for` 时，动作未就绪或固件不支持按动作查询，命令返回 1。完整的就绪查询和配置传输要求固件协议 v3。

## 备份与换机

1. 在轴空闲、关桥时备份板上 RAM 的有效配置，并预览换机后的差异。备份含板卡 UID、64 个标量和两张 256 点表，也可附电机与装配备注。用新的文件名保存备份。

   ```powershell
   phasechord.exe --cli config backup before.json --port COM5 --motor "原电机"
   phasechord.exe --cli config swap --port COM5 --motor "新电机"
   ```

2. 核对预览。换机配置保留本板的电流标定、ADC 窗口和 PWM 等板级值，换相有效位、补偿表、限流和运动参数回到默认值。供电条件变更后，应重新测量并填写 `bus_voltage_v`。若已知极对数，用 `--pole-pairs` 指定。若有同型号、同单位口径的备份，用 `--motor-from KNOWN_MOTOR.json` 复用极对数、相电阻、相电感和 Kt，两种方式任选其一。
3. 加 `--apply` 写入 RAM。`--backup` 指定另一个新文件，保存写入前的配置。等输出中 `applied` 和 `readback_verified` 均为 `true` 后，在空闲、关桥时执行 `save`。收到 `"ok": true` 后切断电源，再更换电机或编码器。未保存时重启会加载 Flash 中的配置。保存会中断编码器跟踪，使用软行程限位时需重新建立机械参考。

   ```powershell
   phasechord.exe --cli config swap --port COM5 --motor "新电机" --backup swap-backup.json --apply
   phasechord.exe --cli command --port COM5 save
   ```

回到原装配时，用 `phasechord.exe --cli config restore before.json --port COM5` 预览差异，确认电机与编码器安装位置都对应这份备份，再加 `--apply` 写回。恢复要求板卡 UID 一致。只比较两个文件时，执行 `phasechord.exe --cli config diff before.json after.json`。如果上传中断，在恢复连接后发送 `cfg abort` 清除未应用的暂存数据，重新备份以核对当前生效的配置。

## 校准新装配

1. 确认功率级关桥且实际零电流，再执行 `zero`。填写实测母线电压、适合本次装配的电流和过流限值、校准激励、极对数。
2. 相参数未知时，先执行 `trial cal r`，再执行 `trial cal l`。具体装夹与参数要求见[单轴校准](calibration.md)。
3. 允许轴在安全范围内扫转时，执行 `trial cal commutation` 建立方向与换相偏置。若需要编码器周期修正表，可改用 `trial cal encoder`，它会同时建立换相关系。等待结果在 RAM 生效，再次运行 `doctor --for current`，确认电流模式就绪。

可先离线检查试验参数格式。以下命令均应打印 `No transport opened.`。

```powershell
phasechord.exe --cli trial cal r --timeout-s 20 --dry-run
phasechord.exe --cli trial iq-step --amps -0.1 --hold-s 0.5 --timeout-s 2 --max-iq-error-a 0.02 --max-id-a 0.03 --dry-run
```

## 记录正、负方向的电流阶跃

实机试验前，用适合预期力矩的夹具锁住电机轴，并准备可独立切断功率级电源的装置。用本次装配实测值选择阶跃电流及验收阈值。带电命令使用 `--port COM5 --power --out RUN_DIR`，每次指定一个新目录。校准的 `--timeout-s` 限制等待标定完成的时间，电流阶跃的同名参数限制受控停机等待时间。

1. 用 `trial iq-step` 分别执行正、负电流阶跃。将幅值填入 `--amps`，保持时间填入 `--hold-s`，并分别用 `--max-iq-error-a`、`--max-id-a` 指定 Iq 误差和 Id 峰值上限。`--trace-decimation` 请求采样分频，取 1～500 的整数，默认为 16。实时串口录波的实际分频至少为 400。旧固件的保持时间须覆盖板上 64 点采集。
2. 工具先检查零电流基线，再触发阶跃和录波，保持期间发送心跳，最后请求停机。确认轴回到 `idle`、PWM 关闭，再检查 `result.json` 中的电流误差、Id 峰值、限幅及截止余量。
3. 查看 `trace.csv` 或在工作台的 **波形分析** 中打开试验目录。报告中的 10%～90% 上升时间按跨过两个阈值的样本线性插值。进入容差带的时间从首点起算，要求末尾至少三个样本保持在容差带内。未捕获完整上升沿、稳定区间或采样分辨率不足时，对应值为 `null`。实时采集的实际分频与丢样数可在 `result.json` 的 `trace_actions` 查看。

若要比较两轮试验，保持阶跃方向和测试条件一致。以下示例比较负向动作，正向动作使用 `iq_positive`。

```powershell
phasechord.exe --cli compare build/bench/baseline build/bench/candidate --action-label iq_negative
```

需将当前配置保留到下次上电时，在空闲、关桥后执行 `save`。接下来若要调位置环，先测量 Kt 并设置力矩和速度限值，再进行正反向位置验证。电流环和位置保持通过验收后，可以标定齿槽补偿或用定位录波估算惯量与摩擦。[位置与速度验证](hardware-validation.md#p4-位置与速度)、[机械辨识](mechanics.md)
