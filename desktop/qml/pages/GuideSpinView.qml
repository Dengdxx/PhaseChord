pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

Item {
    id: root
    objectName: "guideSpinPanel"
    property ThemeManager theme: PcTheme
    required property GuideSpinViewModel viewModel

    readonly property bool narrow: width > 0 && width < 1080
    readonly property bool pageActive: visible && (!Window.window || Window.window.visible)

    Component.onCompleted: {
        if (viewModel) viewModel.setPageActive(pageActive)
    }

    onPageActiveChanged: {
        if (viewModel) viewModel.setPageActive(pageActive)
    }

    Connections {
        target: root.viewModel
        function onParamsUiChanged(): void {
            if (root.viewModel.benchDialogOpen) {
                if (!benchDialog.opened) benchDialog.open()
            } else if (benchDialog.opened) {
                benchDialog.close()
            }
            if (root.viewModel.saveFlashConfirmOpen) {
                if (!flashConfirmDialog.opened) flashConfirmDialog.open()
            } else if (flashConfirmDialog.opened) {
                flashConfirmDialog.close()
            }
        }
    }

    SpinBenchDialog {
        id: benchDialog
        viewModel: root.viewModel
    }

    PcDialog {
        id: flashConfirmDialog
        objectName: "spinSaveFlashConfirmDialog"
        dialogWidth: 420
        title: "保存到 Flash"
        closePolicy: T.Popup.NoAutoClose
        bodyContent: [
            Text {
                Layout.fillWidth: true
                text: "将当前设备 RAM 的全部配置参数和两张补偿表保存到 Flash，掉电重启后继续生效。"
                color: root.theme.panelText
                font.pixelSize: 14
                wrapMode: Text.WordWrap
            }
        ]
        footerContent: [
            Item { Layout.fillWidth: true },
            PcButton {
                objectName: "spinFlashConfirmCancel"
                text: "取消"
                onClicked: root.viewModel.cancelSaveToFlash()
            },
            PcButton {
                objectName: "spinFlashConfirmOk"
                variant: "primary"
                text: "确认保存"
                onClicked: root.viewModel.confirmSaveToFlash()
            }
        ]
    }

    component SpinParamCell: ColumnLayout {
        id: pCell
        objectName: "spinParamCell"
        required property var spec
        property string namePrefix: "spinParam-"
        property bool unitInHeader: false
        readonly property string paramKey: String(spec.key)
        readonly property bool cellDisabled: !root.viewModel.canEditRam || (root.viewModel.velDirectActive && (paramKey === "cascade_position_kp" || paramKey === "trajectory_velocity_turns_s"))
        Layout.fillWidth: true
        spacing: 2

        RowLayout {
            Layout.fillWidth: true
            spacing: 4

            Text {
                objectName: "spinCellLabel"
                Layout.fillWidth: true
                text: String(pCell.spec.label)
                color: root.theme.mutedText
                font.pixelSize: 11
                elide: Text.ElideRight
            }

            Text {
                visible: pCell.unitInHeader && String(pCell.spec.unit).length > 0
                text: String(pCell.spec.unit)
                color: root.theme.mutedText
                font.pixelSize: 11
            }
        }

        PcSpinField {
            id: pSpin
            objectName: pCell.namePrefix + pCell.paramKey
            Layout.fillWidth: true
            implicitHeight: 26
            enabled: !pCell.cellDisabled
            from: Number(pCell.spec.minVal)
            to: Number(pCell.spec.maxVal)
            stepSize: Number(pCell.spec.step)
            decimals: Number(pCell.spec.decimals)
            naturalDecimals: true
            showButtons: false
            suffix: pCell.unitInHeader ? "" : String(pCell.spec.unit)
            accessibleName: String(pCell.spec.label)
            value: root.viewModel.paramDraftValue(pCell.paramKey)
            onValueEdited: function(nextVal: double): void {
                root.viewModel.setParamDraftValue(pCell.paramKey, nextVal)
            }

            Connections {
                target: root.viewModel
                function onParamValuesChanged(): void {
                    pSpin.value = root.viewModel.paramDraftValue(pCell.paramKey)
                }
            }
        }
    }

    component ReadOnlyCell: Rectangle {
        id: roCell
        objectName: "spinParamReadonly"
        property string titleText: ""
        property string valueText: ""
        Layout.fillWidth: true
        implicitHeight: roCol.implicitHeight + 10
        radius: 6
        color: root.theme.subtleBackground
        border.width: 1
        border.color: root.theme.panelLine

        ColumnLayout {
            id: roCol
            anchors.fill: parent
            anchors.leftMargin: 8
            anchors.rightMargin: 8
            anchors.topMargin: 5
            anchors.bottomMargin: 5
            spacing: 2

            Text {
                objectName: "spinCellLabel"
                text: roCell.titleText
                color: root.theme.mutedText
                font.pixelSize: 11
            }

            Text {
                objectName: "spinCellReadonlyVal"
                text: roCell.valueText
                color: root.theme.panelText
                font.family: "Consolas"
                font.pixelSize: 13
                font.weight: Font.DemiBold
            }
        }
    }

    Flickable {
        anchors.fill: parent
        contentWidth: width
        contentHeight: outerGrid.implicitHeight + 8
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        T.ScrollBar.vertical: T.ScrollBar {}

        GridLayout {
            id: outerGrid
            x: 8
            y: 4
            width: Math.max(240, root.width - 16)
            columns: root.narrow ? 1 : 2
            columnSpacing: 14
            rowSpacing: 12

            // ── 左栏：模式切换、状态条、目标给定、裕量条、RAM 参数账本、安全动作坞 ──
            PcCard {
                id: ctrlCard
                objectName: "spinControlCard"
                headerVisible: false
                padding: 0
                contentSpacing: 0
                Layout.fillWidth: root.narrow
                Layout.preferredWidth: root.narrow ? -1 : Math.max(490, outerGrid.width * 0.45)
                Layout.fillHeight: !root.narrow

                cardContent: [
                    // 1. 控制模式栏
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.leftMargin: 16
                        Layout.rightMargin: 16
                        Layout.topMargin: 6
                        Layout.bottomMargin: 4
                        spacing: 8

                        Rectangle {
                            radius: 7
                            color: root.theme.subtleBackground
                            border.width: 1
                            border.color: root.theme.panelLine
                            implicitWidth: modeSegRow.implicitWidth + 6
                            implicitHeight: modeSegRow.implicitHeight + 6

                            RowLayout {
                                id: modeSegRow
                                anchors.centerIn: parent
                                spacing: 2

                                PcButton {
                                    objectName: "spinModeOpenLoop"
                                    variant: "segment"
                                    text: "开环"
                                    checkable: true
                                    checked: root.viewModel.mode === 0
                                    activeState: checked
                                    enabled: !root.viewModel.controlsLocked
                                    onClicked: root.viewModel.setMode(0)
                                }
                                PcButton {
                                    objectName: "spinModeCurrent"
                                    variant: "segment"
                                    text: "电流"
                                    checkable: true
                                    checked: root.viewModel.mode === 1
                                    activeState: checked
                                    enabled: !root.viewModel.controlsLocked
                                    onClicked: root.viewModel.setMode(1)
                                }
                                PcButton {
                                    objectName: "spinModeOuter"
                                    variant: "segment"
                                    text: "外环"
                                    checkable: true
                                    checked: root.viewModel.mode === 2
                                    activeState: checked
                                    enabled: !root.viewModel.controlsLocked
                                    onClicked: root.viewModel.setMode(2)
                                }
                            }
                        }

                        Item { Layout.fillWidth: true }

                        Text {
                            objectName: "spinModeTag"
                            visible: root.viewModel.mode !== 2
                            text: root.viewModel.modeTagText
                            color: root.theme.mutedText
                            font.pixelSize: 12
                        }

                        Rectangle {
                            objectName: "spinOuterImplTrack"
                            visible: root.viewModel.mode === 2
                            radius: 7
                            color: root.theme.subtleBackground
                            border.width: 1
                            border.color: root.theme.panelLine
                            implicitWidth: implSegRow.implicitWidth + 6
                            implicitHeight: implSegRow.implicitHeight + 6

                            RowLayout {
                                id: implSegRow
                                anchors.centerIn: parent
                                spacing: 3

                                PcButton {
                                    objectName: "spinOuterViewCascade"
                                    variant: "miniSeg"
                                    text: (root.viewModel.supportsCascade && root.viewModel.deviceCascade) ? "● 串联" : "串联"
                                    checkable: true
                                    checked: root.viewModel.outerView === GuideSpinViewModel.CascadeView
                                    activeState: checked
                                    enabled: !root.viewModel.controlsLocked && root.viewModel.supportsCascade
                                    tooltipText: (root.viewModel.supportsCascade && root.viewModel.deviceCascade) ? "设备当前生效" : ""
                                    onClicked: root.viewModel.setOuterView(GuideSpinViewModel.CascadeView)
                                }
                                PcButton {
                                    objectName: "spinOuterViewSingle"
                                    variant: "miniSeg"
                                    text: (root.viewModel.supportsCascade && !root.viewModel.deviceCascade) ? "● 单环" : "单环"
                                    checkable: true
                                    checked: root.viewModel.outerView === GuideSpinViewModel.SingleView
                                    activeState: checked
                                    enabled: !root.viewModel.controlsLocked
                                    tooltipText: (root.viewModel.supportsCascade && !root.viewModel.deviceCascade) ? "设备当前生效" : ""
                                    onClicked: root.viewModel.setOuterView(GuideSpinViewModel.SingleView)
                                }
                                PcButton {
                                    objectName: "spinOuterViewImpedance"
                                    variant: "miniSeg"
                                    text: "阻抗"
                                    checkable: true
                                    checked: root.viewModel.outerView === GuideSpinViewModel.ImpedanceView
                                    activeState: checked
                                    enabled: !root.viewModel.controlsLocked
                                    onClicked: root.viewModel.setOuterView(GuideSpinViewModel.ImpedanceView)
                                }
                            }
                        }
                    },

                    PcDivider { Layout.fillWidth: true },

                    // 2. 就绪阻断与状态提示条
                    Rectangle {
                        objectName: "spinBanner"
                        visible: root.viewModel.bannerVisible
                        Layout.fillWidth: true
                        implicitHeight: bannerRow.implicitHeight + 15
                        color: root.viewModel.bannerTone === "danger"
                               ? root.theme.statusDangerBg
                               : (root.viewModel.bannerTone === "warning"
                                  ? root.theme.statusWarningBg
                                  : root.theme.subtleBackground)
                        border.width: 0

                        Rectangle {
                            anchors.left: parent.left
                            anchors.top: parent.top
                            anchors.bottom: parent.bottom
                            width: 3
                            color: root.viewModel.bannerTone === "danger"
                                   ? root.theme.statusDangerInk
                                   : (root.viewModel.bannerTone === "warning"
                                      ? root.theme.statusWarningInk
                                      : root.theme.mutedText)
                        }

                        Rectangle {
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            height: 1
                            color: root.viewModel.bannerTone === "danger"
                                   ? root.theme.statusDangerBorder
                                   : (root.viewModel.bannerTone === "warning"
                                      ? root.theme.statusWarningBorder
                                      : root.theme.panelLine)
                        }

                        RowLayout {
                            id: bannerRow
                            anchors.fill: parent
                            anchors.leftMargin: 16
                            anchors.rightMargin: 14
                            anchors.topMargin: 7
                            anchors.bottomMargin: 8
                            spacing: 8

                            Text {
                                objectName: "spinBannerText"
                                Layout.fillWidth: true
                                text: root.viewModel.bannerText
                                color: root.viewModel.bannerTone === "danger"
                                       ? root.theme.statusDangerInk
                                       : (root.viewModel.bannerTone === "warning"
                                          ? root.theme.statusWarningInk
                                          : root.theme.panelText)
                                font.pixelSize: 12
                                wrapMode: Text.WordWrap
                            }

                            PcButton {
                                objectName: "spinBannerAction"
                                visible: root.viewModel.bannerActionLabel.length > 0
                                text: root.viewModel.bannerActionLabel
                                enabled: root.viewModel.bannerActionEnabled
                                onClicked: root.viewModel.triggerBannerAction()
                            }
                        }
                    },

                    // 3. 目标给定区
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.leftMargin: 16
                        Layout.rightMargin: 16
                        Layout.topMargin: 6
                        Layout.bottomMargin: 6
                        spacing: 4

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
                    },

                    PcDivider { Layout.fillWidth: true },

                    // 4. 双裕量仪条
                    GridLayout {
                        Layout.fillWidth: true
                        Layout.leftMargin: 16
                        Layout.rightMargin: 16
                        Layout.topMargin: 5
                        Layout.bottomMargin: 5
                        columns: 2
                        columnSpacing: 14
                        rowSpacing: 4

                        RowLayout {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            Text { text: "电流裕量"; color: root.theme.mutedText; font.pixelSize: 11 }
                            Item { Layout.fillWidth: true }
                            Text { text: root.viewModel.iqMeterText; color: root.theme.panelText; font.family: "Consolas"; font.pixelSize: 11 }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            Text { text: root.viewModel.auxMeterLabel; color: root.theme.mutedText; font.pixelSize: 11 }
                            Item { Layout.fillWidth: true }
                            Text { text: root.viewModel.auxMeterText; color: root.theme.panelText; font.family: "Consolas"; font.pixelSize: 11 }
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
                    },

                    PcDivider { Layout.fillWidth: true },

                    // 5. 停机态 RAM 参数账本
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.leftMargin: 16
                        Layout.rightMargin: 16
                        Layout.topMargin: 6
                        Layout.bottomMargin: 6
                        spacing: 5

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6

                            Text { text: root.viewModel.paramsTitle; color: root.theme.panelText; font.pixelSize: 13; font.weight: Font.DemiBold }
                            PcBadge {
                                objectName: "spinParamsSync"
                                text: root.viewModel.paramsSyncText
                                tone: root.viewModel.paramsSyncAttention
                                      ? "warn"
                                      : (root.viewModel.paramsSyncText === "已写入 RAM" ? "ok" : "neutral")
                            }
                            Item { Layout.fillWidth: true }
                            PcButton { objectName: "spinResetParams"; variant: "miniSeg"; text: "重置"; enabled: root.viewModel.canResetParams; onClicked: root.viewModel.resetActiveParams() }
                            PcButton { objectName: "spinApplyParams"; variant: "miniSeg"; text: "写入 RAM"; enabled: root.viewModel.canApplyParams; onClicked: root.viewModel.applyActiveParams() }
                            PcButton {
                                objectName: "spinSaveFlash"
                                variant: "miniSeg"
                                text: "保存到 Flash"
                                enabled: root.viewModel.canSaveFlash
                                tooltipText: root.viewModel.saveFlashTooltip
                                onClicked: root.viewModel.requestSaveToFlash()
                            }
                        }

                        StackLayout {
                            Layout.fillWidth: true
                            currentIndex: root.viewModel.targetStackIndex
                            Layout.preferredHeight: currentIndex === 0 ? paramPageOpen.implicitHeight : (currentIndex === 1 ? paramPageCurrent.implicitHeight : (currentIndex === 2 ? paramPageOuter.implicitHeight : paramPageImp.implicitHeight))
                            Layout.maximumHeight: Layout.preferredHeight

                            // 5a. 开环参数（台架 5 项 + 停机斜坡/看门狗）
                            GridLayout {
                                id: paramPageOpen
                                columns: 4
                                columnSpacing: 8
                                rowSpacing: 6

                                SpinParamCell { spec: root.viewModel.benchSpecs[0] }
                                SpinParamCell { spec: root.viewModel.benchSpecs[1] }
                                SpinParamCell { spec: root.viewModel.benchSpecs[2] }
                                SpinParamCell { spec: root.viewModel.benchSpecs[3] }
                                SpinParamCell { spec: root.viewModel.benchSpecs[4]; Layout.columnSpan: 2 }
                                ReadOnlyCell { titleText: "停机斜坡"; valueText: root.viewModel.readonlyRampText }
                                ReadOnlyCell { titleText: "看门狗"; valueText: root.viewModel.readonlyWatchdogText }
                            }

                            // 5b. 电流环参数
                            GridLayout {
                                id: paramPageCurrent
                                columns: 3
                                columnSpacing: 10
                                rowSpacing: 6

                                SpinParamCell { spec: root.viewModel.innerSpecs[0] }
                                SpinParamCell { spec: root.viewModel.innerSpecs[1] }
                                SpinParamCell { spec: root.viewModel.innerSpecs[2] }
                                SpinParamCell { spec: root.viewModel.innerSpecs[3] }
                                SpinParamCell { spec: root.viewModel.benchSpecs[1] }

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 2
                                    Text { text: "电压前馈"; color: root.theme.mutedText; font.pixelSize: 11 }
                                    RowLayout {
                                        spacing: 3
                                        PcButton {
                                            objectName: "spinFfR"
                                            variant: "miniSeg"; text: "R"
                                            checkable: true
                                            checked: root.viewModel.feedforwardEnabled(0)
                                            activeState: checked
                                            enabled: root.viewModel.canEditRam
                                            onClicked: root.viewModel.setFeedforwardEnabled(0, !root.viewModel.feedforwardEnabled(0))
                                        }
                                        PcButton {
                                            objectName: "spinFfL"
                                            variant: "miniSeg"; text: "L"
                                            checkable: true
                                            checked: root.viewModel.feedforwardEnabled(1)
                                            activeState: checked
                                            enabled: root.viewModel.canEditRam
                                            onClicked: root.viewModel.setFeedforwardEnabled(1, !root.viewModel.feedforwardEnabled(1))
                                        }
                                        PcButton {
                                            objectName: "spinFfBemf"
                                            variant: "miniSeg"; text: "反电势"
                                            checkable: true
                                            checked: root.viewModel.feedforwardEnabled(2)
                                            activeState: checked
                                            enabled: root.viewModel.canEditRam
                                            onClicked: root.viewModel.setFeedforwardEnabled(2, !root.viewModel.feedforwardEnabled(2))
                                        }
                                    }
                                }
                            }

                            // 5c. 外环串联 / 单环 + 共用参数
                            ColumnLayout {
                                id: paramPageOuter
                                spacing: 4

                                RowLayout {
                                    visible: root.viewModel.cascadeVisible
                                    Layout.fillWidth: true
                                    spacing: 10
                                    Text { Layout.preferredWidth: 56; text: "速度环"; color: root.theme.panelText; font.pixelSize: 12; font.weight: Font.DemiBold }
                                    SpinParamCell { spec: root.viewModel.cascadeSpecs[0] }
                                    SpinParamCell { spec: root.viewModel.cascadeSpecs[1] }
                                    SpinParamCell { spec: root.viewModel.cascadeSpecs[2] }
                                }

                                RowLayout {
                                    visible: root.viewModel.cascadeVisible
                                    Layout.fillWidth: true
                                    spacing: 10
                                    Text {
                                        Layout.preferredWidth: 56
                                        text: "位置环"
                                        color: root.viewModel.velDirectActive ? root.theme.disabledText : root.theme.panelText
                                        font.pixelSize: 12
                                        font.weight: Font.DemiBold
                                    }
                                    SpinParamCell { spec: root.viewModel.cascadeSpecs[3] }
                                    Text {
                                        objectName: "spinParamNote"
                                        visible: root.viewModel.velDirectActive
                                        Layout.fillWidth: true
                                        text: "定速时不经过位置环"
                                        color: root.theme.mutedText
                                        font.pixelSize: 11
                                    }
                                    Item { Layout.fillWidth: !root.viewModel.velDirectActive }
                                }

                                RowLayout {
                                    visible: root.viewModel.singleVisible
                                    Layout.fillWidth: true
                                    spacing: 10
                                    Text { Layout.preferredWidth: 56; text: "位置 PID"; color: root.theme.panelText; font.pixelSize: 12; font.weight: Font.DemiBold }
                                    GridLayout {
                                        Layout.fillWidth: true
                                        columns: 2
                                        columnSpacing: 10
                                        rowSpacing: 4
                                        SpinParamCell { spec: root.viewModel.singleSpecs[0] }
                                        SpinParamCell { spec: root.viewModel.singleSpecs[1] }
                                        SpinParamCell { spec: root.viewModel.singleSpecs[2] }
                                        SpinParamCell { spec: root.viewModel.singleSpecs[3] }
                                    }
                                }

                                RowLayout {
                                    visible: root.viewModel.sharedOuterVisible
                                    Layout.fillWidth: true
                                    spacing: 6
                                    Text { Layout.preferredWidth: 44; text: "共用"; color: root.theme.panelText; font.pixelSize: 12; font.weight: Font.DemiBold }
                                    SpinParamCell { spec: root.viewModel.sharedOuterSpecs[0]; unitInHeader: true }
                                    SpinParamCell { spec: root.viewModel.sharedOuterSpecs[1]; unitInHeader: true }
                                    SpinParamCell { spec: root.viewModel.sharedOuterSpecs[2]; unitInHeader: true }
                                    SpinParamCell { spec: root.viewModel.sharedOuterSpecs[3]; unitInHeader: true }
                                }
                            }

                            // 5d. 阻抗独立边界参数
                            ColumnLayout {
                                id: paramPageImp
                                objectName: "spinImpParamPage"
                                spacing: 4

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 10
                                    SpinParamCell { spec: root.viewModel.sharedOuterSpecs[2]; namePrefix: "spinImpParam-" }
                                    SpinParamCell { spec: root.viewModel.sharedOuterSpecs[3]; namePrefix: "spinImpParam-" }
                                }

                                Text {
                                    Layout.fillWidth: true
                                    text: "独立于串联/单环 · 关齿槽与积分 · 浮点按板端限值校验 · 合法指令续期"
                                    color: root.theme.mutedText
                                    font.pixelSize: 11
                                    wrapMode: Text.WordWrap
                                }
                            }
                        }

                        RowLayout {
                            visible: root.viewModel.mode !== 0
                            Layout.fillWidth: true
                            Layout.topMargin: 2
                            spacing: 8

                            Text {
                                Layout.fillWidth: true
                                text: root.viewModel.benchSummaryText
                                color: root.theme.mutedText
                                font.pixelSize: 11
                                elide: Text.ElideRight
                            }

                            PcButton {
                                objectName: "spinOpenBenchBtn"
                                variant: "miniSeg"
                                text: "台架参数…"
                                onClicked: root.viewModel.openBenchDialog()
                            }
                        }
                    },

                    Item {
                        visible: !root.narrow
                        Layout.fillHeight: true
                    },

                    PcDivider { Layout.fillWidth: true },

                    // 6. 确认与启停动作坞
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.leftMargin: 16
                        Layout.rightMargin: 16
                        Layout.topMargin: 5
                        Layout.bottomMargin: 8
                        spacing: 6

                        PcCheckBox {
                            id: confirmCheck
                            objectName: "spinConfirmCheck"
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

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8

                            PcButton {
                                objectName: "spinStartButton"
                                variant: "primary"
                                text: "开始试转"
                                enabled: root.viewModel.canStart
                                onClicked: root.viewModel.requestStart()
                            }

                            PcButton {
                                objectName: "spinStopButton"
                                text: "停止"
                                enabled: root.viewModel.canStop
                                onClicked: root.viewModel.requestStop()
                            }

                            Item { Layout.fillWidth: true }

                            PcButton {
                                objectName: "spinEstopButton"
                                variant: "danger"
                                text: "急停"
                                enabled: root.viewModel.canEstop
                                onClicked: root.viewModel.requestEmergencyStop()
                            }
                        }
                    }
                ]
            }

            // ── 右栏：4-KPI 栏 + 三轨 GPU 示波器 + 底部状态条 ──
            ColumnLayout {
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

                GuideSpinScopeCard {
                    id: scopeCard
                    viewModel: root.viewModel
                    narrow: root.narrow
                    hintMaxWidth: root.width
                }

                // 底部设备简要遥测与详情按钮
                PcCard {
                    objectName: "spinMetaBar"
                    headerVisible: false
                    padding: 8
                    Layout.fillWidth: true

                    cardContent: [
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 10

                            Text { text: root.viewModel.axisMetaText; color: root.theme.mutedText; font.pixelSize: 11 }
                            Text { text: root.viewModel.busIdMetaText; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                            Text { text: root.viewModel.protectMetaText; color: root.theme.mutedText; font.pixelSize: 11 }
                            Text { Layout.fillWidth: true; text: root.viewModel.linkMetaText; color: root.theme.mutedText; font.pixelSize: 11; elide: Text.ElideRight }
                            PcButton {
                                objectName: "spinDetailsBtn"
                                text: "设备详情…"
                                onClicked: root.viewModel.requestStatusDetails()
                            }
                        }
                    ]
                }
            }
        }
    }
}
