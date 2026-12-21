pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import PhaseChord

ColumnLayout {
    id: root
    property ThemeManager theme: PcTheme
    required property GuideSpinViewModel viewModel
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
