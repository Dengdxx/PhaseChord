pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

Item {
    id: root
    objectName: "guideDiagnose"
    property ThemeManager theme: PcTheme
    required property GuideLibraryViewModel viewModel

    readonly property bool narrow: width > 0 && width < 740

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 12

        // 顶部标题与症状搜索框
        RowLayout {
            Layout.fillWidth: true
            spacing: 16

            Text {
                objectName: "guideLibraryTitle"
                text: "故障排查"
                color: root.theme.titleText
                font.pixelSize: 20
                font.weight: Font.Bold
            }

            Item { Layout.fillWidth: true }

            PcTextField {
                id: searchField
                objectName: "guideSignalSearch"
                theme: root.theme
                Layout.preferredWidth: 280
                Layout.maximumWidth: 280
                clearable: true
                placeholderText: "搜索症状或测点"
                accessibleName: "搜索测项"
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
        }

        // 左/上：症状分组索引，右/下：排查步骤或搜索结果
        GridLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            columns: root.narrow ? 1 : 2
            columnSpacing: 20
            rowSpacing: 12

            // 症状分组列表（搜索时隐藏）
            ListView {
                id: groupsList
                objectName: "guideGroups"
                Accessible.name: "任务分组"
                visible: !root.viewModel.isSearching
                Layout.fillWidth: root.narrow
                Layout.preferredWidth: root.narrow ? root.width - 32 : Math.max(180, (root.width - 52) * 0.24)
                Layout.fillHeight: !root.narrow
                Layout.preferredHeight: root.narrow ? 136 : -1
                clip: true
                spacing: 4
                boundsBehavior: Flickable.StopAtBounds
                model: root.viewModel.symptoms
                T.ScrollBar.vertical: T.ScrollBar {}

                delegate: T.AbstractButton {
                    id: grpRow
                    required property var modelData
                    readonly property bool selected: grpRow.modelData.index === root.viewModel.selectedSymptomIndex
                    width: groupsList.width
                    implicitHeight: Math.max(46, grpContent.implicitHeight + 16)
                    hoverEnabled: true
                    padding: 0
                    Accessible.name: String(grpRow.modelData.title)
                    onClicked: root.viewModel.selectSymptom(grpRow.modelData.index)

                    background: Rectangle {
                        radius: 6
                        color: grpRow.selected
                               ? root.theme.selectionBackground
                               : (grpRow.hovered ? root.theme.controlHover : root.theme.surface)
                        border.width: 1
                        border.color: grpRow.selected ? root.theme.focusColor : root.theme.panelLine
                    }

                    contentItem: RowLayout {
                        id: grpContent
                        spacing: 8

                        Text {
                            Layout.fillWidth: true
                            Layout.leftMargin: 12
                            Layout.topMargin: 8
                            Layout.bottomMargin: 8
                            text: String(grpRow.modelData.title)
                            color: grpRow.selected ? root.theme.selectionText : root.theme.panelText
                            font.pixelSize: 13
                            font.weight: grpRow.selected ? Font.DemiBold : Font.Normal
                            wrapMode: Text.WordWrap
                        }

                        Text {
                            Layout.rightMargin: 12
                            text: "›"
                            color: grpRow.selected ? root.theme.selectionText : root.theme.mutedText
                            font.pixelSize: 15
                        }
                    }
                }
            }

            // 右侧排查步骤或搜索命中
            PcCard {
                theme: root.theme
                padding: 16
                contentSpacing: 8
                Layout.fillWidth: true
                Layout.fillHeight: true

                cardContent: [
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        Text {
                            Layout.fillWidth: true
                            text: root.viewModel.headingText
                            color: root.theme.headingText
                            font.pixelSize: 16
                            font.weight: Font.Bold
                            wrapMode: Text.WordWrap
                        }

                        Text {
                            text: root.viewModel.countText
                            color: root.theme.mutedText
                            font.pixelSize: 13
                        }
                    },

                    PcDivider { theme: root.theme; Layout.fillWidth: true },

                    // 症状排查步骤（可折叠风琴区）
                    ListView {
                        id: checksList
                        objectName: "guideDiagnoseChecks"
                        visible: !root.viewModel.isSearching
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        spacing: 4
                        boundsBehavior: Flickable.StopAtBounds
                        model: root.viewModel.checks
                        T.ScrollBar.vertical: T.ScrollBar {}

                        delegate: ColumnLayout {
                            id: stepCol
                            required property var modelData
                            width: checksList.width
                            spacing: 4

                            T.AbstractButton {
                                id: checkHeaderBtn
                                Layout.fillWidth: true
                                implicitHeight: Math.max(32, headRow.implicitHeight + 8)
                                hoverEnabled: true
                                padding: 0
                                onClicked: root.viewModel.toggleCheck(stepCol.modelData.index)

                                background: Rectangle {
                                    radius: 5
                                    color: checkHeaderBtn.hovered ? root.theme.controlHover : "transparent"
                                }

                                contentItem: RowLayout {
                                    id: headRow
                                    spacing: 8
                                    Text {
                                        Layout.leftMargin: 4
                                        text: Boolean(stepCol.modelData.expanded) ? "▾" : "▸"
                                        color: root.theme.mutedText
                                        font.pixelSize: 13
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        text: String(stepCol.modelData.title)
                                        color: root.theme.headingText
                                        font.pixelSize: 14
                                        font.weight: Font.DemiBold
                                        wrapMode: Text.WordWrap
                                    }
                                }
                            }

                            ColumnLayout {
                                visible: Boolean(stepCol.modelData.expanded)
                                Layout.fillWidth: true
                                Layout.leftMargin: 22
                                Layout.bottomMargin: 10
                                spacing: 8

                                Text {
                                    objectName: "guideDiagnoseInstructions"
                                    Layout.fillWidth: true
                                    text: String(stepCol.modelData.instructions)
                                    color: root.theme.panelText
                                    font.pixelSize: 13
                                    wrapMode: Text.WordWrap
                                }

                                Flow {
                                    Layout.fillWidth: true
                                    spacing: 8

                                    Repeater {
                                        model: stepCol.modelData.actions
                                        delegate: T.AbstractButton {
                                            id: actBtn
                                            required property var modelData
                                            objectName: "guideDiagnoseTask"
                                            padding: 6
                                            leftPadding: 10
                                            rightPadding: 10
                                            hoverEnabled: true
                                            onClicked: root.viewModel.activateAction(
                                                Boolean(actBtn.modelData.isStatus),
                                                String(actBtn.modelData.taskId),
                                                String(actBtn.modelData.measurementId)
                                            )

                                            background: Rectangle {
                                                radius: 5
                                                color: actBtn.hovered ? root.theme.controlHover : root.theme.subtleBackground
                                                border.width: 1
                                                border.color: actBtn.hovered ? root.theme.controlHoverLine : root.theme.controlLine
                                            }

                                            contentItem: Text {
                                                text: String(actBtn.modelData.label)
                                                color: root.theme.primary
                                                font.pixelSize: 13
                                                font.weight: Font.Medium
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    },

                    // 搜索命中列表
                    ListView {
                        id: tasksList
                        objectName: "guideTasks"
                        Accessible.name: "任务与测项"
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
                            readonly property bool isHdr: Boolean(hitRow.modelData.isTaskGroup)
                            width: tasksList.width
                            implicitHeight: Math.max(30, hitInner.implicitHeight + 8)
                            enabled: !isHdr
                            hoverEnabled: !isHdr
                            padding: 0
                            T.ToolTip.visible: hovered && String(hitRow.modelData.tooltip).length > 0
                            T.ToolTip.text: String(hitRow.modelData.tooltip)
                            onClicked: root.viewModel.activateSearchResult(hitRow.index)

                            background: Rectangle {
                                radius: 4
                                color: (!hitRow.isHdr && hitRow.hovered) ? root.theme.controlHover : "transparent"
                            }

                            contentItem: RowLayout {
                                id: hitInner
                                spacing: 8
                                Text {
                                    Layout.fillWidth: true
                                    Layout.leftMargin: Boolean(hitRow.modelData.indented) ? 20 : 6
                                    text: String(hitRow.modelData.title)
                                    color: hitRow.isHdr ? root.theme.headingText : root.theme.panelText
                                    font.pixelSize: 13
                                    font.weight: hitRow.isHdr ? Font.DemiBold : Font.Normal
                                    wrapMode: Text.WordWrap
                                }
                                Text {
                                    Layout.rightMargin: 8
                                    visible: String(hitRow.modelData.routeHint).length > 0
                                    text: String(hitRow.modelData.routeHint)
                                    color: root.theme.mutedText
                                    font.pixelSize: 12
                                }
                            }
                        }
                    }
                ]
            }
        }
    }
}
