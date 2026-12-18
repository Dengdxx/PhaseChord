import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

Rectangle {
    id: root
    property ThemeManager theme: PcTheme
    property alias text: input.text
    property alias placeholderText: input.placeholderText
    property alias readOnly: input.readOnly
    property alias fontFamily: input.font.family
    property alias fontSize: input.font.pixelSize
    property alias horizontalAlignment: input.horizontalAlignment
    property alias maximumLength: input.maximumLength
    property bool invalid: false
    property bool clearable: false
    property string accessibleName: ""

    signal textEdited(string text)
    signal editingFinished()
    signal accepted()

    implicitWidth: 160
    implicitHeight: 30
    radius: 5
    color: !enabled
           ? theme.disabledSurface
           : (invalid ? theme.statusDangerBg : theme.surface)
    border.width: (input.activeFocus || invalid) ? 2 : 1
    border.color: {
        if (invalid) return theme.statusDangerInk
        if (input.activeFocus) return theme.focusColor
        if (!enabled) return theme.disabledLine
        return hoverHandler.hovered ? theme.controlHoverLine : theme.controlLine
    }

    HoverHandler { id: hoverHandler }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 8
        anchors.rightMargin: 6
        spacing: 4

        T.TextField {
            id: input
            Layout.fillWidth: true
            Layout.fillHeight: true
            enabled: root.enabled
            font.pixelSize: 14
            color: !root.enabled
                   ? root.theme.disabledText
                   : (root.invalid ? root.theme.statusDangerInk : root.theme.controlText)
            placeholderTextColor: root.theme.mutedText
            selectionColor: root.theme.selectionBackground
            selectedTextColor: root.theme.selectionText
            selectByMouse: true
            verticalAlignment: TextInput.AlignVCenter
            background: null
            Accessible.name: root.accessibleName.length > 0 ? root.accessibleName : root.placeholderText

            onTextEdited: root.textEdited(text)
            onEditingFinished: root.editingFinished()
            onAccepted: root.accepted()
        }

        T.ToolButton {
            id: clearBtn
            visible: root.clearable && root.enabled && input.text.length > 0
            implicitWidth: 20
            implicitHeight: 20
            padding: 0
            text: "×"
            onClicked: {
                input.clear()
                root.textEdited("")
                root.editingFinished()
            }
            contentItem: Text {
                text: "×"
                color: root.theme.mutedText
                font.pixelSize: 14
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                radius: 4
                color: clearBtn.hovered ? root.theme.controlHover : "transparent"
            }
        }
    }
}
