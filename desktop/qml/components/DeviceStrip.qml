pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

Rectangle {
    id: root
    objectName: "deviceStrip"
    property ThemeManager theme: PcTheme
    required property WorkbenchApp app

    readonly property bool narrowStrip: width < 900

    implicitHeight: stripColumn.implicitHeight + 10
    color: theme.surface

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: root.theme.bannerLine
    }

    ColumnLayout {
        id: stripColumn
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: 16
        anchors.rightMargin: 16
        anchors.topMargin: 5
        spacing: 5

        // 状态摘要与数据源选择行
        RowLayout {
            Layout.fillWidth: true
            spacing: 10

            Rectangle {
                objectName: "deviceLinkDot"
                implicitWidth: 8
                implicitHeight: 8
                radius: 4
                Layout.alignment: Qt.AlignVCenter
                color: root.app.deviceLinkDotColor
            }

            T.TextField {
                id: summaryField
                objectName: "deviceStatusSummary"
                readOnly: true
                selectByMouse: true
                text: root.app.deviceSummaryText
                color: root.theme.summaryText
                font.pixelSize: 13
                wrapMode: root.narrowStrip ? TextEdit.Wrap : TextEdit.NoWrap
                Layout.fillWidth: root.narrowStrip
                Layout.minimumWidth: 120
                leftPadding: 0
                rightPadding: 2
                topPadding: 1
                bottomPadding: 1
                selectionColor: root.theme.selectionBackground
                selectedTextColor: root.theme.selectionText
                background: null
                hoverEnabled: true

                T.ToolTip.visible: hovered && root.app.deviceSummaryTooltip.length > 0
                T.ToolTip.delay: 450
                T.ToolTip.text: root.app.deviceSummaryTooltip
            }

            PcButton {
                objectName: "deviceRefresh"
                theme: root.theme
                text: root.app.refreshButtonText
                tooltipText: root.app.refreshButtonTooltip
                enabled: root.app.canRefresh
                onClicked: root.app.requestRefresh()
            }

            PcButton {
                objectName: "deviceStatusDetails"
                theme: root.theme
                text: "状态详情"
                onClicked: root.app.openStatusDialog()
            }

            Item {
                visible: !root.narrowStrip
                Layout.fillWidth: true
            }

            Text {
                text: "数据来源"
                color: root.theme.mutedText
                font.pixelSize: 13
                Layout.alignment: Qt.AlignVCenter
            }

            PcComboBox {
                id: sourceCombo
                objectName: "deviceSource"
                theme: root.theme
                Accessible.name: "数据来源"
                enabled: root.app.sourceEnabled
                model: root.app.sourceOptions
                currentIndex: root.app.sourceIndex
                onActivated: function(idx: int): void {
                    root.app.selectSourceIndex(idx)
                }

                Connections {
                    target: root.app
                    function onStateChanged(): void {
                        if (sourceCombo.currentIndex !== root.app.sourceIndex) {
                            sourceCombo.currentIndex = root.app.sourceIndex
                        }
                    }
                }
            }
        }

        // 串口连接控制栏
        RowLayout {
            objectName: "deviceSerialControls"
            visible: root.app.sourceIndex === 0
            Layout.fillWidth: true
            spacing: 10

            Text {
                text: "端口"
                color: root.theme.mutedText
                font.pixelSize: 13
                Layout.alignment: Qt.AlignVCenter
            }

            PcComboBox {
                id: portCombo
                objectName: "deviceSerialPort"
                theme: root.theme
                Accessible.name: "串口端口"
                Layout.fillWidth: true
                Layout.minimumWidth: 160
                enabled: root.app.portEnabled
                model: root.app.portOptions
                currentIndex: root.app.portIndex
                onActivated: function(idx: int): void {
                    root.app.selectPortIndex(idx)
                }

                Connections {
                    target: root.app
                    function onStateChanged(): void {
                        if (portCombo.currentIndex !== root.app.portIndex) {
                            portCombo.currentIndex = root.app.portIndex
                        }
                    }
                }
            }

            PcButton {
                objectName: "deviceScanPorts"
                theme: root.theme
                text: "重扫端口"
                enabled: root.app.canScanPorts
                onClicked: root.app.scanPorts()
            }

            PcButton {
                objectName: "deviceSerialConnect"
                theme: root.theme
                variant: "primary"
                text: root.app.connectButtonText
                enabled: root.app.canConnectSerial
                onClicked: root.app.toggleSerialConnection()
            }
        }

        // CAN 连接控制栏（宽屏单行展开，窄屏自动流式折行）
        Flow {
            objectName: "deviceCanControls"
            visible: root.app.sourceIndex === 1
            Layout.fillWidth: true
            spacing: 8

            Row {
                spacing: 6
                height: 30

                Text {
                    text: "后端"
                    color: root.theme.mutedText
                    font.pixelSize: 13
                    anchors.verticalCenter: parent.verticalCenter
                }

                PcComboBox {
                    id: canBackendCombo
                    objectName: "deviceCanBackend"
                    theme: root.theme
                    Accessible.name: "CAN 后端"
                    enabled: root.app.canControlsEnabled
                    model: root.app.canBackendOptions
                    currentIndex: root.app.canBackendIndex
                    onActivated: function(idx: int): void {
                        root.app.selectCanBackendIndex(idx)
                    }

                    Connections {
                        target: root.app
                        function onStateChanged(): void {
                            if (canBackendCombo.currentIndex !== root.app.canBackendIndex) {
                                canBackendCombo.currentIndex = root.app.canBackendIndex
                            }
                        }
                    }
                }
            }

            Row {
                spacing: 6
                height: 30

                Text {
                    text: "通道"
                    color: root.theme.mutedText
                    font.pixelSize: 13
                    anchors.verticalCenter: parent.verticalCenter
                }

                PcComboBox {
                    id: canChannelCombo
                    objectName: "deviceCanChannel"
                    theme: root.theme
                    Accessible.name: "CAN 通道"
                    editable: true
                    width: Math.max(190, Math.min(300, root.width * 0.25))
                    enabled: root.app.canControlsEnabled
                    model: root.app.canChannelOptions
                    currentIndex: root.app.canChannelIndex
                    Component.onCompleted: {
                        canChannelCombo.editText = root.app.canChannelText
                    }
                    onActivated: function(idx: int): void {
                        root.app.selectCanChannelIndex(idx)
                    }
                    onEditTextChanged: {
                        if (canChannelCombo.editText !== root.app.canChannelText) {
                            root.app.setCanChannelText(canChannelCombo.editText)
                        }
                    }

                    Connections {
                        target: root.app
                        function onStateChanged(): void {
                            if (canChannelCombo.currentIndex !== root.app.canChannelIndex) {
                                canChannelCombo.currentIndex = root.app.canChannelIndex
                            }
                            if (canChannelCombo.editText !== root.app.canChannelText &&
                                !canChannelCombo.activeFocus) {
                                canChannelCombo.editText = root.app.canChannelText
                            }
                        }
                    }
                }
            }

            Row {
                spacing: 6
                height: 30

                Text {
                    text: "节点"
                    color: root.theme.mutedText
                    font.pixelSize: 13
                    anchors.verticalCenter: parent.verticalCenter
                }

                PcSpinField {
                    objectName: "deviceCanNode"
                    theme: root.theme
                    accessibleName: "CAN 节点"
                    width: 82
                    enabled: root.app.canControlsEnabled
                    from: 1
                    to: 127
                    stepSize: 1
                    decimals: 0
                    value: root.app.canNode
                    onValueEdited: function(nextValue: real): void {
                        root.app.setCanNode(Math.round(nextValue))
                    }
                }
            }

            Row {
                spacing: 6
                height: 30

                Text {
                    text: "模式"
                    color: root.theme.mutedText
                    font.pixelSize: 13
                    anchors.verticalCenter: parent.verticalCenter
                }

                PcComboBox {
                    id: canModeCombo
                    objectName: "deviceCanMode"
                    theme: root.theme
                    Accessible.name: "CAN 链路模式"
                    enabled: root.app.canControlsEnabled
                    model: root.app.canModeOptions
                    currentIndex: root.app.canModeIndex
                    T.ToolTip.visible: canModeCombo.hovered
                    T.ToolTip.delay: 450
                    T.ToolTip.text: "选择链路模式，须与板卡 can_fd 参数一致：CAN FD（1M/5M，含 20B/16B 阻抗帧）或经典 CAN 2.0（1M，不支持阻抗帧）"
                    onActivated: function(idx: int): void {
                        root.app.selectCanModeIndex(idx)
                    }

                    Connections {
                        target: root.app
                        function onStateChanged(): void {
                            if (canModeCombo.currentIndex !== root.app.canModeIndex) {
                                canModeCombo.currentIndex = root.app.canModeIndex
                            }
                        }
                    }
                }
            }

            PcButton {
                objectName: "deviceScanCan"
                theme: root.theme
                text: "重扫通道"
                enabled: root.app.canScanCan
                onClicked: root.app.scanCanChannels()
            }

            PcButton {
                objectName: "deviceCanConnect"
                theme: root.theme
                variant: "primary"
                text: root.app.connectButtonText
                enabled: root.app.canConnectCan
                onClicked: root.app.toggleCanConnection()
            }

            PcCheckBox {
                objectName: "deviceCanTelemetry"
                theme: root.theme
                height: 30
                text: "周期状态"
                enabled: root.app.canTelemetryEnabled
                checked: root.app.canTelemetryChecked
                T.ToolTip.visible: hovered
                T.ToolTip.delay: 450
                T.ToolTip.text: "开关板卡 100 ms 周期 CAN 状态广播（上电默认关闭）"
                onToggled: {
                    if (checked !== root.app.canTelemetryChecked) {
                        root.app.setCanTelemetry(checked)
                    }
                }
            }
        }
    }
}
