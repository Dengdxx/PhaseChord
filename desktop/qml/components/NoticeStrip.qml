pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import PhaseChord

// 顶栏下的提示条，一次只说一件事：发生了什么、现在该做什么。
Rectangle {
    id: root
    objectName: "noticeStrip"
    property ThemeManager theme: PcTheme
    required property WorkbenchApp app
    readonly property bool danger: app.noticeTone === "danger"

    visible: app.noticeTone.length > 0
    implicitHeight: Math.max(46, row.implicitHeight + 14)
    color: danger ? theme.statusDangerBg : theme.statusWarningBg

    Rectangle {
        anchors.bottom: parent.bottom
        width: parent.width
        height: 1
        color: root.danger ? root.theme.statusDangerBorder : root.theme.statusWarningBorder
    }

    GridLayout {
        id: row
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: 16
        anchors.rightMargin: 16
        anchors.verticalCenter: parent.verticalCenter
        columns: root.width < 860 ? 1 : 2
        columnSpacing: 14
        rowSpacing: 6

        RowLayout {
            Layout.fillWidth: true
            spacing: 14

            Text {
                objectName: "noticeTitle"
                visible: text.length > 0
                text: root.app.noticeTitle
                color: root.theme.statusDangerInk
                font.pixelSize: 14
                font.weight: Font.Bold
                Layout.alignment: Qt.AlignTop
            }

            Text {
                objectName: "deviceFeedback"
                Layout.fillWidth: true
                text: root.app.noticeText
                color: root.danger ? root.theme.statusDangerInk : root.theme.statusWarningInk
                font.pixelSize: 14
                lineHeight: 1.2
                wrapMode: Text.WordWrap
                Accessible.role: Accessible.AlertMessage
                Accessible.name: text
            }
        }

        Row {
            spacing: 8
            Layout.alignment: Qt.AlignRight

            Repeater {
                model: root.app.noticeActions

                delegate: PcButton {
                    required property var modelData
                    objectName: "notice_" + modelData.id
                    implicitHeight: 30
                    text: modelData.label
                    enabled: modelData.enabled
                    onClicked: root.app.runShellAction(modelData.id)
                }
            }
        }
    }
}
