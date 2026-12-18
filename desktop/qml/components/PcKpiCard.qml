import QtQuick
import QtQuick.Layouts
import PhaseChord

ColumnLayout {
    id: root
    property ThemeManager theme: PcTheme
    property string label: ""
    property string valueText: "--"
    property string subText: ""
    property bool showProgress: false
    property real progress: 0.0
    property color valueColor: theme.fieldText

    spacing: 2

    Text {
        text: root.label
        color: root.theme.mutedText
        font.pixelSize: 12
        elide: Text.ElideRight
        Layout.fillWidth: true
    }

    Text {
        text: root.valueText
        color: root.valueColor
        font.family: "Consolas"
        font.pixelSize: 18
        font.weight: Font.DemiBold
        elide: Text.ElideRight
        Layout.fillWidth: true
    }

    Text {
        visible: root.subText.length > 0
        text: root.subText
        color: root.theme.mutedText
        font.pixelSize: 12
        elide: Text.ElideRight
        Layout.fillWidth: true
    }

    PcProgressBar {
        visible: root.showProgress
        theme: root.theme
        value: root.progress
        implicitHeight: 3
        Layout.fillWidth: true
        Layout.topMargin: 2
    }
}
