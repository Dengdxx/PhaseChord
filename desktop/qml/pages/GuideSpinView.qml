pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

// 试转页：左边选模式、给目标、改参数，底部操作栏一次只给一件该做的事；右边看读数和波形。
Item {
    id: root
    objectName: "guideSpinPanel"
    property ThemeManager theme: PcTheme
    required property GuideSpinViewModel viewModel

    readonly property bool narrow: width > 0 && width < 940
    readonly property bool pageActive: visible && (!Window.window || Window.window.visible)

    // 参数表按模式切换行。先归并成一个整数，行模型只在真正换表时重建，编辑时不丢焦点。
    readonly property int tableKind: viewModel.benchTab ? 0
        : (viewModel.mode === GuideSpinViewModel.CurrentMode ? 1
           : (viewModel.outerView === GuideSpinViewModel.ImpedanceView ? 4
              : (viewModel.outerView === GuideSpinViewModel.CascadeView ? 2 : 3)))
    readonly property var tableRows: {
        switch (tableKind) {
        case 0: return viewModel.benchSpecs
        case 1: return viewModel.innerSpecs
        case 2: return viewModel.cascadeSpecs.concat(viewModel.sharedOuterSpecs)
        case 3: return viewModel.singleSpecs.concat(viewModel.sharedOuterSpecs)
        }
        return viewModel.sharedOuterSpecs.slice(2)
    }
    readonly property list<string> tableTitles: ["台架参数", "电流参数", "串联参数", "单环参数", "阻抗边界"]
    // 用户选择先不写新值、按 RAM 里的旧值试转；新值一变就重新询问。
    property bool keepDrafts: false
    readonly property int dirtyCount: viewModel.dirtyCount
    onDirtyCountChanged: keepDrafts = false

    Component.onCompleted: {
        if (viewModel) viewModel.setPageActive(pageActive)
    }

    onPageActiveChanged: {
        if (viewModel) viewModel.setPageActive(pageActive)
    }

    function selectOuter(view: int): void {
        if (viewModel.mode !== GuideSpinViewModel.OuterMode) viewModel.setMode(GuideSpinViewModel.OuterMode)
        viewModel.setOuterView(view)
    }

    component ModeButton: PcButton {
        variant: "segment"
        fontSize: 14
        checkable: true
        activeState: checked
        implicitWidth: 60
        Layout.fillWidth: true
        Layout.preferredWidth: 1
        enabled: !root.viewModel.controlsLocked
    }

    component TableHead: Text {
        color: root.theme.mutedText
        font.pixelSize: 13
    }

    component ParamTab: T.AbstractButton {
        id: paramTab
        property int count: 0
        implicitWidth: tabLabel.implicitWidth + 4
        implicitHeight: 34
        checkable: true
        focusPolicy: Qt.StrongFocus
        hoverEnabled: true
        background: Rectangle {
            color: "transparent"
            border.width: paramTab.visualFocus ? 2 : 0
            border.color: root.theme.focusColor
            Rectangle {
                visible: paramTab.checked
                anchors.bottom: parent.bottom
                width: parent.width
                height: 2
                color: root.theme.accent
            }
        }
        contentItem: Text {
            id: tabLabel
            text: paramTab.text + (paramTab.count > 0 ? " · " + paramTab.count : "")
            color: paramTab.checked ? root.theme.activeTabText : root.theme.controlText
            font.pixelSize: 14
            font.weight: paramTab.checked ? Font.DemiBold : Font.Normal
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
    }

    component ParamRow: ColumnLayout {
        id: row
        objectName: "spinParamCell"
        required property var modelData
        readonly property string paramKey: String(modelData.key)
        readonly property bool toggle: Boolean(modelData.toggle)
        readonly property bool unused: root.viewModel.velDirectActive
                                       && (paramKey === "cascade_position_kp" || paramKey === "trajectory_velocity_turns_s")
        readonly property bool editable: root.viewModel.canEditRam && !unused
        property string ramText: ""
        property bool dirty: false
        property real draft: 0

        function sync(): void {
            ramText = root.viewModel.paramRamText(paramKey)
            dirty = root.viewModel.paramDirty(paramKey)
            draft = root.viewModel.paramDraftValue(paramKey)
        }

        Component.onCompleted: sync()
        Connections {
            target: root.viewModel
            function onParamValuesChanged(): void { row.sync() }
            function onParamsUiChanged(): void { row.sync() }
        }

        Layout.fillWidth: true
        spacing: 0

        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: root.theme.rowLine }
        RowLayout {
            Layout.fillWidth: true
            Layout.minimumHeight: 34
            spacing: 10

            Text {
                objectName: "spinCellLabel"
                Layout.fillWidth: true
                Layout.preferredWidth: 104
                text: String(row.modelData.label)
                color: row.unused ? root.theme.mutedText : root.theme.panelText
                font.pixelSize: 14
                font.weight: row.dirty ? Font.DemiBold : Font.Normal
                elide: Text.ElideRight
            }
            Text {
                objectName: "spinRam-" + row.paramKey
                Layout.preferredWidth: 72
                text: !row.toggle || row.ramText === "—" ? row.ramText : (row.ramText === "0" ? "关" : "开")
                color: root.theme.mutedText
                font.family: "Consolas"
                font.pixelSize: 14
                elide: Text.ElideRight
            }
            PcSpinField {
                id: field
                objectName: "spinParam-" + row.paramKey
                visible: !row.toggle
                Layout.preferredWidth: 104
                implicitHeight: 28
                enabled: row.editable
                from: Number(row.modelData.minVal ?? 0)
                to: Number(row.modelData.maxVal ?? 1)
                stepSize: Number(row.modelData.step ?? 1)
                decimals: Number(row.modelData.decimals ?? 0)
                showButtons: false
                attention: row.dirty
                accessibleName: String(row.modelData.label) + " 新值"
                value: row.draft
                onValueEdited: function(nextVal: double): void {
                    root.viewModel.setParamDraftValue(row.paramKey, nextVal)
                }
            }
            PcButton {
                objectName: "spinToggle-" + row.paramKey
                visible: row.toggle
                Layout.preferredWidth: 104
                implicitHeight: 28
                enabled: row.editable
                activeState: row.draft !== 0
                text: row.draft !== 0 ? "开" : "关"
                Accessible.name: String(row.modelData.label)
                onClicked: root.viewModel.setParamDraftValue(row.paramKey, row.draft !== 0 ? 0 : 1)
            }
            Text {
                Layout.preferredWidth: 82
                text: row.unused ? "定速不用" : String(row.modelData.unit)
                color: root.theme.mutedText
                font.pixelSize: 13
                elide: Text.ElideRight
            }
        }
    }

    component DockText: Text {
        Layout.fillWidth: true
        color: root.theme.panelText
        font.pixelSize: 14
        lineHeight: 1.2
        wrapMode: Text.WordWrap
    }

    Flickable {
        anchors.fill: parent
        contentWidth: width
        contentHeight: root.narrow ? outerGrid.implicitHeight
                                   : Math.max(height, scopePane.implicitHeight - scopeCard.implicitHeight + scopeCard.minimumHeight)
        interactive: contentHeight > height
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        T.ScrollBar.vertical: T.ScrollBar {}

        GridLayout {
            id: outerGrid
            width: parent.width
            height: parent.height
            columns: root.narrow ? 1 : 2
            columnSpacing: 14
            rowSpacing: 12

            // ── 左栏：模式、目标、参数表、操作栏 ──────────────────────────
            PcCard {
                objectName: "spinControlCard"
                padding: 0
                contentSpacing: 0
                Layout.fillWidth: root.narrow
                Layout.preferredWidth: root.narrow ? -1 : Math.max(430, Math.min(500, root.width * 0.4))
                Layout.fillHeight: !root.narrow
                // 右栏撑高页面时左栏仍和窗口等高，启动按钮留在视野里。
                Layout.maximumHeight: root.narrow ? Number.POSITIVE_INFINITY : root.height
                Layout.alignment: Qt.AlignTop

                cardContent: [
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.margins: 14
                        Layout.bottomMargin: 8
                        implicitHeight: 38
                        radius: 7
                        color: root.theme.subtleBackground
                        border.width: 1
                        border.color: root.theme.panelLine

                        RowLayout {
                            objectName: "spinModeBar"
                            anchors.fill: parent
                            anchors.margins: 3
                            spacing: 2

                            ModeButton {
                                objectName: "spinModeOpenLoop"
                                text: "开环"
                                checked: root.viewModel.mode === GuideSpinViewModel.OpenLoopMode
                                onClicked: root.viewModel.setMode(GuideSpinViewModel.OpenLoopMode)
                            }
                            ModeButton {
                                objectName: "spinModeCurrent"
                                text: "电流"
                                checked: root.viewModel.mode === GuideSpinViewModel.CurrentMode
                                onClicked: root.viewModel.setMode(GuideSpinViewModel.CurrentMode)
                            }
                            ModeButton {
                                objectName: "spinModeCascade"
                                text: root.viewModel.supportsCascade && root.viewModel.deviceCascade ? "● 串联" : "串联"
                                enabled: !root.viewModel.controlsLocked && root.viewModel.supportsCascade
                                checked: root.viewModel.mode === GuideSpinViewModel.OuterMode
                                         && root.viewModel.outerView === GuideSpinViewModel.CascadeView
                                tooltipText: root.viewModel.supportsCascade
                                             ? (root.viewModel.deviceCascade ? "板卡当前用串联" : "") : "当前固件只有单环"
                                onClicked: root.selectOuter(GuideSpinViewModel.CascadeView)
                            }
                            ModeButton {
                                objectName: "spinModeSingle"
                                text: root.viewModel.supportsCascade && !root.viewModel.deviceCascade ? "● 单环" : "单环"
                                checked: root.viewModel.mode === GuideSpinViewModel.OuterMode
                                         && root.viewModel.outerView === GuideSpinViewModel.SingleView
                                tooltipText: root.viewModel.supportsCascade && !root.viewModel.deviceCascade ? "板卡当前用单环" : ""
                                onClicked: root.selectOuter(GuideSpinViewModel.SingleView)
                            }
                            ModeButton {
                                objectName: "spinModeImpedance"
                                text: "阻抗"
                                checked: root.viewModel.isImpedanceView
                                onClicked: root.selectOuter(GuideSpinViewModel.ImpedanceView)
                            }
                        }
                    },

                    T.ScrollView {
                        id: ctrlScroll
                        Layout.fillWidth: true
                        Layout.fillHeight: !root.narrow
                        Layout.preferredHeight: root.narrow ? ctrlColumn.implicitHeight : 0
                        contentWidth: availableWidth
                        contentHeight: ctrlColumn.implicitHeight

                        ColumnLayout {
                            id: ctrlColumn
                            x: 16
                            width: ctrlScroll.availableWidth - 32
                            spacing: 8

                            StackLayout {
                                Layout.fillWidth: true
                                currentIndex: root.viewModel.targetStackIndex
                                Layout.preferredHeight: currentIndex === 0 ? heroPageOpen.implicitHeight : (currentIndex === 1 ? heroPageCurrent.implicitHeight : (currentIndex === 2 ? heroPageOuter.implicitHeight : heroPageImp.implicitHeight))
                                Layout.maximumHeight: Layout.preferredHeight

                                // 3a. 开环页
                                GuideSpinHeroOpenLoop {
                                    id: heroPageOpen
                                    viewModel: root.viewModel
                                }

                                // 3b. 电流页
                                ColumnLayout {
                                    id: heroPageCurrent
                                    spacing: 6

                                    RowLayout {
                                        Layout.fillWidth: true

                                        Text {
                                            text: "目标电流 Iq"
                                            color: root.theme.panelText
                                            font.pixelSize: 13
                                            font.weight: Font.DemiBold
                                        }

                                        Item { Layout.fillWidth: true }

                                        PcSpinField {
                                            id: iqSpin
                                            objectName: "spinIqSpin"
                                            implicitWidth: 112
                                            from: -root.viewModel.iqLimitMax
                                            to: root.viewModel.iqLimitMax
                                            stepSize: 0.05
                                            decimals: 4
                                            naturalDecimals: true
                                            showButtons: false
                                            suffix: "A"
                                            enabled: !root.viewModel.targetLocked
                                            value: root.viewModel.iqTarget
                                            onValueEdited: function(v: double): void {
                                                root.viewModel.setIqTarget(v, false)
                                            }
                                            onActiveFocusChanged: if (!activeFocus) root.viewModel.commitIdlePreviewAndTarget(false)

                                            Connections {
                                                target: root.viewModel
                                                function onTargetSpinsChanged(): void {
                                                    iqSpin.value = root.viewModel.iqTarget
                                                }
                                            }
                                        }
                                    }

                                    Flow {
                                        Layout.fillWidth: true
                                        spacing: 6

                                        Repeater {
                                            model: root.viewModel.iqPresetStates
                                            delegate: PcButton {
                                                required property var modelData
                                                variant: "preset"
                                                visible: Boolean(modelData.visible)
                                                enabled: Boolean(modelData.enabled)
                                                text: String(modelData.label)
                                                onClicked: root.viewModel.setIqTarget(Number(modelData.value), false)
                                            }
                                        }
                                    }

                                    PcSlider {
                                        id: iqSlider
                                        objectName: "spinIqSlider"
                                        Layout.fillWidth: true
                                        enabled: !root.viewModel.targetLocked
                                        from: -root.viewModel.iqLimitMax
                                        to: root.viewModel.iqLimitMax
                                        stepSize: 0.01
                                        value: root.viewModel.iqTarget
                                        onMoved: root.viewModel.setIqTarget(value, true)
                                        onPressedChanged: if (!pressed) root.viewModel.commitIdlePreviewAndTarget(true)

                                        Connections {
                                            target: root.viewModel
                                            function onTargetSlidersChanged(): void {
                                                iqSlider.value = root.viewModel.iqTarget
                                            }
                                        }
                                    }

                                    RowLayout {
                                        Layout.fillWidth: true
                                        Text { text: root.viewModel.iqMinLabel; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                                        Item { Layout.fillWidth: true }
                                        Text { text: "0 A"; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                                        Item { Layout.fillWidth: true }
                                        Text { text: root.viewModel.iqMaxLabel; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                                    }
                                }

                                // 3c. 外环页（位移 / 定速 / 板载参考曲线）
                                GuideSpinHeroOuter {
                                    id: heroPageOuter
                                    viewModel: root.viewModel
                                }

                                // 3d. 单轴阻抗页
                                GuideSpinHeroImpedance {
                                    id: heroPageImp
                                    viewModel: root.viewModel
                                }
                            }

                            // 共享时长与激励行（阻抗模式下隐藏）
                            RowLayout {
                                visible: root.viewModel.durRowVisible
                                Layout.fillWidth: true
                                spacing: 6

                                Text { text: "时长"; color: root.theme.panelText; font.pixelSize: 12; font.weight: Font.DemiBold }
                                PcButton { objectName: "spinDurTimedBtn"; variant: "miniSeg"; text: "定时"; checkable: true; checked: root.viewModel.durationMode === GuideSpinViewModel.TimedDuration; activeState: checked; enabled: !root.viewModel.controlsLocked; onClicked: root.viewModel.setDurationMode(GuideSpinViewModel.TimedDuration) }
                                PcButton { objectName: "spinDurContBtn"; variant: "miniSeg"; text: "连续"; checkable: true; checked: root.viewModel.durationMode === GuideSpinViewModel.ContinuousDuration; activeState: checked; enabled: !root.viewModel.controlsLocked; onClicked: root.viewModel.setDurationMode(GuideSpinViewModel.ContinuousDuration) }

                                PcSpinField {
                                    id: durationSpin
                                    objectName: "spinDurationSpin"
                                    visible: root.viewModel.durationMode === GuideSpinViewModel.TimedDuration
                                    enabled: !root.viewModel.controlsLocked && visible
                                    implicitWidth: 86
                                    from: 0.5; to: 60.0; stepSize: 0.5; decimals: 4
                                    naturalDecimals: true; showButtons: false; suffix: "s"
                                    value: root.viewModel.durationSec
                                    onValueEdited: function(v: double): void { root.viewModel.setDurationSec(v) }
                                    onActiveFocusChanged: if (!activeFocus) root.viewModel.commitIdlePreviewAndTarget(false)

                                    Connections {
                                        target: root.viewModel
                                        function onTargetSpinsChanged(): void {
                                            durationSpin.value = root.viewModel.durationSec
                                        }
                                    }
                                }

                                Text {
                                    visible: root.viewModel.durationMode === GuideSpinViewModel.ContinuousDuration
                                    text: "心跳 75 ms"
                                    color: root.theme.statusWarningInk
                                    font.pixelSize: 11
                                }

                                Item { Layout.fillWidth: true }

                                Text { visible: root.viewModel.showSharedExcite; text: "激励"; color: root.theme.panelText; font.pixelSize: 12; font.weight: Font.DemiBold }
                                PcButton { objectName: "spinExciteConstBtn"; variant: "miniSeg"; text: "恒定"; visible: root.viewModel.showSharedExcite; checkable: true; checked: root.viewModel.excitation === GuideSpinViewModel.ConstantExcitation; activeState: checked; enabled: !root.viewModel.controlsLocked; onClicked: root.viewModel.setExcitation(GuideSpinViewModel.ConstantExcitation) }
                                PcButton { objectName: "spinExciteStepBtn"; variant: "miniSeg"; text: "往复"; visible: root.viewModel.showSharedExcite; checkable: true; checked: root.viewModel.excitation === GuideSpinViewModel.StepExcitation; activeState: checked; enabled: !root.viewModel.controlsLocked; onClicked: root.viewModel.setExcitation(GuideSpinViewModel.StepExcitation) }
                                PcButton { objectName: "spinStepPeriodBtn"; variant: "preset"; text: root.viewModel.stepPeriodText; visible: root.viewModel.sharedStepPeriodVisible; enabled: !root.viewModel.controlsLocked; onClicked: root.viewModel.cycleStepPeriod() }
                                Text {
                                    visible: root.viewModel.mode === GuideSpinViewModel.OuterMode && root.viewModel.isCurveMode
                                    text: "软起振 0.4 s · C² 无冲击"
                                    color: root.theme.mutedText
                                    font.pixelSize: 11
                                }
                            }

                            RowLayout {
                                Layout.fillWidth: true
                                Layout.topMargin: 6
                                spacing: 16

                                ParamTab {
                                    objectName: "spinTabMode"
                                    visible: root.viewModel.mode !== GuideSpinViewModel.OpenLoopMode
                                    text: root.tableTitles[root.viewModel.mode === GuideSpinViewModel.CurrentMode ? 1
                                          : (root.viewModel.isImpedanceView ? 4
                                             : (root.viewModel.outerView === GuideSpinViewModel.CascadeView ? 2 : 3))]
                                    count: root.viewModel.modeDirtyCount
                                    checked: !root.viewModel.benchTab
                                    onClicked: root.viewModel.benchTab = false
                                }
                                ParamTab {
                                    objectName: "spinTabBench"
                                    text: "台架参数"
                                    count: root.viewModel.benchDirtyCount
                                    checked: root.viewModel.benchTab
                                    onClicked: root.viewModel.benchTab = true
                                }
                                Text {
                                    objectName: "spinParamsSync"
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignRight
                                    text: root.viewModel.canStop || root.viewModel.stopping ? "停机后可改" : root.viewModel.paramsSyncText
                                    color: root.viewModel.paramsSyncAttention ? root.theme.statusWarningInk
                                         : (root.viewModel.paramsSyncText === "已写入 RAM" ? root.theme.statusSuccessInk : root.theme.mutedText)
                                    font.pixelSize: 13
                                    elide: Text.ElideRight
                                    T.ToolTip.visible: syncHover.hovered && root.viewModel.paramsSyncTooltip.length > 0
                                    T.ToolTip.delay: 350
                                    T.ToolTip.text: root.viewModel.paramsSyncTooltip
                                    HoverHandler { id: syncHover }
                                }
                            }

                            Text {
                                objectName: "spinParamsError"
                                visible: text.length > 0
                                Layout.fillWidth: true
                                text: root.viewModel.paramsErrorText
                                color: root.theme.statusDangerInk
                                font.pixelSize: 14
                                wrapMode: Text.WordWrap
                                maximumLineCount: 4
                                elide: Text.ElideRight
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 0

                                RowLayout {
                                    Layout.fillWidth: true
                                    Layout.bottomMargin: 4
                                    spacing: 10
                                    TableHead { text: "参数"; Layout.fillWidth: true; Layout.preferredWidth: 104 }
                                    TableHead { text: "RAM"; Layout.preferredWidth: 72 }
                                    TableHead { text: "新值"; Layout.preferredWidth: 104 }
                                    TableHead { text: "单位"; Layout.preferredWidth: 82 }
                                }
                                Repeater {
                                    model: root.tableRows
                                    delegate: ParamRow {}
                                }
                                Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: root.theme.rowLine }
                            }

                            Text {
                                objectName: "spinParamNote"
                                visible: text.length > 0
                                Layout.fillWidth: true
                                Layout.bottomMargin: 10
                                text: {
                                    switch (root.tableKind) {
                                    case 0: return "停机斜坡 " + root.viewModel.readonlyRampText + "、看门狗 "
                                                   + root.viewModel.readonlyWatchdogText + " 由固件固定。"
                                    case 2: return "积分限幅填 0 表示沿用力矩上限。"
                                    case 4: return "阻抗不用串联和单环的增益，运行时关闭齿槽补偿和积分。"
                                    }
                                    return ""
                                }
                                color: root.theme.mutedText
                                font.pixelSize: 13
                                wrapMode: Text.WordWrap
                            }
                        }
                    },

                    Rectangle {
                        objectName: "spinDock"
                        Layout.fillWidth: true
                        implicitHeight: dockColumn.implicitHeight + 24
                        color: root.theme.subtleBackground
                        bottomLeftRadius: 8
                        bottomRightRadius: 8

                        Rectangle { width: parent.width; height: 1; color: root.theme.panelLine }

                        ColumnLayout {
                            id: dockColumn
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.leftMargin: 16
                            anchors.rightMargin: 16
                            spacing: 10

                            readonly property bool busy: root.viewModel.canStop || root.viewModel.stopping
                            readonly property bool blocked: root.viewModel.bannerInShell
                                                            || root.viewModel.bannerVisible && root.viewModel.bannerTone !== "info"
                            readonly property bool asking: !busy && !root.viewModel.bannerInShell
                                                           && root.dirtyCount > 0 && !root.keepDrafts

                            RowLayout {
                                objectName: "spinBanner"
                                visible: root.viewModel.bannerVisible && !root.viewModel.stopping
                                Layout.fillWidth: true
                                spacing: 10

                                DockText {
                                    objectName: "spinBannerText"
                                    text: root.viewModel.bannerInShell ? "先处理页面顶部的提示。" : root.viewModel.bannerText
                                    color: root.viewModel.bannerInShell || root.viewModel.bannerTone === "danger"
                                           ? root.theme.statusDangerInk
                                           : (root.viewModel.bannerTone === "warning" ? root.theme.statusWarningInk : root.theme.mutedText)
                                }
                                PcButton {
                                    objectName: "spinBannerAction"
                                    visible: !root.viewModel.bannerInShell && root.viewModel.bannerActionLabel.length > 0
                                    text: root.viewModel.bannerActionLabel
                                    enabled: root.viewModel.bannerActionEnabled
                                    onClicked: root.viewModel.triggerBannerAction()
                                }
                            }

                            // 输出中：只剩停止
                            RowLayout {
                                visible: dockColumn.busy
                                Layout.fillWidth: true
                                spacing: 12
                                DockText {
                                    text: root.viewModel.stopping ? root.viewModel.bannerText
                                        : (root.viewModel.durationMode === GuideSpinViewModel.TimedDuration && !root.viewModel.isImpedanceView
                                           ? "输出中，到时自动停" : "输出中，停止前一直转")
                                }
                                PcButton {
                                    objectName: "spinStopButton"
                                    implicitHeight: 38
                                    implicitWidth: 86
                                    text: root.viewModel.stopping ? "停机中" : "停止"
                                    enabled: root.viewModel.canStop
                                    onClicked: root.viewModel.requestStop()
                                }
                            }

                            // 有新值没写：先决定写入、放弃，还是按旧值试转
                            GridLayout {
                                visible: dockColumn.asking
                                Layout.fillWidth: true
                                columns: dockColumn.width < 560 ? 1 : 2
                                rowSpacing: 8
                                columnSpacing: 12
                                DockText {
                                    text: "有 " + root.dirtyCount + " 项新值还没生效"
                                    color: root.theme.statusWarningInk
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    PcButton {
                                        objectName: "spinResetParams"
                                        implicitHeight: 38
                                        text: "放弃新值"
                                        enabled: root.viewModel.canEditRam
                                        onClicked: root.viewModel.resetParams()
                                    }
                                    PcButton {
                                        objectName: "spinKeepDrafts"
                                        visible: !dockColumn.blocked
                                        implicitHeight: 38
                                        text: "按旧值试转"
                                        onClicked: root.keepDrafts = true
                                    }
                                    Item { Layout.fillWidth: true }
                                    PcButton {
                                        objectName: "spinApplyParams"
                                        implicitWidth: 140
                                        implicitHeight: 38
                                        variant: "primary"
                                        text: root.viewModel.paramsSyncText === "写入中…" ? "写入中…" : "写入 RAM（" + root.dirtyCount + "）"
                                        enabled: root.viewModel.canApplyParams
                                        onClicked: root.viewModel.applyParams()
                                    }
                                }
                            }

                            // 确认现场后开始
                            RowLayout {
                                visible: !dockColumn.busy && !dockColumn.asking && !dockColumn.blocked
                                Layout.fillWidth: true
                                spacing: 12
                                PcCheckBox {
                                    id: confirmCheck
                                    objectName: "spinConfirmCheck"
                                    Layout.fillWidth: true
                                    wrapLabel: true
                                    text: "转轴无卡阻，可随时断电"
                                    enabled: root.viewModel.confirmEnabled
                                    onToggled: root.viewModel.setConfirmChecked(checked)

                                    Binding {
                                        target: confirmCheck
                                        property: "checked"
                                        value: root.viewModel.confirmChecked
                                        restoreMode: Binding.RestoreNone
                                    }
                                }
                                PcButton {
                                    objectName: "spinStartButton"
                                    implicitHeight: 38
                                    variant: "primary"
                                    text: root.dirtyCount > 0 ? "按 RAM 旧值试转" : "开始试转"
                                    enabled: root.viewModel.canStart
                                    onClicked: root.viewModel.requestStart()
                                }
                            }
                        }
                    }
                ]
            }

            // ── 右栏：读数、裕量和示波 ────────────────────────────────────
            ColumnLayout {
                id: scopePane
                objectName: "spinScopePane"
                Layout.fillWidth: true
                Layout.fillHeight: !root.narrow
                spacing: 8

                GridLayout {
                    objectName: "spinKpiBar"
                    Layout.fillWidth: true
                    columns: 4
                    columnSpacing: 8
                    rowSpacing: 8

                    PcKpiCard {
                        objectName: "spinKpiCard"
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        label: "电流 Iq"
                        valueText: root.viewModel.kpiVal0
                        subText: root.viewModel.kpiSub0
                    }
                    PcKpiCard {
                        objectName: "spinKpiCard"
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        label: "转速"
                        valueText: root.viewModel.kpiVal1
                        subText: root.viewModel.kpiSub1
                    }
                    PcKpiCard {
                        objectName: "spinKpiCard"
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        label: "位置"
                        valueText: root.viewModel.kpiVal2
                        subText: root.viewModel.kpiSub2
                    }
                    PcKpiCard {
                        objectName: "spinKpiCard"
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        label: "输出与计时"
                        valueText: root.viewModel.kpiVal3
                        subText: root.viewModel.kpiSub3
                        showProgress: root.viewModel.runProgressVisible
                        progress: root.viewModel.runProgressRatio
                    }
                }

                GridLayout {
                    Layout.fillWidth: true
                    columns: 2
                    columnSpacing: 16
                    rowSpacing: 4

                    RowLayout {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        Text { Layout.fillWidth: true; text: "电流裕量"; color: root.theme.mutedText; font.pixelSize: 13 }
                        Text { text: root.viewModel.iqMeterText; color: root.theme.panelText; font.family: "Consolas"; font.pixelSize: 13 }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        Text { Layout.fillWidth: true; text: root.viewModel.auxMeterLabel; color: root.theme.mutedText; font.pixelSize: 13 }
                        Text { text: root.viewModel.auxMeterText; color: root.theme.panelText; font.family: "Consolas"; font.pixelSize: 13 }
                    }
                    PcProgressBar {
                        objectName: "spinIqMeter"
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        value: root.viewModel.iqMeterRatio
                        level: root.viewModel.iqMeterLevel
                    }
                    PcProgressBar {
                        objectName: "spinAuxMeter"
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        value: root.viewModel.auxMeterRatio
                        level: root.viewModel.auxMeterLevel
                    }
                }

                GuideSpinScopeCard {
                    id: scopeCard
                    viewModel: root.viewModel
                    narrow: root.narrow
                    hintMaxWidth: root.width
                }

                RowLayout {
                    objectName: "spinMetaBar"
                    Layout.fillWidth: true
                    spacing: 12

                    Text { text: root.viewModel.axisMetaText; color: root.theme.mutedText; font.pixelSize: 13 }
                    Text { text: root.viewModel.busIdMetaText; color: root.theme.mutedText; font.pixelSize: 13 }
                    Text { text: root.viewModel.protectMetaText; color: root.theme.mutedText; font.pixelSize: 13 }
                    Text { Layout.fillWidth: true; text: root.viewModel.linkMetaText; color: root.theme.mutedText; font.pixelSize: 13; elide: Text.ElideRight }
                    PcLink {
                        objectName: "spinDetailsBtn"
                        fontSize: 13
                        text: "状态详情"
                        onClicked: root.viewModel.requestStatusDetails()
                    }
                }
            }
        }
    }
}
