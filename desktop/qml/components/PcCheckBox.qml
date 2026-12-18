import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import QtQuick.Shapes
import PhaseChord

T.CheckBox {
    id: root
    property ThemeManager theme: PcTheme
    property bool wrapLabel: false
    property int fontSize: 14

    implicitWidth: row.implicitWidth + leftPadding + rightPadding
    implicitHeight: Math.max(24, row.implicitHeight + topPadding + bottomPadding)
    leftPadding: 0
    rightPadding: 4
    topPadding: 2
    bottomPadding: 2
    focusPolicy: Qt.StrongFocus

    indicator: Item {}

    contentItem: RowLayout {
        id: row
        spacing: 7

        Rectangle {
            Layout.alignment: Qt.AlignVCenter
            implicitWidth: 16
            implicitHeight: 16
            radius: 3
            color: {
                if (!root.enabled) return root.theme.disabledSurface
                if (root.checked) return root.theme.primary
                if (root.hovered) return root.theme.controlHover
                return root.theme.surface
            }
            border.width: root.visualFocus ? 2 : 1
            border.color: {
                if (root.visualFocus) return root.theme.focusColor
                if (!root.enabled) return root.theme.disabledLine
                if (root.checked) return root.theme.primary
                return root.hovered ? root.theme.controlHoverLine : root.theme.controlLine
            }

            Shape {
                anchors.fill: parent
                visible: root.checked
                ShapePath {
                    strokeWidth: 1.8
                    strokeColor: root.enabled ? root.theme.onPrimary : root.theme.disabledText
                    fillColor: "transparent"
                    capStyle: ShapePath.RoundCap
                    joinStyle: ShapePath.RoundJoin
                    startX: 3.5; startY: 8.2
                    PathLine { x: 6.5; y: 11.4 }
                    PathLine { x: 12.5; y: 4.8 }
                }
            }
        }

        Text {
            Layout.alignment: Qt.AlignVCenter
            Layout.fillWidth: root.wrapLabel
            text: root.text
            font.pixelSize: root.fontSize
            wrapMode: root.wrapLabel ? Text.WordWrap : Text.NoWrap
            color: root.enabled ? root.theme.controlText : root.theme.disabledText
        }
    }
}
