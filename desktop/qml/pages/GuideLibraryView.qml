pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

// 排查页左侧：先按看到的现象找，再逐步检查。搜索只影响现象列表，不打断正在看的步骤。
Item {
    id: root
    objectName: "guideDiagnose"
    property ThemeManager theme: PcTheme
    required property HardwareGuideViewModel guide
    readonly property GuideLibraryViewModel viewModel: guide.library

    readonly property bool narrow: width > 0 && width < 620

    GridLayout {
        anchors.fill: parent
        columns: root.narrow ? 1 : 2
        columnSpacing: 12
        rowSpacing: 12

        // ── 现象与搜索 ────────────────────────────────────────────────────
        PcCard {
            Layout.fillWidth: root.narrow
            Layout.preferredWidth: root.narrow ? -1 : 246
            Layout.fillHeight: !root.narrow
            Layout.preferredHeight: root.narrow ? 220 : -1
            padding: 14

            cardContent: ColumnLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 10

                Text {
                    objectName: "guideLibraryTitle"
                    text: "看到什么现象"
                    color: root.theme.titleText
                    font.pixelSize: 15
                    font.weight: Font.DemiBold
                }

                PcTextField {
                    id: searchField
                    objectName: "guideSignalSearch"
                    Layout.fillWidth: true
                    clearable: true
                    placeholderText: "搜症状、元件或测点"
                    accessibleName: "搜索症状、元件或测点"
                    text: root.viewModel.searchText
                    onTextEdited: function(t: string): void { root.viewModel.searchText = t }
                    Connections {
                        target: root.viewModel
                        function onStateChanged(): void {
                            if (searchField.text !== root.viewModel.searchText)
                                searchField.text = root.viewModel.searchText
                        }
                    }
                }

                Text {
                    objectName: "guideSearchSummary"
                    visible: text.length > 0
                    text: root.viewModel.searchSummary
                    color: root.theme.mutedText
                    font.pixelSize: 13
                }

                ListView {
                    id: groupsList
                    objectName: "guideGroups"
                    Accessible.name: "现象"
                    visible: !root.viewModel.isSearching
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    spacing: 2
                    boundsBehavior: Flickable.StopAtBounds
                    model: root.viewModel.symptoms
                    T.ScrollBar.vertical: T.ScrollBar {}

                    delegate: T.AbstractButton {
                        id: grpRow
                        required property var modelData
                        readonly property bool selected: modelData.index === root.viewModel.selectedSymptomIndex
                        width: groupsList.width
                        implicitHeight: Math.max(38, grpText.implicitHeight + 16)
                        focusPolicy: Qt.StrongFocus
                        hoverEnabled: true
                        padding: 8
                        Accessible.name: String(modelData.title)
                        onClicked: root.viewModel.selectSymptom(modelData.index)

                        background: Rectangle {
                            radius: 5
                            color: grpRow.selected ? root.theme.selectionBackground
                                 : (grpRow.hovered ? root.theme.controlHover : "transparent")
                            border.width: grpRow.visualFocus ? 2 : 0
                            border.color: root.theme.focusColor
                        }

                        contentItem: Text {
                            id: grpText
                            text: String(grpRow.modelData.title)
                            color: grpRow.selected ? root.theme.selectionText : root.theme.panelText
                            font.pixelSize: 14
                            font.weight: grpRow.selected ? Font.DemiBold : Font.Normal
                            lineHeight: 1.2
                            wrapMode: Text.WordWrap
                            verticalAlignment: Text.AlignVCenter
                        }
                    }
                }

                ListView {
                    id: tasksList
                    objectName: "guideTasks"
                    Accessible.name: "搜索结果"
                    visible: root.viewModel.isSearching
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    spacing: 2
                    boundsBehavior: Flickable.StopAtBounds
                    model: root.viewModel.searchResults
                    T.ScrollBar.vertical: T.ScrollBar {}

                    delegate: T.AbstractButton {
                        id: hitRow
                        required property int index
                        required property var modelData
                        readonly property bool heading: Boolean(modelData.isTaskGroup)
                        width: tasksList.width
                        implicitHeight: hitColumn.implicitHeight + 12
                        enabled: !heading
                        focusPolicy: heading ? Qt.NoFocus : Qt.StrongFocus
                        hoverEnabled: !heading
                        padding: 6
                        leftPadding: 8
                        T.ToolTip.visible: hovered && String(modelData.tooltip).length > 0
                        T.ToolTip.delay: 450
                        T.ToolTip.text: String(modelData.tooltip)
                        onClicked: root.viewModel.activateSearchResult(index)

                        background: Rectangle {
                            radius: 5
                            color: hitRow.hovered ? root.theme.controlHover : "transparent"
                            border.width: hitRow.visualFocus ? 2 : 0
                            border.color: root.theme.focusColor
                        }

                        contentItem: Column {
                            id: hitColumn
                            spacing: 1
                            Text {
                                width: parent.width
                                text: String(hitRow.modelData.title)
                                color: hitRow.heading ? root.theme.mutedText : root.theme.panelText
                                font.pixelSize: hitRow.heading ? 13 : 14
                                wrapMode: Text.WordWrap
                            }
                            Text {
                                width: parent.width
                                visible: text.length > 0
                                text: String(hitRow.modelData.routeHint)
                                color: root.theme.mutedText
                                font.pixelSize: 13
                            }
                        }
                    }
                }
            }
        }

        // ── 排查步骤 ──────────────────────────────────────────────────────
        PcCard {
            Layout.fillWidth: true
            Layout.fillHeight: true
            padding: 22

            cardContent: ColumnLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 12

                Text {
                    objectName: "guideSymptomTitle"
                    Layout.fillWidth: true
                    text: root.viewModel.headingText
                    color: root.theme.titleText
                    font.pixelSize: 20
                    font.weight: Font.DemiBold
                    wrapMode: Text.WordWrap
                }

                ListView {
                    id: checksList
                    objectName: "guideDiagnoseChecks"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    model: root.viewModel.checks
                    T.ScrollBar.vertical: T.ScrollBar {}

                    delegate: Item {
                        id: stepRow
                        required property var modelData
                        width: checksList.width
                        implicitHeight: stepLayout.implicitHeight + 32

                        Rectangle {
                            width: parent.width
                            height: 1
                            color: root.theme.panelLine
                        }

                        RowLayout {
                            id: stepLayout
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.rightMargin: 12
                            anchors.top: parent.top
                            anchors.topMargin: 16
                            spacing: 18

                            Text {
                                Layout.alignment: Qt.AlignTop
                                text: String(stepRow.modelData.index + 1)
                                color: root.theme.accentPanelText
                                font.family: "Consolas"
                                font.pixelSize: 16
                                font.weight: Font.Bold
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 6

                                Text {
                                    Layout.fillWidth: true
                                    text: String(stepRow.modelData.title)
                                    color: root.theme.headingText
                                    font.pixelSize: 15
                                    font.weight: Font.DemiBold
                                    wrapMode: Text.WordWrap
                                }
                                Text {
                                    objectName: "guideDiagnoseInstructions"
                                    Layout.fillWidth: true
                                    text: String(stepRow.modelData.instructions)
                                    color: root.theme.panelText
                                    font.pixelSize: 14
                                    lineHeight: 1.3
                                    wrapMode: Text.WordWrap
                                }
                                Flow {
                                    visible: stepRow.modelData.actions.length > 0
                                    Layout.fillWidth: true
                                    Layout.topMargin: 4
                                    spacing: 8

                                    Repeater {
                                        model: stepRow.modelData.actions
                                        delegate: PcButton {
                                            required property var modelData
                                            objectName: "guideDiagnoseTask"
                                            text: String(modelData.label)
                                            activeState: root.guide.detailVisible
                                                         && String(modelData.taskId) === root.guide.taskId
                                                         && (String(modelData.measurementId).length === 0
                                                             || String(modelData.measurementId) === root.guide.measurementId)
                                            onClicked: root.viewModel.activateAction(
                                                Boolean(modelData.isStatus),
                                                String(modelData.taskId),
                                                String(modelData.measurementId))
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
