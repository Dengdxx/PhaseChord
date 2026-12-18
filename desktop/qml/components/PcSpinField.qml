import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import QtQuick.Shapes
import PhaseChord

Rectangle {
    id: root
    property ThemeManager theme: PcTheme
    property real value: 0.0
    property real from: -1e9
    property real to: 1e9
    property real stepSize: 0.1
    property int decimals: 4
    property bool naturalDecimals: true
    property bool showButtons: true
    property string suffix: ""
    property bool underlineOnly: false
    property bool invalid: false
    property string accessibleName: ""

    signal valueEdited(real nextValue)
    signal editingFinished()

    implicitWidth: 112
    implicitHeight: underlineOnly ? 26 : 30
    radius: underlineOnly ? 0 : 5
    color: {
        if (underlineOnly) return "transparent"
        if (!enabled) return theme.disabledSurface
        if (invalid) return theme.statusDangerBg
        return theme.surface
    }
    border.width: underlineOnly ? 0 : ((input.activeFocus || invalid) ? 2 : 1)
    border.color: {
        if (invalid) return theme.statusDangerInk
        if (input.activeFocus) return theme.focusColor
        if (!enabled) return theme.disabledLine
        return hoverHandler.hovered ? theme.controlHoverLine : theme.controlLine
    }

    function formatNumber(v: real): string {
        if (!Number.isFinite(v)) return ""
        var text = v.toFixed(decimals)
        if (naturalDecimals && decimals > 0) {
            text = text.replace(/\.?0+$/, "")
            if (text === "-0") text = "0"
        }
        return text
    }

    function clampAndRound(v: real): real {
        var clamped = Math.max(from, Math.min(to, v))
        var factor = Math.pow(10, decimals)
        return Math.round(clamped * factor) / factor
    }

    function commitText(): void {
        var cleaned = input.text.trim()
        var parsed = Number(cleaned)
        if (cleaned.length > 0 && Number.isFinite(parsed)) {
            const next = clampAndRound(parsed)
            if (next !== value) {
                value = next
                valueEdited(next)
            }
        }
        input.text = formatNumber(value)
        editingFinished()
    }

    function stepBy(deltaSteps: int): void {
        if (!enabled) return
        var next = clampAndRound(value + deltaSteps * stepSize)
        if (next !== value) {
            value = next
            input.text = formatNumber(value)
            valueEdited(next)
        }
        editingFinished()
    }

    onValueChanged: {
        if (!input.activeFocus) {
            input.text = formatNumber(value)
        }
    }
    onDecimalsChanged: {
        if (!input.activeFocus) {
            input.text = formatNumber(value)
        }
    }
    Component.onCompleted: {
        input.text = formatNumber(value)
    }

    HoverHandler { id: hoverHandler }

    // 底部基线（仅在 underlineOnly 模式下显示）
    Rectangle {
        visible: root.underlineOnly
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: (input.activeFocus || root.invalid) ? 2 : 1
        color: root.invalid ? root.theme.statusDangerInk
                            : (input.activeFocus ? root.theme.focusColor : root.theme.controlLine)
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: root.underlineOnly ? 2 : 7
        anchors.rightMargin: root.showButtons ? 1 : (root.underlineOnly ? 2 : 6)
        spacing: 2

        T.TextField {
            id: input
            Layout.fillWidth: true
            Layout.fillHeight: true
            enabled: root.enabled
            font.family: "Consolas"
            font.pixelSize: 15
            horizontalAlignment: root.underlineOnly ? TextInput.AlignRight : TextInput.AlignLeft
            verticalAlignment: TextInput.AlignVCenter
            color: !root.enabled
                   ? root.theme.disabledText
                   : (root.invalid ? root.theme.statusDangerInk : root.theme.controlText)
            selectionColor: root.theme.selectionBackground
            selectedTextColor: root.theme.selectionText
            selectByMouse: true
            background: null
            Accessible.name: root.accessibleName

            Keys.onUpPressed: root.stepBy(1)
            Keys.onDownPressed: root.stepBy(-1)
            onAccepted: root.commitText()
            onActiveFocusChanged: {
                if (!activeFocus) {
                    root.commitText()
                }
            }
        }

        Text {
            visible: root.suffix.length > 0
            text: root.suffix
            color: root.theme.mutedText
            font.pixelSize: 12
        }

        Column {
            visible: root.showButtons
            Layout.fillHeight: true
            Layout.topMargin: 1
            Layout.bottomMargin: 1
            Layout.preferredWidth: 18

            T.AbstractButton {
                id: upBtn
                width: 18
                height: Math.floor((root.height - 2) / 2)
                enabled: root.enabled && root.value < root.to
                onClicked: root.stepBy(1)
                background: Rectangle {
                    color: upBtn.down ? root.theme.controlPressed : (upBtn.hovered ? root.theme.controlHover : root.theme.headerSurface)
                    topRightRadius: root.underlineOnly ? 0 : 4
                    Rectangle {
                        anchors.left: parent.left
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        width: 1
                        color: root.theme.controlLine
                    }
                    Rectangle {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: 1
                        color: root.theme.controlLine
                    }
                }
                contentItem: Item {
                    Shape {
                        anchors.centerIn: parent
                        width: 8
                        height: 5
                        ShapePath {
                            strokeWidth: 1.5
                            strokeColor: upBtn.enabled ? root.theme.controlText : root.theme.disabledText
                            fillColor: "transparent"
                            capStyle: ShapePath.RoundCap
                            joinStyle: ShapePath.RoundJoin
                            startX: 1; startY: 4
                            PathLine { x: 4; y: 1 }
                            PathLine { x: 7; y: 4 }
                        }
                    }
                }
            }

            T.AbstractButton {
                id: downBtn
                width: 18
                height: Math.ceil((root.height - 2) / 2)
                enabled: root.enabled && root.value > root.from
                onClicked: root.stepBy(-1)
                background: Rectangle {
                    color: downBtn.down ? root.theme.controlPressed : (downBtn.hovered ? root.theme.controlHover : root.theme.headerSurface)
                    bottomRightRadius: root.underlineOnly ? 0 : 4
                    Rectangle {
                        anchors.left: parent.left
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        width: 1
                        color: root.theme.controlLine
                    }
                }
                contentItem: Item {
                    Shape {
                        anchors.centerIn: parent
                        width: 8
                        height: 5
                        ShapePath {
                            strokeWidth: 1.5
                            strokeColor: downBtn.enabled ? root.theme.controlText : root.theme.disabledText
                            fillColor: "transparent"
                            capStyle: ShapePath.RoundCap
                            joinStyle: ShapePath.RoundJoin
                            startX: 1; startY: 1
                            PathLine { x: 4; y: 4 }
                            PathLine { x: 7; y: 1 }
                        }
                    }
                }
            }
        }
    }
}
