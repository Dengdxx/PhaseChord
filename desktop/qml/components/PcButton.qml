import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

T.Button {
    id: root
    property ThemeManager theme: PcTheme
    // variant: "secondary" | "primary" | "danger" | "ghost" | "miniSeg" | "segment" | "preset"
    property string variant: "secondary"
    property bool activeState: false
    property string tooltipText: ""
    property int fontSize: (variant === "miniSeg" || variant === "preset") ? 12 : (variant === "segment" ? 15 : 14)

    readonly property bool isPrimary: variant === "primary"
    readonly property bool isDanger: variant === "danger"
    readonly property bool isGhost: variant === "ghost"
    readonly property bool isSelected: (checkable && checked) || activeState
    // 分段控件里没选中的项不画底和边框，选中项才能一眼认出来。
    readonly property bool isQuiet: variant === "preset" || variant === "segment" && !isSelected

    implicitWidth: Math.max(variant === "miniSeg" || variant === "preset" ? 36 : 60, labelRow.implicitWidth + leftPadding + rightPadding)
    implicitHeight: (variant === "miniSeg" || variant === "preset") ? 24 : (variant === "segment" ? 30 : 32)
    leftPadding: (variant === "miniSeg" || variant === "preset") ? 8 : 12
    rightPadding: leftPadding
    topPadding: (variant === "miniSeg" || variant === "preset") ? 2 : 5
    bottomPadding: topPadding
    focusPolicy: Qt.StrongFocus
    hoverEnabled: true

    T.ToolTip.visible: hovered && tooltipText.length > 0
    T.ToolTip.delay: 450
    T.ToolTip.text: tooltipText

    background: Rectangle {
        id: bgRect
        radius: 5
        border.width: root.visualFocus ? 2 : 1
        color: {
            if (!root.enabled) {
                if (root.isGhost || root.isQuiet) return "transparent"
                return root.theme.disabledSurface
            }
            if (root.isPrimary) {
                return root.down || root.hovered ? root.theme.primaryHover : root.theme.primary
            }
            if (root.isDanger) {
                return root.down || root.hovered ? root.theme.statusDangerBorder : root.theme.statusDangerBg
            }
            if (root.isSelected) {
                return (root.variant === "segment") ? root.theme.surface : root.theme.selectionBackground
            }
            if (root.isGhost || root.isQuiet) {
                if (root.down) return root.theme.controlPressed
                if (root.hovered) return root.theme.controlHover
                return "transparent"
            }
            if (root.down) return root.theme.controlPressed
            if (root.hovered) return root.theme.controlHover
            return root.theme.surface
        }
        border.color: {
            if (root.visualFocus) return root.theme.focusColor
            if (!root.enabled) {
                if (root.isGhost || root.isQuiet) return "transparent"
                return root.theme.disabledLine
            }
            if (root.isPrimary) return root.theme.primary
            if (root.isDanger) return root.theme.statusDangerBorder
            if (root.isSelected) {
                return (root.variant === "segment") ? root.theme.panelLine : root.theme.controlHoverLine
            }
            if (root.isGhost || root.isQuiet) {
                return root.hovered ? root.theme.controlHoverLine : "transparent"
            }
            return root.hovered ? root.theme.controlHoverLine : root.theme.controlLine
        }

        Behavior on color {
            ColorAnimation { duration: 100 }
        }
        Behavior on border.color {
            ColorAnimation { duration: 100 }
        }
    }

    contentItem: RowLayout {
        id: labelRow
        spacing: 5
        Text {
            id: labelText
            Layout.alignment: Qt.AlignCenter
            text: root.text
            font.pixelSize: root.fontSize
            font.weight: (root.isPrimary || root.isSelected || root.isDanger) ? Font.DemiBold : Font.Normal
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
            color: {
                if (!root.enabled) return root.theme.disabledText
                if (root.isPrimary) return root.theme.onPrimary
                if (root.isDanger) {
                    return (root.down || root.hovered) ? root.theme.onPrimary : root.theme.statusDangerInk
                }
                if (root.isSelected) {
                    return (root.variant === "segment") ? root.theme.headingText : root.theme.selectionText
                }
                if (root.isGhost) return root.theme.mutedText
                return root.theme.controlText
            }
        }
    }
}
