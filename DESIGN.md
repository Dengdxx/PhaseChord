---
name: PhaseChord 单轴伺服工作台
description: 设备诊断与录波分析的 Qt 桌面视觉规范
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

# PhaseChord 单轴伺服工作台

## Overview

**Creative North Star: "浅暖色工程图册"**

设备诊断与波形分析共用米白底纸、纸白面板和深褐文字。陶土色标出当前页、主要操作和就绪计数。台架读数、单位与来源在同一视线内可辨。

**Key Characteristics:**

- 平面分区靠明度与细线建立层次。
- 状态由文字和色点共同表达。
- 波形按通道分色，基线与候选按线型区分。

## Colors

窗口底色承托面板和绘图区。横向摘要使用较深的浅砂色，选中表格行则用浅赭底色。已就绪用绿，待处理用赭，待查询与不支持用灰褐。具体原因在详情中显示。故障读数或载入错误使用红色。

## Typography

中文标题、表头和正文使用 Microsoft YaHei UI。页面标题与面板标题各占一级。字段名常规，字段值加粗。品牌与大号就绪计数使用 Segoe UI，原始协议使用 Consolas 以方便逐列核读。

## Layout

两页共用左右页边距，来源和操作在页标题旁排列。设备诊断的动作列表与详情在窗口宽度小于 760 个逻辑像素时依次堆叠。波形分析让绘图区占据扣除通道栏后的剩余宽度。

## Elevation & Depth

浅砂摘要贴在底纸上。纸白面板用一条细砂线勾边。表头与详情提示通过局部底色分组，数据行以更淡的横线分隔。

## Shapes

按钮与下拉框共用较小圆角和细边框。摘要与内容面板用较大圆角包住整组内容，圆形色点标注逐行状态。

## Components

- 主按钮用陶土底和白字，悬停时加深。普通按钮和下拉框沿用纸白底，悬停转浅砂，焦点描边转陶土色。
- 当前页签使用粗体和底部横线。就绪摘要把计数放大，其他读数保持次一级字号。
- Qwt 图布使用暖白底与浅砂网格。刻度、轴标题和图例沿用界面字体，以 9 pt 常规字重排印。来源栏用线段分别标识基线实线和候选虚线，图内按通道列出颜色。通道单位右对齐，设置游标后显示 A、B 和差值读数。

## Do's and Don'ts

- 保留表格状态文字以及录波来源旁的线型标注。
- 避免用单一色相区分基线与候选。
