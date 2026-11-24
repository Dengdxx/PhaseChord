---
name: PhaseChord 电机调试工作台
description: 设备调试、波形分析与离线硬件引导的 Qt 桌面视觉规范
colors:
  primary: "#965032"
  accent: "#a44e2b"
  page: "#f5f1e9"
  surface: "#fffcf7"
  summary: "#efe3cf"
  line: "#dfd5c6"
  ink: "#34302a"
  muted: "#716456"
  ready: "#396345"
  pending: "#914919"
  unknown: "#726550"
  plot: "#fffaf1"
  grid: "#e7decd"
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
    textColor: "#493a2d"
    rounded: "{rounded.control}"
    padding: "5px 12px"
  source-select:
    backgroundColor: "{colors.surface}"
    rounded: "{rounded.control}"
    padding: "5px 12px"
  page-tab:
    textColor: "#914624"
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

默认配色中，横向摘要使用浅砂色，选中表格行用浅赭底色。已就绪用绿，待处理用赭，待查询与不支持用灰褐。具体原因在详情中显示。故障读数或载入错误使用红色。

**外观** 页允许修改窗口背景、面板背景、文字颜色和强调色。主题根据这四项派生控件与绘图区配色。应用前检查文字与窗口背景、文字与面板背景的对比度，两组均须达到 `4.5:1`。[默认色值和对比度检查](src/appearance/appearance.cpp)、[控件样式](assets/appearance/workbench.qss)

## Typography

Windows 上的正文默认使用 Microsoft YaHei UI，其他平台使用 Qt 应用字体。页面标题与面板标题各占一级。字段名用常规字重，字段值加粗。样式指定品牌与大号就绪计数使用 Segoe UI，原始协议使用等宽字体 Consolas。

## Layout

主导航依次为 **设备诊断**、**波形分析**、**硬件测试引导** 和 **外观**。各页使用相同的左右页边距。[页面集成](src/main.cpp)

设备诊断的连接控件和横向摘要共用，下方分为 **调试向导** 与 **状态详情**。窗口宽度小于 760 个逻辑像素时，状态详情中的动作列表和详情面板纵向排列；向导面板自身宽度小于 565 个逻辑像素时，步骤列表排在任务详情上方。[向导布局](src/commissioning/commissioning_panel.cpp)

波形分析的绘图区占据扣除通道栏后的剩余宽度，主图和分析图纵向分区，实时示波另显示缓存滑条和时窗控件。硬件测试引导左侧显示局部与播放控件，右侧总览上下显示正面和背面；该页宽度小于 680 个逻辑像素时，总览排在局部下方。外观页空间不足时，预览排在配色表单下方。[波形页](src/wave/wave_page.cpp)、[引导页](src/hardware_guide/hardware_guide_page.cpp)

## Elevation & Depth

摘要和内容面板用各自的底色分组。内容面板有细边框，表头与详情提示用局部底色区分，数据行用更淡的横线分隔。

## Shapes

按钮与下拉框共用较小圆角和细边框。摘要与内容面板用较大圆角包住整组内容，圆形色点标注逐行状态。

文档配图沿用 `colors.page`、`surface`、`summary`、`ink`、`line` 和 `primary`。架构框使用 9 px 圆角，流程矩形不圆角，判定、数据存储等符号保留语义形状。节点文字为 16 px，边标签为 14 px，字体为 `Noto Sans CJK SC,Microsoft YaHei,Arial,sans-serif`。每图只回答一个问题，解释放在临近正文；节点、端口、通道和标签共同编排。连接使用显式端口和正交折点，容器在可编辑模型中真实包含其子节点。

## Components

- 默认配色的主按钮用陶土底和白字，悬停时加深。普通按钮和下拉框使用暖白底，悬停时改用浅砂色，聚焦时用陶土色描边。
- 当前页签使用粗体和底部横线。就绪摘要把计数放大，其他读数保持次一级字号。
- Windows 上的顶栏将导航和窗口按钮放在同一行，系统处理拖动、缩放和最大化。其他平台使用系统标题栏。[窗口框架](src/shell/workbench_frame.cpp)
- 调试向导逐项显示识别、备份、参数读回、校零和测阻任务。校零与测阻各有操作者确认，任务执行时禁用页面切换；未确认关桥时显示独立断电提示。GUI 不提供其他校准或 `save`。[调试任务与确认](src/commissioning/commissioning.cpp)、[任务面板](src/commissioning/commissioning_panel.cpp)
- 硬件测试引导以总览框选、局部放大和探头落点展示工程测点，区域下显示元件位号、引脚、网络、原理图页及操作条件。页面标题下说明板图来自工程重建且尚未实板核对，背面按翻板视角显示。播放结束保留落点，不自动循环。[引导绘制与播放](src/hardware_guide/hardware_guide_page.cpp)
- Qwt 图布使用暖白底与浅砂网格。刻度、轴标题和图例沿用界面字体，以 9 pt 常规字重排印。来源栏用线段分别标识基线实线和候选虚线，图内按通道列出颜色。通道单位右对齐，设置游标后显示 A、B 和差值读数。

## Do's and Don'ts

- 保留表格状态文字。来源栏同时标明基线与候选的名称和线型。
