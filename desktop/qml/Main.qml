pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import QtQuick.Shapes
import PhaseChord

Window {
    id: rootWindow
    objectName: "workbenchWindow"
    minimumWidth: 640
    minimumHeight: 480
    width: 1280
    height: 800
    title: "PhaseChord · 电机调试工作台"
    color: PcTheme.frameBorderColor

    required property WorkbenchApp app
    required property WinFramelessHelper chrome

    Component.onCompleted: {
        chrome.registerChrome(bannerBar, navRow, maxButton, winControlsRow)
    }

    onClosing: function(close): void {
        if (!rootWindow.app.canCloseWindow()) {
            close.accepted = false
        }
    }

    Connections {
        target: rootWindow.app
        function onCloseWindowRequested(): void {
            rootWindow.close()
        }
    }

    Rectangle {
        id: rootFrame
        anchors.fill: parent
        anchors.margins: rootWindow.chrome.frameInset
        color: PcTheme.background

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // 顶部主导航与集成窗口控制栏
            Rectangle {
                id: bannerBar
                objectName: "banner"
                Layout.fillWidth: true
                implicitHeight: 34
                color: PcTheme.bannerBackground

                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: 1
                    color: PcTheme.bannerLine
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 16
                    anchors.rightMargin: rootWindow.chrome.usesIntegratedChrome ? 8 : 16
                    spacing: 10

                    Rectangle {
                        objectName: "workbenchBrandMark"
                        implicitWidth: 20
                        implicitHeight: 20
                        radius: 5
                        color: "#ba5332"
                        Layout.alignment: Qt.AlignVCenter

                        // 按 20 px 对齐像素的版本；基准图形见 packaging/org.phasechord.Workbench.svg。
                        Shape {
                            anchors.fill: parent
                            preferredRendererType: Shape.CurveRenderer
                            ShapePath {
                                strokeWidth: -1
                                fillColor: "#faf9f5"
                                PathSvg {
                                    path: "M6.95 5L17.18 5A8.8 8.8 0 0 1 18.11 8L8.68 8Z"
                                          + "M14.11 9L9 17.86A8.8 8.8 0 0 1 5.93 17.16L10.65 9Z"
                                          + "M7.06 13.2L1.95 4.34A8.8 8.8 0 0 1 4.08 2.04L8.8 10.2Z"
                                }
                            }
                        }
                    }

                    Text {
                        objectName: "brand"
                        text: "PhaseChord"
                        color: PcTheme.brandText
                        font.pixelSize: 14
                        font.weight: Font.DemiBold
                        Layout.alignment: Qt.AlignVCenter
                    }

                    Item { implicitWidth: 4; implicitHeight: 1 }

                    Row {
                        id: navRow
                        objectName: "pageNav"
                        spacing: 2
                        Layout.fillHeight: true
                        enabled: rootWindow.app.navEnabled

                        Repeater {
                            model: rootWindow.app.tabLabels
                            delegate: T.AbstractButton {
                                id: tabBtn
                                required property int index
                                required property string modelData
                                readonly property bool selected: rootWindow.app.currentTab === index

                                height: navRow.height
                                leftPadding: 12
                                rightPadding: 12
                                hoverEnabled: true
                                focusPolicy: Qt.StrongFocus
                                text: modelData
                                onClicked: rootWindow.app.selectTab(tabBtn.index)

                                background: Rectangle {
                                    color: tabBtn.selected
                                           ? "transparent"
                                           : (tabBtn.hovered ? PcTheme.tabHover : "transparent")

                                    Rectangle {
                                        visible: tabBtn.selected
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.bottom: parent.bottom
                                        height: 2
                                        color: PcTheme.accent
                                    }
                                }

                                contentItem: Text {
                                    text: tabBtn.modelData
                                    color: !rootWindow.app.navEnabled
                                           ? PcTheme.disabledText
                                           : (tabBtn.selected ? PcTheme.activeTabText : PcTheme.bannerMuted)
                                    font.pixelSize: 14
                                    font.weight: tabBtn.selected ? Font.DemiBold : Font.Normal
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                            }
                        }
                    }

                    Item { Layout.fillWidth: true }

                    Row {
                        id: bannerConn
                        objectName: "bannerConnection"
                        visible: rootWindow.width >= 760
                        spacing: 6
                        Layout.alignment: Qt.AlignVCenter

                        Rectangle {
                            width: 7
                            height: 7
                            radius: 3.5
                            anchors.verticalCenter: parent.verticalCenter
                            color: rootWindow.app.bannerConnectionDotColor
                        }

                        Text {
                            objectName: "connection"
                            text: rootWindow.app.bannerConnectionText
                            color: PcTheme.bannerMuted
                            font.pixelSize: 12
                            anchors.verticalCenter: parent.verticalCenter
                        }
                    }

                    Row {
                        id: winControlsRow
                        visible: rootWindow.chrome.usesIntegratedChrome
                        spacing: 2
                        Layout.alignment: Qt.AlignVCenter

                        readonly property color hoverBg: Qt.rgba(PcTheme.text.r, PcTheme.text.g, PcTheme.text.b, 0.10)
                        readonly property color pressBg: Qt.rgba(PcTheme.text.r, PcTheme.text.g, PcTheme.text.b, 0.20)

                        T.AbstractButton {
                            id: minButton
                            objectName: "windowMinimize"
                            width: 38
                            height: 26
                            hoverEnabled: true
                            focusPolicy: Qt.StrongFocus
                            Accessible.name: "最小化"
                            T.ToolTip.visible: hovered
                            T.ToolTip.delay: 450
                            T.ToolTip.text: "最小化"
                            onClicked: rootWindow.chrome.minimizeWindow()

                            background: Rectangle {
                                radius: 5
                                color: minButton.down
                                       ? winControlsRow.pressBg
                                       : (minButton.hovered ? winControlsRow.hoverBg : "transparent")
                                border.width: minButton.visualFocus ? 1.5 : 0
                                border.color: PcTheme.focusColor
                            }
                            contentItem: Item {
                                Shape {
                                    anchors.centerIn: parent
                                    width: 12
                                    height: 12
                                    ShapePath {
                                        strokeWidth: 1.25
                                        strokeColor: PcTheme.text
                                        fillColor: "transparent"
                                        capStyle: ShapePath.RoundCap
                                        startX: 1; startY: 6
                                        PathLine { x: 11; y: 6 }
                                    }
                                }
                            }
                        }

                        T.AbstractButton {
                            id: maxButton
                            objectName: "windowMaximize"
                            width: 38
                            height: 26
                            hoverEnabled: true
                            focusPolicy: Qt.StrongFocus
                            Accessible.name: rootWindow.chrome.maximized ? "还原" : "最大化"
                            T.ToolTip.visible: hovered || rootWindow.chrome.maximizeHovered
                            T.ToolTip.delay: 450
                            T.ToolTip.text: rootWindow.chrome.maximized ? "还原" : "最大化"
                            onClicked: rootWindow.chrome.toggleMaximize()

                            readonly property bool isPressed: down || rootWindow.chrome.maximizePressed
                            readonly property bool isHovered: hovered || rootWindow.chrome.maximizeHovered || isPressed

                            background: Rectangle {
                                radius: 5
                                color: maxButton.isPressed
                                       ? winControlsRow.pressBg
                                       : (maxButton.isHovered ? winControlsRow.hoverBg : "transparent")
                                border.width: maxButton.visualFocus ? 1.5 : 0
                                border.color: PcTheme.focusColor
                            }
                            contentItem: Item {
                                Shape {
                                    anchors.centerIn: parent
                                    width: 12
                                    height: 12
                                    visible: !rootWindow.chrome.maximized
                                    ShapePath {
                                        strokeWidth: 1.25
                                        strokeColor: PcTheme.text
                                        fillColor: "transparent"
                                        joinStyle: ShapePath.MiterJoin
                                        startX: 1; startY: 1
                                        PathLine { x: 11; y: 1 }
                                        PathLine { x: 11; y: 11 }
                                        PathLine { x: 1; y: 11 }
                                        PathLine { x: 1; y: 1 }
                                    }
                                }
                                Shape {
                                    anchors.centerIn: parent
                                    width: 12
                                    height: 12
                                    visible: rootWindow.chrome.maximized
                                    ShapePath {
                                        strokeWidth: 1.25
                                        strokeColor: PcTheme.text
                                        fillColor: "transparent"
                                        joinStyle: ShapePath.MiterJoin
                                        startX: 4; startY: 4
                                        PathLine { x: 4; y: 1 }
                                        PathLine { x: 11; y: 1 }
                                        PathLine { x: 11; y: 8 }
                                        PathLine { x: 8; y: 8 }
                                    }
                                    ShapePath {
                                        strokeWidth: 1.25
                                        strokeColor: PcTheme.text
                                        fillColor: "transparent"
                                        joinStyle: ShapePath.MiterJoin
                                        startX: 1; startY: 4
                                        PathLine { x: 8; y: 4 }
                                        PathLine { x: 8; y: 11 }
                                        PathLine { x: 1; y: 11 }
                                        PathLine { x: 1; y: 4 }
                                    }
                                }
                            }
                        }

                        T.AbstractButton {
                            id: closeButton
                            objectName: "windowClose"
                            width: 38
                            height: 26
                            hoverEnabled: true
                            focusPolicy: Qt.StrongFocus
                            Accessible.name: "关闭"
                            T.ToolTip.visible: hovered
                            T.ToolTip.delay: 450
                            T.ToolTip.text: "关闭"
                            onClicked: rootWindow.chrome.closeWindow()

                            background: Rectangle {
                                radius: 5
                                color: closeButton.down
                                       ? "#942520"
                                       : (closeButton.hovered ? "#b32d28" : "transparent")
                                border.width: closeButton.visualFocus ? 1.5 : 0
                                border.color: closeButton.hovered ? "#ffffff" : PcTheme.focusColor
                            }
                            contentItem: Item {
                                Shape {
                                    anchors.centerIn: parent
                                    width: 12
                                    height: 12
                                    ShapePath {
                                        strokeWidth: 1.25
                                        strokeColor: closeButton.hovered || closeButton.down ? "#ffffff" : PcTheme.text
                                        fillColor: "transparent"
                                        capStyle: ShapePath.RoundCap
                                        startX: 1.5; startY: 1.5
                                        PathLine { x: 10.5; y: 10.5 }
                                    }
                                    ShapePath {
                                        strokeWidth: 1.25
                                        strokeColor: closeButton.hovered || closeButton.down ? "#ffffff" : PcTheme.text
                                        fillColor: "transparent"
                                        capStyle: ShapePath.RoundCap
                                        startX: 1.5; startY: 10.5
                                        PathLine { x: 10.5; y: 1.5 }
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // 设备连接工具条（仅在设备调试与电机音频页显示）
            DeviceStrip {
                Layout.fillWidth: true
                visible: rootWindow.app.deviceStripVisible
                app: rootWindow.app
            }

            // 主页面工作区（按需延迟实例化音频、波形、电机档案和外观页）
            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                HardwareGuidePage {
                    anchors.fill: parent
                    visible: rootWindow.app.currentTab === 0
                    viewModel: rootWindow.app.guide
                }

                Loader {
                    anchors.fill: parent
                    active: rootWindow.app.tone !== null
                    visible: rootWindow.app.currentTab === 1
                    sourceComponent: Component {
                        TonePage {
                            viewModel: rootWindow.app.tone
                        }
                    }
                }

                Loader {
                    anchors.fill: parent
                    active: rootWindow.app.wave !== null
                    visible: rootWindow.app.currentTab === 2
                    sourceComponent: Component {
                        WavePage {
                            viewModel: rootWindow.app.wave
                        }
                    }
                }

                Loader {
                    anchors.fill: parent
                    active: rootWindow.app.motorProfiles !== null
                    visible: rootWindow.app.currentTab === 3
                    sourceComponent: Component {
                        MotorProfilePage {
                            viewModel: rootWindow.app.motorProfiles
                        }
                    }
                }

                Loader {
                    anchors.fill: parent
                    active: rootWindow.app.appearanceEditor !== null
                    visible: rootWindow.app.currentTab === 4
                    sourceComponent: Component {
                        AppearancePage {
                            model: rootWindow.app.appearanceEditor
                        }
                    }
                }
            }

            // 底部工作台全局状态/异常反馈条
            Text {
                objectName: "deviceFeedback"
                visible: rootWindow.app.feedbackVisible && rootWindow.app.currentTab === 0
                Layout.fillWidth: true
                Layout.leftMargin: 24
                Layout.rightMargin: 24
                Layout.topMargin: 3
                Layout.bottomMargin: 6
                text: rootWindow.app.feedbackText
                color: PcTheme.mutedText
                font.pixelSize: 13
                wrapMode: Text.WordWrap
            }
        }
    }

    DeviceStatusDialog {
        app: rootWindow.app
    }
}
