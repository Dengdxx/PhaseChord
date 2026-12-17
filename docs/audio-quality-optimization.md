# 首批音频音质优化记录

日期：2026-12-17；对照基线：`ef8837aefc281716866f17353fc1fb337a86bade`。背景与硬件证据边界见[优化前调研](audio-quality-research.md)。

本次只优化上位机DSP、重采样与流预处理：正常电平保留线性，默认drive改为1；沿用文件级峰值/RMS统一增益，采用2 ms反向预视、60 ms释放，仅在包络超过0.98时降增益；`ToneController` 将解码、DSP 与分包移入后台线程，支持取消及单条流参数缓存复用。采样率、固件、codec和界面布局沿用原方案。[DSP实现](../desktop/src/audio/audio_processor.cpp#L890-L1005)、[默认参数](../desktop/src/audio/audio_processor.hpp#L39-L49)、[后台预处理](../desktop/src/tone/tone_controller.cpp#L592-L728)。

重采样改为Kaiser窗（`beta=9.0`）带限sinc，基准半宽40并按降采样比例扩展，有理相位数不超过512时精确查表、端点延拓数组与4路展开点积加速，核表超过64 MiB时返回空PCM。[重采样实现](../desktop/src/audio/audio_processor.cpp#L223-L324)、[接口约束](../desktop/src/audio/audio_processor.hpp#L69-L75)。

| 离线指标 | 优化前 | 当前 |
| --- | --- | --- |
| 16 kHz，1 kHz单音THD+N | 9.787% | 0.001211% |
| 16 kHz，3 kHz单音THD+N | 9.721% | 0.000931% |
| 1/1.2 kHz双音三阶IMD | 9.788% | 0.000365% |
| 曲内输入20 dB高低动态差 | 15.075 dB | 20.001 dB |
| 48→16 kHz内部重采样，9 kHz折叠到7 kHz增益 | −14.092 dB | −89.314 dB |
| 48→16 kHz内部重采样，5 kHz通带增益 | −2.082 dB | −0.000113 dB |

以上为合入前 Blackman 半宽 80 版实际`ProcessAudio`及其重采样函数的主机输出，无听觉加权；单音峰值0.35、双音每音峰值0.15，2 s输入取后1 s，THD+N统计0–8 kHz。单音、双音和曲内动态均使用各版默认drive：基线1.6、当前1.0；动态输入高低峰值0.3/0.03。重采样单音峰值0.1，只测重采样阶段。[基线数据](../context/audio-quality-research/dsp/dsp_measurements.json)、[当前数据](../context/audio-quality-optimization/dsp/dsp_measurements.json)。

默认16 kHz、1 kHz单音的输出RMS由0.77465降到0.62276，约低1.9 dB；指标改善不等于同响度听评通过。限幅只保证采样峰值，不保证重建波形的true peak，2804不锁轴、确保不转的空闲发声听感仍待实测。

Blackman 半宽 80 版在 ARM64 Linux `-O3` 主机单次轻并发测量下，600 s、44.1 kHz 单声道素材的实际 `ProcessAudio` 耗时由 1.48 s 增至 9.81 s（包含重采样与 DSP，不含文件解码；不能用于推断固件 ISR 性能）。[性能记录](../context/audio-quality-optimization/perf/performance.json)。

本次完整desktop回归初跑52/55通过：音频测试宏传递问题与`guide_spin`、`workbench_layout`两个布局失败在精确HEAD基线重现；音频测试的libav宏传递已修复，两个既有布局失败仍保留。不能宣称完整55项全绿。[完整回归日志](../context/audio-quality-optimization/desktop-ctest.log)。

修复后`audio_processor`、`tone_controller`、`tone_page`、`cli_regressions`四项相关回归4/4通过，真实头文件增量重编译检查通过；改动行格式检查与`git diff --check`也通过。[音频回归日志](../context/audio-quality-optimization/desktop-audio-ctest.log)、[增量检查日志](../context/audio-quality-optimization/desktop-incremental.log)。

合入 dx（`d3010e7`，Windows x64 MSVC）并改为 Kaiser（`beta=9.0`、半宽 40）及后台异步预处理后：`Desktop Debug` 下 `audio_processor`（48→16 kHz 1 kHz THD+N 0.001105%、16 kHz 1 kHz 0.001211%、9 kHz 折叠 −79.02 dBc）、`tone_controller`（含异步取消与缓存复用）、`tone_page`、`cli_regressions` 4/4 通过，`workbench_gui_tone`、`desktop_incremental_build` 2/2 通过；`Desktop Release` 构建与打包冒烟通过，dx MSVC `/O2` 下 600 s 44.1→16 kHz `ProcessAudio` 实测耗时 1.065 s（180 s 为 0.322 s），改动行格式与 `git diff --check` 通过。[dx 构建日志](../context/audio-quality-optimization/dx-opt2-debug-build.log)、[dx 音频回归](../context/audio-quality-optimization/dx-opt2-audio-ctest.log)、[dx 补充回归](../context/audio-quality-optimization/dx-opt2-extra-ctest.log)、[dx Release 检查](../context/audio-quality-optimization/dx-release-check.log)、[dx 性能日志](../context/audio-quality-optimization/dx-perf.log)。

二期继续完成三项通用音质升级与端到端无损 `AUDIO_CODEC_PCM16`：（1）PWM 对齐 1:1 播放：固件 `StepActive()` 在 `phase_q16_ == 0U` 时跳过线性插值，`TonePage` 默认 `跟随 PWM` 并新增 `20000 Hz`，CLI 新增 `--sample-hz pwm`；（2）按板卡实测 `current_bandwidth_hz` 在 `ProcessAudio` 施加 `<= +6 dB` 有界一阶低架补偿（`MakeCurrentLoopShelf` 并纳入缓存键）；（3）`PCM-8` 增加 `xorshift32` TPDF 抖动与 0.85 一阶噪声整形（静音门控），新增端到端 `AUDIO_CODEC_PCM16`（每帧 31 样本、921600 baud 85% 串口带宽预检、3 ms `audioPumpTimer_`、串口 `bytesToWrite() > 512` 背压）。在 dx 上验证：Firmware Release（`RAM 91.23%`、`CCMRAM 93.55%`、`FLASH 92.75%`）与 Debug（`FLASH 93.60%`）构建通过，`check_fast_loop.py` 返回 `fast-loop pass`，固件主机测试 35/35 通过（含 `audio_stream`）；`Desktop Debug` 下 `audio_processor`（44.1/48→20 kHz 1 kHz THD+N 0.001077%、3 kHz 0.001435% / 0.001641%；`current_bw` 200 Hz 下 150 Hz +2.840 dB / 4 kHz +0.006 dB，1000 Hz 下 150 Hz +5.747 dB / 4 kHz +0.150 dB；低电平 PCM8 500 Hz 三次谐波 −26.72→−61.28 dBc）、`tone_controller`、`tone_page`、`cli_regressions` 4/4 通过，`workbench_gui_tone`、`desktop_incremental_build` 2/2 通过；`Desktop Release` 构建与 `check-windows-release.ps1` 校验通过（实板测试 PCM-16 与 1:1 播放前仍须刷写新构建的 `phasechord/build/Release/phasechord.elf`，本次未烧录）。[固件Release](../context/audio-quality-optimization/phase2-fw-release.log)、[固件Debug](../context/audio-quality-optimization/phase2-fw-debug.log)、[快环检查](../context/audio-quality-optimization/phase2-fast-loop-report.json)、[固件主机回归](../context/audio-quality-optimization/phase2-fw-host-ctest.log)、[桌面构建](../context/audio-quality-optimization/phase2-desktop-debug-build.log)、[桌面音频回归](../context/audio-quality-optimization/phase2-desktop-audio-ctest.log)、[桌面补充回归](../context/audio-quality-optimization/phase2-desktop-extra-ctest.log)、[桌面Release构建](../context/audio-quality-optimization/phase2-desktop-release-build.log)。

原始脚本、CSV、JSON和日志位于`context/audio-quality-{research,optimization}/`，属于Git忽略的本机实验档案；精确基线复现日志已归档：[配置](../context/audio-quality-optimization/baseline/configure.log)、[构建](../context/audio-quality-optimization/baseline/build.log)、[测试](../context/audio-quality-optimization/baseline/ctest.log)。后续继续测真实素材、codec/播放器组合和电流/声学，不把本次数字指标当作实板验收。
