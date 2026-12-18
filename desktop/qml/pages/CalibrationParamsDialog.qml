pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

PcDialog {
    id: root
    objectName: "calibrationParamsDialog"
    required property GuideCalibrationViewModel viewModel
    title: "标定参数"
    dialogWidth: 560

    onClosed: root.viewModel.paramsDialogOpen = false

    bodyContent: [
        Text {
            id: paramsNote
            objectName: "muted"
            Layout.fillWidth: true
            Layout.minimumHeight: 20
            Layout.maximumHeight: 20
            text: root.viewModel.paramsNoteText
            color: root.theme.mutedText
            font.pixelSize: 13
            maximumLineCount: 1
            clip: true
            elide: Text.ElideRight
            verticalAlignment: Text.AlignVCenter
            Accessible.description: text
            T.ToolTip.visible: noteHover.hovered && text.length > 0
            T.ToolTip.text: text
            T.ToolTip.delay: 350

            HoverHandler { id: noteHover }
        },

        GridLayout {
            Layout.fillWidth: true
            columns: 3
            columnSpacing: 12
            rowSpacing: 10

            Repeater {
                model: root.viewModel.paramSpecs

                delegate: ColumnLayout {
                    id: paramCell
                    objectName: "spinParamCell"
                    required property var modelData
                    readonly property string paramKey: String(modelData.key)
                    Layout.fillWidth: true
                    spacing: 4

                    Text {
                        objectName: "spinCellLabel"
                        Layout.fillWidth: true
                        text: String(paramCell.modelData.label)
                        color: root.theme.mutedText
                        font.pixelSize: 12
                        elide: Text.ElideRight
                    }

                    PcSpinField {
                        id: paramSpin
                        objectName: "calibrationParam-" + paramCell.paramKey
                        theme: root.theme
                        Layout.fillWidth: true
                        enabled: root.viewModel.paramsEditable
                        from: Number(paramCell.modelData.minVal)
                        to: Number(paramCell.modelData.maxVal)
                        stepSize: Number(paramCell.modelData.step)
                        decimals: Number(paramCell.modelData.decimals)
                        naturalDecimals: true
                        showButtons: false
                        suffix: String(paramCell.modelData.unit)
                        accessibleName: String(paramCell.modelData.label)
                        value: root.viewModel.paramDraftValue(paramCell.paramKey)
                        onValueEdited: function(nextValue: double): void {
                            root.viewModel.setParamDraftValue(paramCell.paramKey, nextValue)
                        }

                        Connections {
                            target: root.viewModel
                            function onParamValuesChanged(): void {
                                paramSpin.value = root.viewModel.paramDraftValue(paramCell.paramKey)
                            }
                        }
                    }
                }
            }
        }
    ]

    footerContent: [
        PcBadge {
            id: syncBadge
            objectName: "spinParamsSync"
            theme: root.theme
            text: root.viewModel.paramsSyncText
            tone: root.viewModel.paramsSyncAttention
                  ? "warn"
                  : (root.viewModel.paramsSyncText === "已写入 RAM" ? "ok" : "neutral")
            T.ToolTip.visible: syncHover.hovered && root.viewModel.paramsSyncTooltip.length > 0
            T.ToolTip.text: root.viewModel.paramsSyncTooltip
            T.ToolTip.delay: 350

            HoverHandler { id: syncHover }
        },
        Item { Layout.fillWidth: true },
        PcButton {
            objectName: "calibrationParamsReset"
            theme: root.theme
            text: "恢复默认"
            enabled: root.viewModel.paramsEditable
            onClicked: root.viewModel.resetParametersToDefault()
        },
        PcButton {
            objectName: "calibrationParamsApply"
            theme: root.theme
            variant: "primary"
            text: "写入 RAM"
            enabled: root.viewModel.paramsApplyEnabled
            onClicked: root.viewModel.applyParametersToRam()
        },
        PcButton {
            objectName: "calibrationParamsClose"
            theme: root.theme
            text: "关闭"
            onClicked: root.close()
        }
    ]
}
