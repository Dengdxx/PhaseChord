import QtQuick
import QtQuick.Layouts
import PhaseChord

Rectangle {
    id: root
    property ThemeManager theme: PcTheme
    property bool headerVisible: false
    property string title: ""
    property bool subtle: false
    property bool selected: false
    property real padding: 12
    // 为 0 内边距卡片保留至少 1px 边框内缩，避免子矩形覆盖外框线。
    readonly property real innerMargin: Math.max(root.border.width, root.padding)
    property int contentSpacing: 8
    property alias cardContent: bodySlot.data
    property alias headerActions: headerActionsSlot.data

    implicitWidth: mainColumn.implicitWidth + innerMargin * 2
    implicitHeight: mainColumn.implicitHeight + innerMargin * 2
    color: root.subtle
           ? root.theme.subtleBackground
           : (root.selected ? root.theme.selectionBackground : root.theme.surface)
    radius: 9
    border.width: 1
    border.color: root.selected ? root.theme.primary : root.theme.panelLine

    Behavior on color {
        enabled: root.theme.animationsEnabled
        ColorAnimation { duration: 120 }
    }
    Behavior on border.color {
        enabled: root.theme.animationsEnabled
        ColorAnimation { duration: 120 }
    }

    ColumnLayout {
        id: mainColumn
        anchors.fill: parent
        anchors.margins: root.innerMargin
        spacing: 8

        Rectangle {
            id: headerBar
            visible: root.headerVisible || root.title.length > 0
            Layout.fillWidth: true
            implicitHeight: Math.max(28, headerRow.implicitHeight + 6)
            color: root.theme.headerSurface
            radius: 6

            RowLayout {
                id: headerRow
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 8
                spacing: 8

                Text {
                    visible: root.title.length > 0
                    text: root.title
                    color: root.theme.headingText
                    font.pixelSize: 15
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }

                RowLayout {
                    id: headerActionsSlot
                    spacing: 6
                }
            }
        }

        ColumnLayout {
            id: bodySlot
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: root.contentSpacing
        }
    }
}
