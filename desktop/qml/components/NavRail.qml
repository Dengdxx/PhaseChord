pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Shapes
import PhaseChord

// 左侧主导航。输出期间按钮仍可点，由工作台说明为什么换不了页。
Rectangle {
    id: root
    property ThemeManager theme: PcTheme
    required property WorkbenchApp app

    // 24×24 视图框的线稿，顺序与 WorkbenchApp::Tab 一致。
    readonly property list<string> marks: [
        "M6 6H18V18H6ZM9.5 2.5V6M14.5 2.5V6M9.5 18V21.5M14.5 18V21.5M2.5 9.5H6M2.5 14.5H6M18 9.5H21.5M18 14.5H21.5",
        "M3 7H11M16 7H21M3 17H6M11 17H21M11 7A2.5 2.5 0 1 1 16 7A2.5 2.5 0 1 1 11 7M6 17A2.5 2.5 0 1 1 11 17A2.5 2.5 0 1 1 6 17",
        "M21 12A9 9 0 1 1 18 5.3M21 3V9H15M9.8 12A2.2 2.2 0 1 1 14.2 12A2.2 2.2 0 1 1 9.8 12",
        "M9 18V5.5L19 3.5V16M4 18A2.5 2.5 0 1 1 9 18A2.5 2.5 0 1 1 4 18M14 16A2.5 2.5 0 1 1 19 16A2.5 2.5 0 1 1 14 16",
        "M2 12H7L10 4L14 20L17 12H22",
        "M3.5 3.5V20.5H20.5M7 15C9 6 11 6 13 11.5S17 15 20 7",
        "M6 3H14.5L19 7.5V21H6ZM9.5 12H15.5M9.5 16H15.5",
        "M3.5 12A8.5 8.5 0 1 1 20.5 12A8.5 8.5 0 1 1 3.5 12M12 3.5V20.5M12 8H19M12 12H20M12 16H19"
    ]

    implicitWidth: 72
    color: theme.subtleBackground

    Rectangle {
        anchors.right: parent.right
        width: 1
        height: parent.height
        color: root.theme.bannerLine
    }

    Column {
        objectName: "pageNav"
        anchors.fill: parent
        anchors.leftMargin: 4
        anchors.rightMargin: 5
        anchors.topMargin: 8
        spacing: 4

        Repeater {
            model: root.app.tabLabels

            delegate: T.AbstractButton {
                id: tabButton
                required property int index
                required property string modelData
                readonly property bool selected: root.app.currentTab === index
                readonly property bool held: root.app.navLocked && !selected
                readonly property color ink: selected ? root.theme.activeTabText : root.theme.controlText

                width: parent.width
                // 最小窗口高度下八项仍要全部可见。
                height: Math.min(54, (root.height - 44) / 8)
                focusPolicy: Qt.StrongFocus
                hoverEnabled: true
                text: modelData
                opacity: held ? 0.5 : 1
                Accessible.name: modelData
                Accessible.description: held ? "正在输出，暂时不能切换" : ""
                onClicked: root.app.selectTab(tabButton.index)

                background: Rectangle {
                    radius: 5
                    color: tabButton.selected ? root.theme.selectionBackground
                         : (tabButton.hovered && !tabButton.held ? root.theme.tabHover : "transparent")
                    border.width: tabButton.visualFocus ? 2 : 0
                    border.color: root.theme.focusColor
                }

                contentItem: Item {
                    Column {
                        anchors.centerIn: parent
                        spacing: 3

                        Shape {
                            width: 20
                            height: 20
                            anchors.horizontalCenter: parent.horizontalCenter
                            preferredRendererType: Shape.CurveRenderer
                            ShapePath {
                                scale: Qt.size(20 / 24, 20 / 24)
                                strokeWidth: 1.4
                                strokeColor: tabButton.ink
                                fillColor: "transparent"
                                capStyle: ShapePath.RoundCap
                                joinStyle: ShapePath.RoundJoin
                                PathSvg { path: root.marks[tabButton.index] }
                            }
                        }

                        Text {
                            anchors.horizontalCenter: parent.horizontalCenter
                            text: tabButton.modelData
                            color: tabButton.ink
                            font.pixelSize: 13
                            font.weight: tabButton.selected ? Font.Bold : Font.Normal
                        }
                    }
                }
            }
        }
    }
}
