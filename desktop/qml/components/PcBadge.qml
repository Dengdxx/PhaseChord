import QtQuick
import QtQuick.Layouts
import PhaseChord

Rectangle {
    id: root
    property ThemeManager theme: PcTheme
    property string text: ""
    // tone: "neutral" | "ok" | "warn" | "danger" | "accent"
    property string tone: "neutral"
    property int fontSize: 12

    implicitWidth: row.implicitWidth + 16
    implicitHeight: Math.max(22, row.implicitHeight + 6)
    radius: 5
    border.width: 1
    color: {
        if (tone === "ok") return theme.statusSuccessBg
        if (tone === "warn") return theme.statusWarningBg
        if (tone === "danger") return theme.statusDangerBg
        if (tone === "accent") return theme.selectionBackground
        return theme.subtleBackground
    }
    border.color: {
        if (tone === "warn") return theme.statusWarningBorder
        if (tone === "danger") return theme.statusDangerBorder
        if (tone === "accent") return theme.controlHoverLine
        return theme.panelLine
    }

    RowLayout {
        id: row
        anchors.centerIn: parent
        spacing: 5

        Rectangle {
            visible: root.tone !== "neutral"
            implicitWidth: 6
            implicitHeight: 6
            radius: 3
            color: label.color
        }

        Text {
            id: label
            text: root.text
            font.pixelSize: root.fontSize
            font.weight: root.tone === "neutral" ? Font.Normal : Font.DemiBold
            color: {
                if (root.tone === "ok") return root.theme.statusSuccessInk
                if (root.tone === "warn") return root.theme.statusWarningInk
                if (root.tone === "danger") return root.theme.statusDangerInk
                if (root.tone === "accent") return root.theme.selectionText
                return root.theme.mutedText
            }
        }
    }
}
