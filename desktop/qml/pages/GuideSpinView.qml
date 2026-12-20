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
        function onStateChanged(): void {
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
        theme: root.theme
        viewModel: root.viewModel
    }

    PcDialog {
        id: flashConfirmDialog
        objectName: "spinSaveFlashConfirmDialog"
        theme: root.theme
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
                theme: root.theme
                text: "取消"
                onClicked: root.viewModel.cancelSaveToFlash()
            },
            PcButton {
                objectName: "spinFlashConfirmOk"
                theme: root.theme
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
            theme: root.theme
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

    component SwatchLegendItem: RowLayout {
        id: legItem
        property string labelText: ""
        property color lineColor: root.theme.primary
        property bool dashed: false
        property bool errorStyle: false
        property string tooltipText: ""
        spacing: 4

        T.ToolTip.visible: legHover.hovered && legItem.tooltipText.length > 0
        T.ToolTip.text: legItem.tooltipText
        T.ToolTip.delay: 350

        HoverHandler { id: legHover }

        Canvas {
            id: swatchCanvas
            implicitWidth: 16
            implicitHeight: 10
            onPaint: {
                const ctx = getContext("2d")
                ctx.reset()
                ctx.strokeStyle = legItem.lineColor
                ctx.lineWidth = 1.8
                ctx.lineCap = "round"
                if (legItem.dashed) ctx.setLineDash([4, 3])
                ctx.beginPath()
                ctx.moveTo(1, 5)
                ctx.lineTo(15, 5)
                ctx.stroke()
            }
            Connections {
                target: legItem
                function onLineColorChanged(): void { swatchCanvas.requestPaint() }
            }
        }

        Text {
            objectName: legItem.errorStyle ? "spinLegendErrorText" : "spinLegendText"
            text: legItem.labelText
            color: legItem.errorStyle ? legItem.lineColor : root.theme.mutedText
            font.pixelSize: 11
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
                theme: root.theme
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
                                    theme: root.theme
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
                                    theme: root.theme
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
                                    theme: root.theme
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
                                    theme: root.theme
                                    variant: "miniSeg"
                                    text: (root.viewModel.supportsCascade && root.viewModel.deviceCascade) ? "● 串联" : "串联"
                                    checkable: true
                                    checked: root.viewModel.outerView === 0
                                    activeState: checked
                                    enabled: !root.viewModel.controlsLocked && root.viewModel.supportsCascade
                                    tooltipText: (root.viewModel.supportsCascade && root.viewModel.deviceCascade) ? "设备当前生效" : ""
                                    onClicked: root.viewModel.setOuterView(0)
                                }
                                PcButton {
                                    objectName: "spinOuterViewSingle"
                                    theme: root.theme
                                    variant: "miniSeg"
                                    text: (root.viewModel.supportsCascade && !root.viewModel.deviceCascade) ? "● 单环" : "单环"
                                    checkable: true
                                    checked: root.viewModel.outerView === 1
                                    activeState: checked
                                    enabled: !root.viewModel.controlsLocked
                                    tooltipText: (root.viewModel.supportsCascade && !root.viewModel.deviceCascade) ? "设备当前生效" : ""
                                    onClicked: root.viewModel.setOuterView(1)
                                }
                                PcButton {
                                    objectName: "spinOuterViewImpedance"
                                    theme: root.theme
                                    variant: "miniSeg"
                                    text: "阻抗"
                                    checkable: true
                                    checked: root.viewModel.outerView === 2
                                    activeState: checked
                                    enabled: !root.viewModel.controlsLocked
                                    onClicked: root.viewModel.setOuterView(2)
                                }
                            }
                        }
                    },

                    PcDivider { theme: root.theme; Layout.fillWidth: true },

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
                                theme: root.theme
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
                            ColumnLayout {
                                id: heroPageOpen
                                spacing: 6

                                Flow {
                                    Layout.fillWidth: true
                                    spacing: 6

                                    Text {
                                        text: "电压"
                                        color: root.theme.panelText
                                        font.pixelSize: 13
                                        font.weight: Font.DemiBold
                                    }

                                    Repeater {
                                        model: root.viewModel.olVoltagePresetStates
                                        delegate: PcButton {
                                            required property var modelData
                                            theme: root.theme
                                            variant: "preset"
                                            text: String(modelData.label)
                                            enabled: Boolean(modelData.enabled)
                                            onClicked: root.viewModel.setOlVoltage(Number(modelData.value), false)
                                        }
                                    }

                                    PcSpinField {
                                        id: olVoltageSpin
                                        objectName: "spinOlVoltageSpin"
                                        theme: root.theme
                                        implicitWidth: 108
                                        from: 0.0
                                        to: root.viewModel.olVoltageMax
                                        stepSize: 0.1
                                        decimals: 4
                                        naturalDecimals: true
                                        showButtons: false
                                        suffix: "V"
                                        enabled: !root.viewModel.targetLocked
                                        value: root.viewModel.olVoltage
                                        onValueEdited: function(v: double): void {
                                            root.viewModel.setOlVoltage(v, false)
                                        }
                                        onActiveFocusChanged: if (!activeFocus) root.viewModel.commitIdlePreviewAndTarget(false)

                                        Connections {
                                            target: root.viewModel
                                            function onTargetSpinsChanged(): void {
                                                olVoltageSpin.value = root.viewModel.olVoltage
                                            }
                                        }
                                    }
                                }

                                PcSlider {
                                    id: olVoltageSlider
                                    objectName: "spinOlVoltageSlider"
                                    theme: root.theme
                                    Layout.fillWidth: true
                                    enabled: !root.viewModel.targetLocked
                                    from: 0.0
                                    to: root.viewModel.olVoltageMax
                                    stepSize: 0.1
                                    value: root.viewModel.olVoltage
                                    onMoved: root.viewModel.setOlVoltage(value, true)
                                    onPressedChanged: if (!pressed) root.viewModel.commitIdlePreviewAndTarget(true)

                                    Connections {
                                        target: root.viewModel
                                        function onTargetSlidersChanged(): void {
                                            olVoltageSlider.value = root.viewModel.olVoltage
                                        }
                                    }
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 6

                                    Text {
                                        text: "速度"
                                        color: root.theme.panelText
                                        font.pixelSize: 13
                                        font.weight: Font.DemiBold
                                    }

                                    PcButton {
                                        theme: root.theme; variant: "miniSeg"; text: "rev/s"
                                        checkable: true; checked: root.viewModel.olUnit === 0; activeState: checked
                                        onClicked: root.viewModel.setOlUnit(0)
                                    }
                                    PcButton {
                                        theme: root.theme; variant: "miniSeg"; text: "RPM"
                                        checkable: true; checked: root.viewModel.olUnit === 1; activeState: checked
                                        onClicked: root.viewModel.setOlUnit(1)
                                    }
                                    PcButton {
                                        theme: root.theme; variant: "miniSeg"; text: "eHz"
                                        checkable: true; checked: root.viewModel.olUnit === 2; activeState: checked
                                        onClicked: root.viewModel.setOlUnit(2)
                                    }

                                    Item { Layout.fillWidth: true }

                                    PcButton {
                                        objectName: "spinOlDirBtn"
                                        theme: root.theme
                                        text: root.viewModel.olDirText
                                        enabled: !root.viewModel.targetLocked
                                        onClicked: root.viewModel.toggleOlDir()
                                    }

                                    PcSpinField {
                                        id: olSpeedSpin
                                        objectName: "spinOlSpeedSpin"
                                        theme: root.theme
                                        implicitWidth: 118
                                        from: root.viewModel.olSpeedMin
                                        to: root.viewModel.olSpeedMax
                                        stepSize: root.viewModel.olSpeedStep
                                        decimals: 4
                                        naturalDecimals: true
                                        showButtons: false
                                        suffix: root.viewModel.olSpeedUnitText
                                        enabled: !root.viewModel.targetLocked
                                        value: root.viewModel.olSpeedDisplay
                                        onValueEdited: function(v: double): void {
                                            root.viewModel.setOlSpeedDisplay(v, false)
                                        }
                                        onActiveFocusChanged: if (!activeFocus) root.viewModel.commitIdlePreviewAndTarget(false)

                                        Connections {
                                            target: root.viewModel
                                            function onTargetSpinsChanged(): void {
                                                olSpeedSpin.value = root.viewModel.olSpeedDisplay
                                            }
                                        }
                                    }
                                }

                                PcSlider {
                                    id: olSpeedSlider
                                    objectName: "spinOlSpeedSlider"
                                    theme: root.theme
                                    Layout.fillWidth: true
                                    enabled: !root.viewModel.targetLocked
                                    from: root.viewModel.olSpeedMin
                                    to: root.viewModel.olSpeedMax
                                    stepSize: root.viewModel.olUnit === 0 ? 0.1 : 1.0
                                    value: root.viewModel.olSpeedDisplay
                                    onMoved: root.viewModel.setOlSpeedDisplay(value, true)
                                    onPressedChanged: if (!pressed) root.viewModel.commitIdlePreviewAndTarget(true)

                                    Connections {
                                        target: root.viewModel
                                        function onTargetSlidersChanged(): void {
                                            olSpeedSlider.value = root.viewModel.olSpeedDisplay
                                        }
                                    }
                                }

                                Text {
                                    Layout.fillWidth: true
                                    text: root.viewModel.olEquivText
                                    color: root.theme.mutedText
                                    font.family: "Consolas"
                                    font.pixelSize: 11
                                    elide: Text.ElideRight
                                }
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
                                        theme: root.theme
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
                                            theme: root.theme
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
                                    theme: root.theme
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
                            ColumnLayout {
                                id: heroPageOuter
                                spacing: 4

                                Flow {
                                    objectName: "spinRefExciteRow"
                                    Layout.fillWidth: true
                                    spacing: 4

                                    Text {
                                        text: "激励"
                                        color: root.theme.panelText
                                        font.pixelSize: 13
                                        font.weight: Font.DemiBold
                                    }

                                    PcButton {
                                        objectName: "spinOuterExciteConst"
                                        theme: root.theme; variant: "miniSeg"; text: "恒定"
                                        checkable: true; checked: root.viewModel.excitation === 0; activeState: checked
                                        enabled: !root.viewModel.controlsLocked
                                        tooltipText: "单次阶跃或定速给定"
                                        onClicked: root.viewModel.setExcitation(0)
                                    }
                                    PcButton {
                                        objectName: "spinOuterExciteStep"
                                        theme: root.theme; variant: "miniSeg"; text: "往复"
                                        checkable: true; checked: root.viewModel.excitation === 1; activeState: checked
                                        enabled: !root.viewModel.controlsLocked
                                        tooltipText: "按固定节拍正反切换给定"
                                        onClicked: root.viewModel.setExcitation(1)
                                    }
                                    PcButton {
                                        objectName: "spinOuterExciteSine"
                                        theme: root.theme; variant: "miniSeg"; text: "正弦"
                                        checkable: true; checked: root.viewModel.excitation === 2; activeState: checked
                                        enabled: !root.viewModel.controlsLocked
                                        tooltipText: "板载 1 kHz 正弦曲线跟踪（含 0.4 s 软起振）"
                                        onClicked: root.viewModel.setExcitation(2)
                                    }
                                    PcButton {
                                        objectName: "spinOuterExciteTri"
                                        theme: root.theme; variant: "miniSeg"; text: "三角"
                                        checkable: true; checked: root.viewModel.excitation === 3; activeState: checked
                                        enabled: !root.viewModel.controlsLocked
                                        tooltipText: "板载 1 kHz 等速拐角平滑三角波跟踪"
                                        onClicked: root.viewModel.setExcitation(3)
                                    }
                                    PcButton {
                                        objectName: "spinOuterExciteChirp"
                                        theme: root.theme; variant: "miniSeg"; text: "扫频"
                                        checkable: true; checked: root.viewModel.excitation === 4; activeState: checked
                                        enabled: !root.viewModel.controlsLocked
                                        tooltipText: "板载 1 kHz 线性扫频，观察外环闭环带宽"
                                        onClicked: root.viewModel.setExcitation(4)
                                    }
                                    PcButton {
                                        objectName: "spinOuterStepPeriodBtn"
                                        theme: root.theme; variant: "preset"
                                        visible: root.viewModel.outerStepPeriodVisible
                                        enabled: !root.viewModel.controlsLocked
                                        text: root.viewModel.stepPeriodText
                                        onClicked: root.viewModel.cycleStepPeriod()
                                    }
                                    PcButton {
                                        objectName: "spinRefFfBtn"
                                        theme: root.theme; variant: "miniSeg"; text: "v/a 前馈"
                                        visible: root.viewModel.isCurveMode
                                        checkable: true
                                        checked: root.viewModel.refFeedforward
                                        activeState: checked
                                        enabled: root.viewModel.refFfEnabled
                                        tooltipText: "在线切换速度与加速度前馈；可在运行过程中随时开关对照"
                                        onClicked: root.viewModel.setRefFeedforward(!root.viewModel.refFeedforward)
                                    }
                                }

                                Flow {
                                    Layout.fillWidth: true
                                    spacing: 6

                                    Text {
                                        text: "给定"
                                        color: root.theme.panelText
                                        font.pixelSize: 13
                                        font.weight: Font.DemiBold
                                    }

                                    PcButton {
                                        objectName: "spinOuterPosBtn"
                                        theme: root.theme; variant: "miniSeg"; text: "位移"
                                        checkable: true; checked: root.viewModel.outerCmd === 0; activeState: checked
                                        enabled: root.viewModel.canSwitchOuterCmd
                                        onClicked: root.viewModel.setOuterCmd(0)
                                    }
                                    PcButton {
                                        objectName: "spinOuterVelBtn"
                                        theme: root.theme; variant: "miniSeg"; text: "定速"
                                        checkable: true; checked: root.viewModel.outerCmd === 1; activeState: checked
                                        enabled: root.viewModel.canSwitchOuterCmd
                                        onClicked: root.viewModel.setOuterCmd(1)
                                    }

                                    PcButton {
                                        visible: !root.viewModel.isCurveMode && root.viewModel.outerCmd === 1
                                        theme: root.theme; variant: "miniSeg"; text: "rev/s"
                                        checkable: true; checked: root.viewModel.velUnit === 0; activeState: checked
                                        onClicked: root.viewModel.setVelUnit(0)
                                    }
                                    PcButton {
                                        visible: !root.viewModel.isCurveMode && root.viewModel.outerCmd === 1
                                        theme: root.theme; variant: "miniSeg"; text: "RPM"
                                        checkable: true; checked: root.viewModel.velUnit === 1; activeState: checked
                                        onClicked: root.viewModel.setVelUnit(1)
                                    }

                                    Repeater {
                                        model: root.viewModel.refPresetList
                                        delegate: PcButton {
                                            required property var modelData
                                            objectName: String(modelData.objectName)
                                            theme: root.theme; variant: "preset"
                                            visible: root.viewModel.isCurveMode
                                            enabled: !root.viewModel.controlsLocked
                                            activeState: Boolean(modelData.active)
                                            text: String(modelData.label)
                                            tooltipText: String(modelData.tooltip)
                                            onClicked: root.viewModel.applyRefPreset(String(modelData.id))
                                        }
                                    }

                                    PcSpinField {
                                        id: posMoveSpin
                                        objectName: "spinPosMoveSpin"
                                        theme: root.theme
                                        visible: !root.viewModel.isCurveMode && root.viewModel.outerCmd === 0
                                        implicitWidth: 108
                                        from: -20.0; to: 20.0; stepSize: 0.1; decimals: 4
                                        naturalDecimals: true; showButtons: false; suffix: "rev"
                                        enabled: !root.viewModel.targetLocked
                                        value: root.viewModel.posMove
                                        onValueEdited: function(v: double): void { root.viewModel.setPosMove(v, false) }
                                        onActiveFocusChanged: if (!activeFocus) root.viewModel.commitIdlePreviewAndTarget(false)

                                        Connections {
                                            target: root.viewModel
                                            function onTargetSpinsChanged(): void {
                                                posMoveSpin.value = root.viewModel.posMove
                                            }
                                        }
                                    }

                                    PcButton {
                                        objectName: "spinSendMoveBtn"
                                        theme: root.theme
                                        visible: root.viewModel.sendMoveVisible
                                        enabled: root.viewModel.sendMoveEnabled
                                        text: "发送"
                                        onClicked: root.viewModel.sendRelativeMove()
                                    }

                                    PcButton {
                                        objectName: "spinVelDirBtn"
                                        theme: root.theme
                                        visible: !root.viewModel.isCurveMode && root.viewModel.outerCmd === 1
                                        enabled: !root.viewModel.targetLocked
                                        text: root.viewModel.velDirText
                                        onClicked: root.viewModel.toggleVelDir()
                                    }

                                    PcSpinField {
                                        id: velSpeedSpin
                                        objectName: "spinVelSpeedSpin"
                                        theme: root.theme
                                        visible: !root.viewModel.isCurveMode && root.viewModel.outerCmd === 1
                                        implicitWidth: 118
                                        from: root.viewModel.velSpeedMin; to: root.viewModel.velSpeedMax
                                        stepSize: root.viewModel.velSpeedStep; decimals: 4
                                        naturalDecimals: true; showButtons: false
                                        suffix: root.viewModel.velUnitText
                                        enabled: !root.viewModel.targetLocked
                                        value: root.viewModel.velSpeedDisplay
                                        onValueEdited: function(v: double): void { root.viewModel.setVelSpeedDisplay(v, false) }
                                        onActiveFocusChanged: if (!activeFocus) root.viewModel.commitIdlePreviewAndTarget(false)

                                        Connections {
                                            target: root.viewModel
                                            function onTargetSpinsChanged(): void {
                                                velSpeedSpin.value = root.viewModel.velSpeedDisplay
                                            }
                                        }
                                    }
                                }

                                StackLayout {
                                    Layout.fillWidth: true
                                    currentIndex: root.viewModel.isCurveMode ? 2 : (root.viewModel.outerCmd === 0 ? 0 : 1)
                                    Layout.preferredHeight: currentIndex === 0 ? outerPosSliderPage.implicitHeight : (currentIndex === 1 ? outerVelSliderPage.implicitHeight : outerRefCurvePage.implicitHeight)
                                    Layout.maximumHeight: Layout.preferredHeight

                                    // 3c-0: 位移滑条
                                    ColumnLayout {
                                        id: outerPosSliderPage
                                        spacing: 4
                                        PcSlider {
                                            id: posMoveSlider
                                            objectName: "spinPosMoveSlider"
                                            theme: root.theme
                                            Layout.fillWidth: true
                                            enabled: !root.viewModel.targetLocked
                                            from: -5.0; to: 5.0; stepSize: 0.01
                                            value: Math.max(-5.0, Math.min(5.0, root.viewModel.posMove))
                                            onMoved: root.viewModel.setPosMove(value, true)
                                            onPressedChanged: if (!pressed) root.viewModel.commitIdlePreviewAndTarget(true)

                                            Connections {
                                                target: root.viewModel
                                                function onTargetSlidersChanged(): void {
                                                    posMoveSlider.value = Math.max(-5.0, Math.min(5.0, root.viewModel.posMove))
                                                }
                                            }
                                        }
                                        RowLayout {
                                            Layout.fillWidth: true
                                            Text { text: "-5 rev"; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                                            Item { Layout.fillWidth: true }
                                            Text { text: "起点 0"; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                                            Item { Layout.fillWidth: true }
                                            Text { text: "+5 rev"; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                                        }
                                    }

                                    // 3c-1: 定速滑条
                                    ColumnLayout {
                                        id: outerVelSliderPage
                                        spacing: 4
                                        PcSlider {
                                            id: velSpeedSlider
                                            objectName: "spinVelSpeedSlider"
                                            theme: root.theme
                                            Layout.fillWidth: true
                                            enabled: !root.viewModel.targetLocked
                                            from: root.viewModel.velSpeedMin; to: root.viewModel.velSpeedMax
                                            stepSize: root.viewModel.velUnit === 0 ? 0.1 : 1.0
                                            value: root.viewModel.velSpeedDisplay
                                            onMoved: root.viewModel.setVelSpeedDisplay(value, true)
                                            onPressedChanged: if (!pressed) root.viewModel.commitIdlePreviewAndTarget(true)

                                            Connections {
                                                target: root.viewModel
                                                function onTargetSlidersChanged(): void {
                                                    velSpeedSlider.value = root.viewModel.velSpeedDisplay
                                                }
                                            }
                                        }
                                        Text {
                                            Layout.fillWidth: true
                                            text: root.viewModel.velEquivText
                                            color: root.theme.mutedText
                                            font.family: "Consolas"
                                            font.pixelSize: 11
                                            elide: Text.ElideRight
                                        }
                                    }

                                    // 3c-2: 激励曲线参数卡 + 线框条
                                    ColumnLayout {
                                        id: outerRefCurvePage
                                        spacing: 4

                                        RowLayout {
                                            Layout.fillWidth: true
                                            spacing: 6

                                            Repeater {
                                                model: 4
                                                delegate: Rectangle {
                                                    id: refCell
                                                    objectName: "spinRefCell"
                                                    required property int index
                                                    readonly property var meta: root.viewModel.refSlotMeta(index)
                                                    readonly property bool slotActive: Boolean(meta.active)
                                                    readonly property bool slotInvalid: Boolean(meta.invalid)
                                                    visible: slotActive
                                                    Layout.fillWidth: true
                                                    implicitHeight: refCol.implicitHeight + 8
                                                    radius: 6
                                                    color: root.theme.subtleBackground
                                                    border.width: 1
                                                    border.color: slotInvalid ? root.theme.statusDangerInk : root.theme.panelLine

                                                    ColumnLayout {
                                                        id: refCol
                                                        anchors.fill: parent
                                                        anchors.leftMargin: 6; anchors.rightMargin: 6
                                                        anchors.topMargin: 3; anchors.bottomMargin: 3
                                                        spacing: 2

                                                        RowLayout {
                                                            Layout.fillWidth: true
                                                            Text { text: String(refCell.meta.title); color: root.theme.panelText; font.pixelSize: 11; font.weight: Font.DemiBold }
                                                            Item { Layout.fillWidth: true }
                                                            Text { text: String(refCell.meta.unit); color: root.theme.mutedText; font.pixelSize: 10 }
                                                            Text { visible: refCell.slotInvalid; text: "→超限"; color: root.theme.statusDangerInk; font.pixelSize: 10 }
                                                        }

                                                        PcSpinField {
                                                            id: refSlotSpin
                                                            objectName: String(refCell.meta.objectName)
                                                            theme: root.theme
                                                            Layout.fillWidth: true
                                                            implicitHeight: 26
                                                            enabled: !root.viewModel.controlsLocked
                                                            from: Number(refCell.meta.minVal)
                                                            to: Number(refCell.meta.maxVal)
                                                            stepSize: Number(refCell.meta.step)
                                                            decimals: Number(refCell.meta.decimals)
                                                            naturalDecimals: true
                                                            showButtons: false
                                                            invalid: refCell.slotInvalid
                                                            value: root.viewModel.refSlotValue(refCell.index)
                                                            onValueEdited: function(v: double): void {
                                                                root.viewModel.setRefSlotValue(refCell.index, v, false)
                                                            }
                                                            onActiveFocusChanged: if (!activeFocus) root.viewModel.commitIdlePreviewAndTarget(false)

                                                            Connections {
                                                                target: root.viewModel
                                                                function onTargetSpinsChanged(): void {
                                                                    refSlotSpin.value = root.viewModel.refSlotValue(refCell.index)
                                                                }
                                                                function onStateChanged(): void {
                                                                    if (!refSlotSpin.activeFocus)
                                                                        refSlotSpin.value = root.viewModel.refSlotValue(refCell.index)
                                                                }
                                                            }
                                                        }

                                                        PcSlider {
                                                            id: refSlotSlider
                                                            objectName: "spinRefSlider-" + refCell.index
                                                            theme: root.theme
                                                            Layout.fillWidth: true
                                                            enabled: !root.viewModel.controlsLocked
                                                            from: Number(refCell.meta.sliderMin)
                                                            to: Number(refCell.meta.sliderMax)
                                                            stepSize: Number(refCell.meta.sliderStep)
                                                            value: Math.max(from, Math.min(to, root.viewModel.refSlotValue(refCell.index)))
                                                            onMoved: root.viewModel.setRefSlotValue(refCell.index, value, true)
                                                            onPressedChanged: if (!pressed) root.viewModel.commitIdlePreviewAndTarget(true)

                                                            Connections {
                                                                target: root.viewModel
                                                                function onTargetSlidersChanged(): void {
                                                                    refSlotSlider.value = Math.max(refSlotSlider.from, Math.min(refSlotSlider.to, root.viewModel.refSlotValue(refCell.index)))
                                                                }
                                                            }
                                                        }
                                                    }
                                                }
                                            }

                                            Rectangle {
                                                objectName: "spinRefSummaryCard"
                                                visible: root.viewModel.refSummaryVisible
                                                Layout.fillWidth: true
                                                implicitHeight: refSumCol.implicitHeight + 10
                                                radius: 6
                                                color: root.theme.subtleBackground
                                                border.width: 1
                                                border.color: root.theme.panelLine

                                                ColumnLayout {
                                                    id: refSumCol
                                                    anchors.fill: parent
                                                    anchors.margins: 6
                                                    spacing: 3
                                                    RowLayout {
                                                        Layout.fillWidth: true
                                                        Text { text: "曲线包络"; color: root.theme.panelText; font.pixelSize: 11; font.weight: Font.DemiBold }
                                                        Item { Layout.fillWidth: true }
                                                        Text { text: "峰值"; color: root.theme.mutedText; font.pixelSize: 10 }
                                                    }
                                                    Text { text: root.viewModel.refPeakVelText; color: root.theme.panelText; font.family: "Consolas"; font.pixelSize: 12 }
                                                    Text { text: root.viewModel.refPeakAccText; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                                                }
                                            }
                                        }

                                        Rectangle {
                                            objectName: "spinRefWireBar"
                                            Layout.fillWidth: true
                                            implicitHeight: refWireRow.implicitHeight + 6
                                            radius: 5
                                            color: root.theme.subtleBackground
                                            border.width: 1
                                            border.color: root.theme.panelLine

                                            RowLayout {
                                                id: refWireRow
                                                anchors.fill: parent
                                                anchors.leftMargin: 8; anchors.rightMargin: 8
                                                anchors.topMargin: 3; anchors.bottomMargin: 3
                                                spacing: 6

                                                Text { text: "1kHz 板载"; color: root.theme.mutedText; font.pixelSize: 11 }
                                                Text {
                                                    Layout.fillWidth: true
                                                    text: root.viewModel.refWireText
                                                    color: root.theme.panelText
                                                    font.family: "Consolas"
                                                    font.pixelSize: 11
                                                    elide: Text.ElideRight
                                                }
                                                Text {
                                                    visible: root.viewModel.refWirePeaksVisible
                                                    text: root.viewModel.refWirePeaksText
                                                    color: root.theme.mutedText
                                                    font.family: "Consolas"
                                                    font.pixelSize: 11
                                                }
                                                PcBadge {
                                                    theme: root.theme
                                                    text: root.viewModel.refWirePillText
                                                    tone: root.viewModel.refWirePillTone
                                                }
                                            }
                                        }
                                    }
                                }
                            }

                            // 3d. 单轴阻抗页
                            ColumnLayout {
                                id: heroPageImp
                                objectName: "spinImpedanceHero"
                                spacing: 4

                                Flow {
                                    Layout.fillWidth: true
                                    spacing: 4

                                    Repeater {
                                        model: root.viewModel.impPresets
                                        delegate: PcButton {
                                            required property var modelData
                                            objectName: String(modelData.objectName)
                                            theme: root.theme; variant: "preset"
                                            text: String(modelData.label)
                                            tooltipText: String(modelData.tip)
                                            activeState: String(modelData.id) === root.viewModel.impPresetId
                                            enabled: root.viewModel.impAlignEnabled
                                            onClicked: root.viewModel.applyImpedancePreset(Number(modelData.index))
                                        }
                                    }

                                    PcButton {
                                        objectName: "spinImpAlignBtn"
                                        theme: root.theme; variant: "preset"
                                        text: "对齐 q"
                                        tooltipText: "把 q_ref 设为当前实测位置，避免带偏置跃动"
                                        enabled: root.viewModel.impAlignEnabled
                                        onClicked: root.viewModel.alignImpedancePosition()
                                    }

                                    PcButton {
                                        objectName: "spinImpPokeBtn"
                                        theme: root.theme; variant: "preset"
                                        text: "拨动转轴"
                                        tooltipText: "模拟外力轻拨转轴 0.4 s，观察柔顺回中与阻尼抑振"
                                        visible: root.viewModel.impPokeVisible
                                        enabled: root.viewModel.impPokeEnabled
                                        onClicked: root.viewModel.triggerSimulationDisturbance()
                                    }
                                }

                                GridLayout {
                                    Layout.fillWidth: true
                                    columns: 3
                                    columnSpacing: 8
                                    rowSpacing: 4

                                    Repeater {
                                        model: root.viewModel.impFieldSpecs
                                        delegate: Rectangle {
                                            id: impCell
                                            objectName: "spinImpCell"
                                            required property var modelData
                                            readonly property int fieldIndex: Number(modelData.index)
                                            readonly property var uiState: root.viewModel.impFieldUiState(fieldIndex)
                                            readonly property bool fieldInvalid: Boolean(uiState.invalid)
                                            Layout.fillWidth: true
                                            implicitHeight: impCol.implicitHeight + 8
                                            radius: 6
                                            color: root.theme.subtleBackground
                                            border.width: 1
                                            border.color: fieldInvalid ? root.theme.statusDangerInk : root.theme.panelLine

                                            ColumnLayout {
                                                id: impCol
                                                anchors.fill: parent
                                                anchors.leftMargin: 6; anchors.rightMargin: 6
                                                anchors.topMargin: 3; anchors.bottomMargin: 3
                                                spacing: 2

                                                RowLayout {
                                                    Layout.fillWidth: true
                                                    Text { text: String(impCell.modelData.symbol); color: root.theme.panelText; font.pixelSize: 11; font.weight: Font.DemiBold }
                                                    Text { text: String(impCell.modelData.unit); color: root.theme.mutedText; font.pixelSize: 10 }
                                                    Item { Layout.fillWidth: true }
                                                    Text {
                                                        visible: String(impCell.uiState.badge).length > 0
                                                        text: String(impCell.uiState.badge)
                                                        color: root.theme.statusDangerInk
                                                        font.pixelSize: 10
                                                    }
                                                }

                                                PcSpinField {
                                                    id: impSpin
                                                    objectName: String(impCell.modelData.objectName)
                                                    theme: root.theme
                                                    Layout.fillWidth: true
                                                    enabled: !root.viewModel.targetLocked
                                                    from: Number(impCell.modelData.minVal)
                                                    to: Number(impCell.modelData.maxVal)
                                                    stepSize: Number(impCell.modelData.step)
                                                    decimals: Number(impCell.modelData.decimals)
                                                    naturalDecimals: true
                                                    showButtons: false
                                                    invalid: impCell.fieldInvalid
                                                    accessibleName: String(impCell.modelData.name)
                                                    value: root.viewModel.impFieldValue(impCell.fieldIndex)
                                                    onValueEdited: function(v: double): void {
                                                        root.viewModel.setImpFieldValue(impCell.fieldIndex, v, false)
                                                    }
                                                    onActiveFocusChanged: if (!activeFocus) root.viewModel.commitIdlePreviewAndTarget(false)

                                                    Connections {
                                                        target: root.viewModel
                                                        function onTargetSpinsChanged(): void {
                                                            impSpin.value = root.viewModel.impFieldValue(impCell.fieldIndex)
                                                        }
                                                    }
                                                }

                                                PcSlider {
                                                    id: impSlider
                                                    objectName: String(impCell.modelData.sliderObjectName)
                                                    theme: root.theme
                                                    Layout.fillWidth: true
                                                    enabled: !root.viewModel.targetLocked
                                                    from: Number(impCell.uiState.sliderMin)
                                                    to: Number(impCell.uiState.sliderMax)
                                                    stepSize: Number(impCell.uiState.sliderStep)
                                                    value: Math.max(from, Math.min(to, root.viewModel.impFieldValue(impCell.fieldIndex)))
                                                    onMoved: root.viewModel.setImpFieldValue(impCell.fieldIndex, value, true)
                                                    onPressedChanged: if (!pressed) root.viewModel.commitIdlePreviewAndTarget(true)

                                                    Connections {
                                                        target: root.viewModel
                                                        function onTargetSlidersChanged(): void {
                                                            impSlider.value = Math.max(impSlider.from, Math.min(impSlider.to, root.viewModel.impFieldValue(impCell.fieldIndex)))
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }

                                    Rectangle {
                                        objectName: "spinImpSummaryCard"
                                        Layout.fillWidth: true
                                        implicitHeight: impSumCol.implicitHeight + 10
                                        radius: 6
                                        color: root.theme.subtleBackground
                                        border.width: 1
                                        border.color: root.theme.panelLine

                                        ColumnLayout {
                                            id: impSumCol
                                            anchors.fill: parent
                                            anchors.margins: 6
                                            spacing: 3
                                            RowLayout {
                                                Layout.fillWidth: true
                                                Text { text: "理论输出"; color: root.theme.panelText; font.pixelSize: 11; font.weight: Font.DemiBold }
                                                Item { Layout.fillWidth: true }
                                                Text { text: "τ / Iq"; color: root.theme.mutedText; font.pixelSize: 10 }
                                            }
                                            Text { text: root.viewModel.impPredTorqueText; color: root.theme.panelText; font.family: "Consolas"; font.pixelSize: 12; font.weight: Font.DemiBold }
                                            Text { text: root.viewModel.impPredIqText; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                                        }
                                    }
                                }

                                Rectangle {
                                    objectName: "spinImpWireBar"
                                    Layout.fillWidth: true
                                    implicitHeight: impWireRow.implicitHeight + 6
                                    radius: 5
                                    color: root.theme.subtleBackground
                                    border.width: 1
                                    border.color: root.theme.panelLine

                                    RowLayout {
                                        id: impWireRow
                                        anchors.fill: parent
                                        anchors.leftMargin: 8; anchors.rightMargin: 8
                                        anchors.topMargin: 3; anchors.bottomMargin: 3
                                        spacing: 6

                                        Text { text: root.viewModel.impWireProtoText; color: root.theme.mutedText; font.pixelSize: 11 }
                                        Text {
                                            Layout.fillWidth: true
                                            text: root.viewModel.impWireText
                                            color: root.theme.panelText
                                            font.family: "Consolas"
                                            font.pixelSize: 11
                                            elide: Text.ElideRight
                                        }
                                        PcBadge {
                                            theme: root.theme
                                            text: root.viewModel.impWirePillText
                                            tone: root.viewModel.impWirePillTone
                                        }
                                    }
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 6

                                    Text { text: "续期"; color: root.theme.panelText; font.pixelSize: 12; font.weight: Font.DemiBold }
                                    PcButton { objectName: "spinImpHz20"; theme: root.theme; variant: "miniSeg"; text: "20Hz"; checkable: true; checked: root.viewModel.impRenewHz === 20; activeState: checked; enabled: !root.viewModel.targetLocked; onClicked: root.viewModel.setImpRenewHz(20) }
                                    PcButton { objectName: "spinImpHz50"; theme: root.theme; variant: "miniSeg"; text: "50Hz"; checkable: true; checked: root.viewModel.impRenewHz === 50; activeState: checked; enabled: !root.viewModel.targetLocked; onClicked: root.viewModel.setImpRenewHz(50) }
                                    PcButton { objectName: "spinImpHz100"; theme: root.theme; variant: "miniSeg"; text: "100Hz"; checkable: true; checked: root.viewModel.impRenewHz === 100; activeState: checked; enabled: !root.viewModel.targetLocked; onClicked: root.viewModel.setImpRenewHz(100) }

                                    Text { text: root.viewModel.impWatchdogText; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }

                                    Item { Layout.fillWidth: true }

                                    Text { text: "激励"; color: root.theme.panelText; font.pixelSize: 12; font.weight: Font.DemiBold }
                                    PcButton { objectName: "spinImpExciteConstBtn"; theme: root.theme; variant: "miniSeg"; text: "恒定"; checkable: true; checked: root.viewModel.excitation === 0; activeState: checked; enabled: !root.viewModel.controlsLocked; onClicked: root.viewModel.setExcitation(0) }
                                    PcButton { objectName: "spinImpExciteStepBtn"; theme: root.theme; variant: "miniSeg"; text: "往复"; checkable: true; checked: root.viewModel.excitation === 1; activeState: checked; enabled: !root.viewModel.controlsLocked; onClicked: root.viewModel.setExcitation(1) }
                                    PcButton { objectName: "spinImpStepPeriodBtn"; theme: root.theme; variant: "preset"; text: root.viewModel.stepPeriodText; visible: root.viewModel.excitation === 1; enabled: !root.viewModel.controlsLocked; onClicked: root.viewModel.cycleStepPeriod() }
                                }
                            }
                        }

                        // 共享时长与激励行（阻抗模式下隐藏）
                        RowLayout {
                            visible: root.viewModel.durRowVisible
                            Layout.fillWidth: true
                            spacing: 6

                            Text { text: "时长"; color: root.theme.panelText; font.pixelSize: 12; font.weight: Font.DemiBold }
                            PcButton { objectName: "spinDurTimedBtn"; theme: root.theme; variant: "miniSeg"; text: "定时"; checkable: true; checked: root.viewModel.durationMode === 0; activeState: checked; enabled: !root.viewModel.controlsLocked; onClicked: root.viewModel.setDurationMode(0) }
                            PcButton { objectName: "spinDurContBtn"; theme: root.theme; variant: "miniSeg"; text: "连续"; checkable: true; checked: root.viewModel.durationMode === 1; activeState: checked; enabled: !root.viewModel.controlsLocked; onClicked: root.viewModel.setDurationMode(1) }

                            PcSpinField {
                                id: durationSpin
                                objectName: "spinDurationSpin"
                                theme: root.theme
                                visible: root.viewModel.durationMode === 0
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
                                visible: root.viewModel.durationMode === 1
                                text: "心跳 75 ms"
                                color: root.theme.statusWarningInk
                                font.pixelSize: 11
                            }

                            Item { Layout.fillWidth: true }

                            Text { visible: root.viewModel.showSharedExcite; text: "激励"; color: root.theme.panelText; font.pixelSize: 12; font.weight: Font.DemiBold }
                            PcButton { objectName: "spinExciteConstBtn"; theme: root.theme; variant: "miniSeg"; text: "恒定"; visible: root.viewModel.showSharedExcite; checkable: true; checked: root.viewModel.excitation === 0; activeState: checked; enabled: !root.viewModel.controlsLocked; onClicked: root.viewModel.setExcitation(0) }
                            PcButton { objectName: "spinExciteStepBtn"; theme: root.theme; variant: "miniSeg"; text: "往复"; visible: root.viewModel.showSharedExcite; checkable: true; checked: root.viewModel.excitation === 1; activeState: checked; enabled: !root.viewModel.controlsLocked; onClicked: root.viewModel.setExcitation(1) }
                            PcButton { objectName: "spinStepPeriodBtn"; theme: root.theme; variant: "preset"; text: root.viewModel.stepPeriodText; visible: root.viewModel.sharedStepPeriodVisible; enabled: !root.viewModel.controlsLocked; onClicked: root.viewModel.cycleStepPeriod() }
                            Text {
                                visible: root.viewModel.mode === 2 && root.viewModel.isCurveMode
                                text: "软起振 0.4 s · C² 无冲击"
                                color: root.theme.mutedText
                                font.pixelSize: 11
                            }
                        }
                    },

                    PcDivider { theme: root.theme; Layout.fillWidth: true },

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
                            theme: root.theme
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            value: root.viewModel.iqMeterRatio
                            level: root.viewModel.iqMeterLevel
                        }
                        PcProgressBar {
                            objectName: "spinAuxMeter"
                            theme: root.theme
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            value: root.viewModel.auxMeterRatio
                            level: root.viewModel.auxMeterLevel
                        }
                    },

                    PcDivider { theme: root.theme; Layout.fillWidth: true },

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
                                theme: root.theme
                                text: root.viewModel.paramsSyncText
                                tone: root.viewModel.paramsSyncAttention
                                      ? "warn"
                                      : (root.viewModel.paramsSyncText === "已写入 RAM" ? "ok" : "neutral")
                            }
                            Item { Layout.fillWidth: true }
                            PcButton { objectName: "spinResetParams"; theme: root.theme; variant: "miniSeg"; text: "重置"; enabled: root.viewModel.canResetParams; onClicked: root.viewModel.resetActiveParams() }
                            PcButton { objectName: "spinApplyParams"; theme: root.theme; variant: "miniSeg"; text: "写入 RAM"; enabled: root.viewModel.canApplyParams; onClicked: root.viewModel.applyActiveParams() }
                            PcButton {
                                objectName: "spinSaveFlash"
                                theme: root.theme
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
                                            theme: root.theme; variant: "miniSeg"; text: "R"
                                            checkable: true
                                            checked: root.viewModel.feedforwardEnabled(0)
                                            activeState: checked
                                            enabled: root.viewModel.canEditRam
                                            onClicked: root.viewModel.setFeedforwardEnabled(0, !root.viewModel.feedforwardEnabled(0))
                                        }
                                        PcButton {
                                            objectName: "spinFfL"
                                            theme: root.theme; variant: "miniSeg"; text: "L"
                                            checkable: true
                                            checked: root.viewModel.feedforwardEnabled(1)
                                            activeState: checked
                                            enabled: root.viewModel.canEditRam
                                            onClicked: root.viewModel.setFeedforwardEnabled(1, !root.viewModel.feedforwardEnabled(1))
                                        }
                                        PcButton {
                                            objectName: "spinFfBemf"
                                            theme: root.theme; variant: "miniSeg"; text: "反电势"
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
                                theme: root.theme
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

                    PcDivider { theme: root.theme; Layout.fillWidth: true },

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
                            theme: root.theme
                            text: "转轴无卡阻，可随时断电"
                            enabled: root.viewModel.confirmEnabled
                            checked: root.viewModel.confirmChecked
                            onToggled: root.viewModel.setConfirmChecked(checked)

                            Connections {
                                target: root.viewModel
                                function onStateChanged(): void {
                                    if (confirmCheck.checked !== root.viewModel.confirmChecked)
                                        confirmCheck.checked = root.viewModel.confirmChecked
                                }
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8

                            PcButton {
                                objectName: "spinStartButton"
                                theme: root.theme
                                variant: "primary"
                                text: "开始试转"
                                enabled: root.viewModel.canStart
                                onClicked: root.viewModel.requestStart()
                            }

                            PcButton {
                                objectName: "spinStopButton"
                                theme: root.theme
                                text: "停止"
                                enabled: root.viewModel.canStop
                                onClicked: root.viewModel.requestStop()
                            }

                            Item { Layout.fillWidth: true }

                            PcButton {
                                objectName: "spinEstopButton"
                                theme: root.theme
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
                        theme: root.theme
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        label: "电流 Iq"
                        valueText: root.viewModel.kpiVal0
                        subText: root.viewModel.kpiSub0
                    }
                    PcKpiCard {
                        objectName: "spinKpiCard"
                        theme: root.theme
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        label: "转速"
                        valueText: root.viewModel.kpiVal1
                        subText: root.viewModel.kpiSub1
                    }
                    PcKpiCard {
                        objectName: "spinKpiCard"
                        theme: root.theme
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        label: "位置"
                        valueText: root.viewModel.kpiVal2
                        subText: root.viewModel.kpiSub2
                    }
                    PcKpiCard {
                        objectName: "spinKpiCard"
                        theme: root.theme
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        label: "输出与计时"
                        valueText: root.viewModel.kpiVal3
                        subText: root.viewModel.kpiSub3
                        showProgress: root.viewModel.runProgressVisible
                        progress: root.viewModel.runProgressRatio
                    }
                }

                PcCard {
                    id: scopeCard
                    objectName: "spinScopeCard"
                    theme: root.theme
                    headerVisible: false
                    padding: 0
                    contentSpacing: 0
                    Layout.fillWidth: true
                    Layout.fillHeight: !root.narrow

                    cardContent: [
                        // 示波器头栏
                        GridLayout {
                            Layout.fillWidth: true
                            Layout.leftMargin: 10
                            Layout.rightMargin: 10
                            Layout.topMargin: 6
                            Layout.bottomMargin: 4
                            columns: scopeCard.width < 620 ? 1 : 2
                            columnSpacing: 8
                            rowSpacing: 4

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 6

                                Rectangle {
                                    objectName: "spinLiveDot"
                                    implicitWidth: 7
                                    implicitHeight: 7
                                    radius: 4
                                    color: root.viewModel.liveDotActive
                                           ? root.viewModel.liveDotColor
                                           : root.theme.mutedText
                                }

                                Text {
                                    text: root.viewModel.scopeTitle
                                    color: root.theme.panelText
                                    font.pixelSize: 12
                                    font.weight: Font.DemiBold
                                }

                                Text {
                                    Layout.fillWidth: true
                                    text: root.viewModel.scopeSampleText
                                    color: root.theme.mutedText
                                    font.pixelSize: 11
                                    elide: Text.ElideRight
                                }
                            }

                            RowLayout {
                                Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
                                spacing: 6

                                RowLayout {
                                    spacing: 4

                                    T.ToolTip.visible: streamRateHover.hovered
                                    T.ToolTip.delay: 350
                                    T.ToolTip.text: root.viewModel.streamRateTooltip

                                    HoverHandler { id: streamRateHover }

                                    Text {
                                        text: "遥测"
                                        color: root.theme.mutedText
                                        font.pixelSize: 11
                                    }

                                    PcSpinField {
                                        id: streamRateSpin
                                        objectName: "spinStreamRateSpin"
                                        theme: root.theme
                                        implicitWidth: 78
                                        Layout.preferredWidth: 78
                                        Layout.minimumWidth: 78
                                        implicitHeight: 26
                                        from: 1
                                        to: 500
                                        stepSize: 50
                                        decimals: 0
                                        naturalDecimals: false
                                        showButtons: false
                                        suffix: "Hz"
                                        accessibleName: "遥测推流频率"
                                        enabled: root.viewModel.canEditStreamRate
                                        value: root.viewModel.streamRateHz
                                        onValueEdited: function(v: double): void {
                                            root.viewModel.setStreamRateHz(Math.round(v))
                                        }

                                        Connections {
                                            target: root.viewModel
                                            function onStateChanged(): void {
                                                streamRateSpin.value = root.viewModel.streamRateHz
                                            }
                                        }
                                    }
                                }

                                PcButton { objectName: "spinRefWin5"; theme: root.theme; variant: "miniSeg"; text: "5s"; checkable: true; checked: root.viewModel.scopeWindowSec === 5; activeState: checked; onClicked: root.viewModel.setScopeWindowSec(5) }
                                PcButton { objectName: "spinRefWin10"; theme: root.theme; variant: "miniSeg"; text: "10s"; checkable: true; checked: root.viewModel.scopeWindowSec === 10; activeState: checked; onClicked: root.viewModel.setScopeWindowSec(10) }
                                PcButton { objectName: "spinRefWin30"; theme: root.theme; variant: "miniSeg"; text: "30s"; checkable: true; checked: root.viewModel.scopeWindowSec === 30; activeState: checked; onClicked: root.viewModel.setScopeWindowSec(30) }

                                PcButton { objectName: "spinScopeRefBtn"; theme: root.theme; variant: "miniSeg"; text: "参考线"; checkable: true; checked: root.viewModel.showRefTraces; activeState: checked; onClicked: root.viewModel.setShowRefTraces(!root.viewModel.showRefTraces) }
                                PcButton { objectName: "spinScopeFreezeBtn"; theme: root.theme; variant: "miniSeg"; text: root.viewModel.scopeFrozen ? "继续" : "定格"; checkable: true; checked: root.viewModel.scopeFrozen; activeState: checked; enabled: root.viewModel.canFreeze; onClicked: root.viewModel.setScopeFrozen(!root.viewModel.scopeFrozen) }
                                PcButton { objectName: "spinScopeClearBtn"; theme: root.theme; variant: "miniSeg"; text: "清空"; enabled: root.viewModel.canClearScope; onClicked: root.viewModel.clearScopeTrace() }
                            }
                        },

                        // 阻抗实时链路与力矩条
                        Rectangle {
                            objectName: "spinImpFeedbackBar"
                            visible: root.viewModel.showImpFeedbackBar
                            Layout.fillWidth: true
                            implicitHeight: impFbFlow.implicitHeight + 8
                            color: root.theme.subtleBackground

                            Flow {
                                id: impFbFlow
                                anchors.fill: parent
                                anchors.leftMargin: 12; anchors.rightMargin: 12
                                anchors.topMargin: 4; anchors.bottomMargin: 4
                                spacing: 6

                                Text { text: root.viewModel.impFbTransport; color: root.theme.panelText; font.family: "Consolas"; font.pixelSize: 11 }
                                PcBadge { theme: root.theme; text: root.viewModel.impFbAcceptText; tone: root.viewModel.impFbAcceptTone; fontSize: 11 }
                                PcBadge { theme: root.theme; text: root.viewModel.impFbQText; tone: root.viewModel.impFbQTone; fontSize: 11 }
                                PcBadge { theme: root.theme; text: root.viewModel.impFbWText; tone: root.viewModel.impFbWTone; fontSize: 11 }
                                PcBadge { theme: root.theme; text: root.viewModel.impFbIqText; tone: root.viewModel.impFbIqTone; fontSize: 11 }
                                Text { text: root.viewModel.impFbTorqueText; color: root.theme.panelText; font.family: "Consolas"; font.pixelSize: 11 }
                            }
                        },

                        // 曲线跟踪误差指标栏
                        Rectangle {
                            objectName: "spinRefMetricsBar"
                            visible: root.viewModel.showCurveMetricsBar
                            Layout.fillWidth: true
                            implicitHeight: refMetRow.implicitHeight + 6
                            color: root.theme.subtleBackground

                            RowLayout {
                                id: refMetRow
                                anchors.fill: parent
                                anchors.leftMargin: 10; anchors.rightMargin: 10
                                anchors.topMargin: 3; anchors.bottomMargin: 3
                                spacing: 8

                                Flow {
                                    Layout.fillWidth: true
                                    spacing: 6

                                    Text { text: root.viewModel.refTagText; color: root.theme.panelText; font.pixelSize: 11; font.weight: Font.DemiBold }
                                    PcBadge { theme: root.theme; text: "触及限幅"; tone: "warn"; visible: root.viewModel.refSatVisible; fontSize: 11 }
                                    Text { text: root.viewModel.refPeakText; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                                    Text { text: root.viewModel.refRmsText; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                                    Text { visible: root.viewModel.refIsSine; text: root.viewModel.refLagText; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                                    Text { visible: root.viewModel.refIsSine; text: root.viewModel.refAmpText; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                                }

                                PcButton {
                                    objectName: "spinScopeErrBtn"
                                    theme: root.theme
                                    variant: "miniSeg"
                                    text: "误差轨"
                                    checkable: true
                                    checked: root.viewModel.showErrorTrack
                                    activeState: checked
                                    onClicked: root.viewModel.setShowErrorTrack(!root.viewModel.showErrorTrack)
                                }
                            }
                        },

                        // GPU 示波画布 + 离线引导浮层
                        Item {
                            Layout.fillWidth: true
                            Layout.fillHeight: !root.narrow
                            Layout.minimumHeight: root.viewModel.scopePlot.compact ? 328 : Math.max(328, wavePlot.implicitHeight)
                            Layout.preferredHeight: root.viewModel.scopePlot.compact ? (root.narrow ? 340 : ((root.viewModel.showCurveMetricsBar || root.viewModel.showImpFeedbackBar) ? 372 : 412)) : Math.max(420, wavePlot.implicitHeight)

                            PcWavePlot {
                                id: wavePlot
                                objectName: "spinWavePlot"
                                anchors.fill: parent
                                theme: root.theme
                                controller: root.viewModel.scopePlot
                            }

                            Rectangle {
                                objectName: "spinScopeOfflineHint"
                                visible: root.viewModel.showOfflineHint
                                anchors.centerIn: parent
                                width: Math.min(parent.width - 32, offlineText.implicitWidth + 24)
                                height: offlineText.implicitHeight + 16
                                radius: 8
                                color: root.theme.surface
                                border.width: 1
                                border.color: root.theme.panelLine
                                opacity: 0.92

                                Text {
                                    id: offlineText
                                    anchors.centerIn: parent
                                    width: Math.min(360, root.width - 64)
                                    text: "未连接设备 · 请连接串口 / CAN 或切换到「模拟」显示波形与目标预览"
                                    color: root.theme.mutedText
                                    font.pixelSize: 13
                                    horizontalAlignment: Text.AlignHCenter
                                    wrapMode: Text.WordWrap
                                }
                            }
                        },

                        // 示波器底栏（进度文本、图例、限流标识）
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.leftMargin: 10
                            Layout.rightMargin: 10
                            Layout.topMargin: 4
                            Layout.bottomMargin: 6
                            spacing: 8

                            Text {
                                Layout.fillWidth: true
                                text: root.viewModel.progressText
                                color: root.theme.mutedText
                                font.pixelSize: 11
                                elide: Text.ElideRight
                            }

                            RowLayout {
                                objectName: "spinScopeLegend"
                                spacing: 6
                                SwatchLegendItem { labelText: "电流"; lineColor: root.viewModel.legendColor0 }
                                SwatchLegendItem { labelText: "转速"; lineColor: root.viewModel.legendColor1 }
                                SwatchLegendItem { labelText: "位置"; lineColor: root.viewModel.legendColor2 }
                                SwatchLegendItem { labelText: "参考"; lineColor: root.viewModel.legendColor3; dashed: true; tooltipText: "虚线表示设定参考或目标轨迹" }
                                SwatchLegendItem { visible: root.viewModel.showErrLegend; labelText: "误差"; lineColor: root.viewModel.legendColor4; errorStyle: true }
                            }

                            Text {
                                text: root.viewModel.limitMetaText
                                color: root.theme.mutedText
                                font.family: "Consolas"
                                font.pixelSize: 11
                            }
                        }
                    ]
                }

                // 底部设备简要遥测与详情按钮
                PcCard {
                    objectName: "spinMetaBar"
                    theme: root.theme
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
                                theme: root.theme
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
