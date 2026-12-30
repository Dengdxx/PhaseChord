pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import QtQuick.Shapes
import PhaseChord

// 顶栏：连接、输出、母线、保护四个读数，Flash 状态，以及随时可按的急停。
// 变窄时先收起次要读数；输出状态和急停在任何宽度下都保留。
Rectangle {
    id: root
    objectName: "banner"
    property ThemeManager theme: PcTheme
    required property WorkbenchApp app
    required property WinFramelessHelper chrome

    // 无边框窗口据此区分可拖动区域与控件。
    readonly property Item connectionArea: linkArea
    readonly property Item controlArea: controls
    readonly property Item maximizeButton: maxButton

    function toneColor(tone: string, fallback: color): color {
        switch (tone) {
        case "ok": return root.theme.statusSuccessInk
        case "warn": return root.theme.statusWarningInk
        case "hot": return root.theme.accentPanelText
        case "danger": return root.theme.statusDangerInk
        }
        return fallback
    }

    implicitHeight: 48
    color: theme.surface

    component Reading: Row {
        id: reading
        property string label: ""
        property string value: ""
        property string tone: ""
        property bool strong: true
        spacing: 6
        Layout.alignment: Qt.AlignVCenter

        Text {
            text: reading.label
            color: root.theme.mutedText
            font.pixelSize: 14
        }
        Text {
            text: reading.value
            color: root.toneColor(reading.tone, root.theme.headingText)
            font.pixelSize: 14
            font.weight: reading.strong ? Font.DemiBold : Font.Normal
        }
    }

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: root.theme.bannerLine
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 14
        anchors.rightMargin: 8
        spacing: root.width < 900 ? 12 : 18

        RowLayout {
            spacing: 9
            Layout.alignment: Qt.AlignVCenter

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
                visible: root.width >= 900
                text: "PhaseChord"
                color: PcTheme.brandText
                font.pixelSize: 15
                font.weight: Font.DemiBold
                Layout.alignment: Qt.AlignVCenter
            }
        }

        // 整段都要能悬停和点击，Windows 下不能算进可拖动的标题区。
        RowLayout {
            id: linkArea
            spacing: root.width < 900 ? 12 : 18
            Layout.alignment: Qt.AlignVCenter

            T.AbstractButton {
                id: connectionChip
                objectName: "bannerConnection"
                Layout.alignment: Qt.AlignVCenter
                Layout.maximumWidth: root.width < 900 ? 150 : 230
                implicitWidth: chipRow.implicitWidth + 20
                implicitHeight: 30
                leftPadding: 10
                rightPadding: 10
                focusPolicy: Qt.StrongFocus
                hoverEnabled: true
                Accessible.name: "连接：" + root.app.linkText + "，打开设备页"
                onClicked: root.app.selectTab(WorkbenchApp.DeviceTab)

                background: Rectangle {
                    radius: 5
                    color: connectionChip.hovered ? root.theme.controlHover : root.theme.background
                    border.width: connectionChip.visualFocus ? 2 : 1
                    border.color: connectionChip.visualFocus ? root.theme.focusColor : root.theme.controlLine
                }

                contentItem: RowLayout {
                    id: chipRow
                    spacing: 8
                    Rectangle {
                        objectName: "deviceLinkDot"
                        implicitWidth: 8
                        implicitHeight: 8
                        radius: 4
                        color: root.toneColor(root.app.linkTone, root.theme.mutedText)
                    }
                    Text {
                        objectName: "connection"
                        text: root.app.linkText
                        color: root.theme.controlText
                        font.pixelSize: 14
                        elide: Text.ElideMiddle
                        Layout.fillWidth: true
                    }
                    Text {
                        visible: text.length > 0
                        text: root.app.linkFirmware
                        color: root.theme.mutedText
                        font.pixelSize: 14
                    }
                }
            }

            T.AbstractButton {
                id: refreshButton
                objectName: "bannerRefresh"
                Layout.alignment: Qt.AlignVCenter
                Layout.leftMargin: 6 - linkArea.spacing
                visible: root.app.linkConnected && root.width >= 760
                implicitWidth: 30
                implicitHeight: 30
                enabled: root.app.canRefresh
                focusPolicy: Qt.StrongFocus
                hoverEnabled: true
                Accessible.name: "只读刷新"
                T.ToolTip.visible: hovered
                T.ToolTip.delay: 450
                T.ToolTip.text: ["只读刷新，不会转动电机", root.app.refreshButtonTooltip].filter(line => line.length > 0).join("\n")
                onClicked: root.app.requestRefresh()

                background: Rectangle {
                    radius: 5
                    color: refreshButton.hovered && refreshButton.enabled ? root.theme.controlHover : "transparent"
                    border.width: refreshButton.visualFocus ? 2 : 0
                    border.color: root.theme.focusColor
                }
                contentItem: Item {
                    Shape {
                        anchors.centerIn: parent
                        width: 16
                        height: 16
                        preferredRendererType: Shape.CurveRenderer
                        ShapePath {
                            scale: Qt.size(16 / 24, 16 / 24)
                            strokeWidth: 1.5
                            strokeColor: refreshButton.enabled ? root.theme.controlText : root.theme.disabledText
                            fillColor: "transparent"
                            capStyle: ShapePath.RoundCap
                            joinStyle: ShapePath.RoundJoin
                            PathSvg { path: "M20 8A8.5 8.5 0 0 0 5 7M5 3V7H9M4 16A8.5 8.5 0 0 0 19 17M19 21V17H15" }
                        }
                    }
                }
            }

            Reading {
                objectName: "readingOutput"
                visible: root.app.readingsVisible
                label: "输出"
                value: root.app.outputText
                tone: root.app.outputTone
            }
            Reading {
                objectName: "readingBus"
                visible: root.app.readingsVisible && root.width >= 1080
                label: "母线"
                value: root.app.busVoltageText
                strong: false

                HoverHandler { id: busHover }
                T.ToolTip.visible: busHover.hovered
                T.ToolTip.delay: 450
                T.ToolTip.text: "按 RAM 中的 bus_voltage_v 显示，板卡不测量母线电压"
            }
            Reading {
                objectName: "readingProtection"
                visible: root.app.readingsVisible && root.width >= 900
                label: "保护"
                value: root.app.protectionText
                tone: root.app.protectionTone
            }
        }

        Item { Layout.fillWidth: true }

        RowLayout {
            id: controls
            spacing: 12
            Layout.alignment: Qt.AlignVCenter

            Text {
                objectName: "flashStatus"
                visible: text.length > 0 && root.width >= 1180
                text: root.app.flashText
                color: root.toneColor(root.app.flashTone, root.theme.mutedText)
                font.pixelSize: 14
            }

            PcButton {
                objectName: "flashAction"
                visible: root.width >= 760 && root.app.flashAction.id !== undefined
                implicitHeight: 30
                text: root.app.flashAction.label ?? ""
                enabled: root.app.flashAction.enabled ?? false
                tooltipText: root.app.flashText
                onClicked: root.app.runShellAction(root.app.flashAction.id)
            }

            PcButton {
                objectName: "bannerToneStop"
                visible: root.app.toneOutputActive && root.app.currentTab !== WorkbenchApp.ToneTab
                implicitHeight: 30
                text: "停止发声"
                onClicked: root.app.runShellAction("stop")
            }

            T.AbstractButton {
                id: estopButton
                objectName: "emergencyStop"
                implicitWidth: 82
                implicitHeight: 34
                enabled: root.app.canEmergencyStop
                focusPolicy: Qt.StrongFocus
                hoverEnabled: true
                text: "急停"
                // 急停后提示条就在按钮正下方弹出，气泡不能盖住上面的操作。
                T.ToolTip.visible: hovered && root.app.noticeTone.length === 0
                T.ToolTip.delay: 450
                T.ToolTip.text: "立即关桥。不能代替断电急停开关"
                onClicked: root.app.emergencyStop()

                background: Rectangle {
                    radius: 5
                    color: !estopButton.enabled ? root.theme.disabledSurface
                         : (estopButton.down || estopButton.hovered ? "#8e332c" : "#a13a32")
                    border.width: estopButton.visualFocus ? 2 : 0
                    border.color: root.theme.focusColor
                }
                contentItem: Text {
                    text: estopButton.text
                    color: estopButton.enabled ? "#ffffff" : root.theme.disabledText
                    font.pixelSize: 14
                    font.weight: Font.Bold
                    font.letterSpacing: 2
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
            }

            Row {
                id: winControlsRow
                visible: root.chrome.usesIntegratedChrome
                spacing: 2
                Layout.alignment: Qt.AlignVCenter

                readonly property color hoverBg: Qt.rgba(PcTheme.text.r, PcTheme.text.g, PcTheme.text.b, 0.10)
                readonly property color pressBg: Qt.rgba(PcTheme.text.r, PcTheme.text.g, PcTheme.text.b, 0.20)

                T.AbstractButton {
                    id: minButton
                    objectName: "windowMinimize"
                    width: 38
                    height: 30
                    hoverEnabled: true
                    focusPolicy: Qt.StrongFocus
                    Accessible.name: "最小化"
                    T.ToolTip.visible: hovered
                    T.ToolTip.delay: 450
                    T.ToolTip.text: "最小化"
                    onClicked: root.chrome.minimizeWindow()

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
                    height: 30
                    hoverEnabled: true
                    focusPolicy: Qt.StrongFocus
                    Accessible.name: root.chrome.maximized ? "还原" : "最大化"
                    T.ToolTip.visible: hovered || root.chrome.maximizeHovered
                    T.ToolTip.delay: 450
                    T.ToolTip.text: root.chrome.maximized ? "还原" : "最大化"
                    onClicked: root.chrome.toggleMaximize()

                    readonly property bool isPressed: down || root.chrome.maximizePressed
                    readonly property bool isHovered: hovered || root.chrome.maximizeHovered || isPressed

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
                            visible: !root.chrome.maximized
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
                            visible: root.chrome.maximized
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
                    height: 30
                    hoverEnabled: true
                    focusPolicy: Qt.StrongFocus
                    Accessible.name: "关闭"
                    T.ToolTip.visible: hovered
                    T.ToolTip.delay: 450
                    T.ToolTip.text: "关闭"
                    onClicked: root.chrome.closeWindow()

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
}
