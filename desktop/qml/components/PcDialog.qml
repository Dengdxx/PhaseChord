import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

T.Popup {
    id: root
    property ThemeManager theme: PcTheme
    property string title: ""
    property alias bodyContent: bodySlot.data
    property alias footerContent: footerSlot.data
    property real dialogWidth: 520

    modal: true
    focus: true
    anchors.centerIn: T.Overlay.overlay
    width: Math.min(dialogWidth, parent ? parent.width - 32 : dialogWidth)
    padding: 0
    closePolicy: T.Popup.CloseOnEscape

    T.Overlay.modal: Rectangle {
        color: "#55000000"
    }

    background: Rectangle {
        radius: 10
        color: root.theme.background
        border.width: 1
        border.color: root.theme.panelLine
    }

    contentItem: ColumnLayout {
        spacing: 0

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 42
            color: root.theme.headerSurface
            topLeftRadius: 10
            topRightRadius: 10

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 14
                anchors.rightMargin: 10
                spacing: 8

                Text {
                    text: root.title
                    color: root.theme.headingText
                    font.pixelSize: 16
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }

                PcButton {
                    theme: root.theme
                    variant: "ghost"
                    text: "关闭"
                    onClicked: root.close()
                }
            }

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: root.theme.rowLine
            }
        }

        ColumnLayout {
            id: bodySlot
            Layout.fillWidth: true
            Layout.margins: 14
            spacing: 10
        }

        Rectangle {
            visible: footerSlot.children.length > 0
            Layout.fillWidth: true
            implicitHeight: footerSlot.implicitHeight + 16
            color: root.theme.surface
            bottomLeftRadius: 10
            bottomRightRadius: 10

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                height: 1
                color: root.theme.rowLine
            }

            RowLayout {
                id: footerSlot
                anchors.fill: parent
                anchors.leftMargin: 14
                anchors.rightMargin: 14
                spacing: 8
            }
        }
    }
}
