pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Shapes
import PhaseChord

T.ComboBox {
    id: root
    property ThemeManager theme: PcTheme
    property bool invalid: false
    property int fontSize: 14

    implicitWidth: Math.max(100, contentItem.implicitWidth + 36)
    implicitHeight: 30
    font.pixelSize: fontSize
    focusPolicy: Qt.StrongFocus
    hoverEnabled: true

    indicator: Item {
        x: root.width - width - 8
        y: (root.height - height) / 2
        width: 12
        height: 10

        Shape {
            anchors.fill: parent
            ShapePath {
                strokeWidth: 1.6
                strokeColor: root.enabled ? root.theme.controlText : root.theme.disabledText
                fillColor: "transparent"
                capStyle: ShapePath.RoundCap
                joinStyle: ShapePath.RoundJoin
                startX: 1.5; startY: 3.0
                PathLine { x: 6.0; y: 7.5 }
                PathLine { x: 10.5; y: 3.0 }
            }
        }
    }

    contentItem: T.TextField {
        leftPadding: 9
        rightPadding: 26
        text: root.editable ? root.editText : root.displayText
        enabled: root.enabled && root.editable
        readOnly: !root.editable
        autoScroll: root.editable
        font: root.font
        color: !root.enabled
               ? root.theme.disabledText
               : (root.invalid ? root.theme.statusDangerInk : root.theme.controlText)
        selectionColor: root.theme.selectionBackground
        selectedTextColor: root.theme.selectionText
        verticalAlignment: Text.AlignVCenter
        background: null
        onTextEdited: {
            if (root.editable) {
                root.editText = text
            }
        }
    }

    background: Rectangle {
        radius: 5
        color: !root.enabled
               ? root.theme.disabledSurface
               : (root.invalid ? root.theme.statusDangerBg : (root.hovered ? root.theme.controlHover : root.theme.surface))
        border.width: (root.visualFocus || root.invalid) ? 2 : 1
        border.color: {
            if (root.invalid) return root.theme.statusDangerInk
            if (root.visualFocus || root.activeFocus) return root.theme.focusColor
            if (!root.enabled) return root.theme.disabledLine
            return root.hovered ? root.theme.controlHoverLine : root.theme.controlLine
        }
    }

    delegate: T.ItemDelegate {
        id: del
        required property int index
        required property var modelData
        width: root.popup.width
        height: 28
        highlighted: root.highlightedIndex === index

        contentItem: Text {
            text: root.textRole.length > 0 ? String(del.modelData[root.textRole]) : String(del.modelData)
            color: (del.highlighted || root.currentIndex === del.index)
                   ? root.theme.selectionText
                   : root.theme.controlText
            font: root.font
            elide: Text.ElideRight
            verticalAlignment: Text.AlignVCenter
        }

        background: Rectangle {
            color: (del.highlighted || root.currentIndex === del.index)
                   ? root.theme.selectionBackground
                   : "transparent"
        }
    }

    popup: T.Popup {
        y: root.height + 2
        width: Math.max(root.width, implicitWidth)
        implicitHeight: Math.min(280, contentItem.implicitHeight + 4)
        padding: 2

        contentItem: ListView {
            clip: true
            implicitHeight: contentHeight
            model: root.popup.visible ? root.delegateModel : null
            currentIndex: root.highlightedIndex
            T.ScrollIndicator.vertical: T.ScrollIndicator {}
        }

        background: Rectangle {
            radius: 6
            color: root.theme.surface
            border.width: 1
            border.color: root.theme.panelLine
        }
    }
}
