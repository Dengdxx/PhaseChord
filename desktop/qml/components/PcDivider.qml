import QtQuick
import PhaseChord

Rectangle {
    id: root
    property ThemeManager theme: PcTheme
    property bool vertical: false

    implicitWidth: vertical ? 1 : 16
    implicitHeight: vertical ? 16 : 1
    color: theme.divider
}
