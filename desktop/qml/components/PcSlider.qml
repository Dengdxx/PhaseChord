import QtQuick
import QtQuick.Controls.Basic as T
import PhaseChord

T.Slider {
    id: root
    property ThemeManager theme: PcTheme
    // 调色滑块的槽底：从左到右等距的七个颜色，留空则按普通滑块画。
    property list<color> trackColors
    readonly property bool colored: trackColors.length === 7

    implicitWidth: 160
    implicitHeight: 22
    focusPolicy: Qt.StrongFocus

    background: Item {
        x: root.leftPadding
        y: root.topPadding + (root.availableHeight - groove.height) / 2
        width: root.availableWidth
        height: root.colored ? 8 : 6

        Rectangle {
            id: groove
            anchors.fill: parent
            radius: height / 2
            border.width: 1
            border.color: root.enabled ? root.theme.controlLine : root.theme.disabledLine
            color: root.colored ? "transparent" : root.theme.insetSurface
            gradient: root.colored ? trackGradient : null

            Gradient {
                id: trackGradient
                orientation: Gradient.Horizontal
                GradientStop { position: 0; color: root.trackColors[0] ?? "black" }
                GradientStop { position: 1 / 6; color: root.trackColors[1] ?? "black" }
                GradientStop { position: 2 / 6; color: root.trackColors[2] ?? "black" }
                GradientStop { position: 3 / 6; color: root.trackColors[3] ?? "black" }
                GradientStop { position: 4 / 6; color: root.trackColors[4] ?? "black" }
                GradientStop { position: 5 / 6; color: root.trackColors[5] ?? "black" }
                GradientStop { position: 1; color: root.trackColors[6] ?? "black" }
            }

            Rectangle {
                visible: !root.colored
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
