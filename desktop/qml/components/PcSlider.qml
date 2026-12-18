import QtQuick
import QtQuick.Controls.Basic as T
import PhaseChord

T.Slider {
    id: root
    property ThemeManager theme: PcTheme
    // 明度条模式：槽底使用黑到 gradientPeak 的线性渐变
    property bool valueGradient: false
    property color gradientPeak: "#ffffff"

    implicitWidth: 160
    implicitHeight: 22
    focusPolicy: Qt.StrongFocus

    background: Item {
        x: root.leftPadding
        y: root.topPadding + (root.availableHeight - groove.height) / 2
        width: root.availableWidth
        height: 6

        Rectangle {
            id: groove
            anchors.fill: parent
            radius: 3
            border.width: 1
            border.color: root.enabled ? root.theme.controlLine : root.theme.disabledLine
            color: root.valueGradient ? "transparent" : root.theme.insetSurface
            gradient: root.valueGradient ? valueGrad : null

            Gradient {
                id: valueGrad
                orientation: Gradient.Horizontal
                GradientStop { position: 0.0; color: "#000000" }
                GradientStop { position: 1.0; color: root.gradientPeak }
            }

            Rectangle {
                visible: !root.valueGradient
                width: root.visualPosition * parent.width
                height: parent.height
                radius: 3
                color: root.enabled ? root.theme.primary : root.theme.disabledLine
            }
        }
    }

    handle: Rectangle {
        x: root.leftPadding + root.visualPosition * (root.availableWidth - width)
        y: root.topPadding + (root.availableHeight - height) / 2
        width: 14
        height: 14
        radius: 7
        color: root.enabled ? "#ffffff" : root.theme.disabledSurface
        border.width: (root.visualFocus || root.pressed) ? 2 : 1
        border.color: {
            if (!root.enabled) return root.theme.disabledLine
            if (root.visualFocus || root.pressed || root.hovered) return root.theme.focusColor
            return "#292622"
        }
    }
}
