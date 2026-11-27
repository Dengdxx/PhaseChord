---
name: PhaseChord 电机调试工作台
description: 设备调试、波形分析与离线硬件引导的 Qt 桌面视觉规范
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
    fontSize: "10pt"
    fontWeight: 400
  title:
    fontFamily: "Microsoft YaHei UI"
    fontSize: "27px"
    fontWeight: 700
  heading:
    fontFamily: "Microsoft YaHei UI"
    fontSize: "17px"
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
  page-tab:
    textColor: "#8a4128"
    padding: "11px 18px 9px"
  panel:
    backgroundColor: "{colors.surface}"
    rounded: "{rounded.panel}"
  status-ready:
    textColor: "{colors.ready}"
---

# PhaseChord 电机调试工作台

## Overview

**Creative North Star: "浅暖色工程图册"**

默认配色使用米白窗口底色、暖白面板和深褐文字。陶土色标出当前页、主要操作和就绪计数。读数附近显示单位和来源。

**Key Characteristics:**

- 平面分区靠明度与细线建立层次。
- 状态由文字和色点共同表达。
- 波形按通道分色，基线与候选按线型区分。

## Colors

默认配色采用暖白窗口底色（`#faf9f5`）、近纯白面板（`#fffefb`）、深炭黑文字（`#141413`），以赤陶橘（`#d97757` / `#ba5332`）标出当前页签与主要操作。浅底提示块与横向摘要使用 `#f2f0e8`，选中表格行与导航项使用 `#e8e6dc`。已就绪用 `#3e5632`，待处理/警告用 `#86572d`，故障/输出未知与危险警示用 `#a13a32`。

**外观** 页允许修改窗口背景、面板背景、文字颜色和强调色。主题根据这四项派生控件与绘图区配色。应用前检查文字与窗口背景、文字与面板背景的对比度，同时在 `AppearanceTheme` 中对弱化文字（`Kind::Muted` 兼顾窗口与卡片双底色）、语义徽标、高亮页签及主按钮文字执行 `>= 4.5:1` 自动可辨度保底，确保深色与 `#888888` 中灰等自定义主题下安全提示依然清晰。[默认色值和对比度检查](src/appearance/appearance.cpp)、[控件样式](assets/appearance/workbench.qss)

## Typography

Windows 上的正文默认使用 Microsoft YaHei UI，其他平台使用 Qt 应用字体。页面标题与面板标题各占一级。字段名用常规字重，字段值加粗。样式指定品牌与大号就绪计数使用 Segoe UI，原始协议使用等宽字体 Consolas。

## Layout

主导航依次为 **设备诊断**、**波形分析**、**硬件测试引导** 和 **外观**。窗口默认启动尺寸为 `1280×800`（受可用桌面边界约束），各页使用一致的页边距与卡片视觉层次。[页面集成](src/main.cpp)

设备诊断的连接控件和横向摘要共用，下方分为 **调试向导** 与 **状态详情**；动作就绪与动作详情按 `58:42` 比例并排，窗口宽度小于 `760` 逻辑像素时转为纵向排列，向导面板自身宽度小于 `565` 逻辑像素时，步骤列表排在任务详情上方。[向导布局](src/commissioning/commissioning_panel.cpp)

波形分析左侧通道栏与右侧绘图区按 `18:82` 分配，绘图区纵向按 `72:28` 区分时域主图与频谱分析区；实时示波另显示缓存滑条和时窗控件。硬件测试引导采用 `18:56:26` 三栏工作区（页面宽度小于 `860` 逻辑像素时自动纵向堆叠）：左栏放置目的/搜索与分组目录树，中栏容纳 PCB 定位画布、中文化 RAM 参数表与两步保存核对舞台，右栏收敛四项安全门控、核心读数/判定及紧凑历史；外观页空间不足时，预览排在配色表单下方。[波形页](src/wave/wave_page.cpp)、[引导页](src/hardware_guide/hardware_guide_page.cpp)

## Elevation & Depth

摘要和内容面板用各自的底色分组。内容面板有细边框，表头与详情提示用局部底色区分，数据行用更淡的横线分隔。

## Shapes

按钮与下拉框共用较小圆角和细边框。摘要与内容面板用较大圆角包住整组内容，圆形色点标注逐行状态。

文档配图沿用 `colors.page`、`surface`、`summary`、`ink`、`line` 和 `primary`。架构框使用 9 px 圆角，流程矩形不圆角，判定、数据存储等符号保留语义形状。节点文字为 16 px，边标签为 14 px，字体为 `Noto Sans CJK SC,Microsoft YaHei,Arial,sans-serif`。每图只回答一个问题，解释放在临近正文；节点、端口、通道和标签共同编排。连接使用显式端口和正交折点，容器在可编辑模型中真实包含其子节点。

## Components

- 默认配色的主按钮用深陶土底（`#ba5332`）和白字，悬停时加深至 `#a34627`。普通按钮和下拉框使用暖白底，悬停时改用 `#f0eee6`，聚焦时用 `#d97757` 描边。
- 当前页签使用粗体与 `#d97757` 底部横线、#8a4128 深陶土文字。就绪摘要把计数放大，其他读数保持次一级字号。
- Windows 上的顶栏将导航和窗口按钮放在同一行，系统处理拖动、缩放和最大化。其他平台使用系统标题栏。[窗口框架](src/shell/workbench_frame.cpp)
- 调试向导逐项显示识别、备份、参数读回、校零和测阻任务。校零与测阻各有操作者确认，任务执行时禁用页面切换；未确认关桥时显示独立断电提示。GUI 不提供其他校准或 `save`。[调试任务与确认](src/commissioning/commissioning.cpp)、[任务面板](src/commissioning/commissioning_panel.cpp)
- 硬件测试引导在左下角嵌入可点击切换整板/局部视角的画中画（`guideMinimap`），右上提供正反面切换，右下角提供 `−` / `+` 视角按钮；`1.12 s` 动效完成区域框选、放大聚焦与双探头同时接近落点（点击画布可跳过动效直接落位），候选区域仅绘虚线框而绝不伪造红/黑探头。页面顶部保留工程重建与未实板核对声明，参数与保存任务在中栏切换为中文 RAM 表单（切任务保留编辑草稿）和两步保存复验卡片；所有安全确认复选框默认未勾选，完整工况 JSON 与详细证据字段收纳于从属于页面的二级弹窗。[引导绘制与播放](src/hardware_guide/hardware_guide_page.cpp)
- Qwt 图布使用 `#fcfbf7` 暖白纸底与 `#e6e4db` 网格。刻度、轴标题和图例沿用界面字体，以 9 pt 常规字重排印。来源栏用线段分别标识基线实线和候选虚线，图内按通道列出颜色。通道单位右对齐，设置游标后显示 A、B 和差值读数。

## Do's and Don'ts

- 保留表格状态文字。来源栏同时标明基线与候选的名称和线型。
