pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

// 设备页：左边管连接，右边回答“现在该做什么、还差什么”。
Item {
    id: root
    objectName: "devicePage"
    property ThemeManager theme: PcTheme
    required property WorkbenchApp app

    readonly property bool narrow: width < 860
    readonly property bool identified: app.linkConnected && app.deviceUid.length > 0
    // 已连接时默认只显示板卡信息，换来源会断开当前连接，所以收在按钮后面。
    property bool sourceFormOpen: false

    function field(index: int): string {
        return root.app.boardFields[index]?.value ?? "—"
    }

    Connections {
        target: root.app
        function onStateChanged(): void {
            if (!root.app.linkConnected) root.sourceFormOpen = false
        }
    }

    component FieldLabel: Text {
        color: root.theme.mutedText
        font.pixelSize: 14
    }

    component Fact: ColumnLayout {
        id: fact
        property string label: ""
        property string value: ""
        spacing: 2
        Layout.fillWidth: true
        Layout.preferredWidth: 1
        FieldLabel { text: fact.label }
        Text {
            Layout.fillWidth: true
            text: fact.value
            color: root.theme.panelText
            font.pixelSize: 15
            wrapMode: Text.WordWrap
        }
    }

    T.ScrollView {
        id: scroll
        anchors.fill: parent
        contentWidth: availableWidth

        GridLayout {
            width: scroll.availableWidth
            height: Math.max(implicitHeight, scroll.availableHeight)
            columns: root.narrow ? 1 : 2
            columnSpacing: 12
            rowSpacing: 12

            // ── 连接 ──────────────────────────────────────────────────────
            PcCard {
                objectName: "connectionCard"
                Layout.preferredWidth: 336
                Layout.fillWidth: root.narrow
                Layout.fillHeight: !root.narrow
                Layout.margins: 12
                Layout.rightMargin: root.narrow ? 12 : 0
                Layout.bottomMargin: root.narrow ? 0 : 12
                padding: 20
                cardContent: ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 14

                    RowLayout {
                        visible: root.app.linkConnected
                        Layout.fillWidth: true
                        Text {
                            Layout.fillWidth: true
                            text: root.app.linkText
                            color: root.theme.titleText
                            font.pixelSize: 20
                            font.weight: Font.DemiBold
                            elide: Text.ElideMiddle
                        }
                        Text {
                            text: root.identified ? "已连接" : ""
                            color: root.theme.statusSuccessInk
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                        }
                    }

                    GridLayout {
                        visible: root.app.linkConnected
                        Layout.fillWidth: true
                        columns: 2
                        columnSpacing: 12
                        rowSpacing: 8

                        FieldLabel { text: "链路" }
                        Text {
                            Layout.fillWidth: true
                            text: root.app.linkDetailText
                            color: root.theme.panelText
                            font.pixelSize: 14
                            wrapMode: Text.WordWrap
                        }
                        FieldLabel { text: "固件"; Layout.alignment: Qt.AlignTop }
                        Text {
                            Layout.fillWidth: true
                            text: root.field(4)
                            color: root.theme.panelText
                            font.pixelSize: 14
                            wrapMode: Text.WrapAnywhere
                        }
                        FieldLabel { text: "UID"; Layout.alignment: Qt.AlignTop }
                        Text {
                            objectName: "deviceUidText"
                            Layout.fillWidth: true
                            text: root.app.deviceUid.length > 0 ? root.app.deviceUid : "—"
                            color: root.theme.panelText
                            font.family: "Consolas"
                            font.pixelSize: 14
                            wrapMode: Text.WrapAnywhere
                        }
                    }

                    Flow {
                        visible: root.app.linkConnected
                        Layout.fillWidth: true
                        spacing: 8

                        PcButton {
                            objectName: "deviceRefresh"
                            text: root.app.refreshButtonText
                            tooltipText: root.app.refreshButtonTooltip
                            enabled: root.app.canRefresh
                            onClicked: root.app.requestRefresh()
                        }
                        PcButton {
                            objectName: "deviceDisconnect"
                            visible: root.app.sourceIndex !== WorkbenchApp.SimulatedSource
                            text: "断开"
                            enabled: root.app.sourceIndex === WorkbenchApp.CanSource
                                     ? root.app.canConnectCan : root.app.canConnectSerial
                            onClicked: root.app.sourceIndex === WorkbenchApp.CanSource
                                       ? root.app.toggleCanConnection() : root.app.toggleSerialConnection()
                        }
                        PcButton {
                            objectName: "deviceChangeSource"
                            text: root.sourceFormOpen ? "收起" : "换来源"
                            enabled: root.app.sourceEnabled
                            onClicked: root.sourceFormOpen = !root.sourceFormOpen
                        }
                    }

                    PcCheckBox {
                        objectName: "deviceCanTelemetry"
                        visible: root.app.linkConnected && root.app.sourceIndex === WorkbenchApp.CanSource
                        text: "接收周期状态"
                        enabled: root.app.canTelemetryEnabled
                        checked: root.app.canTelemetryChecked
                        T.ToolTip.visible: hovered
                        T.ToolTip.delay: 450
                        T.ToolTip.text: "开关板卡 100 ms 周期 CAN 状态广播（上电默认关闭）"
                        onToggled: {
                            if (checked !== root.app.canTelemetryChecked) root.app.setCanTelemetry(checked)
                        }
                    }

                    Text {
                        visible: root.app.toneOutputActive
                        Layout.fillWidth: true
                        text: "音频正在输出，停声后才能断开或换来源。"
                        color: root.theme.statusWarningInk
                        font.pixelSize: 14
                        wrapMode: Text.WordWrap
                    }

                    PcDivider {
                        visible: root.app.linkConnected && root.sourceFormOpen
                        Layout.fillWidth: true
                    }

                    ColumnLayout {
                        objectName: "connectForm"
                        visible: !root.app.linkConnected || root.sourceFormOpen
                        Layout.fillWidth: true
                        spacing: 14

                        Text {
                            text: root.app.linkConnected ? "换一个来源" : "连接板卡"
                            color: root.theme.titleText
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                        }

                        Rectangle {
                            objectName: "deviceSource"
                            Layout.fillWidth: true
                            implicitHeight: 38
                            radius: 7
                            color: root.theme.subtleBackground
                            border.width: 1
                            border.color: root.theme.panelLine

                            RowLayout {
                                anchors.fill: parent
                                anchors.margins: 3
                                spacing: 2
                                Repeater {
                                    model: root.app.sourceOptions
                                    delegate: PcButton {
                                        required property int index
                                        required property string modelData
                                        objectName: "deviceSource" + index
                                        Layout.fillWidth: true
                                        Layout.fillHeight: true
                                        variant: "segment"
                                        fontSize: 14
                                        text: modelData
                                        activeState: root.app.sourceIndex === index
                                        enabled: root.app.sourceEnabled
                                        onClicked: root.app.selectSourceIndex(index)
                                    }
                                }
                            }
                        }

                        // 串口
                        ColumnLayout {
                            objectName: "deviceSerialControls"
                            visible: root.app.sourceIndex === WorkbenchApp.SerialSource && !root.app.linkConnected
                            Layout.fillWidth: true
                            spacing: 5

                            FieldLabel { text: "端口" }
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8
                                PcComboBox {
                                    id: portCombo
                                    objectName: "deviceSerialPort"
                                    Accessible.name: "串口端口"
                                    Layout.fillWidth: true
                                    implicitWidth: 120
                                    enabled: root.app.portEnabled
                                    model: root.app.portOptions
                                    onActivated: function(idx: int): void { root.app.selectPortIndex(idx) }
                                    Binding {
                                        target: portCombo
                                        property: "currentIndex"
                                        value: root.app.portIndex
                                        restoreMode: Binding.RestoreNone
                                    }
                                }
                                PcButton {
                                    objectName: "deviceScanPorts"
                                    text: "重扫"
                                    enabled: root.app.canScanPorts
                                    onClicked: root.app.scanPorts()
                                }
                            }
                            PcButton {
                                objectName: "deviceSerialConnect"
                                Layout.fillWidth: true
                                Layout.topMargin: 9
                                implicitHeight: 38
                                variant: "primary"
                                text: root.app.connectButtonText
                                enabled: root.app.canConnectSerial
                                onClicked: root.app.toggleSerialConnection()
                            }
                        }

                        // CAN
                        GridLayout {
                            objectName: "deviceCanControls"
                            visible: root.app.sourceIndex === WorkbenchApp.CanSource && !root.app.linkConnected
                            Layout.fillWidth: true
                            columns: 2
                            columnSpacing: 12
                            rowSpacing: 5

                            FieldLabel { text: "后端" }
                            FieldLabel { text: "模式" }
                            PcComboBox {
                                id: canBackendCombo
                                objectName: "deviceCanBackend"
                                Accessible.name: "CAN 后端"
                                Layout.fillWidth: true
                                Layout.preferredWidth: 1
                                enabled: root.app.canControlsEnabled
                                model: root.app.canBackendOptions
                                onActivated: function(idx: int): void { root.app.selectCanBackendIndex(idx) }
                                Binding {
                                    target: canBackendCombo
                                    property: "currentIndex"
                                    value: root.app.canBackendIndex
                                    restoreMode: Binding.RestoreNone
                                }
                            }
                            PcComboBox {
                                id: canModeCombo
                                objectName: "deviceCanMode"
                                Accessible.name: "CAN 链路模式"
                                Layout.fillWidth: true
                                Layout.preferredWidth: 1
                                enabled: root.app.canControlsEnabled
                                model: root.app.canModeOptions
                                T.ToolTip.visible: canModeCombo.hovered
                                T.ToolTip.delay: 450
                                T.ToolTip.text: "CAN FD（1M/5M，含 20B/16B 阻抗帧）或经典 CAN 2.0（1M，不支持阻抗帧）"
                                onActivated: function(idx: int): void { root.app.selectCanModeIndex(idx) }
                                Binding {
                                    target: canModeCombo
                                    property: "currentIndex"
                                    value: root.app.canModeIndex
                                    restoreMode: Binding.RestoreNone
                                }
                            }

                            FieldLabel { text: "通道"; Layout.topMargin: 6 }
                            FieldLabel { text: "节点（1–127）"; Layout.topMargin: 6 }
                            PcComboBox {
                                id: canChannelCombo
                                objectName: "deviceCanChannel"
                                Accessible.name: "CAN 通道"
                                Layout.fillWidth: true
                                Layout.preferredWidth: 1
                                editable: true
                                enabled: root.app.canControlsEnabled
                                model: root.app.canChannelOptions
                                onActivated: function(idx: int): void { root.app.selectCanChannelIndex(idx) }
                                onEditTextChanged: {
                                    if (canChannelCombo.editText !== root.app.canChannelText)
                                        root.app.setCanChannelText(canChannelCombo.editText)
                                }
                                Binding {
                                    target: canChannelCombo
                                    property: "currentIndex"
                                    value: root.app.canChannelIndex
                                    restoreMode: Binding.RestoreNone
                                }
                                Binding {
                                    target: canChannelCombo
                                    property: "editText"
                                    value: root.app.canChannelText
                                    when: !canChannelCombo.activeFocus
                                    restoreMode: Binding.RestoreNone
                                }
                            }
                            PcSpinField {
                                objectName: "deviceCanNode"
                                accessibleName: "CAN 节点"
                                Layout.fillWidth: true
                                Layout.preferredWidth: 1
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

                            RowLayout {
                                Layout.columnSpan: 2
                                Layout.fillWidth: true
                                Layout.topMargin: 9
                                spacing: 8
                                PcButton {
                                    objectName: "deviceCanConnect"
                                    Layout.fillWidth: true
                                    implicitHeight: 38
                                    variant: "primary"
                                    text: root.app.connectButtonText
                                    enabled: root.app.canConnectCan
                                    onClicked: root.app.toggleCanConnection()
                                }
                                PcButton {
                                    objectName: "deviceScanCan"
                                    implicitHeight: 38
                                    text: "重扫通道"
                                    enabled: root.app.canScanCan
                                    onClicked: root.app.scanCanChannels()
                                }
                            }
                        }

                        Text {
                            Layout.fillWidth: true
                            text: {
                                if (root.app.linkConnected) return "选了别的来源，当前连接会先断开。"
                                if (root.app.sourceIndex === WorkbenchApp.CanSource) return "模式要和板卡的 can_fd 参数一致。"
                                if (root.app.sourceIndex === WorkbenchApp.SerialSource) return "连接只做只读查询，不会转动电机。"
                                return "不接硬件，走一遍完整流程。结果不能代替实板验证。"
                            }
                            color: root.theme.mutedText
                            font.pixelSize: 13
                            lineHeight: 1.3
                            wrapMode: Text.WordWrap
                        }
                    }

                    Item { Layout.fillHeight: true }
                }
            }

            // ── 下一步与就绪情况 ──────────────────────────────────────────
            PcCard {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.margins: 12
                Layout.leftMargin: root.narrow ? 12 : 0
                Layout.topMargin: root.narrow ? 0 : 12
                padding: 20
                cardContent: ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 16

                    Rectangle {
                        objectName: "nextStepCard"
                        Layout.fillWidth: true
                        implicitHeight: nextRow.implicitHeight + 32
                        radius: 6
                        color: root.theme.subtleBackground

                        GridLayout {
                            id: nextRow
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.margins: 18
                            anchors.verticalCenter: parent.verticalCenter
                            columns: width < 620 ? 1 : 2
                            columnSpacing: 24
                            rowSpacing: 12

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 2
                                FieldLabel { text: root.identified ? "下一步" : "连接" }
                                Text {
                                    objectName: "nextStepTitle"
                                    Layout.fillWidth: true
                                    text: root.app.nextStep.title
                                    color: root.theme.titleText
                                    font.pixelSize: 20
                                    font.weight: Font.DemiBold
                                    wrapMode: Text.WordWrap
                                }
                                Text {
                                    Layout.fillWidth: true
                                    text: root.app.nextStep.text
                                    color: root.theme.panelText
                                    font.pixelSize: 14
                                    lineHeight: 1.25
                                    wrapMode: Text.WordWrap
                                }
                            }

                            Row {
                                spacing: 8
                                Repeater {
                                    model: [root.app.nextStep.secondary, root.app.nextStep.primary]
                                        .filter(action => action.id !== undefined)
                                    delegate: PcButton {
                                        required property var modelData
                                        objectName: "nextStep_" + modelData.id
                                        implicitHeight: 38
                                        leftPadding: 18
                                        variant: modelData.primary ? "primary" : "secondary"
                                        text: modelData.label
                                        enabled: modelData.enabled
                                        onClicked: root.app.runShellAction(modelData.id)
                                    }
                                }
                            }
                        }
                    }

                    GridLayout {
                        visible: root.app.stages.length > 0
                        Layout.fillWidth: true
                        columns: width < 640 ? 2 : 4
                        columnSpacing: 8
                        rowSpacing: 8
                        uniformCellWidths: true

                        Repeater {
                            model: root.app.stages
                            delegate: T.AbstractButton {
                                id: stage
                                required property var modelData
                                Layout.fillWidth: true
                                implicitHeight: 56
                                leftPadding: 12
                                focusPolicy: Qt.StrongFocus
                                hoverEnabled: true
                                Accessible.name: modelData.name + "，" + modelData.state
                                onClicked: root.app.runShellAction(modelData.action)
                                background: Rectangle {
                                    radius: 5
                                    color: stage.hovered ? root.theme.controlHover : root.theme.surface
                                    border.width: stage.visualFocus ? 2 : 1
                                    border.color: stage.visualFocus ? root.theme.focusColor : root.theme.panelLine
                                }
                                contentItem: ColumnLayout {
                                    spacing: 1
                                    Item { Layout.fillHeight: true }
                                    Text {
                                        text: stage.modelData.name
                                        color: root.theme.headingText
                                        font.pixelSize: 14
                                        font.weight: Font.DemiBold
                                    }
                                    Text {
                                        text: stage.modelData.state
                                        color: stage.modelData.ok ? root.theme.statusSuccessInk
                                                                  : root.theme.statusWarningInk
                                        font.pixelSize: 14
                                    }
                                    Item { Layout.fillHeight: true }
                                }
                            }
                        }
                    }

                    // 固件给出的七项就绪结果，和“状态详情”同源。
                    ColumnLayout {
                        visible: root.identified
                        Layout.fillWidth: true
                        spacing: 0

                        RowLayout {
                            Layout.fillWidth: true
                            Layout.bottomMargin: 6
                            spacing: 12
                            FieldLabel { text: "现在能做什么"; Layout.preferredWidth: 130 }
                            FieldLabel { text: "状态"; Layout.preferredWidth: 64 }
                            FieldLabel { text: "还差什么"; Layout.fillWidth: true }
                            FieldLabel { text: "去处理"; Layout.preferredWidth: 64 }
                        }

                        Repeater {
                            model: root.app.readinessRows
                            delegate: ColumnLayout {
                                id: ready
                                required property int index
                                required property var modelData
                                Layout.fillWidth: true
                                spacing: 0

                                Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: root.theme.rowLine }
                                RowLayout {
                                    Layout.fillWidth: true
                                    Layout.minimumHeight: 36
                                    spacing: 12
                                    Text {
                                        Layout.preferredWidth: 130
                                        text: ready.modelData.name
                                        color: root.theme.headingText
                                        font.pixelSize: 14
                                        font.weight: Font.DemiBold
                                    }
                                    Text {
                                        Layout.preferredWidth: 64
                                        text: ready.modelData.status.length > 0 ? ready.modelData.status : "未读回"
                                        color: ready.modelData.tone === 1 ? root.theme.statusSuccessInk
                                             : (ready.modelData.tone === 2 ? root.theme.statusWarningInk : root.theme.mutedText)
                                        font.pixelSize: 14
                                        font.weight: Font.DemiBold
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        Layout.topMargin: 6
                                        Layout.bottomMargin: 6
                                        text: ready.modelData.tone === 1 ? "不缺" : ready.modelData.reason
                                        color: root.theme.panelText
                                        font.pixelSize: 14
                                        wrapMode: Text.WordWrap
                                    }
                                    Item {
                                        Layout.preferredWidth: 64
                                        implicitHeight: 24
                                        PcLink {
                                            objectName: "deviceReady" + ready.index
                                            visible: ready.modelData.tone !== 0
                                            enabled: !root.app.navLocked
                                            text: ready.modelData.tone === 1 ? "去执行" : "去处理"
                                            onClicked: root.app.navigateReadiness(ready.index)
                                        }
                                    }
                                }
                            }
                        }
                        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: root.theme.rowLine }
                    }

                    RowLayout {
                        visible: root.identified
                        Layout.fillWidth: true
                        spacing: 24
                        Fact { label: "快环采样"; value: root.field(1) }
                        Fact { label: "编码器与位置"; value: root.field(2) }
                        Fact { label: "相电流 A / B / C"; value: root.field(3) }
                    }

                    Item { Layout.fillHeight: true }

                    Row {
                        visible: root.app.linkConnected
                        spacing: 8
                        PcButton {
                            objectName: "deviceExportBackup"
                            text: "导出 RAM 备份…"
                            enabled: root.app.canReadRam
                            onClicked: backupDialog.open()
                        }
                        PcButton {
                            objectName: "deviceStatusDetails"
                            text: "状态详情"
                            onClicked: root.app.openStatusDialog()
                        }
                    }
                }
            }
        }
    }

    NativeFileDialog {
        id: backupDialog
        title: "导出 RAM 备份"
        mode: NativeFileDialog.SaveFile
        nameFilters: ["JSON (*.json)"]
        onAccepted: root.app.exportRamBackupUrl(selectedFile)
    }
}
