pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

Item {
    id: root
    objectName: "wavePage"
    property ThemeManager theme: PcTheme
    required property WaveViewModel viewModel

    Component.onCompleted: {
        if (viewModel) viewModel.setActive(visible)
    }

    onVisibleChanged: {
        if (viewModel) viewModel.setActive(visible)
    }

    Shortcut {
        sequence: "F11"
        onActivated: root.viewModel.chartFullScreen = !root.viewModel.chartFullScreen
    }

    Shortcut {
        sequence: "Esc"
        enabled: root.viewModel.chartFullScreen
        onActivated: root.viewModel.chartFullScreen = false
    }

    // 文件/目录选择器状态
    property bool filePickCandidate: false

    NativeFileDialog {
        id: csvDialog
        title: "打开波形 CSV"
        mode: NativeFileDialog.OpenFile
        nameFilters: ["波形 CSV (*.csv)", "所有文件 (*)"]
        onAccepted: {
            if (root.filePickCandidate) root.viewModel.openCandidateUrl(selectedFile)
            else root.viewModel.openBaselineUrl(selectedFile)
        }
    }

    NativeFileDialog {
        id: cliDirDialog
        title: "打开 CLI 试验目录"
        mode: NativeFileDialog.OpenFolder
        onAccepted: {
            if (root.filePickCandidate) root.viewModel.openCandidateUrl(selectedFolder)
            else root.viewModel.openBaselineUrl(selectedFolder)
        }
    }

    PcRangeDialog {
        id: rangeDialog
        objectName: "waveRangeDialog"
        theme: root.theme
        onApplyRequested: function(pairs: var): void {
            root.viewModel.applyManualRanges(pairs)
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: root.viewModel.chartFullScreen ? 6 : 20
        anchors.rightMargin: root.viewModel.chartFullScreen ? 6 : 20
        anchors.topMargin: root.viewModel.chartFullScreen ? 6 : 10
        anchors.bottomMargin: root.viewModel.chartFullScreen ? 6 : 10
        spacing: 8

        // 1. 顶栏：页面标题 + 实时示波/回放 + 打开基线/叠加候选/模型演示
        RowLayout {
            visible: !root.viewModel.chartFullScreen
            Layout.fillWidth: true
            spacing: 8

            Text {
                text: "波形分析"
                color: root.theme.titleText
                font.pixelSize: 20
                font.weight: Font.Bold
            }

            Item { Layout.fillWidth: true }

            PcButton {
                objectName: "waveLive"
                theme: root.theme
                text: root.viewModel.isLive ? "停止示波" : "实时示波"
                enabled: root.viewModel.liveAvailable
                tooltipText: root.viewModel.liveAvailable ? "" : "连接板卡并等待当前查询结束后使用示波"
                onClicked: root.viewModel.toggleLive()
            }

            PcButton {
                objectName: "waveReplay"
                visible: !root.viewModel.isPlayback
                theme: root.theme
                text: "录波回放"
                enabled: !root.viewModel.isLive || root.viewModel.liveAvailable
                onClicked: root.viewModel.returnToPlayback()
            }

            // 打开基线 + 下拉菜单
            RowLayout {
                visible: root.viewModel.isPlayback
                spacing: 3
                PcButton {
                    objectName: "waveOpenBaseline"
                    theme: root.theme
                    text: "打开基线"
                    onClicked: {
                        root.filePickCandidate = false
                        csvDialog.open()
                    }
                }
                PcButton {
                    theme: root.theme
                    implicitWidth: 26
                    leftPadding: 4; rightPadding: 4
                    text: "▾"
                    onClicked: baselineMenu.open()
                }
            }

            // 叠加候选 + 下拉菜单
            RowLayout {
                visible: root.viewModel.isPlayback
                spacing: 3
                PcButton {
                    objectName: "waveOpenCandidate"
                    theme: root.theme
                    text: "叠加候选"
                    enabled: root.viewModel.hasBaseline
                    onClicked: {
                        root.filePickCandidate = true
                        csvDialog.open()
                    }
                }
                PcButton {
                    theme: root.theme
                    implicitWidth: 26
                    leftPadding: 4; rightPadding: 4
                    text: "▾"
                    enabled: root.viewModel.hasBaseline
                    onClicked: candidateMenu.open()
                }
            }

            PcButton {
                objectName: "waveDemo"
                visible: root.viewModel.isPlayback
                theme: root.theme
                text: "模型演示"
                onClicked: root.viewModel.openDemo()
            }
        }

        // 2. 来源标识条（基线/候选 Provenance）
        Rectangle {
            visible: root.viewModel.isPlayback && !root.viewModel.chartFullScreen
            Layout.fillWidth: true
            implicitHeight: sourcesRow.implicitHeight + 14
            radius: 6
            color: root.theme.surface
            border.width: 1
            border.color: root.theme.panelLine

            RowLayout {
                id: sourcesRow
                anchors.fill: parent
                anchors.leftMargin: 14; anchors.rightMargin: 14
                anchors.topMargin: 7; anchors.bottomMargin: 7
                spacing: 8

                Rectangle { implicitWidth: 24; implicitHeight: 2; color: root.theme.primary }
                Text { text: "基线"; color: root.theme.mutedText; font.pixelSize: 12 }
                Text {
                    id: baseSrcTxt
                    objectName: "waveBaselineSource"
                    Accessible.name: "基线"
                    Accessible.description: text
                    Layout.fillWidth: true
                    text: root.viewModel.baselineSource
                    color: root.theme.waveSourceText
                    font.pixelSize: 13
                    elide: Text.ElideMiddle
                    T.ToolTip.visible: baseSrcHover.hovered && baseSrcTxt.text.length > 0
                    T.ToolTip.text: baseSrcTxt.text
                    HoverHandler { id: baseSrcHover }
                }

                Row {
                    spacing: 3
                    Repeater {
                        model: 4
                        delegate: Rectangle { width: 4; height: 2; color: root.theme.accent }
                    }
                }
                Text { text: "候选"; color: root.theme.mutedText; font.pixelSize: 12 }
                Text {
                    id: candSrcTxt
                    objectName: "waveCandidateSource"
                    Accessible.name: "候选"
                    Accessible.description: text
                    Layout.fillWidth: true
                    text: root.viewModel.candidateSource
                    color: root.theme.waveSourceText
                    font.pixelSize: 13
                    elide: Text.ElideMiddle
                    T.ToolTip.visible: candSrcHover.hovered && candSrcTxt.text.length > 0
                    T.ToolTip.text: candSrcTxt.text
                    HoverHandler { id: candSrcHover }
                }
            }
        }

        // 3. 对齐与状态提示条
        Text {
            id: alignStatusTxt
            objectName: "waveAlignment"
            Layout.fillWidth: true
            text: root.viewModel.statusText
            Accessible.description: text
            color: root.viewModel.statusError ? root.theme.statusDangerInk : root.theme.mutedText
            font.pixelSize: 13
            elide: Text.ElideRight
            T.ToolTip.visible: alignHover.hovered && alignStatusTxt.text.length > 0
            T.ToolTip.text: alignStatusTxt.text
            HoverHandler { id: alignHover }
        }

        // 4. 动作、采样间隔与绘图设置栏
        RowLayout {
            visible: !root.viewModel.chartFullScreen
            Layout.fillWidth: true
            spacing: 8

            Text {
                visible: root.viewModel.isPlayback
                text: "动作"
                color: root.theme.panelText
                font.pixelSize: 13
            }

            PcComboBox {
                id: actionCombo
                objectName: "waveAction"
                visible: root.viewModel.isPlayback
                theme: root.theme
                Layout.minimumWidth: 160
                Layout.maximumWidth: 300
                enabled: root.viewModel.actionOptions.length > 0
                model: root.viewModel.actionOptions
                currentIndex: root.viewModel.actionIndex
                onActivated: function(idx: int): void { root.viewModel.setActionIndex(idx) }
                Connections {
                    target: root.viewModel
                    function onStateChanged(): void {
                        if (actionCombo.currentIndex !== root.viewModel.actionIndex)
                            actionCombo.currentIndex = root.viewModel.actionIndex
                    }
                }
                T.ToolTip.visible: actionHover.hovered && root.viewModel.actionTooltip.length > 0
                T.ToolTip.text: root.viewModel.actionTooltip
                HoverHandler { id: actionHover }
            }

            Item { Layout.fillWidth: true }

            Text { text: "采样间隔"; color: root.theme.panelText; font.pixelSize: 13 }
            PcSpinField {
                id: intervalSpin
                objectName: "waveSampleInterval"
                theme: root.theme
                implicitWidth: 144
                from: 0; to: 10000; stepSize: 0.1; decimals: 6
                suffix: intervalSpin.value === 0 ? "自动" : "ms"
                accessibleName: "采样间隔"
                value: root.viewModel.sampleIntervalMs
                onValueEdited: function(v: real): void { root.viewModel.sampleIntervalMs = v }
                Connections {
                    target: root.viewModel
                    function onStateChanged(): void {
                        if (intervalSpin.value !== root.viewModel.sampleIntervalMs)
                            intervalSpin.value = root.viewModel.sampleIntervalMs
                    }
                }
            }

            PcButton {
                id: formatBtn
                theme: root.theme
                text: "绘图设置"
                onClicked: formatPopup.open()
            }
        }

        // 5. 视图控制栏（横轴、多横轴、分析、主图叠显、手动/自动量程、全屏）
        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Text { text: "横轴"; color: root.theme.panelText; font.pixelSize: 13 }
            PcComboBox {
                id: xAxisCombo
                objectName: "waveXAxis"
                theme: root.theme
                Accessible.name: "横轴"
                Layout.preferredWidth: 140
                model: root.viewModel.xAxisOptions
                currentIndex: root.viewModel.xAxisIndex
                onActivated: function(idx: int): void { root.viewModel.xAxisIndex = idx }
                Connections {
                    target: root.viewModel
                    function onStateChanged(): void {
                        if (xAxisCombo.currentIndex !== root.viewModel.xAxisIndex)
                            xAxisCombo.currentIndex = root.viewModel.xAxisIndex
                    }
                }
            }

            PcButton {
                id: extraXBtn
                objectName: "waveExtraX"
                visible: root.viewModel.extraXVisible
                theme: root.theme
                text: "多横轴"
                onClicked: extraXPopup.open()
            }

            Text { text: "分析"; color: root.theme.panelText; font.pixelSize: 13; Layout.leftMargin: 6 }
            PcComboBox {
                id: analysisCombo
                objectName: "waveAnalysisMode"
                theme: root.theme
                Accessible.name: "分析"
                Layout.preferredWidth: 112
                model: root.viewModel.analysisModeOptions
                currentIndex: root.viewModel.analysisModeIndex
                onActivated: function(idx: int): void { root.viewModel.analysisModeIndex = idx }
                Connections {
                    target: root.viewModel
                    function onStateChanged(): void {
                        if (analysisCombo.currentIndex !== root.viewModel.analysisModeIndex)
                            analysisCombo.currentIndex = root.viewModel.analysisModeIndex
                    }
                }
            }

            PcCheckBox {
                id: showPrimaryChk
                objectName: "waveShowPrimary"
                visible: root.viewModel.showAnalysisPlot
                theme: root.theme
                text: "同时显示主图"
                checked: root.viewModel.showPrimary
                onToggled: root.viewModel.showPrimary = checked
                Connections {
                    target: root.viewModel
                    function onStateChanged(): void {
                        if (showPrimaryChk.checked !== root.viewModel.showPrimary)
                            showPrimaryChk.checked = root.viewModel.showPrimary
                    }
                }
            }

            Item { Layout.fillWidth: true }

            PcButton {
                objectName: "waveManualRange"
                theme: root.theme
                text: "手动量程…"
                enabled: root.viewModel.rangeAvailable
                tooltipText: "选择坐标轴并输入上下限。实时跟随时可调整纵轴或设置时窗。"
                onClicked: {
                    var axes = root.viewModel.collectRangeAxes()
                    if (axes.length > 0) rangeDialog.openWithAxes(axes)
                }
            }

            PcButton {
                objectName: "waveAutoRange"
                theme: root.theme
                text: "自动量程"
                onClicked: root.viewModel.resetAllViews()
            }

            PcButton {
                objectName: "waveFocus"
                theme: root.theme
                checkable: true
                checked: root.viewModel.chartFullScreen
                text: root.viewModel.chartFullScreen ? "退出全屏" : "全屏图表"
                onClicked: root.viewModel.chartFullScreen = !root.viewModel.chartFullScreen
            }
        }

        // 6. 实时采样缓存回看条
        RowLayout {
            visible: root.viewModel.historyVisible
            Layout.fillWidth: true
            spacing: 8

            Text { text: "采样缓存"; color: root.theme.panelText; font.pixelSize: 13 }

            Item {
                Layout.fillWidth: true
                implicitHeight: historySlider.implicitHeight
                PcSlider {
                    id: historySlider
                    objectName: "waveHistory"
                    anchors.fill: parent
                    theme: root.theme
                    Accessible.name: "采样缓存"
                    from: 0
                    to: Math.max(0, root.viewModel.historyMax)
                    stepSize: 10
                    enabled: root.viewModel.historyMax > 0
                    value: root.viewModel.historyValue
                    onMoved: root.viewModel.scrubHistory(Math.round(value))
                    Connections {
                        target: root.viewModel
                        function onLiveHistoryChanged(): void {
                            if (!historySlider.pressed && Math.round(historySlider.value) !== root.viewModel.historyValue)
                                historySlider.value = root.viewModel.historyValue
                        }
                    }
                }
                MouseArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.RightButton
                    onClicked: historyMenu.popup()
                }
            }

            Text {
                objectName: "waveHistoryRange"
                text: root.viewModel.historyRangeText
                color: root.theme.mutedText
                font.family: "Consolas"
                font.pixelSize: 12
            }

            Text { text: "时窗"; color: root.theme.panelText; font.pixelSize: 13 }
            PcSpinField {
                id: historySpanSpin
                objectName: "waveHistorySpan"
                theme: root.theme
                implicitWidth: 104
                from: 0.05; to: 100000; stepSize: 1; decimals: 2
                suffix: "s"
                accessibleName: "时窗"
                value: root.viewModel.historySpanS
                onValueEdited: function(v: real): void { root.viewModel.historySpanS = v }
                Connections {
                    target: root.viewModel
                    function onLiveHistoryChanged(): void {
                        if (historySpanSpin.value !== root.viewModel.historySpanS)
                            historySpanSpin.value = root.viewModel.historySpanS
                    }
                }
            }

            PcButton {
                objectName: "waveFollowLive"
                visible: root.viewModel.isLive
                theme: root.theme
                text: root.viewModel.followLive ? "暂停跟随" : "跟随最新"
                onClicked: root.viewModel.toggleFollowLive()
            }
        }

        // 7. 主分栏工作区：左通道清单 + 右上主波形/XY + 右下统计分析
        T.SplitView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            orientation: Qt.Horizontal

            handle: Rectangle {
                implicitWidth: 8
                color: "transparent"
                Rectangle {
                    anchors.centerIn: parent
                    width: 2
                    height: Math.min(48, parent.height * 0.4)
                    radius: 1
                    color: T.SplitHandle.hovered || T.SplitHandle.pressed
                           ? root.theme.focusColor : root.theme.panelLine
                }
            }

            // 左侧可见通道侧栏
            PcCard {
                objectName: "channelPanel"
                visible: !root.viewModel.chartFullScreen
                theme: root.theme
                padding: 10
                T.SplitView.preferredWidth: 216
                T.SplitView.minimumWidth: 155
                T.SplitView.fillHeight: true

                cardContent: [
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 4
                        Text {
                            objectName: "waveChannelsHeading"
                            text: "可见通道"
                            color: root.theme.headingText
                            font.pixelSize: 14
                            font.weight: Font.Bold
                        }
                        Item { Layout.fillWidth: true }
                        Text {
                            objectName: "waveChannelsCount"
                            text: root.viewModel.channelsCountText
                            color: root.theme.mutedText
                            font.family: "Consolas"
                            font.pixelSize: 12
                        }
                    },

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 4
                        PcButton {
                            objectName: "wavePresetCurrent"
                            theme: root.theme
                            variant: "miniSeg"
                            text: "电流环"
                            enabled: root.viewModel.presetsEnabled
                            onClicked: root.viewModel.applyChannelPreset(0)
                        }
                        PcButton {
                            objectName: "wavePresetMotion"
                            theme: root.theme
                            variant: "miniSeg"
                            text: "运动"
                            enabled: root.viewModel.presetsEnabled
                            onClicked: root.viewModel.applyChannelPreset(1)
                        }
                        PcButton {
                            objectName: "wavePresetAll"
                            theme: root.theme
                            variant: "miniSeg"
                            text: "全选"
                            enabled: root.viewModel.presetsEnabled
                            onClicked: root.viewModel.applyChannelPreset(2)
                        }
                        Item { Layout.fillWidth: true }
                    },

                    ListView {
                        id: channelList
                        objectName: "waveChannels"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        bottomMargin: 6
                        boundsBehavior: Flickable.StopAtBounds
                        model: root.viewModel.channelItems
                        T.ScrollBar.vertical: T.ScrollBar {}

                        delegate: T.AbstractButton {
                            id: chRow
                            required property var modelData
                            readonly property bool chEnabled: Boolean(chRow.modelData.enabled)
                            readonly property bool chChecked: Boolean(chRow.modelData.checked)

                            width: channelList.width
                            implicitHeight: 28
                            leftPadding: 6
                            rightPadding: 6
                            enabled: chEnabled
                            hoverEnabled: true
                            Accessible.name: (String(chRow.modelData.name) + " " + String(chRow.modelData.unit)).trim()
                            T.ToolTip.visible: hovered && String(chRow.modelData.rawName).length > 0
                            T.ToolTip.text: String(chRow.modelData.rawName)
                            onClicked: root.viewModel.toggleChannel(chRow.modelData.index)

                            background: Rectangle {
                                radius: 4
                                color: chRow.chChecked
                                       ? root.theme.subtleBackground
                                       : (chRow.hovered ? root.theme.controlHover : "transparent")
                            }

                            contentItem: RowLayout {
                                spacing: 6

                                // 复选方框（只做视觉展示，点击由整行 AbstractButton 处理）
                                Rectangle {
                                    implicitWidth: 14; implicitHeight: 14; radius: 3
                                    color: !chRow.chEnabled ? root.theme.disabledSurface
                                           : (chRow.chChecked ? root.theme.primary : root.theme.surface)
                                    border.width: 1
                                    border.color: !chRow.chEnabled ? root.theme.disabledLine
                                                  : (chRow.chChecked ? root.theme.primary : root.theme.controlLine)
                                    Text {
                                        visible: chRow.chChecked
                                        anchors.centerIn: parent
                                        text: "✓"
                                        color: chRow.chEnabled ? root.theme.onPrimary : root.theme.disabledText
                                        font.pixelSize: 10
                                        font.weight: Font.Bold
                                    }
                                }

                                // 轨道色点
                                Rectangle {
                                    implicitWidth: 7; implicitHeight: 7; radius: 3.5
                                    color: chRow.modelData.color
                                    opacity: !chRow.chEnabled ? 0.37 : (chRow.chChecked ? 1.0 : 0.61)
                                }

                                Text {
                                    Layout.fillWidth: true
                                    text: String(chRow.modelData.name)
                                    color: chRow.chEnabled ? root.theme.panelText : root.theme.disabledText
                                    font.pixelSize: 13
                                    font.weight: chRow.chChecked ? Font.DemiBold : Font.Normal
                                    elide: Text.ElideRight
                                }

                                Text {
                                    text: String(chRow.modelData.unit)
                                    color: chRow.chEnabled ? root.theme.mutedText : root.theme.disabledText
                                    font.pixelSize: 12
                                }
                            }
                        }
                    }
                ]
            }

            // 右侧垂直分栏：主波形 / X-Y 图 / 统计分析图
            T.SplitView {
                id: plotSplit
                orientation: Qt.Vertical
                T.SplitView.fillWidth: true
                T.SplitView.fillHeight: true

                handle: Rectangle {
                    implicitHeight: 6
                    color: "transparent"
                    Rectangle {
                        anchors.centerIn: parent
                        width: Math.min(64, parent.width * 0.25)
                        height: 2
                        radius: 1
                        color: T.SplitHandle.hovered || T.SplitHandle.pressed
                               ? root.theme.focusColor : root.theme.panelLine
                    }
                }

                Item {
                    id: timePlotHost
                    objectName: "wavePlotPanel"
                    visible: root.viewModel.showTimePlot
                    T.SplitView.fillWidth: true
                    T.SplitView.fillHeight: !root.viewModel.showAnalysisPlot
                    T.SplitView.preferredHeight: root.viewModel.showAnalysisPlot ? plotSplit.height * 0.68 : plotSplit.height
                    T.SplitView.minimumHeight: 160

                    MouseArea {
                        anchors.fill: parent
                        acceptedButtons: Qt.LeftButton
                        onDoubleClicked: function(mouse: var): void {
                            if (mouse.x < 10 || mouse.y < 10 || mouse.x > timePlotHost.width - 10 || mouse.y > timePlotHost.height - 10)
                                root.viewModel.chartFullScreen = !root.viewModel.chartFullScreen
                            else
                                mouse.accepted = false
                        }
                    }

                    PcWavePlot {
                        anchors.fill: parent
                        theme: root.theme
                        controller: root.viewModel.timePlot
                    }
                }

                Item {
                    id: xyPlotHost
                    objectName: "waveXyPlot"
                    visible: root.viewModel.showXyPlot
                    T.SplitView.fillWidth: true
                    T.SplitView.fillHeight: !root.viewModel.showAnalysisPlot
                    T.SplitView.preferredHeight: root.viewModel.showAnalysisPlot ? plotSplit.height * 0.68 : plotSplit.height
                    T.SplitView.minimumHeight: 160

                    PcXyPlot {
                        anchors.fill: parent
                        theme: root.theme
                        controller: root.viewModel.xyPlot
                    }
                }

                PcAnalysisPlot {
                    id: analysisPlotHost
                    objectName: "waveAnalysis"
                    visible: root.viewModel.showAnalysisPlot
                    theme: root.theme
                    controller: root.viewModel.analysisPlot
                    T.SplitView.fillWidth: true
                    T.SplitView.fillHeight: !(root.viewModel.showTimePlot || root.viewModel.showXyPlot)
                    T.SplitView.preferredHeight: (root.viewModel.showTimePlot || root.viewModel.showXyPlot) ? plotSplit.height * 0.32 : plotSplit.height
                    T.SplitView.minimumHeight: 150
                }
            }
        }
    }

    // 弹出菜单：打开基线
    T.Menu {
        id: baselineMenu
        T.MenuItem {
            text: "打开 CSV…"
            onTriggered: { root.filePickCandidate = false; csvDialog.open() }
        }
        T.MenuItem {
            text: "打开 CLI 试验目录…"
            onTriggered: { root.filePickCandidate = false; cliDirDialog.open() }
        }
    }

    // 弹出菜单：叠加候选
    T.Menu {
        id: candidateMenu
        T.MenuItem {
            text: "打开 CSV…"
            onTriggered: { root.filePickCandidate = true; csvDialog.open() }
        }
        T.MenuItem {
            text: "打开 CLI 试验目录…"
            onTriggered: { root.filePickCandidate = true; cliDirDialog.open() }
        }
        T.MenuSeparator {}
        T.MenuItem {
            objectName: "waveClearCandidate"
            text: "清除候选"
            enabled: root.viewModel.hasCandidate
            onTriggered: root.viewModel.clearCandidate()
        }
    }

    // 右键清除缓存菜单
    T.Menu {
        id: historyMenu
        T.MenuItem {
            text: "清除采样缓存"
            enabled: root.viewModel.hasLiveSamples
            onTriggered: root.viewModel.clearLiveHistory()
        }
    }

    // 绘图设置弹窗
    T.Popup {
        id: formatPopup
        x: Math.max(8, root.width - width - 24)
        y: 120
        width: 270
        padding: 12
        background: Rectangle {
            radius: 8
            color: root.theme.surface
            border.width: 1
            border.color: root.theme.panelLine
        }
        contentItem: GridLayout {
            columns: 2
            columnSpacing: 10
            rowSpacing: 8

            Text { text: "曲线线宽"; color: root.theme.panelText; font.pixelSize: 13 }
            PcSpinField {
                id: lwSpin
                theme: root.theme; Layout.fillWidth: true
                from: 0.5; to: 6.0; stepSize: 0.1; decimals: 1; suffix: "px"
                value: root.viewModel.lineWidth
                onValueEdited: function(v: real): void { root.viewModel.lineWidth = v }
                Connections { target: root.viewModel; function onStateChanged(): void { if (lwSpin.value !== root.viewModel.lineWidth) lwSpin.value = root.viewModel.lineWidth } }
            }

            Text { text: "横轴小数位"; color: root.theme.panelText; font.pixelSize: 13 }
            PcSpinField {
                id: xdSpin
                theme: root.theme; Layout.fillWidth: true
                from: -1; to: 9; stepSize: 1; decimals: 0; suffix: xdSpin.value < 0 ? "自动" : ""
                value: root.viewModel.xDecimals
                onValueEdited: function(v: real): void { root.viewModel.xDecimals = Math.round(v) }
                Connections { target: root.viewModel; function onStateChanged(): void { if (xdSpin.value !== root.viewModel.xDecimals) xdSpin.value = root.viewModel.xDecimals } }
            }

            Text { text: "纵轴小数位"; color: root.theme.panelText; font.pixelSize: 13 }
            PcSpinField {
                id: ydSpin
                theme: root.theme; Layout.fillWidth: true
                from: -1; to: 9; stepSize: 1; decimals: 0; suffix: ydSpin.value < 0 ? "自动" : ""
                value: root.viewModel.yDecimals
                onValueEdited: function(v: real): void { root.viewModel.yDecimals = Math.round(v) }
                Connections { target: root.viewModel; function onStateChanged(): void { if (ydSpin.value !== root.viewModel.yDecimals) ydSpin.value = root.viewModel.yDecimals } }
            }

            Text { text: "缓存容量（点）"; color: root.theme.panelText; font.pixelSize: 13 }
            PcSpinField {
                id: limSpin
                objectName: "waveHistoryLimit"
                theme: root.theme; Layout.fillWidth: true
                from: 100; to: 1000000; stepSize: 1000; decimals: 0
                value: root.viewModel.historyLimit
                onValueEdited: function(v: real): void { root.viewModel.historyLimit = Math.round(v) }
                Connections { target: root.viewModel; function onStateChanged(): void { if (limSpin.value !== root.viewModel.historyLimit) limSpin.value = root.viewModel.historyLimit } }
            }
        }
    }

    // 多横轴弹窗
    T.Popup {
        id: extraXPopup
        x: Math.max(8, extraXBtn.x)
        y: 160
        width: 220
        padding: 10
        background: Rectangle {
            radius: 8
            color: root.theme.surface
            border.width: 1
            border.color: root.theme.panelLine
        }
        contentItem: ColumnLayout {
            spacing: 4
            Text { text: "附加 X 轴信号"; color: root.theme.headingText; font.pixelSize: 13; font.weight: Font.DemiBold }
            Repeater {
                model: root.viewModel.extraXOptions
                delegate: PcCheckBox {
                    id: exChk
                    required property var modelData
                    theme: root.theme
                    Layout.fillWidth: true
                    text: String(exChk.modelData.name)
                    checked: Boolean(exChk.modelData.checked)
                    enabled: Boolean(exChk.modelData.enabled)
                    onToggled: root.viewModel.toggleExtraX(exChk.modelData.index)
                }
            }
        }
    }
}
