pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

PcDialog {
    id: root
    objectName: "spinBenchDialog"
    required property GuideSpinViewModel viewModel
    title: "台架参数"
    dialogWidth: 460

    onClosed: root.viewModel.benchDialogOpen = false

    bodyContent: [
        Text {
            objectName: "muted"
            Layout.fillWidth: true
            Layout.minimumHeight: 20
            Layout.maximumHeight: 20
            text: root.viewModel.dialogNoteText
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
            columns: 2
            columnSpacing: 12
            rowSpacing: 10

            Repeater {
                model: root.viewModel.benchSpecs

                delegate: ColumnLayout {
                    id: benchCell
                    objectName: "spinParamCell"
                    required property var modelData
                    readonly property string paramKey: String(modelData.key)
                    Layout.fillWidth: true
                    spacing: 4

                    Text {
                        objectName: "spinCellLabel"
                        Layout.fillWidth: true
                        text: String(benchCell.modelData.label)
                        color: root.theme.mutedText
                        font.pixelSize: 12
                        elide: Text.ElideRight
                    }

                    PcSpinField {
                        id: benchSpin
                        objectName: "spinParam-" + benchCell.paramKey
                        theme: root.theme
                        Layout.fillWidth: true
                        enabled: root.viewModel.canEditRam
                        from: Number(benchCell.modelData.minVal)
                        to: Number(benchCell.modelData.maxVal)
                        stepSize: Number(benchCell.modelData.step)
                        decimals: Number(benchCell.modelData.decimals)
                        naturalDecimals: true
                        showButtons: false
                        suffix: String(benchCell.modelData.unit)
                        accessibleName: String(benchCell.modelData.label)
                        value: root.viewModel.paramDraftValue(benchCell.paramKey)
                        onValueEdited: function(nextValue: double): void {
                            root.viewModel.setParamDraftValue(benchCell.paramKey, nextValue)
                        }

                        Connections {
                            target: root.viewModel
                            function onParamValuesChanged(): void {
                                benchSpin.value = root.viewModel.paramDraftValue(benchCell.paramKey)
                            }
                        }
                    }
                }
            }
        }
    ]

    footerContent: [
        PcBadge {
            objectName: "spinParamsSync"
            theme: root.theme
            text: root.viewModel.dialogSyncText
            tone: root.viewModel.dialogSyncAttention
                  ? "warn"
                  : (root.viewModel.dialogSyncText === "已写入 RAM" ? "ok" : "neutral")
            T.ToolTip.visible: syncHover.hovered && root.viewModel.dialogSyncTooltip.length > 0
            T.ToolTip.text: root.viewModel.dialogSyncTooltip
            T.ToolTip.delay: 350

            HoverHandler { id: syncHover }
        },
        Item { Layout.fillWidth: true },
        PcButton {
            objectName: "spinDialogApplyRam"
            theme: root.theme
            variant: "primary"
            text: "写入 RAM"
            enabled: root.viewModel.canApplyBench
            onClicked: root.viewModel.applyBenchParams()
        },
        PcButton {
            objectName: "spinBenchClose"
            theme: root.theme
            text: "关闭"
            onClicked: root.close()
        }
    ]
}
