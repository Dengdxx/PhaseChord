pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import PhaseChord

ColumnLayout {
    id: root
    property ThemeManager theme: PcTheme
    required property GuideSpinViewModel viewModel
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
                variant: "preset"
                text: String(modelData.label)
                enabled: Boolean(modelData.enabled)
                onClicked: root.viewModel.setOlVoltage(Number(modelData.value), false)
            }
        }

        PcSpinField {
            id: olVoltageSpin
            objectName: "spinOlVoltageSpin"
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
            variant: "miniSeg"; text: "rev/s"
            checkable: true; checked: root.viewModel.olUnit === GuideSpinViewModel.RpsUnit; activeState: checked
            onClicked: root.viewModel.setOlUnit(GuideSpinViewModel.RpsUnit)
        }
        PcButton {
            variant: "miniSeg"; text: "RPM"
            checkable: true; checked: root.viewModel.olUnit === GuideSpinViewModel.RpmUnit; activeState: checked
            onClicked: root.viewModel.setOlUnit(GuideSpinViewModel.RpmUnit)
        }
        PcButton {
            variant: "miniSeg"; text: "eHz"
            checkable: true; checked: root.viewModel.olUnit === GuideSpinViewModel.ElecHzUnit; activeState: checked
            onClicked: root.viewModel.setOlUnit(GuideSpinViewModel.ElecHzUnit)
        }

        Item { Layout.fillWidth: true }

        PcButton {
            objectName: "spinOlDirBtn"
            text: root.viewModel.olDirText
            enabled: !root.viewModel.targetLocked
            onClicked: root.viewModel.toggleOlDir()
        }

        PcSpinField {
            id: olSpeedSpin
            objectName: "spinOlSpeedSpin"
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
        Layout.fillWidth: true
        enabled: !root.viewModel.targetLocked
        from: root.viewModel.olSpeedMin
        to: root.viewModel.olSpeedMax
        stepSize: root.viewModel.olUnit === GuideSpinViewModel.RpsUnit ? 0.1 : 1.0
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
