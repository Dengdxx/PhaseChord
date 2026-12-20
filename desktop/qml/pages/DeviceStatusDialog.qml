pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Dialogs
import QtQuick.Layouts
import PhaseChord

PcDialog {
    id: root
    objectName: "deviceStatusDialog"
    required property WorkbenchApp app

    title: "设备状态详情"
    dialogWidth: 860

    Connections {
        target: root.app
        function onStateChanged(): void {
            if (root.app.statusDialogOpen && !root.opened) {
                root.open()
            } else if (!root.app.statusDialogOpen && root.opened) {
                root.close()
            }
        }
    }

    onClosed: root.app.statusDialogOpen = false

    bodyContent: [
        Flickable {
            id: bodyScroll
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(contentHeight, Math.max(240, (T.Overlay.overlay ? T.Overlay.overlay.height : 640) - 108))
            contentWidth: width
            contentHeight: dialogCol.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            T.ScrollBar.vertical: T.ScrollBar {}

            ColumnLayout {
                id: dialogCol
                width: bodyScroll.width
                spacing: 12

                // 顶部四项关键状态摘要卡片
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: summaryRow.implicitHeight + 22
                    radius: 9
                    color: root.theme.summaryBackground
                    border.width: 1
                    border.color: root.theme.panelLine

                    RowLayout {
                        id: summaryRow
                        anchors.fill: parent
                        anchors.leftMargin: 18
                        anchors.rightMargin: 18
                        anchors.topMargin: 11
                        anchors.bottomMargin: 11
                        spacing: 14

                        ColumnLayout {
                            objectName: "deviceSummaryCell"
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            spacing: 3
                            Text {
                                text: "动作已就绪"
                                color: root.theme.summaryMuted
                                font.pixelSize: 12
                            }
                            Text {
                                text: root.app.summaryReadyText
                                color: root.theme.summaryCount
                                font.pixelSize: 16
                                font.weight: Font.DemiBold
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                        }

                        Rectangle { implicitWidth: 1; implicitHeight: 34; color: root.theme.divider }

                        ColumnLayout {
                            objectName: "deviceSummaryCell"
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            spacing: 3
                            Text {
                                text: "轴状态"
                                color: root.theme.summaryMuted
                                font.pixelSize: 12
                            }
                            Text {
                                text: root.app.summaryAxisText
                                color: root.theme.summaryText
                                font.pixelSize: 16
                                font.weight: Font.DemiBold
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                        }

                        Rectangle { implicitWidth: 1; implicitHeight: 34; color: root.theme.divider }

                        ColumnLayout {
                            objectName: "deviceSummaryCell"
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            spacing: 3
                            Text {
                                text: "快环采样"
                                color: root.theme.summaryMuted
                                font.pixelSize: 12
                            }
                            Text {
                                text: root.app.summaryRateText
                                color: root.theme.summaryText
                                font.pixelSize: 16
                                font.weight: Font.DemiBold
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                        }

                        Rectangle { implicitWidth: 1; implicitHeight: 34; color: root.theme.divider }

                        ColumnLayout {
                            objectName: "deviceSummaryCell"
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            spacing: 3
                            Text {
                                text: "保护状态"
                                color: root.theme.summaryMuted
                                font.pixelSize: 12
                            }
                            Text {
                                text: root.app.summaryProtectionText
                                color: root.app.summaryProtectionColor
                                font.pixelSize: 16
                                font.weight: Font.DemiBold
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                        }
                    }
                }

                // 中部左：动作就绪表 / 右：动作详情、板卡字段及协议原始数据
                GridLayout {
                    id: inspectionGrid
                    Layout.fillWidth: true
                    readonly property bool narrow: width < 680
                    columns: narrow ? 1 : 2
                    columnSpacing: 14
                    rowSpacing: 14

                    PcCard {
                        theme: root.theme
                        title: "动作就绪"
                        Layout.fillWidth: true
                        Layout.preferredWidth: inspectionGrid.narrow ? -1 : 58
                        Layout.alignment: Qt.AlignTop

                        cardContent: [
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 0

                                Rectangle {
                                    Layout.fillWidth: true
                                    implicitHeight: 28
                                    color: root.theme.headerSurface
                                    radius: 4

                                    RowLayout {
                                        anchors.fill: parent
                                        anchors.leftMargin: 10
                                        anchors.rightMargin: 10
                                        spacing: 8

                                        Text {
                                            text: "动作"
                                            color: root.theme.mutedText
                                            font.pixelSize: 12
                                            font.weight: Font.DemiBold
                                            Layout.fillWidth: true
                                        }
                                        Text {
                                            objectName: "readinessStatusHeader"
                                            text: "状态"
                                            color: root.theme.mutedText
                                            font.pixelSize: 12
                                            font.weight: Font.DemiBold
                                            Layout.preferredWidth: 112
                                        }
                                    }
                                }

                                Repeater {
                                    model: root.app.readinessRows
                                    delegate: Rectangle {
                                        id: rowItem
                                        required property int index
                                        required property var modelData
                                        readonly property bool selected: root.app.selectedReadinessRow === index

                                        Layout.fillWidth: true
                                        implicitHeight: 38
                                        radius: 5
                                        color: selected
                                               ? root.theme.tableSelection
                                               : (rowMouse.containsMouse ? root.theme.controlHover : "transparent")

                                        Rectangle {
                                            anchors.left: parent.left
                                            anchors.right: parent.right
                                            anchors.bottom: parent.bottom
                                            height: 1
                                            color: root.theme.rowLine
                                            visible: !rowItem.selected
                                        }

                                        RowLayout {
                                            anchors.fill: parent
                                            anchors.leftMargin: 10
                                            anchors.rightMargin: 10
                                            spacing: 8

                                            Text {
                                                text: String(rowItem.modelData.name)
                                                color: rowItem.selected ? root.theme.tableSelectionText : root.theme.controlText
                                                font.pixelSize: 14
                                                elide: Text.ElideRight
                                                Layout.fillWidth: true
                                            }

                                            RowLayout {
                                                objectName: "readinessStatusCell"
                                                Layout.preferredWidth: 112
                                                Layout.fillWidth: false
                                                spacing: 7

                                                Rectangle {
                                                    implicitWidth: 14
                                                    implicitHeight: 14
                                                    radius: 7
                                                    color: rowItem.modelData.dotBg
                                                    Layout.alignment: Qt.AlignVCenter

                                                    Rectangle {
                                                        anchors.centerIn: parent
                                                        width: 6
                                                        height: 6
                                                        radius: 3
                                                        color: rowItem.modelData.dotInk
                                                    }
                                                }

                                                Text {
                                                    text: String(rowItem.modelData.status)
                                                    color: rowItem.selected ? root.theme.tableSelectionText : rowItem.modelData.ink
                                                    font.pixelSize: 13
                                                    elide: Text.ElideRight
                                                    Layout.fillWidth: true
                                                }
                                            }
                                        }

                                        MouseArea {
                                            id: rowMouse
                                            anchors.fill: parent
                                            hoverEnabled: true
                                            onClicked: root.app.selectedReadinessRow = rowItem.index
                                        }
                                    }
                                }
                            }
                        ]
                    }

                    PcCard {
                        theme: root.theme
                        Layout.fillWidth: true
                        Layout.preferredWidth: inspectionGrid.narrow ? -1 : 42
                        Layout.alignment: Qt.AlignTop

                        cardContent: [
                            Text {
                                text: "动作详情"
                                color: root.theme.headingText
                                font.pixelSize: 15
                                font.weight: Font.DemiBold
                            },

                            Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: detailBoxCol.implicitHeight + 18
                                radius: 7
                                color: root.theme.detailBackground
                                border.width: 1
                                border.color: root.theme.rowLine

                                ColumnLayout {
                                    id: detailBoxCol
                                    anchors.fill: parent
                                    anchors.leftMargin: 13
                                    anchors.rightMargin: 13
                                    anchors.topMargin: 9
                                    anchors.bottomMargin: 9
                                    spacing: 6

                                    Text {
                                        text: root.app.selectedActionTitle
                                        color: root.app.selectedActionTitleColor
                                        font.pixelSize: 14
                                        font.weight: Font.DemiBold
                                    }

                                    Text {
                                        text: root.app.selectedActionText
                                        color: root.theme.detailText
                                        font.pixelSize: 13
                                        wrapMode: Text.WordWrap
                                        Layout.fillWidth: true
                                        Layout.minimumHeight: 36
                                    }

                                    PcButton {
                                        objectName: "guideReasonNavigation"
                                        theme: root.theme
                                        text: "查看对应任务"
                                        enabled: root.app.canNavigateSelectedAction
                                        onClicked: root.app.navigateSelectedAction()
                                    }
                                }
                            },

                            Text {
                                text: "板卡与采样"
                                color: root.theme.headingText
                                font.pixelSize: 15
                                font.weight: Font.DemiBold
                                Layout.topMargin: 4
                            },

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 7

                                Repeater {
                                    model: root.app.boardFields
                                    delegate: RowLayout {
                                        id: fieldRow
                                        required property var modelData
                                        Layout.fillWidth: true
                                        spacing: 12

                                        Text {
                                            text: String(fieldRow.modelData.label)
                                            color: root.theme.mutedText
                                            font.pixelSize: 13
                                            Layout.preferredWidth: 112
                                            Layout.alignment: Qt.AlignTop
                                        }

                                        TextEdit {
                                            readOnly: true
                                            selectByMouse: true
                                            text: String(fieldRow.modelData.value)
                                            color: root.theme.fieldText
                                            font.pixelSize: 13
                                            wrapMode: TextEdit.Wrap
                                            Layout.fillWidth: true
                                            Layout.preferredWidth: 0
                                            selectionColor: root.theme.selectionBackground
                                            selectedTextColor: root.theme.selectionText
                                        }
                                    }
                                }
                            },

                            PcButton {
                                objectName: "disclosure"
                                theme: root.theme
                                variant: "ghost"
                                text: (root.app.rawReadbackOpen ? "▾ " : "▸ ") + "协议与原始数据"
                                Layout.topMargin: 4
                                onClicked: root.app.rawReadbackOpen = !root.app.rawReadbackOpen
                            },

                            Rectangle {
                                visible: root.app.rawReadbackOpen
                                Layout.fillWidth: true
                                implicitHeight: 132
                                radius: 6
                                color: root.theme.insetSurface
                                border.width: 1
                                border.color: root.theme.controlLine

                                Flickable {
                                    id: rawFlick
                                    anchors.fill: parent
                                    anchors.margins: 6
                                    contentWidth: width
                                    contentHeight: rawArea.implicitHeight
                                    clip: true
                                    T.ScrollBar.vertical: T.ScrollBar {}

                                    T.TextArea {
                                        id: rawArea
                                        objectName: "deviceRawReadback"
                                        width: rawFlick.width
                                        readOnly: true
                                        selectByMouse: true
                                        wrapMode: TextEdit.Wrap
                                        font.family: "Consolas"
                                        font.pixelSize: 12
                                        color: root.theme.protocolText
                                        selectionColor: root.theme.selectionBackground
                                        selectedTextColor: root.theme.selectionText
                                        text: root.app.rawReadbackText
                                        background: null
                                    }
                                }
                            }
                        ]
                    }
                }

                // 底部 RAM 读取、备份与板图跳转操作条
                Flow {
                    Layout.fillWidth: true
                    spacing: 8

                    PcButton {
                        objectName: "deviceReadRam"
                        theme: root.theme
                        text: root.app.readRamButtonText
                        tooltipText: root.app.readRamButtonTooltip
                        enabled: root.app.canReadRam
                        onClicked: root.app.requestReadRam()
                    }

                    PcButton {
                        objectName: "deviceBackup"
                        theme: root.theme
                        text: "导出 RAM 备份…"
                        enabled: root.app.canReadRam
                        onClicked: ramBackupDialog.open()
                    }

                    PcButton {
                        objectName: "deviceBoardMap"
                        theme: root.theme
                        text: "查看工程板图"
                        onClicked: root.app.openBoardMap()
                    }
                }

                Rectangle {
                    visible: root.app.ramDetailVisible
                    Layout.fillWidth: true
                    implicitHeight: 160
                    radius: 6
                    color: root.theme.insetSurface
                    border.width: 1
                    border.color: root.theme.controlLine

                    Flickable {
                        id: ramFlick
                        anchors.fill: parent
                        anchors.margins: 6
                        contentWidth: width
                        contentHeight: ramArea.implicitHeight
                        clip: true
                        T.ScrollBar.vertical: T.ScrollBar {}

                        T.TextArea {
                            id: ramArea
                            objectName: "deviceRamReadback"
                            width: ramFlick.width
                            readOnly: true
                            selectByMouse: true
                            wrapMode: TextEdit.Wrap
                            font.family: "Consolas"
                            font.pixelSize: 12
                            color: root.theme.protocolText
                            selectionColor: root.theme.selectionBackground
                            selectedTextColor: root.theme.selectionText
                            text: root.app.ramDetailText
                            background: null
                        }
                    }
                }
            }
        }
    ]

    FileDialog {
        id: ramBackupDialog
        title: "导出当前 RAM 快照"
        fileMode: FileDialog.SaveFile
        nameFilters: ["JSON (*.json)"]
        onAccepted: root.app.exportRamBackupUrl(selectedFile)
    }
}
