---
name: PhaseChord 电机调试工作台
description: 板卡调试、波形对照与离线硬件引导的 Qt 桌面视觉规范
colors:
  primary: "#ba5332"
  accent: "#d97757"
  page: "#faf9f5"
  surface: "#fffefb"
  summary: "#f2f0e8"
  line: "#e2e0d6"
  ink: "#141413"
  muted: "#66645c"
  ready: "#3e5632"
  pending: "#86572d"
  unknown: "#66645c"
  danger: "#a13a32"
  plot: "#fcfbf7"
  grid: "#e6e4db"
typography:
  body:
    fontFamily: "Microsoft YaHei UI"
    fontSize: "14px"
    fontWeight: 400
  title:
    fontFamily: "Microsoft YaHei UI"
    fontSize: "20px"
    fontWeight: 700
  heading:
    fontFamily: "Microsoft YaHei UI"
    fontSize: "15px"
    fontWeight: 700
  count:
    fontFamily: "Segoe UI"
    fontSize: "31px"
    fontWeight: 600
rounded:
  control: "5px"
  panel: "9px"
spacing:
  page-edge: "24px"
  control-gap: "10px"
components:
  button-primary:
    backgroundColor: "{colors.primary}"
    textColor: "white"
    rounded: "{rounded.control}"
    padding: "5px 12px"
  button-secondary:
    backgroundColor: "{colors.surface}"
    textColor: "#141413"
    rounded: "{rounded.control}"
    padding: "5px 12px"
  source-select:
    backgroundColor: "{colors.surface}"
    rounded: "{rounded.control}"
    padding: "5px 12px"
  page-nav:
    backgroundColor: "#e8e6dc"
    textColor: "#8a4128"
    rounded: "{rounded.control}"
  panel:
    backgroundColor: "{colors.surface}"
    rounded: "{rounded.panel}"
  status-ready:
    textColor: "{colors.ready}"
---

# PhaseChord 电机调试工作台

## Overview

"浅暖色工程图册"视觉方案：默认配色使用米白窗口底色、暖白面板和深褐文字；陶土色标出当前页和主要操作；读数附近显示单位和来源。

- 平面分区靠明度与细线建立层次。
- 状态由文字和色点共同表达。
- 波形按通道分色，基线与候选按线型区分。

## Colors

默认配色采用暖白窗口底色（`#faf9f5`）、近纯白面板（`#fffefb`）、深炭黑文字（`#141413`），以赤陶橘（`#d97757` / `#ba5332`）标出当前页与主要操作。浅底提示块、下一步卡片与左侧导航使用 `#f2f0e8`，选中表格行与导航项使用 `#e8e6dc`。已就绪用 `#3e5632`，待处理/警告用 `#86572d`，故障/输出未知与危险警示用 `#a13a32`。

**外观** 页允许修改窗口背景、面板背景、文字颜色和强调色。主题根据这四项派生控件与绘图区配色；自定义 `surface` 下直接按浅底 `14%` / 暗底 `22%` 混入语义基色作为语义提示底色，并派生 `frameBorderColor` 供 Windows 11 无边框外框细描边使用。应用前检查文字与窗口背景、文字与面板背景的对比度，同时在 `AppearanceTheme` 中对弱化文字（`Kind::Muted` 兼顾窗口与卡片双底色）、语义徽标、高亮导航项及主按钮文字执行 `>= 4.5:1` 自动可辨度保底，确保深色与 `#888888` 中灰等自定义主题下安全提示依然清晰。[默认色值和对比度检查](src/appearance/appearance.cpp)、[外观视图模型](src/appearance/appearance_model.cpp)、[控件组件](qml/components/PcButton.qml)

## Typography

Windows 上的正文默认使用 Microsoft YaHei UI，其他平台使用 Qt 应用字体。应用默认字号、顶栏读数和提示条为 `14 px` 固定逻辑字号，品牌 `15 px`，导航标签 `13 px`，页面与步骤标题 `20 px`，卡片标题与数值框数值 `15 px`、单位 `12 px`。标题按用途区分层级，试转参数使用右对齐等宽数字，参数与原始协议使用 Consolas。系统 DPI 缩放由 Qt Quick 原生处理，调整窗口尺寸不改变字号。[主窗口主题与字体](qml/Main.qml)、[卡片与字号组件](qml/components/PcCard.qml)

Windows GUI 默认通过 Qt 的 `windows:fontengine=freetype` 使用 FreeType 绘制字体，统一不同字号下的栅格化观感；显式的 `QT_QPA_PLATFORM` 或 Qt `-platform` 选项仍可选择其他后端。数值框为上下按钮预留独立宽度，按钮和箭头都由主题完整绘制，避免只设按钮宽度后小字号原生箭头消失。[启动设置](src/main.cpp)、[数值控件组件](qml/components/PcSpinField.qml)、[布局与组件回归](tests/shell/workbench_layout_test.cpp)

## Layout

每一页的外框相同：`48 px` 顶栏、需要时出现的一条提示条、`72 px` 左侧导航和页面内容。导航依次为 **设备**、**标定**、**试转**、**音频**、**排查**、**波形**、**档案**、**外观**，前三项就是一块新板从接上到转起来的顺序。窗口默认启动尺寸为 `1280×800`，最小 `640×480`，受可用桌面边界约束。[主窗口](qml/Main.qml)、[导航栏](qml/components/NavRail.qml)

顶栏回答三件事：连着谁、有没有输出、改动存没存。从左到右是连接按钮、**输出** / **母线** / **保护** 读数、Flash 状态与对应操作，最右是常驻的 **急停**。窗口变窄时先省略 Flash 说明和母线，再省略保护和保存按钮；连接、输出和急停始终可见。[顶栏](qml/components/TopBar.qml)

提示条一次只说一件事，优先级为输出未知、故障锁存、普通提示，每条都带下一步操作。试转或标定输出期间其他页面锁定，点导航会说明原因并给出停止按钮。保存到 Flash 和关闭窗口的确认框由外壳统一提供，各页面不再各写一套。[提示条](qml/components/NoticeStrip.qml)、[确认框](qml/components/ShellDialogs.qml)、[外壳状态](src/shell/workbench_app_shell.cpp)

**档案** 左侧列出本机档案，右侧默认只读，依次为来源、关键参数和原文参数表；点 **编辑** 后才能增删改，**取消** 与 **保存档案** 固定在标题行。窄窗时列表移到上方。长文本换行，较小窗口在内容区滚动；字号保持可读，不随窗口尺寸缩小。档案页不持有设备或控制会话，可在查看资料时继续使用其他页面。[档案页](qml/pages/MotorProfilePage.qml)、[档案视图模型](src/motor_profile/motor_profile_view_model.cpp)、[存储契约](../docs/motor-profile-format.md)

**音频** 顶部展示可用频段、相压注入上限和纹波余量预算条，主体是按音高排列的琴键、工程频点与和弦，右侧依次为 4 个通道的状态、内置提示音和长音频流。在其他页面时，顶栏提供 **停止发声**。[音频页](qml/pages/TonePage.qml)、[音频视图模型](src/tone/tone_view_model.cpp)

Qt Quick 界面采用系统 DPI 缩放与固定逻辑度量，宽窗（如 `1280×800`）按设计比例展示并保持双列等高；窗口放大时由波形、列表与内容区吸收空间，内容区窄于各页面断点（试转 `940`、音频与波形 `900`、设备与外观 `860`、标定 `820`、档案 `760`、状态弹窗 `680`、排查 `620`）时改为纵向堆叠并由滚动区域兜底。主窗口通过 `AppearanceModel` 与 QML 主题属性传播字体和配色，主题切换继续经过原有对比度检查。[应用入口与主题协调](src/shell/workbench_app.cpp)、[主窗口](qml/Main.qml)、[整窗验证](tests/shell/workbench_layout_test.cpp)

**设备** 左栏负责连接：未连接时选择来源（**串口** / **CAN** / **模拟**）并连接，连接后显示链路、固件和 UID。右栏最上面是 **下一步**，按连接、故障、RAM 读回、标定、保存、核对、试转的顺序只给一个主要操作；下面是四个阶段的进度和固件给出的七项就绪结果，每行都能直接去处理。[设备页](qml/pages/DevicePage.qml)

**标定** 左栏按工装列出 7 步和收尾的保存、核对两步，右栏只处理选中的一步：说明、勾选现场条件、开始、结果。这一步读取的 `calibration_*` 限值就在同一处修改，写入 RAM 之前不能开始。[标定页](qml/pages/GuideCalibrationView.qml)、[标定视图模型](src/hardware_guide/guide_calibration_view_model.cpp)

**试转** 左列为内容宽度的 `40%`（`430–500 px`），从上到下是 **开环** / **电流** / **串联** / **单环** / **阻抗** 五个互斥模式、目标与激励、参数表和贴底的操作区。参数表并排列出 RAM 值和新值，分 **本模式参数** 与 **台架参数** 两个页签；操作区同一时刻只问一件事：有新值先决定写入、放弃还是按旧值试转，没有新值就确认现场并开始，输出中只剩停止。右侧为读数、30 s 三轨 `PcWavePlot`（`A`、`圈/s`、`圈`，参考曲线模式下可展开第 4 条可选 **误差** 轨，窗口缓存上限 `16000` 点）及状态底栏，示波器头栏提供 **遥测 [Hz]**（`1–500 Hz`）。[试转页](qml/pages/GuideSpinView.qml)、[试转视图模型](src/hardware_guide/guide_spin_view_model.cpp)

**排查** 左侧选现象，右侧按顺序列出检查步骤，按任务性质直接跳转到对应页面。选中测点后，工程板图在宽窗中并排展开，窄窗中替换整页；板图工具栏内置 **正面 / 背面** 与 **查看整板 / 查看局部**。[排查页](qml/pages/GuideLibraryView.qml)、[测项详情](qml/pages/GuideDetailView.qml)、[设备引导视图模型](src/hardware_guide/hardware_guide_view_model.cpp)

**波形** 上方是录波来源与绘图选项，中间按单位分图，右侧 **通道与读数** 把通道开关和游标 A、B、`B − A` 读数放在同一行。时域主图与分析图按 `62:38` 上下分区；实时示波另显示缓存滑条和时窗控件。外观页空间不足时，预览排在配色表单下方。[波形页](qml/pages/WavePage.qml)、[波形视图模型](src/wave/wave_view_model.cpp)

## Elevation & Depth

摘要和内容面板用各自的底色分组。内容面板有细边框，表头与详情提示用局部底色区分，数据行用更淡的横线分隔。

## Shapes

按钮与下拉框共用较小圆角和细边框。摘要与内容面板（`PcCard`）用较大圆角包住整组内容，并通过 `innerMargin: Math.max(border.width, padding)` 避免零内边距卡片覆盖 `1 px` 外框线；圆形色点标注逐行状态。

文档配图沿用 `colors.page`、`surface`、`summary`、`ink`、`line` 和 `primary`。普通架构节点使用 8 px 圆角（`arcSize=16`），外层分组容器使用 12 px 圆角（`arcSize=24`），控制框图与流程矩形不圆角（`rounded=0`），判定等符号保留语义形状。节点文字为 16 px，边标签为 14 px，字体为 `Noto Sans CJK SC,Microsoft YaHei,Arial,sans-serif`。每图只回答一个问题，解释放在临近正文；节点、端口、通道和标签共同编排。连接使用显式端口和正交折点，容器在可编辑模型中真实包含其子节点。

## Components

- 标志是三条互成 120° 的弦，外端落在同一圆上。应用图标用 `#ba5332` 底和 `#faf9f5` 图形，不随 **外观** 配色变化。基准图形在 `packaging/org.phasechord.Workbench.svg`，窗口图标和顶栏标记各按小尺寸对齐像素，改形状时三处一起改。[应用图标](packaging/org.phasechord.Workbench.svg)、[窗口图标](src/main.cpp)、[顶栏标记](qml/components/TopBar.qml)
- 默认配色的主按钮用深陶土底（`#ba5332`）和白字，悬停时加深至 `#a34627`。普通按钮和下拉框使用暖白底，悬停时改用 `#f0eee6`，聚焦时用 `#d97757` 描边。
- 当前页的导航项使用 `#e8e6dc` 底色、粗体和 `#8a4128` 深陶土文字；输出期间其余导航项降为半透明，但仍可点击以查看原因。
- Windows 上的顶栏将读数和窗口按钮放在同一行，系统处理拖动、缩放和最大化；无边框辅控在窗口显示/曝光时补齐原生 `WS_THICKFRAME` 样式、Windows 11 微圆角（`DWMWCP_ROUND`）与随主题同步的 `DWMWA_BORDER_COLOR` 外框细描边（`frameBorderColor`），非最大化时按 `frameInset` 内缩内容避免压边，并在表面销毁前重置就绪标记。其他平台使用系统标题栏。[主窗口顶栏](qml/components/TopBar.qml)、[无边框窗口辅助](src/shell/win_frameless_helper.cpp)
- 状态详情展示板上动作就绪和首个原因，提供只读 RAM 读回与备份。标定、保存与试转直接基于当前设备状态确认执行，输出未知时锁定动作并提示先独立断电与读回恢复。写入参数后须重新勾选现场条件，防止连点在同一位置误触开始。[应用协调](src/shell/workbench_app.cpp)、[设备状态弹窗](qml/pages/DeviceStatusDialog.qml)、[标定页](qml/pages/GuideCalibrationView.qml)
- 只读测项详情以卡片展示静态工程板图、触点描述与参考条件；板图工具栏提供正面/背面和整板/局部切换。已映射触点标明测量端、参考端，候选区域使用虚线框。[测项详情](qml/pages/GuideDetailView.qml)、[板图渲染项](src/hardware_guide/guide_pcb_item.cpp)
- GPU 场景图画布（Qt RHI `QSGGeometryNode` 与软件栅格回退）使用 `#fcfbf7` 暖白纸底与 `#e6e4db` 网格。刻度与单位为 `11 px`、轨内角标与游标标签为 `12 px`、分图标题与图例为 `13 px`，沿用界面字体与常规字重。来源栏用线段分别标识基线实线和候选虚线，每个分图上方列出自己的通道颜色。设置游标后，右侧通道表显示 A、B 和差值读数。[GPU 波形画布](src/wave/gpu_wave_plot_item.cpp)、[QML 波形组件](qml/components/PcWavePlot.qml)
- **试转**（`GuideSpinView` + `GuideSpinViewModel`）复用 `PcWavePlot`（`GpuWaveTrackItem`）同步绘制电流、转速与位置，实测为实线、参考为同色虚线；开环电流轨仅绘制安培，电压保留在目标和读数中。紧凑三轨共享底部时间标尺，限制主刻度密度，支持 `1–500 Hz` 推流频率配置与 `16000` 点滚动缓存，并区分待机预览、运行、停机保留记录与输出未知。参数表的状态区分未读回、完整读回与待写入；运行、停机、故障及输出未知时锁定调参。真实串口/CAN 会话继续独占连接、维持 75 ms 心跳并在收尾后重连刷新。[试转会话](src/hardware_guide/guide_spin_session.cpp)、[试转视图模型](src/hardware_guide/guide_spin_view_model.cpp)、[试转页面](qml/pages/GuideSpinView.qml)

## Do's and Don'ts

- 保留表格状态文字。来源栏同时标明基线与候选的名称和线型。
