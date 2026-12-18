import QtQuick
import PhaseChord

Rectangle {
    id: root
    property ThemeManager theme: PcTheme
    // 0.0 .. 1.0
    property real value: 0.0
    // level: "ok" | "warn" | "over" | "accent"
    property string level: "accent"

    readonly property real clamped: Math.max(0.0, Math.min(1.0, value))

    implicitWidth: 120
    implicitHeight: 6
    radius: height / 2
    color: theme.insetSurface
    border.width: height >= 6 ? 1 : 0
    border.color: theme.panelLine
    clip: true

    Rectangle {
        height: parent.height
        width: parent.width * root.clamped
        radius: parent.radius
        color: {
            if (root.level === "ok") return root.theme.statusSuccessInk
            if (root.level === "warn") return root.theme.statusWarningInk
            if (root.level === "over") return root.theme.statusDangerInk
            return root.theme.primary
        }

        Behavior on width {
            enabled: root.theme.animationsEnabled
            NumberAnimation { duration: 90; easing.type: Easing.OutCubic }
        }
    }
}
