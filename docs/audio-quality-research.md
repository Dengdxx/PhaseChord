# 电机音频音质调研

本文保留首次调研的**优化前基线**，文中的“当前”指提交 `ef8837aefc281716866f17353fc1fb337a86bade` 当时的实现。已授权的首批优化与现状结果见[音频音质优化记录](audio-quality-optimization.md)。

调研日期：2026-12-17。仓库基线：`ef8837aefc281716866f17353fc1fb337a86bade`。本轮只查阅资料、核对源码、运行离线测量与主机回归，未修改产品实现、未提交 Git、未对板卡执行动作。本文用于共同决定后续方案，尚未选定实现路线。

用户当前工况为 **2804电机、不锁轴但可以确保不转、从空闲状态发声**。以下围绕该工况研究；“可以确保不转”是用户给定条件，不等于物理锁轴，也没有排除音频引起的微小角度振动。仅有“2804”不能确定厂家、绕组、磁路、R/L或声学特性，本文默认DSP参数和现有电机模型参数都不当作该实物的已测参数。

仓库保存了“M创动力工坊2804 A0”的手册档案，其中Rs=2.55 Ω、Ls=0.86 mH、12N14P，与当前DSP默认R/L一致；该档案明确注明“非本板实测或运行配置”，且尚未确认用户电机正是这一厂家/版本。它可解释默认值背景，不能替代本机参数读回。[2804手册记录](../desktop/assets/motor_profiles/2804-a0.json#L5-L10)，5–10、25–29、70–73、126–129 行。

## 已经摸清楚的部分

音频到达电机之前，已有可以复现的失真：默认上位机 DSP 对 1 kHz、3 kHz 正弦的离线 THD+N 约为 **9.8%**；44.1/48 kHz 降到 16 kHz 时，目标奈奎斯特以上的输入仍能折叠进入通带；固件 16→20 kHz 线性插值在 4 kHz 的基波衰减约 **1.90 dB**，同时出现约 **−19.8 dBc** 的第一折叠镜像。数值的输入、分析窗和适用边界见下文，不能作为实板声学失真指标。

这足以把问题拆成 **数字信号、传输连续性、电流控制、机械声学** 四部分，尚不足以判定哪部分主导目前听到的音质。现有实板验证文档明确记录音频时序、电流纹波、音量和 q/d 轴比较尚无实板数据。[实板验证](hardware-validation.md#音频注入)，173–187 行。

### 证据等级

| 标记 | 本文含义 | 能支持的结论 |
| --- | --- | --- |
| 源码事实 | 当前仓库或固定版本原始源码直接给出的行为 | 算法、协议、状态、调用位置和参数约束 |
| 离线测量 | 主机执行当前产品源码后得到的数据 | 该输入与参数下的数字输出；不包括 ARM 实际时序或声学 |
| 理论估计 | 从采样、控制模型或帧格式推导的结果 | 预算、趋势、理想模型；不是硬件实测上界 |
| 未测硬件 | 需要板卡、电机、夹具和仪器得到的结果 | 本文不为其给出通过结论或确定排序 |

## 现状：端到端链路

| 环节 | 当前行为与参数 | 源码依据 |
| --- | --- | --- |
| 文件解码与混声 | 原生解析 WAV；Windows 用 Media Foundation，Linux 可用 libav，最后尝试系统 `ffmpeg`。原生 WAV 等权平均各声道到单声道；反相声道可能相消。`ffmpeg` 回退输出 PCM16 WAV，未指定目标采样率 | [audio_processor.cpp](https://github.com/Dengdxx/PhaseChord/blob/ef8837aefc281716866f17353fc1fb337a86bade/desktop/src/audio/audio_processor.cpp#L188-L229)，188–229、675–749 行 |
| 上位机采样率变换 | 目标默认 16 kHz；降采样前串联两个同截止频率的二阶 Butterworth LPF，截止为 `0.42 × 输出采样率`，然后 Catmull–Rom 四点插值；插值结果逐样本夹到 `[-1,1]`。同采样率直接返回输入 | [audio_processor.cpp](https://github.com/Dengdxx/PhaseChord/blob/ef8837aefc281716866f17353fc1fb337a86bade/desktop/src/audio/audio_processor.cpp#L139-L185)，139–185 行；[默认参数](https://github.com/Dengdxx/PhaseChord/blob/ef8837aefc281716866f17353fc1fb337a86bade/desktop/src/audio/audio_processor.hpp#L39-L48) |
| 声学预处理 | 二阶 HPF，默认 180 Hz；可选 RL 高架均衡，默认 R=2.55 Ω、L=0.86 mH；二阶 LPF，截止 `min(0.42 × fs, 0.25 × PWM)`；随后文件级峰值/RMS 归一化、2 ms/60 ms 包络限幅、`tanh` 和 ±0.98 夹紧，最后舍入成 PCM16 | [audio_processor.cpp](https://github.com/Dengdxx/PhaseChord/blob/ef8837aefc281716866f17353fc1fb337a86bade/desktop/src/audio/audio_processor.cpp#L770-L838)，770–838 行 |
| 编码与分包 | 默认 IMA-ADPCM，每帧最多 125 样本；可选 PCM8，每帧最多 62 样本。ADPCM 帧带独立初始 predictor/index；PCM8 对 PCM16 加128后右移8位量化。每帧固定 98 字节 ASCII/Base64，含序号和 CRC | [audio_processor.cpp](https://github.com/Dengdxx/PhaseChord/blob/ef8837aefc281716866f17353fc1fb337a86bade/desktop/src/audio/audio_processor.cpp#L850-L885)，850–885 行；[audio_stream_wire.h](../phasechord/src/communication/audio_stream_wire.h#L18-L42)，18–42 行 |
| UART 与喂流 | USART1 921600 baud、8N1。GUI 使用 5 ms `Qt::PreciseTimer`，每次至多发送4帧，参考100 Hz `@`反馈估算水位，目标为容量的75%；该计时器参数不是操作系统调度保证 | [协议](protocol.md#串口命令)，7 行；[tone_controller.cpp](../desktop/src/tone/tone_controller.cpp#L54-L58)，54–58、985–1028 行 |
| 固件解码与缓冲 | 前台解码到 PCM16；1024 样本 SPSC 环形缓冲，256 样本预填充；空间不足时整帧丢弃。序号/接收计数/欠载/丢帧通过反馈可观测 | [audio_stream.hpp](../phasechord/src/motor/audio_stream.hpp#L22-L25)，22–25、138–189 行；[线协议实现](../phasechord/src/communication/audio_stream_wire.c#L113-L146) |
| PWM 节拍播放 | Q16 相位递增，两个输入样本线性插值到 PWM 频率；2 ms 起止/欠载淡出。RMS² 估计与增益步进构成持续限幅；欠载时保持上一样本并退包络，不补回丢失内容 | [audio_stream.hpp](../phasechord/src/motor/audio_stream.hpp#L78-L107)，78–107、209–280 行 |
| 电流控制与调制 | 电压注入进入 d/q 前馈，与电流 PI 输出一起限压并回算积分，再逆 Park、死区补偿、共模居中和最终占空比夹紧；d 轴优先使用电压圆额度 | [servo.cpp](../phasechord/src/motor/servo.cpp#L312-L391)，312–391 行；[数值约定](servo-source.md#调用约定) |
| 功率级、电机与空气 | 电流变化激励机械振动，经安装结构辐射声音；电流环、PWM、磁路和结构都可能改变频响与失真。目前缺少本板同步电流/振动/麦克风数据 | [现有验证边界](hardware-validation.md#音频注入)，173–187 行 |

**空闲发声仍使用电流PI。** `audio start`从idle进入时，`ResetDrive`清零Iq目标，复制由实际配置构建的`startup_servo_`，进入`kTone`并设置`ServoMode::kCurrent`；该对象没有音频专用低带宽，d/q增益仍按配置R/L与`current_bandwidth_hz`生成。每拍使用编码器估计的电角度执行`StepCurrent`，音频作q或d电压前馈；不运行位置外环，也不叠加齿槽补偿。因此当前问题包括“零Iq目标下的电流反馈如何改变注入”，不能将空闲发声理解成开环绕组电压播放。[axis_controller.cpp](../phasechord/src/motor/axis_controller.cpp#L30-L33)，30–33、144–157、1169–1186、1682–1724、1734–1736 行。

GUI 可选与 PWM 同步或 20/16/12/10/8 kHz；固件协议接受 `4000..pwm_hz`，这两个范围不同。默认 PWM 为 20 kHz 时，16 kHz 等流仍会经历固件第二次采样率变换。[tone_view_model.cpp](../desktop/src/tone/tone_view_model.cpp#L60) 与 [TonePage.qml](../desktop/qml/pages/TonePage.qml#L749-L760)；[协议](protocol.md#音频注入)，95 行。

GUI/CLI将同一个`min_hz`同时用于DSP高通和固件纹波预算的最低估计频率；它不是独立的音色旋钮。后续若降低高通或扩展低频，必须同步核算纹波/持续预算，不能让实际低频内容仍按较高`min_hz`估计。默认180 Hz高通、20 kHz PWM下5 kHz低通构成当前主要频带约束，5 kHz是二阶低通的截止点，不是硬频率墙。[GUI参数传递](../desktop/src/tone/tone_controller.cpp#L538-L566)，538–566 行；[CLI参数传递](../desktop/src/cli/cli.cpp#L824-L835)，824–835、884–888 行；[DSP低通](https://github.com/Dengdxx/PhaseChord/blob/ef8837aefc281716866f17353fc1fb337a86bade/desktop/src/audio/audio_processor.cpp#L790-L794)，790–794 行。

## 数字音质机制与离线证据

### 1. 已有滤波没有保证全链路带限

**源码事实。** 降采样前的两个同截止二阶 Butterworth 串联，不等于标准四阶 Butterworth：截止处两级总衰减约6 dB；其过渡带有限，不能将奈奎斯特以上内容完全消除。Catmull–Rom 是局部三次插值，当前实现没有长带限插值核。[滤波系数](https://github.com/Dengdxx/PhaseChord/blob/ef8837aefc281716866f17353fc1fb337a86bade/desktop/src/audio/audio_processor.cpp#L87-L100)，87–100 行；[降采样实现](https://github.com/Dengdxx/PhaseChord/blob/ef8837aefc281716866f17353fc1fb337a86bade/desktop/src/audio/audio_processor.cpp#L148-L185)，148–185 行。

**离线测量。** 输入均为2 s、峰值0.1的单音，输出16 kHz，分析后1 s，表中衰减只测内部 `ResampleCatmullRom`，尚未经过 HPF/RL/最终LPF/归一化/限幅。

| 输入采样率 | 输入频率 | 输出主频 | 主频增益 |
| --- | --- | --- | --- |
| 44.1 kHz | 1 kHz | 1 kHz | −0.003 dB |
| 44.1 kHz | 5 kHz | 5 kHz | −2.063 dB |
| 44.1 kHz | 7 kHz | 7 kHz | −6.996 dB |
| 44.1 kHz | 9 kHz | 7 kHz（折叠） | −14.704 dB |
| 44.1 kHz | 10 kHz | 6 kHz（折叠） | −19.141 dB |
| 44.1 kHz | 12 kHz | 4 kHz（折叠） | −28.728 dB |
| 48 kHz | 9 kHz | 7 kHz（折叠） | −14.092 dB |

等幅1/9/10/12 kHz混合输入、每音峰值0.1时，44.1→16 kHz的内部重采样输出在7/6/4 kHz分别为−14.70/−19.14/−28.72 dBc（以输出1 kHz基波为参考）。继续经过完整DSP、关闭归一化且drive=0.25后，对应值为−24.19/−16.82/−20.03 dBc；后级RL与LPF改变各分量比例。这说明折叠进入通带的内容不能靠一个输出低通恢复成原始高频。[离线数据](../context/audio-quality-research/dsp/dsp_resampling.csv)、[混合输入数据](../context/audio-quality-research/dsp/dsp_composite_aliasing.csv)；这些为当前工作区非版本化实验档案。

**源码事实与数学推导。** 最终LPF之后仍有包络增益变化、`tanh` 和硬夹紧。`tanh(x)=x−x³/3+…`，因此单音会产生奇次谐波，多音会产生互调；超过输出奈奎斯特的分量折叠。更换前级重采样器不能单独消除后级产生的这些分量。[限幅实现](https://github.com/Dengdxx/PhaseChord/blob/ef8837aefc281716866f17353fc1fb337a86bade/desktop/src/audio/audio_processor.cpp#L823-L838)，823–838 行。

### 2. 默认归一化与限幅明显改变波形和动态

默认归一化取峰值目标增益与RMS目标增益中的较大者，增益可达16；不是仅把峰值降到0.90。即使 `normalizePeak=false`，后续 `tanh` 和±0.98夹紧仍然执行；`limiterDrive`最小0.25也不等于完全旁路。[audio_processor.cpp](https://github.com/Dengdxx/PhaseChord/blob/ef8837aefc281716866f17353fc1fb337a86bade/desktop/src/audio/audio_processor.cpp#L807-L838)，807–838 行。

**离线测量设置。** 直接编译当前未修改的 `ProcessAudio` 与线协议codec；Qt 6.12.0、GNU 11.4.0、aarch64 Release。共139行测量记录：6个默认单音、48个电平/参数组合、40个重采样单音、36个codec组合、3个互调组合、2个动态组合和4个混合折叠组合。默认单音输入16 kHz、2 s、峰值0.35；默认180 Hz HPF、RL开启、R=2.55 Ω、L=0.86 mH、PWM=20 kHz、归一化开启、drive=1.6。取1–2 s的矩形相干窗，以最小二乘移除基波；THD+N为剩余全0–8 kHz RMS与基波RMS之比，包含谐波、折叠谐波、DC及PCM16误差，未加听觉权重。

| 输入 | DSP PCM16的THD+N | 主要谐波/互调 | 说明 |
| --- | --- | --- | --- |
| 1 kHz单音 | 9.787% | 3 kHz约−20.20 dBc | 稳态25%样本达到±0.98限值 |
| 3 kHz单音 | 9.721% | 三次谐波9 kHz折叠到7 kHz，约−20.26 dBc | 此时输入和输出同采样率，没有前级降采样 |
| 1 kHz+1.2 kHz，每音峰值0.15 | 三阶IMD=9.788% | 800/1400 Hz互调 | IMD为两互调RMS合成与两基波RMS合成之比 |

同一双音关闭归一化、drive=0.25时三阶IMD约0.257%；但输出电平随之下降，不是等响度候选比较。1 kHz在同一文件内高低幅相差20 dB，默认处理后高低段差约15.07 dB。结果支持“默认DSP会改变音色与动态”，不能直接推出“某个参数听起来最好”。[单音](../context/audio-quality-research/dsp/dsp_tones.csv)、[互调](../context/audio-quality-research/dsp/dsp_intermodulation.csv)、[动态](../context/audio-quality-research/dsp/dsp_dynamics.csv)。

### 3. IMA-ADPCM与PCM8的损失不同

**源码事实。** PCM8是均匀量化；解码后样本间距为256个PCM16计数。当前未加抖动。IMA-ADPCM用4-bit码表示相对predictor的变化，步长随index自适应；每帧首样本保存为精确predictor，后续index沿编码序列传递。它的误差与频率、斜率、瞬态、初始步长和电平有关，不能称为固定“等效N位PCM”。独立初始状态使下一帧不依赖上一帧的解码状态，却不能重建丢失帧的时间内容。[本项目codec](../phasechord/src/communication/audio_stream_wire.c#L45-L145)，45–145 行；[FFmpeg原始IMA解码](https://github.com/FFmpeg/FFmpeg/blob/a969c0ca8ab42e99afa652baf1b724a241893a39/libavcodec/adpcm.c#L483-L506)。

**离线测量。** 以下SNR只比较“codec解码输出”与“送入codec的DSP PCM16”，不把DSP原有失真计入codec误差；取同样1–2 s窗、全0–8 kHz、不加权。

| 默认DSP输入 | IMA-ADPCM codec SNR | PCM8 codec SNR | DSP+ADPCM输出THD+N | DSP+PCM8输出THD+N |
| --- | --- | --- | --- | --- |
| 1 kHz、峰值0.35单音 | 29.49 dB | 50.05 dB | 10.404% | 9.984% |
| 3 kHz、峰值0.35单音 | 21.90 dB | 49.61 dB | 13.730% | 9.771% |

右两列是**DSP+codec数字输出**的THD+N，尚未经过播放器/PWM/电机，不能称为端到端声学THD+N；与左两列的codec直差SNR含义不同。

另直接把PCM16诊断信号送入codec，旁路全部DSP，得到：

| 16 kHz原始PCM诊断输入 | IMA-ADPCM直差SNR | PCM8直差SNR |
| --- | --- | --- |
| 1 kHz，峰值0.35 | 30.82 dB | 41.32 dB |
| 3 kHz，峰值0.35 | 18.88 dB | 41.32 dB |
| 6 kHz，峰值0.35 | 15.84 dB | 42.03 dB |
| 1 kHz，峰值0.02 | 31.48 dB | 16.91 dB |
| 11音合成，峰值0.35 | 21.50 dB | 36.19 dB |
| 11音合成，峰值0.02 | 21.35 dB | 11.49 dB |

11音频率为220/440/660/880/1100/1760/2420/3300/4400/5500/6600 Hz，各幅值按`1/√f`，初相为序号×0.618 rad，总和归一化到所列峰值；分析后1 s。它是诊断信号，不是真人声或音乐评分。**低电平下优势确实反转**，因此不能根据默认DSP后的两个高电平单音直接决定换PCM8。ADPCM在高频与瞬态可能吃亏，PCM8则更受电平影响，必须用实际素材与等输出电平比较。[codec数据](../context/audio-quality-research/dsp/dsp_codecs.csv)、[生成与分析](../context/audio-quality-research/dsp/dsp_measure.py)。

**理论估计。** 理想均匀N位量化、满幅正弦、误差近似均匀且与信号不相关时，`SNR≈6.02N+1.76 dB`，PCM8约49.9 dB，PCM16约98.1 dB；低电平每降低1 dB，固定步长量化的相对SNR通常也降低约1 dB。该式由 `q_rms=Δ/√12` 与满幅正弦RMS推导，假设对相干低电平单音不一定成立，也不适用于直接评价4-bit ADPCM。抖动可把相关量化杂散转成较稳定的噪声，但增加噪声功率；是否值得须结合PWM最小有效电压与机械背景噪声测量。

### 4. 固件线性插值构成第二层频响与镜像

**源码事实。** 播放器只在相邻两个样本之间线性插值，没有额外带限重建滤波器。16 kHz流在20 kHz PWM下的Q16步进为52429，实际源样本消耗频率约16000.061 Hz，误差约3.815 ppm；这与严重音色失真相比属于另一量级的问题，长时水位仍可能受到两端时钟差影响。[audio_stream.hpp](../phasechord/src/motor/audio_stream.hpp#L83-L87)，83–87、225–246 行。

**离线测量设置。** 主机直接执行当前 `AudioStreamPlayer`；输入峰值0.8正弦，持续按125样本补入，水位上限768；排除起音0.2 s，随后拟合2 s，按实际Q16频率拟合基波，无欠载和丢帧。镜像是当前离散实现的有限窗测量，不是连续理想FOH解析公式。

| 16→20 kHz输入频率 | 基波增益 | 第一折叠镜像 | 镜像/基波 |
| --- | --- | --- | --- |
| 1 kHz | −0.113 dB | 约5 kHz | −47.28 dBc |
| 2 kHz | −0.537 dB | 约6 kHz | −35.07 dBc |
| 4 kHz | −1.899 dB | 约8 kHz | −19.83 dBc |
| 6 kHz | −4.616 dB | 接近PWM奈奎斯特，未给可靠独立镜像比 | — |
| 7 kHz | −5.909 dB | 约9 kHz | −4.40 dBc |

低频镜像较弱，高频衰减和镜像较强；电机RL、电流闭环与声学结构还会对它们继续过滤。本表没有测PWM占空比、实际电流或声压，不能把表中镜像比等同可听杂音水平。[播放响应数据](../context/audio-quality-research/firmware/response.csv)、[方法与边界](../context/audio-quality-research/firmware/metadata.json)。

RMS限制估计的是经过包络/增益的**归一化电压样本均方值**，不是直接测电机RMS电流或温度；`rms_alpha≈1/PWM`对应约1 s时间常数，增益步进每秒约2，阈值至少0.04，最低增益默认0.25。持续变化的增益可能影响响度包络，需要独立记录 `rms_gain_q12` 并做长素材比较。[audio_stream.hpp](../phasechord/src/motor/audio_stream.hpp#L91-L97)，91–97、272–280 行。

### 5. DSP、codec和播放器的实际数字组合

将上述默认DSP的1/3 kHz单音输出、其ADPCM/PCM8解码输出，分别直接送入当前`AudioStreamPlayer`（16→20 kHz、幅值1 V、RMS²阈值1、最低增益0.25），持续补样。输出1.8 s，取1–1.5 s矩形窗10000样本，按实际Q16频率最小二乘仅去除基波，统计**全0–10 kHz**无权重残差；6组均无欠载、无丢帧，热增益保持1。

| 原始单音 | DSP→播放器THD+N | DSP→ADPCM→播放器THD+N | DSP→PCM8→播放器THD+N |
| --- | --- | --- | --- |
| 1 kHz | 8.907% | 9.307% | 9.087% |
| 3 kHz | 3.654% | 8.427% | 3.533% |

这里的0–10 kHz窗口与前述DSP的0–8 kHz窗口不同，不能横向当作相同带宽评分。3 kHz残差下降包含线性插值对高频失真分量的衰减及镜像重分布，不代表已丢细节恢复；PCM8组合结果略低也不代表量化改善了原信号。该表说明各阶段误差相互作用且依赖频率，不能从某个单阶段百分比直接判定现场唯一主因。它没有执行真实UART、电流控制/PWM、ARM快环或电机声学。[组合结果](../context/audio-quality-research/firmware/combined_summary.csv)、[完整方法](../context/audio-quality-research/firmware/combined_metadata.json)。

## 传输、实时性与资源预算

### UART容量充足不等于流一定连续

**理论估计。** 98字节帧、8N1的前向串口占用为 `fs/每帧样本数 × 98 × 10` bit/s。反馈走反向，不能把反向26字节/10 ms也加到前向UART占用；前台CPU调度与响应优先级则仍可能影响两端处理。

| 格式与采样率 | 前向线速 | 921600 baud占比 | 每次至多4帧时，持续供给所需平均pump间隔上限 |
| --- | --- | --- | --- |
| IMA-ADPCM，16 kHz | 125.44 kbit/s | 13.61% | 31.25 ms |
| PCM8，16 kHz | 252.90 kbit/s | 27.44% | 15.50 ms |
| IMA-ADPCM，32 kHz | 250.88 kbit/s | 27.22% | 15.625 ms |
| PCM8，32 kHz | 505.81 kbit/s | 54.88% | 7.75 ms |
| 假设新增PCM16，20 kHz、每帧31样本 | 632.26 kbit/s | 68.60% | 6.20 ms |
| 假设新增PCM16，32 kHz、每帧31样本 | 1011.61 kbit/s | 109.77% | 3.875 ms，当前线速不足 |

PCM16两行仅用现有62字节payload作假设预算，当前codec枚举不支持PCM16。32 kHz两行也只是候选预算：只有PWM≥32 kHz时协议才接受，GUI目前没有该选项。5 ms计时器在理想调度下可供当前16 kHz两种codec，长时间实际回调间隔超过上表限值时，平均供给仍会不足；需抓取真实调度、写队列、反馈和水位，不能从标称波特率单独排除欠载。[帧格式](../phasechord/src/communication/audio_stream_wire.h#L18-L42)；[pump实现](../desktop/src/tone/tone_controller.cpp#L1003-L1028)；[计算表](../context/audio-quality-research/firmware/transport.csv)。

**源码事实与理论估计。** GUI `sendAudioFrame`仅检查`QSerialPort::write`返回值是否等于帧长度，没有依据`bytesToWrite`限制积压；这不证明固件已经接收该帧，确认仍依赖反馈。固件512字节RX DMA环在满线速时约5.56 ms写满，单次4帧392字节在线路上约需4.253 ms；这些时间要求结合前台轮询与实际Qt写队列检查。当前没有证据表明现场已经发生积压或覆盖。[serial_session.cpp](../desktop/src/device/serial_session.cpp#L303-L310)，303–310 行；[串口参数](protocol.md#串口命令)，7 行。

16 kHz下，256样本预填充对应16 ms，1024样本容量64 ms，常用768样本水位48 ms；这些是样本时长，不包括解码、预处理、串口排队和机械响应的完整延迟。欠载淡出降低突变，仍会听到内容中断；丢帧与序号处理的真实调度结果需另测。[播放器](../phasechord/src/motor/audio_stream.hpp#L22-L25)，22–25、138–163、250–259 行。

### MCU规格与当前布局是两个层次

ST原始数据手册 DS12589 Rev6：STM32G431为170 MHz Cortex-M4，带FPU/DSP指令；xB型号最多128 KiB Flash，普通SRAM22 KiB、CCM10 KiB。第18页还明确CCM在`0x20005800`有CPU/DMA可用的SBUS别名；“原生`0x10000000`供I/D总线取指”不等于芯片所有CCM地址都无法由DMA访问。[ST数据手册](https://www.st.com/resource/en/datasheet/stm32g431cb.pdf)，1、18 页。

当前链接脚本使用22 KiB普通SRAM、10 KiB原生CCM、124 KiB程序Flash；快环代码占用CCM，音频1024个PCM16样本单数组为2 KiB，活跃播放主体留在Flash。增加FIR tap、缓存或更多音频快环计算，须看最终ELF余量和实板最大ISR时间，不能把170 MHz全部当音频预算。[链接脚本](../phasechord/STM32G431xx_FLASH.ld#L56-L60)，56–60、158–166 行；[播放器布局](../phasechord/src/motor/audio_stream.hpp#L14-L18)，14–18、283 行。

FMAC支持FIR/IIR，但只有256×16-bit局部存储、16×16-bit乘法器、24+2-bit累加器和16-bit输入/输出；它是可研究的定点加速候选，需要滤波器缩放、缓存分配与DMA/快环时序验证。规格本身不证明某个高质量重采样器可以放入现有快环。[ST数据手册](https://www.st.com/resource/en/datasheet/stm32g431cb.pdf)，20–21 页。

## 电流环与电机声学：尚不能跳过的部分

**源码事实。** 电压注入加入PI前馈，但电流反馈仍以目标d=0及正常Iq目标闭环调节。低于电流环带宽的电压扰动会被反馈部分抵消；当前配置默认带宽200 Hz，实际设备配置必须读回。[servo.cpp](../phasechord/src/motor/servo.cpp#L312-L336)，312–336 行；[config_schema.json](../phasechord/src/config/config_schema.json#L137-L145)，137–145 行。

**理论估计。** 静止、无饱和、解耦充分、忽略采样/PWM延迟，绕组 `G(s)=1/(R+Ls)`，当前按带宽生成PI `C(s)=ωc(R+Ls)/s`，则音频电压到电流为 `G/(1+GC)=s/[(R+Ls)(s+ωc)]`。它比纯开环RL多一个低频抑制因子 `f/√(f²+fc²)`。因此桌面只补偿RL不能保证最终电流平直；更不能保证声压平直。延迟、死区、磁饱和、夹紧和旋转侧带会使简化模型偏离实物。[PI增益源码](../phasechord/src/motor/servo.cpp#L85-L88)，85–88 行；[协议明确的模型边界](protocol.md#音频注入)，89、93 行。

**现有平均电机模型的离线补充。** 复用仓库`servo_plant_test.cpp`的锁轴平均模型，R=0.8 Ω、L=1 mH、注入0.5 V，PWM20/40 kHz、带宽200/500/1000 Hz；烧入0.5 s后取0.5 s相干拟合，显式`PHASECHORD_PWM_LATCH_NEXT_PEAK=ON`。36组均维持current+tone、没有限压。以下为20 kHz下Iq基波与纯开环RL估计的比值：

| 频率 | 电流带宽200 Hz | 电流带宽1000 Hz |
| --- | --- | --- |
| 200 Hz | −2.713 dB | −14.178 dB |
| 1 kHz | +0.670 dB | −0.714 dB |
| 4 kHz | +0.674 dB | +2.891 dB |

该模型说明加入离散延迟后，PI对注入可能同时产生低频抑制与其他频段增益，不能仅用无延迟公式概括。它是**current+tone、锁轴平均模型**，不是用户2804、不锁轴、idle audio的实物模型，也未包含真实机械声学；只能辅助解释同一电流PI注入机制。[模型结果](../context/audio-quality-research/model/model-response.csv)、[参数和复现命令](../context/audio-quality-research/model/metadata.json)、[模型驱动](../context/audio-quality-research/model/motor_model_sweep.cpp)、[原有模型](../phasechord/tests/motor/servo_plant_test.cpp)。

q轴与力矩相连，d轴在理想永磁电机中主要改变磁链；本电机的声辐射还取决于磁路、转子/定子结构和固定方式。q轴可能较响也可能更扰动位置，d轴可能有另一套频响与电流限制；**先按相同注入电压比较传递效率，再按相同声压比较失真、电流RMS和角度扰动**，两种实验各自固定比较条件，不能同时要求电压、电流RMS和声压都相等。当前没有可核验的2804非锁轴音频注入声学模型或一手实测研究，因此机械声学仍是明确缺口；不能以电气RL模型替代。[本项目力矩/电流约定](servo-source.md#位置外环)；[现有q/d比较缺口](hardware-validation.md#音频注入)，187 行。

## 一手资料核查

### VESC：可参考机制，不能照搬音质结论

核对官方 `vedderb/bldc` 固定提交 `7af932ac2b411f0f0691defdca4669d2b943fb17`（2026-12-15）。

| 原始实现 | 查明的事实 | 对本项目的含义 |
| --- | --- | --- |
| `mcpwm_foc_play_tone` | 设表频率/电压；不运行时进入CURRENT，Iq/Id设0 | 与空闲发声的零目标电流思路相近，不能据此证明本机安全预算或音量 |
| `MC_AUDIO_TABLE` | 按浮点表位置 `floorf` 取样，累加；电压乘`1.5/Vbus`后沿q方向加到alpha/beta，再限向量幅值 | 是查表取样，未见该处高质量带限重采样；q轴“most volume”是源码注释，未给跨电机测量 |
| `MC_AUDIO_SAMPLED` | 双块`int8_t`样本，`floorf(sample_pos)`取样，按`dt×sample_freq`推进、块结束切换 | 使用PCM8级样本；该分支没有像TABLE分支显式乘`voltage_normalize`，移植前必须核清接口单位 |
| 注入位置 | PI/dq限压与逆Park完成后，在alpha/beta调制向量中叠加并再次限幅 | 与PhaseChord进入dq前馈、共同限压及积分回算的拓扑不同，不能把其电流或饱和行为等同本项目 |

原始链接：[启动与双块供给](https://github.com/vedderb/bldc/blob/7af932ac2b411f0f0691defdca4669d2b943fb17/motor/mcpwm_foc.c#L2183-L2305)、[实际注入路径](https://github.com/vedderb/bldc/blob/7af932ac2b411f0f0691defdca4669d2b943fb17/motor/mcpwm_foc.c#L4695-L4781)。

### 重采样工具的原始契约

| 来源 | 已核实内容 | 取舍与验证边界 |
| --- | --- | --- |
| FFmpeg/libswresample | `swr`为默认引擎，`filter_size`默认32、`phase_shift`默认10；`cutoff`在swr表示6 dB点、soxr表示0 dB点，默认分别0.97/0.91。原始 `resample.c`构建多相窗化sinc滤波器（另有cubic选项），支持Kaiser/Blackman–Nuttall | 可用作上位机带限候选；相同cutoff数字在两引擎含义不同。已有libav解码不代表当前DSP已经用swresample；还要验证构建/分发、延迟与尾部flush |
| SoX | 官方`sox.1`明确quick为cubic，其余为带限插值；high档文档为95%带宽、125 dB rejection。可选minimum/intermediate/linear phase；更窄过渡带会增加计算与瞬态振铃 | 可做离线参考转换和候选比较；文档规格不等于本板或当前工具安装的实测性能。不要默认允许aliasing的`-a`用于当前低采样率听觉带 |
| libsamplerate | 提供sinc、ZOH、linear；官方明确linear/ZOH不带限，调用方负责滤波。分块转换必须保留`SRC_STATE`，不能对连续小块重复`src_simple`；滤波有延迟，峰值可超过输入范围 | 可做浮点上位机候选；需处理真实生成/消费样本数、尾部与余量。不能逐块重置以消除状态，也不能在重采样中每点夹紧当透明处理 |

原始资料：[FFmpeg resampler官方文档](https://ffmpeg.org/ffmpeg-resampler.html)、[FFmpeg固定版本滤波器源码](https://github.com/FFmpeg/FFmpeg/blob/a969c0ca8ab42e99afa652baf1b724a241893a39/libswresample/resample.c#L35-L101)、[SoX官方SourceForge手册原文](https://sourceforge.net/p/sox/code/ci/master/tree/sox.1?format=raw)、[SoX相同手册固定版本](https://github.com/chirlu/sox/blob/42b3557e13e0fe01a83465b672d89faddbe65f49/sox.1#L2606-L2782)、[libsamplerate固定版本API](https://github.com/libsndfile/libsamplerate/blob/0844c208f683527c08ea8a80acc13b398aa9c8bf/docs/api_misc.md#L23-L68)、[FAQ：带限、状态、延迟与峰值](https://github.com/libsndfile/libsamplerate/blob/0844c208f683527c08ea8a80acc13b398aa9c8bf/docs/faq.md)。

**资料可得性。** 以上官方文档、固定源码和ST PDF均成功读取。SoX旧`sox.sourceforge.net/sox.html`、尝试的Stanford具体子页及Microsoft ADPCM概述路径返回404；Analog Devices `MT-001.pdf`连续两次读取超时，未把未读取到的教程当已核实引用。量化公式按本文假设直接推导。libsamplerate `quality.md`自称尚未完成且含旧工具比较，本文只采用其SNR/带宽/速度三个评价维度，不采用该页作当前库优劣排名。[原始quality文档](https://github.com/libsndfile/libsamplerate/blob/0844c208f683527c08ea8a80acc13b398aa9c8bf/docs/quality.md)。

## 竞争候选与取舍：全部待决策

| 候选 | 针对已知机制 | 收益预期与代价 | 决定前必须补的证据 |
| --- | --- | --- | --- |
| 调整上位机动态处理，区分透明限峰与音色压缩 | 归一化、`tanh`、硬夹紧造成的谐波/互调与动态损失 | 可主要留在桌面；弱化压缩会改变响度与峰均比，须保持既有电压/电流预算 | 等输出RMS/峰值的素材比较、THD+N/IMD、短瞬态、完整链路限压与热增益 |
| 替换桌面采样率变换为带限实现 | 输入高频折叠、现有插值与过渡带 | swr、soxr、libsamplerate或固定FIR均可比较；增加依赖、预处理时间或滤波延迟；后级非线性仍需一起核查 | 44.1/48→16/20/32 kHz通带/阻带、脉冲、尾部、耗时与Windows/Linux分发 |
| 比较PCM8、现有ADPCM及其他精度路径 | codec量化与预测误差 | 当前PCM8带宽约ADPCM两倍，单音误差较小；ADPCM低带宽但误差随素材变化；新增PCM16涉及协议与调度 | 人声/音乐/瞬态/低电平/宽带素材、编码前后SNR、包边界、等电平与真实UART余量 |
| 将流采样率对齐PWM，或提高PWM/流采样率 | 消除或减轻第二次插值衰减/镜像 | 20→20 kHz可避开16→20转换；更高PWM可扩展带宽，但改变定时分辨率、采样窗口、开关损耗和快环预算 | 最终ELF、ISR时序、占空比分辨率、电流纹波与声学；不得只凭波特率选32 kHz |
| 固件采用带限多相重建 | 第二次插值的镜像与高频衰减 | 保留低码率流但增加tap、状态和快环计算；FMAC是另一种实现途径，资源/定点行为待验证 | 主机频响/镜像/边界、ARM WCET和抖动、CCM/SRAM余量、欠载行为 |
| 基于实测的q/d与电流/声学均衡 | RL模型与实际电流/机械声压之间的差异 | 有望针对本电机改善有效频段；只补RL或照搬VESC不能代替识别；换注入位置会改变闭环和保护契约 | q/d同电压传递效率、同声压失真与电流热开销分别比较，记录角度扰动；若考虑电流目标注入须单独建模其闭环带宽 |

这些候选可以组合，但测量应每次只改变一个主变量，先保留各阶段数字输出与遥测，再做等响度听评。当前证据不支持直接选定“提高采样率”“更换codec”或“沿某轴注入”作为唯一方案。

## 尚缺证据与复测清单

1. **确认目标与当前现场。** 固定待改善的人声/音乐片段、原始文件、主观症状与期望有效频段；记录电机型号、锁轴/松轴/夹具、母线、R/L/Kt、实际电流带宽、PWM、codec/fs、q/d和幅值。保存原始录音及设备读回，避免混淆不同工况。
2. **完成数字分段比较。** 保存解码mono、重采样输出、各滤波输出、限幅前后PCM16、codec解码输出、PWM节拍归一化电压；补宽带/脉冲/瞬态/低电平/真实素材和跨帧差值。分开测通带、混叠、THD+N、IMD、动态范围与codec误差；候选保持相同RMS或明确记录电平差。
3. **抓取真实传输与调度。** 各平台/codec/fs记录pump实际间隔分布、Qt串口写队列、串口时戳、`@`水位/欠载/丢帧/最后序号/热增益；覆盖窗口繁忙、首尾帧、长素材和短时中断。证明连续性后再归因听感。
4. **同步测电流、控制时序与声音。** 由用户在已确认的台架前提下执行；现有[音频验证](hardware-validation.md#音频注入)以锁轴为前提，不能直接视作当前不锁轴工况的已完成验收。为2804空闲发声单独记录“如何确保不转”，在相同固定方式下先做q/d同电压短单音与频扫，再按同声压比较失真和电流RMS；同步采集麦克风、电流与转子角度，区分绕组/定子振动、转子微动和可听噪声。固定麦克风位置、距离、输入增益和环境，记录背景噪声、限压/热增益、最大ISR与最小提交余量；保存原始时间序列与对齐方法。
5. **共同决定候选与判据。** 按有效频段、允许失真/间断、响度/位置约束、延迟、平台依赖和MCU余量选择最小候选组合；先明确接受标准再实施。电气失真改善与声学改善分开验收，不能用主机测试通过替代实板结论。

## 复现与记录位置

离线实验记录位于当前工作区 `context/audio-quality-research/{dsp,firmware,model,baseline}/`；`context/`已被Git忽略，原始脚本/CSV/JSON/log为**非版本化实验档案**，干净检出不保证包含这些文件。本文收录了关键输入、参数、指标定义与数值；严格复跑应保留该目录或按本文参数重新建立测量驱动。外部下载与PDF文本核对放在 `/tmp/phasechord-audio-research-primary/`，属于临时资料。

当前工作区的复跑入口：

```bash
python3 context/audio-quality-research/dsp/dsp_measure.py
python3 context/audio-quality-research/firmware/measure.py
python3 context/audio-quality-research/firmware/combined_measure.py
```

DSP实际编译当前 `desktop/src/audio/audio_processor.cpp` 及共享MCU codec，主机驱动同时覆盖公开 `ProcessAudio` 和同翻译单元内部 `ResampleCatmullRom`；后者只用于定位单个阶段，未改变产品函数。播放器测量通过 `g++ -std=c++17 -O2 -I phasechord/src` 编译当前头文件，执行结果按实际Q16频率拟合。参数和版本见[DSP记录](../context/audio-quality-research/dsp/dsp_measurements.json)、[播放器记录](../context/audio-quality-research/firmware/metadata.json)。

当前配置基线另在隔离主机构建中显式开启`PHASECHORD_PWM_LATCH_NEXT_PEAK=ON`，`servo`、`servo_runtime`、`tone`、`tone_sequence`、`axis_controller`、`servo_plant`、`command`、`console`、`audio_stream`共9项CTest **9/9通过**。它验证现有软件契约，不代表音质或硬件时序达标。[配置日志](../context/audio-quality-research/baseline/host-configure.log)、[构建日志](../context/audio-quality-research/baseline/host-build.log)、[测试日志](../context/audio-quality-research/baseline/host-ctest.log)。配置/模型编译的完整命令见[模型元数据](../context/audio-quality-research/model/metadata.json)；已构建基线的复跑命令为：

```bash
python3 tools/run_logged.py --log context/audio-quality-research/baseline/host-ctest.log -- ctest --test-dir build/audio-quality-research/host-tests --output-on-failure -R '^(servo|servo_runtime|tone|tone_sequence|axis_controller|servo_plant|command|console|audio_stream)$'
```

现有软件验证表仍写512样本缓冲/128样本预填充，当前源码和协议为1024/256，是文档漂移；本轮只记录，未顺带修改该文档。[software-validation.md](software-validation.md#固件主机测试)，17 行；[当前常量](../phasechord/src/motor/audio_stream.hpp#L22-L25)；[协议](protocol.md#音频注入)，95 行。
