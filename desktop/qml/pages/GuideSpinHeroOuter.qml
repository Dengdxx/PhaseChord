pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import PhaseChord

ColumnLayout {
    id: root
    property ThemeManager theme: PcTheme
    required property GuideSpinViewModel viewModel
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
            variant: "miniSeg"; text: "恒定"
            checkable: true; checked: root.viewModel.excitation === GuideSpinViewModel.ConstantExcitation; activeState: checked
            enabled: !root.viewModel.controlsLocked
            tooltipText: "单次阶跃或定速给定"
            onClicked: root.viewModel.setExcitation(GuideSpinViewModel.ConstantExcitation)
        }
        PcButton {
            objectName: "spinOuterExciteStep"
            variant: "miniSeg"; text: "往复"
            checkable: true; checked: root.viewModel.excitation === GuideSpinViewModel.StepExcitation; activeState: checked
            enabled: !root.viewModel.controlsLocked
            tooltipText: "按固定节拍正反切换给定"
            onClicked: root.viewModel.setExcitation(GuideSpinViewModel.StepExcitation)
        }
        PcButton {
            objectName: "spinOuterExciteSine"
            variant: "miniSeg"; text: "正弦"
            checkable: true; checked: root.viewModel.excitation === GuideSpinViewModel.SineExcitation; activeState: checked
            enabled: !root.viewModel.controlsLocked
            tooltipText: "板载 1 kHz 正弦曲线跟踪（含 0.4 s 软起振）"
            onClicked: root.viewModel.setExcitation(GuideSpinViewModel.SineExcitation)
        }
        PcButton {
            objectName: "spinOuterExciteTri"
            variant: "miniSeg"; text: "三角"
            checkable: true; checked: root.viewModel.excitation === GuideSpinViewModel.TriangleExcitation; activeState: checked
            enabled: !root.viewModel.controlsLocked
            tooltipText: "板载 1 kHz 等速拐角平滑三角波跟踪"
            onClicked: root.viewModel.setExcitation(GuideSpinViewModel.TriangleExcitation)
        }
        PcButton {
            objectName: "spinOuterExciteChirp"
            variant: "miniSeg"; text: "扫频"
            checkable: true; checked: root.viewModel.excitation === GuideSpinViewModel.ChirpExcitation; activeState: checked
            enabled: !root.viewModel.controlsLocked
            tooltipText: "板载 1 kHz 线性扫频，观察外环闭环带宽"
            onClicked: root.viewModel.setExcitation(GuideSpinViewModel.ChirpExcitation)
        }
        PcButton {
            objectName: "spinOuterStepPeriodBtn"
            variant: "preset"
            visible: root.viewModel.outerStepPeriodVisible
            enabled: !root.viewModel.controlsLocked
            text: root.viewModel.stepPeriodText
            onClicked: root.viewModel.cycleStepPeriod()
        }
        PcButton {
            objectName: "spinRefFfBtn"
            variant: "miniSeg"; text: "v/a 前馈"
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
            variant: "miniSeg"; text: "位移"
            checkable: true; checked: root.viewModel.outerCmd === GuideSpinViewModel.PositionCmd; activeState: checked
            enabled: root.viewModel.canSwitchOuterCmd
            onClicked: root.viewModel.setOuterCmd(GuideSpinViewModel.PositionCmd)
        }
        PcButton {
            objectName: "spinOuterVelBtn"
            variant: "miniSeg"; text: "定速"
            checkable: true; checked: root.viewModel.outerCmd === GuideSpinViewModel.VelocityCmd; activeState: checked
            enabled: root.viewModel.canSwitchOuterCmd
            onClicked: root.viewModel.setOuterCmd(GuideSpinViewModel.VelocityCmd)
        }

        PcButton {
            visible: !root.viewModel.isCurveMode && root.viewModel.outerCmd === GuideSpinViewModel.VelocityCmd
            variant: "miniSeg"; text: "rev/s"
            checkable: true; checked: root.viewModel.velUnit === GuideSpinViewModel.RpsUnit; activeState: checked
            onClicked: root.viewModel.setVelUnit(GuideSpinViewModel.RpsUnit)
        }
        PcButton {
            visible: !root.viewModel.isCurveMode && root.viewModel.outerCmd === GuideSpinViewModel.VelocityCmd
            variant: "miniSeg"; text: "RPM"
            checkable: true; checked: root.viewModel.velUnit === GuideSpinViewModel.RpmUnit; activeState: checked
            onClicked: root.viewModel.setVelUnit(GuideSpinViewModel.RpmUnit)
        }

        Repeater {
            model: root.viewModel.refPresetList
            delegate: PcButton {
                required property var modelData
                objectName: String(modelData.objectName)
                variant: "preset"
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
            visible: !root.viewModel.isCurveMode && root.viewModel.outerCmd === GuideSpinViewModel.PositionCmd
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
            visible: root.viewModel.sendMoveVisible
            enabled: root.viewModel.sendMoveEnabled
            text: "发送"
            onClicked: root.viewModel.sendRelativeMove()
        }

        PcButton {
            objectName: "spinVelDirBtn"
            visible: !root.viewModel.isCurveMode && root.viewModel.outerCmd === GuideSpinViewModel.VelocityCmd
            enabled: !root.viewModel.targetLocked
            text: root.viewModel.velDirText
            onClicked: root.viewModel.toggleVelDir()
        }

        PcSpinField {
            id: velSpeedSpin
            objectName: "spinVelSpeedSpin"
            visible: !root.viewModel.isCurveMode && root.viewModel.outerCmd === GuideSpinViewModel.VelocityCmd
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
        currentIndex: root.viewModel.isCurveMode ? 2 : (root.viewModel.outerCmd === GuideSpinViewModel.PositionCmd ? 0 : 1)
        Layout.preferredHeight: currentIndex === 0 ? outerPosSliderPage.implicitHeight : (currentIndex === 1 ? outerVelSliderPage.implicitHeight : outerRefCurvePage.implicitHeight)
        Layout.maximumHeight: Layout.preferredHeight

        // 3c-0: 位移滑条
        ColumnLayout {
            id: outerPosSliderPage
            spacing: 4
            PcSlider {
                id: posMoveSlider
                objectName: "spinPosMoveSlider"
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
                Layout.fillWidth: true
                enabled: !root.viewModel.targetLocked
                from: root.viewModel.velSpeedMin; to: root.viewModel.velSpeedMax
                stepSize: root.viewModel.velUnit === GuideSpinViewModel.RpsUnit ? 0.1 : 1.0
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
                                    function onTargetUiChanged(): void {
                                        if (!refSlotSpin.activeFocus)
                                            refSlotSpin.value = root.viewModel.refSlotValue(refCell.index)
                                    }
                                }
                            }

                            PcSlider {
                                id: refSlotSlider
                                objectName: "spinRefSlider-" + refCell.index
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
                        text: root.viewModel.refWirePillText
                        tone: root.viewModel.refWirePillTone
                    }
                }
            }
        }
    }
}
