import QtQuick
import QtQuick.Controls.Basic as T
import PhaseChord

// 带下划线的文字按钮，用于去往别处的次要入口。
T.AbstractButton {
    id: root
    property ThemeManager theme: PcTheme
    property int fontSize: 14

    implicitWidth: label.implicitWidth
    implicitHeight: Math.max(24, label.implicitHeight)
    focusPolicy: Qt.StrongFocus
    hoverEnabled: true

    background: Rectangle {
        color: "transparent"
        radius: 4
        border.width: root.visualFocus ? 2 : 0
        border.color: root.theme.focusColor
    }

    contentItem: Text {
        id: label
        text: root.text
        font.pixelSize: root.fontSize
        font.underline: true
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
        color: !root.enabled ? root.theme.disabledText
             : (root.hovered ? root.theme.primaryHover : root.theme.accentPanelText)
    }
}
