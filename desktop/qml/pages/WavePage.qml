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
    readonly property WavePlotController plot: viewModel.timePlot
    readonly property bool stacked: width > 0 && width < 900
    readonly property int channelColumn: 134

    function timeText(seconds: real, signed: bool): string {
        if (!Number.isFinite(seconds)) return "—"
        const text = plot.useMilliseconds ? (seconds * 1000).toFixed(3) + " ms" : seconds.toFixed(3) + " s"
        return signed && seconds > 0 ? "+" + text : text
    }

    function windowText(): string {
        const scale = plot.useMilliseconds ? 1000 : 1
        const digits = (plot.timeMax - plot.timeMin) * scale < 15 ? 2 : 1
        return (plot.timeMin * scale).toFixed(digits) + "–" + (plot.timeMax * scale).toFixed(digits)
                + (plot.useMilliseconds ? " ms" : " s")
    }

    function hintText(): string {
        const rows = viewModel.isPlayback && viewModel.hasCandidate ? "每格上面是基线，下面是候选。" : ""
        if (viewModel.showXyPlot) return rows + "横轴换回时间后才能移动游标。"
        if (plot.liveRunning) return rows + "正在跟随最新样点，暂停跟随后才能放游标。"
        return rows + "单击波形放游标，拖动可微调；滚轮缩放，按住中键平移；双击样点测量间隔。"
    }

    // 表格里只放能并排看的位数，完整读数在提示里。
    function shortValue(value: string): string {
        const number = Number(value)
        if (!Number.isFinite(number)) return "—"
        const size = Math.abs(number)
        // 小信号至少留三位有效数字，不然毫安级电流和微小跟随误差会被四舍五入掉。
        const digits = size < 0.1 ? Math.min(6, 2 - Math.floor(Math.log10(size))) : size < 10 ? 4 : size < 1000 ? 2 : 0
        const text = Number.isInteger(number) ? String(number)
                   : size < 1e-5 ? number.toExponential(1) : number.toFixed(digits)
        return value.startsWith("+") ? "+" + text : text
    }

    function pick(candidate: bool, directory: bool): void {
        filePickCandidate = candidate
        if (directory) cliDirDialog.open()
        else csvDialog.open()
    }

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
        onApplyRequested: function(pairs: var): void {
            root.viewModel.applyManualRanges(pairs)
        }
    }

    component Label: Text {
        color: root.theme.mutedText
        font.pixelSize: 13
        elide: Text.ElideRight
    }

    // 一行录波来源：线型、名称、说明和它的操作。
    component Source: RowLayout {
        id: source
        property string name: ""
        property string text: ""
        property bool dashed: false
        property bool loaded: true
        property alias textName: sourceText.objectName
        default property alias actions: actionSlot.data

        Layout.fillWidth: true
        Layout.preferredWidth: 1
        spacing: 10

        Row {
            spacing: source.dashed ? 4 : 0
            Repeater {
                model: source.dashed ? 3 : 1
                delegate: Rectangle {
                    width: source.dashed ? 6 : 26
                    height: 2
                    color: source.loaded ? root.theme.headingText : root.theme.mutedText
                }
            }
        }
        Text {
            text: source.name
            color: source.loaded ? root.theme.headingText : root.theme.mutedText
            font.pixelSize: 14
            font.weight: Font.DemiBold
        }
        Text {
            id: sourceText
            Layout.fillWidth: true
            text: source.text
            Accessible.name: source.name
            Accessible.description: text
            color: source.loaded ? root.theme.panelText : root.theme.mutedText
            font.pixelSize: 14
            elide: Text.ElideMiddle
            T.ToolTip.visible: sourceHover.hovered && truncated
            T.ToolTip.text: text
            HoverHandler { id: sourceHover }
        }
        RowLayout { id: actionSlot; spacing: 8 }
    }

    component SourceMenu: T.Menu {
        id: sourceMenu
        implicitWidth: 196
        padding: 4
        background: Rectangle {
            radius: 7
            color: root.theme.surface
            border.width: 1
            border.color: root.theme.panelLine
        }
        delegate: T.MenuItem {
            id: menuItem
            implicitHeight: 32
            contentItem: Text {
                leftPadding: 6
                text: menuItem.text
                color: menuItem.enabled ? root.theme.controlText : root.theme.disabledText
                font.pixelSize: 14
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                radius: 5
                color: menuItem.highlighted ? root.theme.controlHover : "transparent"
            }
        }
    }

    // 游标在两个位置之间切换；选中的那个会在下次单击波形时放下。
    component CursorChip: T.AbstractButton {
        id: chip
        required property int slot
        readonly property bool next: root.plot.nextCursor === slot
        Layout.fillWidth: true
        Layout.preferredWidth: 1
        implicitHeight: chipColumn.implicitHeight + 10
        topPadding: 5
        focusPolicy: Qt.StrongFocus
        hoverEnabled: true
        Accessible.name: "游标 " + (slot === 0 ? "A" : "B")
        T.ToolTip.visible: hovered
        T.ToolTip.delay: 450
        T.ToolTip.text: "点一下，下次单击波形就放这个游标"
        onClicked: root.plot.nextCursor = slot
        background: Rectangle {
            radius: 5
            color: chip.next ? root.theme.surface : (chip.hovered ? root.theme.controlHover : "transparent")
            border.width: chip.next || chip.visualFocus ? 1 : 0
            border.color: chip.visualFocus ? root.theme.focusColor : root.theme.accent
        }
        contentItem: Column {
            id: chipColumn
            leftPadding: 10
            Label { text: "游标 " + (chip.slot === 0 ? "A" : "B") }
            CursorTime { text: root.timeText(Number(root.plot.cursorMarks[chip.slot].time), false) }
        }
    }

    component CursorTime: Text {
        color: root.theme.headingText
        font.family: "Consolas"
        font.pixelSize: 15
        font.weight: Font.DemiBold
    }

    // 可换行的一组控件；needed 是全部排成一行要的宽度。
    component ControlFlow: Flow {
        id: controlFlow
        readonly property real needed: {
            let total = -spacing
            for (const item of children) {
                if (item.visible) total += item.width + spacing
            }
            return total
        }
        spacing: 12
    }

    component ChannelRow: T.AbstractButton {
        id: row
        required property int index
        readonly property var channel: root.viewModel.channelItems[index]
        readonly property bool shown: Boolean(channel.checked)
        readonly property var readings: shown
            ? root.plot.readouts.filter(reading => reading.channel === channel.name) : []

        function column(key: string): string {
            return readings.map(reading => root.shortValue(String(reading[key]))).join("\n")
        }

        objectName: "waveChannel-" + channel.rawName
        width: ListView.view ? ListView.view.width : 300
        implicitHeight: Math.max(30, 10 + 19 * readings.length)
        rightPadding: 10
        enabled: Boolean(channel.enabled)
        hoverEnabled: true
        focusPolicy: Qt.StrongFocus
        checkable: false
        Accessible.role: Accessible.CheckBox
        Accessible.checked: shown
        Accessible.name: (String(channel.name) + " " + String(channel.unit)).trim()
        T.ToolTip.visible: hovered
        T.ToolTip.delay: 450
        T.ToolTip.text: [String(channel.rawName)].concat(readings.map(reading =>
            reading.run + "：A " + reading.valA + "，B " + reading.valB + "，B − A " + reading.delta)).join("\n")
        onClicked: root.viewModel.toggleChannel(channel.index)

        background: Rectangle {
            color: row.hovered ? root.theme.controlHover : "transparent"
            border.width: row.visualFocus ? 2 : 0
            border.color: root.theme.focusColor
            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 1
                color: root.theme.rowLine
            }
        }
        contentItem: RowLayout {
            spacing: 6
            RowLayout {
                Layout.preferredWidth: root.channelColumn
                Layout.maximumWidth: root.channelColumn
                spacing: 6
                Rectangle {
                    implicitWidth: 15
                    implicitHeight: 15
                    radius: 3
                    color: !row.enabled ? root.theme.disabledSurface : (row.shown ? row.channel.color : root.theme.surface)
                    border.width: 1
                    border.color: !row.enabled ? root.theme.disabledLine : row.channel.color
                    Text {
                        visible: row.shown
                        anchors.centerIn: parent
                        text: "✓"
                        color: root.theme.plotCanvas
                        font.pixelSize: 11
                        font.weight: Font.Bold
                    }
                }
                Text {
                    text: String(row.channel.name)
                    color: row.enabled ? root.theme.panelText : root.theme.disabledText
                    font.pixelSize: 13
                    font.weight: row.shown ? Font.DemiBold : Font.Normal
                    elide: Text.ElideRight
                    Layout.maximumWidth: 84
                }
                Label {
                    Layout.fillWidth: true
                    text: String(row.channel.unit)
                    color: row.enabled ? root.theme.mutedText : root.theme.disabledText
                    font.pixelSize: 12
                }
            }
            Reading { text: row.column("valA") }
            Reading { text: row.column("valB") }
            Reading { text: row.column("delta") }
        }
    }

    component Reading: Text {
        Layout.preferredWidth: 1
        Layout.fillWidth: true
        horizontalAlignment: Text.AlignRight
        color: root.theme.panelText
        font.family: "Consolas"
        font.pixelSize: 12
        lineHeight: 1.25
    }

    Flickable {
        id: scroll
        anchors.fill: parent
        contentWidth: width
        // 窄窗口里图和读数表上下排，各留够高度，整页滚动。
        contentHeight: root.stacked ? toolsCard.implicitHeight + 24 + 12 + Math.max(732, height - toolsCard.implicitHeight - 36) : height
        // 按住拖动要留给游标和分栏，整页只跟滚轮走；滚轮停在波形上时缩放波形。
        acceptedButtons: Qt.NoButton
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        T.ScrollBar.vertical: T.ScrollBar { visible: root.stacked }

        ColumnLayout {
            x: root.viewModel.chartFullScreen ? 6 : 12
            y: x
            width: scroll.width - 2 * x
            height: scroll.contentHeight - 2 * y
            spacing: root.viewModel.chartFullScreen ? 6 : 12

            // ── 录波来源和看图方式 ────────────────────────────────────────
            PcCard {
                id: toolsCard
                padding: 12
                contentSpacing: 10
                Layout.fillWidth: true

                cardContent: [
                    GridLayout {
                        visible: root.viewModel.isPlayback && !root.viewModel.chartFullScreen
                        Layout.fillWidth: true
                        columns: root.stacked ? 1 : 2
                        columnSpacing: 24
                        rowSpacing: 8

                        Source {
                            name: "基线"
                            textName: "waveBaselineSource"
                            text: root.viewModel.baselineSource
                            loaded: root.viewModel.hasBaseline
                            PcButton {
                                objectName: "waveOpenBaseline"
                                text: "打开…"
                                onClicked: baselineMenu.popup(this, 0, height + 4)
                            }
                        }
                        Source {
                            name: "候选"
                            textName: "waveCandidateSource"
                            text: root.viewModel.candidateSource
                            dashed: true
                            loaded: root.viewModel.hasCandidate
                            PcButton {
                                objectName: "waveOpenCandidate"
                                text: root.viewModel.hasCandidate ? "更换…" : "叠加…"
                                enabled: root.viewModel.hasBaseline
                                onClicked: candidateMenu.popup(this, 0, height + 4)
                            }
                            PcButton {
                                objectName: "waveClearCandidate"
                                visible: root.viewModel.hasCandidate
                                text: "移除"
                                onClicked: root.viewModel.clearCandidate()
                            }
                        }
                    },

                    PcDivider {
                        visible: root.viewModel.isPlayback && !root.viewModel.chartFullScreen
                        Layout.fillWidth: true
                    },

                    GridLayout {
                        id: controls
                        readonly property bool oneRow: viewControls.needed + rangeControls.needed + 12 <= width
                        Layout.fillWidth: true
                        columns: oneRow ? 2 : 1
                        columnSpacing: 12
                        rowSpacing: 8

                        ControlFlow {
                            id: viewControls
                            Layout.fillWidth: true

                            Rectangle {
                                width: modeRow.implicitWidth + 6
                                height: 32
                                radius: 6
                                color: root.theme.subtleBackground
                                border.width: 1
                                border.color: root.theme.panelLine
                                Row {
                                    id: modeRow
                                    anchors.centerIn: parent
                                    spacing: 2
                                    PcButton {
                                        objectName: "waveReplay"
                                        variant: "segment"
                                        fontSize: 14
                                        implicitHeight: 26
                                        text: "录波回放"
                                        activeState: root.viewModel.isPlayback
                                        enabled: !root.viewModel.isLive || root.viewModel.liveAvailable
                                        onClicked: root.viewModel.returnToPlayback()
                                    }
                                    PcButton {
                                        objectName: "waveLive"
                                        variant: "segment"
                                        fontSize: 14
                                        implicitHeight: 26
                                        text: "实时示波"
                                        activeState: !root.viewModel.isPlayback
                                        enabled: !root.viewModel.isPlayback || root.viewModel.liveAvailable
                                        tooltipText: enabled ? "" : "只支持旧固件（fw < 5）的串口连接。当前固件的实时波形在试转页"
                                        onClicked: if (root.viewModel.isPlayback) root.viewModel.toggleLive()
                                    }
                                }
                            }

                            Row {
                                visible: root.viewModel.isPlayback
                                spacing: 8
                                Label { anchors.verticalCenter: parent.verticalCenter; text: "动作" }
                                PcComboBox {
                                    objectName: "waveAction"
                                    width: 196
                                    height: 32
                                    enabled: root.viewModel.actionOptions.length > 0
                                    model: root.viewModel.actionOptions
                                    onActivated: function(index: int): void { root.viewModel.setActionIndex(index) }
                                    Binding on currentIndex { value: root.viewModel.actionIndex }
                                    T.ToolTip.visible: hovered && root.viewModel.actionTooltip.length > 0
                                    T.ToolTip.delay: 450
                                    T.ToolTip.text: root.viewModel.actionTooltip
                                }
                            }

                            Row {
                                spacing: 8
                                Label { anchors.verticalCenter: parent.verticalCenter; text: "横轴" }
                                PcComboBox {
                                    objectName: "waveXAxis"
                                    Accessible.name: "横轴"
                                    width: 116
                                    height: 32
                                    model: root.viewModel.xAxisOptions
                                    onActivated: function(index: int): void { root.viewModel.xAxisIndex = index }
                                    Binding on currentIndex { value: root.viewModel.xAxisIndex }
                                }
                                PcButton {
                                    objectName: "waveExtraX"
                                    visible: root.viewModel.extraXVisible
                                    text: "多横轴…"
                                    onClicked: extraXPopup.openUnder(this)
                                }
                            }

                            Row {
                                spacing: 8
                                Label { anchors.verticalCenter: parent.verticalCenter; text: "分析" }
                                PcComboBox {
                                    objectName: "waveAnalysisMode"
                                    Accessible.name: "分析"
                                    width: 96
                                    height: 32
                                    model: root.viewModel.analysisModeOptions
                                    onActivated: function(index: int): void { root.viewModel.analysisModeIndex = index }
                                    Binding on currentIndex { value: root.viewModel.analysisModeIndex }
                                }
                                PcCheckBox {
                                    objectName: "waveShowPrimary"
                                    height: 32
                                    visible: root.viewModel.showAnalysisPlot
                                    text: "同时显示主图"
                                    onToggled: root.viewModel.showPrimary = checked
                                    Binding on checked { value: root.viewModel.showPrimary }
                                }
                            }
                        }

                        ControlFlow {
                            id: rangeControls
                            spacing: 8
                            Layout.fillWidth: !controls.oneRow

                            PcButton {
                                objectName: "waveAutoRange"
                                text: "自动量程"
                                onClicked: root.viewModel.resetAllViews()
                            }
                            PcButton {
                                objectName: "waveManualRange"
                                text: "手动量程…"
                                enabled: root.viewModel.rangeAvailable
                                onClicked: {
                                    const axes = root.viewModel.collectRangeAxes()
                                    if (axes.length > 0) rangeDialog.openWithAxes(axes)
                                }
                            }
                            PcButton {
                                objectName: "waveFormat"
                                text: "绘图设置…"
                                onClicked: formatPopup.openUnder(this)
                            }
                            PcButton {
                                objectName: "waveFocus"
                                activeState: root.viewModel.chartFullScreen
                                text: root.viewModel.chartFullScreen ? "退出全屏" : "全屏图表"
                                onClicked: root.viewModel.chartFullScreen = !root.viewModel.chartFullScreen
                            }
                        }
                    },

                    // 实时采样缓存回看条
                    RowLayout {
                        visible: root.viewModel.historyVisible
                        Layout.fillWidth: true
                        spacing: 10

                        PcButton {
                            objectName: "waveLiveToggle"
                            text: root.viewModel.isLive ? "停止示波" : "重新开始"
                            enabled: root.viewModel.liveAvailable
                            onClicked: root.viewModel.toggleLive()
                        }
                        PcButton {
                            objectName: "waveFollowLive"
                            visible: root.viewModel.isLive
                            text: root.viewModel.followLive ? "暂停跟随" : "跟随最新"
                            onClicked: root.viewModel.toggleFollowLive()
                        }

                        Label { text: "采样缓存" }
                        PcSlider {
                            id: historySlider
                            objectName: "waveHistory"
                            Layout.fillWidth: true
                            Accessible.name: "采样缓存"
                            from: 0
                            to: Math.max(0, root.viewModel.historyMax)
                            stepSize: 10
                            enabled: root.viewModel.historyMax > 0
                            onMoved: root.viewModel.scrubHistory(Math.round(value))
                            Binding on value {
                                value: root.viewModel.historyValue
                                when: !historySlider.pressed
                                restoreMode: Binding.RestoreNone
                            }
                        }
                        Label {
                            objectName: "waveHistoryRange"
                            text: root.viewModel.historyRangeText
                            font.family: "Consolas"
                        }
                        Label { text: "时窗" }
                        PcSpinField {
                            objectName: "waveHistorySpan"
                            implicitWidth: 104
                            from: 0.05; to: 100000; stepSize: 1; decimals: 2
                            suffix: "s"
                            accessibleName: "时窗"
                            onValueEdited: function(v: real): void { root.viewModel.historySpanS = v }
                            Binding on value { value: root.viewModel.historySpanS }
                        }
                        PcButton {
                            objectName: "waveClearHistory"
                            text: "清空"
                            enabled: root.viewModel.hasLiveSamples
                            onClicked: root.viewModel.clearLiveHistory()
                        }
                    }
                ]
            }

            // ── 左边波形，右边通道勾选和游标读数 ──────────────────────────
            T.SplitView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                orientation: root.stacked ? Qt.Vertical : Qt.Horizontal

                handle: Item {
                    implicitWidth: 12
                    implicitHeight: 12
                    Rectangle {
                        anchors.centerIn: parent
                        width: root.stacked ? 48 : 2
                        height: root.stacked ? 2 : 48
                        radius: 1
                        visible: T.SplitHandle.hovered || T.SplitHandle.pressed
                        color: root.theme.focusColor
                    }
                }

                PcCard {
                    padding: 12
                    contentSpacing: 6
                    T.SplitView.fillWidth: true
                    T.SplitView.fillHeight: true
                    T.SplitView.minimumWidth: 320
                    T.SplitView.minimumHeight: 320

                    cardContent: [
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.leftMargin: 64
                            spacing: 12
                            Text {
                                id: statusLine
                                objectName: "waveAlignment"
                                Layout.fillWidth: true
                                text: root.viewModel.statusText
                                Accessible.description: text
                                color: root.viewModel.statusError ? root.theme.statusDangerInk : root.theme.mutedText
                                font.pixelSize: 13
                                elide: Text.ElideRight
                                T.ToolTip.visible: statusHover.hovered && truncated
                                T.ToolTip.text: text
                                HoverHandler { id: statusHover }
                            }
                            Label {
                                visible: root.viewModel.showTimePlot && root.plot.trackCount > 0
                                text: "窗口 " + root.windowText()
                            }
                        },

                        T.SplitView {
                            id: plotSplit
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            orientation: Qt.Vertical

                            handle: Item {
                                implicitHeight: 8
                                Rectangle {
                                    anchors.centerIn: parent
                                    width: 48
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
                                T.SplitView.preferredHeight: root.viewModel.showAnalysisPlot ? plotSplit.height * 0.62 : plotSplit.height
                                T.SplitView.minimumHeight: 120

                                // 双击图的边缘切换全屏，中间的双击留给波形测量。
                                MouseArea {
                                    anchors.fill: parent
                                    onDoubleClicked: function(mouse: var): void {
                                        if (mouse.x < 10 || mouse.y < 10 || mouse.x > width - 10 || mouse.y > height - 10)
                                            root.viewModel.chartFullScreen = !root.viewModel.chartFullScreen
                                    }
                                }

                                Text {
                                    visible: root.plot.trackCount === 0
                                    anchors.centerIn: parent
                                    text: root.viewModel.channelItems.length > 0 ? "在通道表里勾选要看的通道。" : "打开录波后在这里看波形。"
                                    color: root.theme.mutedText
                                    font.pixelSize: 14
                                }

                                Flickable {
                                    id: trackScroll
                                    anchors.fill: parent
                                    contentWidth: width
                                    contentHeight: Math.max(height, timePlot.Layout.minimumHeight, timePlot.implicitHeight)
                                    interactive: false
                                    clip: true
                                    T.ScrollBar.vertical: T.ScrollBar { visible: trackScroll.contentHeight > trackScroll.height + 1 }

                                    PcWavePlot {
                                        id: timePlot
                                        width: trackScroll.width
                                        height: trackScroll.contentHeight
                                        controller: root.plot
                                        showReadouts: root.viewModel.chartFullScreen
                                    }
                                }
                            }

                            Item {
                                objectName: "waveXyPlot"
                                visible: root.viewModel.showXyPlot
                                T.SplitView.fillWidth: true
                                T.SplitView.fillHeight: !root.viewModel.showAnalysisPlot
                                T.SplitView.preferredHeight: root.viewModel.showAnalysisPlot ? plotSplit.height * 0.62 : plotSplit.height
                                T.SplitView.minimumHeight: 160

                                PcXyPlot {
                                    anchors.fill: parent
                                    controller: root.viewModel.xyPlot
                                }
                            }

                            PcAnalysisPlot {
                                objectName: "waveAnalysis"
                                visible: root.viewModel.showAnalysisPlot
                                controller: root.viewModel.analysisPlot
                                T.SplitView.fillWidth: true
                                T.SplitView.fillHeight: !(root.viewModel.showTimePlot || root.viewModel.showXyPlot)
                                T.SplitView.preferredHeight: (root.viewModel.showTimePlot || root.viewModel.showXyPlot) ? plotSplit.height * 0.38 : plotSplit.height
                                T.SplitView.minimumHeight: 150
                            }
                        }
                    ]
                }

                PcCard {
                    objectName: "channelPanel"
                    visible: !root.viewModel.chartFullScreen
                    padding: 14
                    contentSpacing: 10
                    T.SplitView.preferredWidth: 372
                    T.SplitView.minimumWidth: 300
                    T.SplitView.preferredHeight: 400
                    T.SplitView.minimumHeight: 240
                    T.SplitView.fillHeight: !root.stacked

                    cardContent: [
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            Text {
                                objectName: "waveChannelsHeading"
                                text: "通道与读数"
                                color: root.theme.headingText
                                font.pixelSize: 15
                                font.weight: Font.Bold
                            }
                            Label {
                                objectName: "waveChannelsCount"
                                Layout.fillWidth: true
                                text: root.viewModel.channelsCountText
                                font.family: "Consolas"
                            }
                            PcButton {
                                objectName: "wavePresetCurrent"
                                implicitHeight: 28
                                fontSize: 13
                                text: "电流环"
                                enabled: root.viewModel.presetsEnabled
                                onClicked: root.viewModel.applyChannelPreset(0)
                            }
                            PcButton {
                                objectName: "wavePresetMotion"
                                implicitHeight: 28
                                fontSize: 13
                                text: "运动"
                                enabled: root.viewModel.presetsEnabled
                                onClicked: root.viewModel.applyChannelPreset(1)
                            }
                            PcButton {
                                objectName: "wavePresetAll"
                                implicitHeight: 28
                                fontSize: 13
                                text: "全选"
                                enabled: root.viewModel.presetsEnabled
                                onClicked: root.viewModel.applyChannelPreset(2)
                            }
                        },

                        Rectangle {
                            Layout.fillWidth: true
                            implicitHeight: chips.implicitHeight + 8
                            radius: 6
                            color: root.theme.subtleBackground
                            RowLayout {
                                id: chips
                                anchors.fill: parent
                                anchors.margins: 4
                                spacing: 4
                                CursorChip { objectName: "waveCursorA"; slot: 0 }
                                CursorChip { objectName: "waveCursorB"; slot: 1 }
                                Column {
                                    Layout.fillWidth: true
                                    Layout.preferredWidth: 1
                                    leftPadding: 10
                                    Label { text: "B − A" }
                                    CursorTime {
                                        objectName: "waveCursorDelta"
                                        text: root.timeText(Number(root.plot.cursorMarks[1].time) - Number(root.plot.cursorMarks[0].time), true)
                                    }
                                }
                            }
                        },

                        RowLayout {
                            visible: root.plot.hasCursors || root.plot.measurementSummary.length > 0
                            Layout.fillWidth: true
                            spacing: 8
                            Label {
                                objectName: "waveMeasurement"
                                Layout.fillWidth: true
                                text: root.plot.measurementSummary
                                color: root.theme.panelText
                                wrapMode: Text.WordWrap
                                elide: Text.ElideNone
                            }
                            PcLink {
                                objectName: "waveClearCursors"
                                text: "清除游标"
                                onClicked: root.plot.clearCursors()
                            }
                        },

                        RowLayout {
                            Layout.fillWidth: true
                            Layout.rightMargin: 10
                            spacing: 6
                            Label { Layout.preferredWidth: root.channelColumn; text: "通道" }
                            Reading { text: "A"; color: root.theme.mutedText }
                            Reading { text: "B"; color: root.theme.mutedText }
                            Reading { text: "B − A"; color: root.theme.mutedText }
                        },

                        ListView {
                            id: channelList
                            objectName: "waveChannels"
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.minimumHeight: 100
                            clip: true
                            boundsBehavior: Flickable.StopAtBounds
                            // 只给数量：勾选和读数变化时行不重建，滚动位置和焦点都保留。
                            model: root.viewModel.channelItems.length
                            T.ScrollBar.vertical: T.ScrollBar {}

                            delegate: ChannelRow {}
                        },

                        PcDivider { Layout.fillWidth: true },
                        Label {
                            Layout.fillWidth: true
                            text: root.hintText()
                            wrapMode: Text.WordWrap
                            elide: Text.ElideNone
                            lineHeight: 1.3
                        }
                    ]
                }
            }
        }
    }

    SourceMenu {
        id: baselineMenu
        T.Action { text: "打开 CSV…"; onTriggered: root.pick(false, false) }
        T.Action { text: "打开 CLI 试验目录…"; onTriggered: root.pick(false, true) }
        T.Action { text: "电机模型演示"; onTriggered: root.viewModel.openDemo() }
    }

    SourceMenu {
        id: candidateMenu
        T.Action { text: "打开 CSV…"; onTriggered: root.pick(true, false) }
        T.Action { text: "打开 CLI 试验目录…"; onTriggered: root.pick(true, true) }
    }

    // 绘图设置弹窗
    T.Popup {
        id: formatPopup
        function openUnder(button: Item): void {
            const at = button.mapToItem(root, 0, button.height + 4)
            x = Math.max(8, Math.min(at.x, root.width - width - 8))
            y = at.y
            open()
        }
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

            Text { text: "采样间隔"; color: root.theme.panelText; font.pixelSize: 13 }
            PcSpinField {
                id: intervalSpin
                objectName: "waveSampleInterval"
                Layout.fillWidth: true
                from: 0; to: 10000; stepSize: 0.1; decimals: 6
                suffix: intervalSpin.value === 0 ? "自动" : "ms"
                accessibleName: "采样间隔"
                onValueEdited: function(v: real): void { root.viewModel.sampleIntervalMs = v }
                Binding { target: intervalSpin; property: "value"; value: root.viewModel.sampleIntervalMs; restoreMode: Binding.RestoreNone }
            }

            Text { text: "曲线线宽"; color: root.theme.panelText; font.pixelSize: 13 }
            PcSpinField {
                id: lwSpin
                Layout.fillWidth: true
                from: 0.5; to: 6.0; stepSize: 0.1; decimals: 1; suffix: "px"
                onValueEdited: function(v: real): void { root.viewModel.lineWidth = v }
                Binding { target: lwSpin; property: "value"; value: root.viewModel.lineWidth; restoreMode: Binding.RestoreNone }
            }

            Text { text: "横轴小数位"; color: root.theme.panelText; font.pixelSize: 13 }
            PcSpinField {
                id: xdSpin
                Layout.fillWidth: true
                from: -1; to: 9; stepSize: 1; decimals: 0; suffix: xdSpin.value < 0 ? "自动" : ""
                onValueEdited: function(v: real): void { root.viewModel.xDecimals = Math.round(v) }
                Binding { target: xdSpin; property: "value"; value: root.viewModel.xDecimals; restoreMode: Binding.RestoreNone }
            }

            Text { text: "纵轴小数位"; color: root.theme.panelText; font.pixelSize: 13 }
            PcSpinField {
                id: ydSpin
                Layout.fillWidth: true
                from: -1; to: 9; stepSize: 1; decimals: 0; suffix: ydSpin.value < 0 ? "自动" : ""
                onValueEdited: function(v: real): void { root.viewModel.yDecimals = Math.round(v) }
                Binding { target: ydSpin; property: "value"; value: root.viewModel.yDecimals; restoreMode: Binding.RestoreNone }
            }

            Text { text: "缓存容量（点）"; color: root.theme.panelText; font.pixelSize: 13 }
            PcSpinField {
                id: limSpin
                objectName: "waveHistoryLimit"
                Layout.fillWidth: true
                from: 100; to: 1000000; stepSize: 1000; decimals: 0
                onValueEdited: function(v: real): void { root.viewModel.historyLimit = Math.round(v) }
                Binding { target: limSpin; property: "value"; value: root.viewModel.historyLimit; restoreMode: Binding.RestoreNone }
            }
        }
    }

    // 多横轴弹窗
    T.Popup {
        id: extraXPopup
        function openUnder(button: Item): void {
            const at = button.mapToItem(root, 0, button.height + 4)
            x = Math.max(8, Math.min(at.x, root.width - width - 8))
            y = at.y
            open()
        }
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
