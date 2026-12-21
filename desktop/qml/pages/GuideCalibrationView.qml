pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

Item {
    id: root
    objectName: "guideCalibrationPanel"
    property ThemeManager theme: PcTheme
    required property GuideCalibrationViewModel viewModel

    readonly property bool narrow: width > 0 && width < 760

    Connections {
        target: root.viewModel
        function onStateChanged(): void {
            if (root.viewModel.paramsDialogOpen) {
                if (!paramsDialog.opened) paramsDialog.open()
            } else if (paramsDialog.opened) {
                paramsDialog.close()
            }

            if (root.viewModel.pendingConfirmKind.length > 0) {
                if (!confirmDialog.opened) confirmDialog.open()
            } else if (confirmDialog.opened) {
                confirmDialog.close()
            }
        }
    }

    CalibrationParamsDialog {
        id: paramsDialog
        theme: root.theme
        viewModel: root.viewModel
    }

    PcDialog {
        id: confirmDialog
        objectName: "calibrationConfirmDialog"
        theme: root.theme
        dialogWidth: 440
        title: root.viewModel.pendingConfirmTitle
        closePolicy: T.Popup.NoAutoClose
        bodyContent: [
            Text {
                Layout.fillWidth: true
                text: root.viewModel.pendingConfirmMessage
                color: root.theme.panelText
                font.pixelSize: 13
                wrapMode: Text.WordWrap
            }
        ]
        footerContent: [
            Item { Layout.fillWidth: true },
            PcButton {
                objectName: "calibrationConfirmCancel"
                theme: root.theme
                text: "取消"
                onClicked: root.viewModel.cancelPendingAction()
            },
            PcButton {
                objectName: "calibrationConfirmOk"
                theme: root.theme
                variant: "primary"
                text: root.viewModel.pendingConfirmKind === "verify" ? "是" : "确定"
                onClicked: root.viewModel.confirmPendingAction()
            }
        ]
    }

    Flickable {
        anchors.fill: parent
        contentWidth: width
        contentHeight: mainCol.implicitHeight + 24
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        T.ScrollBar.vertical: T.ScrollBar {}

        ColumnLayout {
            id: mainCol
            x: 20
            y: 12
            width: Math.max(240, root.width - 40)
            spacing: 14

            // 页头标题与操作
            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Text {
                    objectName: "calibrationTitle"
                    text: "标定校准"
                    color: root.theme.titleText
                    font.pixelSize: 18
                    font.weight: Font.Bold
                }

                Item { Layout.fillWidth: true }

                PcButton {
                    objectName: "calibrationParams"
                    theme: root.theme
                    text: "标定参数…"
                    enabled: root.viewModel.canOpenParams
                    onClicked: root.viewModel.openParametersDialog()
                }

                PcButton {
                    objectName: "calibrationRead"
                    theme: root.theme
                    text: "读取 RAM"
                    enabled: root.viewModel.canReadRam
                    onClicked: root.viewModel.requestReadRam()
                }
            }

            // 故障锁存提示横幅
            Rectangle {
                id: faultBanner
                visible: root.viewModel.faultStripVisible
                Layout.fillWidth: true
                implicitHeight: faultRow.implicitHeight + 10
                radius: 8
                color: root.theme.statusDangerBg
                border.width: 1
                border.color: root.theme.statusDangerInk

                RowLayout {
                    id: faultRow
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 10
                    anchors.topMargin: 5
                    anchors.bottomMargin: 5
                    spacing: 10

                    Text {
                        objectName: "calibrationFaultText"
                        Layout.fillWidth: true
                        text: root.viewModel.faultText
                        color: root.theme.statusDangerInk
                        font.pixelSize: 13
                        wrapMode: Text.WordWrap
                    }

                    PcButton {
                        objectName: "calibrationClearFault"
                        theme: root.theme
                        text: "清除故障"
                        enabled: root.viewModel.canClearFault
                        onClicked: root.viewModel.requestClearFault()
                    }
                }
            }

            // 左侧 3 阶段 7 步目录 + 右侧详情区
            GridLayout {
                Layout.fillWidth: true
                columns: root.narrow ? 1 : 2
                columnSpacing: 16
                rowSpacing: 12

                // 左侧目录卡
                PcCard {
                    theme: root.theme
                    headerVisible: false
                    padding: 12
                    Layout.fillWidth: root.narrow
                    Layout.preferredWidth: root.narrow ? -1 : Math.max(260, Math.min(320, mainCol.width * 0.28))
                    Layout.alignment: Qt.AlignTop

                    cardContent: [
                        Repeater {
                            model: root.viewModel.itemsModel

                            delegate: ColumnLayout {
                                id: itemEntry
                                required property var modelData
                                readonly property int itemIndex: Number(modelData.index)
                                readonly property int stepNum: Number(modelData.stepNum)
                                readonly property bool selected: itemIndex === root.viewModel.selectedIndex
                                readonly property string dotTone: String(modelData.dotTone)
                                readonly property string fixtureTone: String(modelData.fixtureTone)
                                Layout.fillWidth: true
                                Layout.topMargin: (modelData.showGroupHeader && itemIndex > 0) ? 14 : 0
                                spacing: 2

                                RowLayout {
                                    visible: Boolean(itemEntry.modelData.showGroupHeader)
                                    Layout.fillWidth: true
                                    Layout.leftMargin: 8
                                    Layout.rightMargin: 8
                                    Layout.bottomMargin: 4
                                    spacing: 6

                                    Text {
                                        text: String(itemEntry.modelData.group)
                                        color: root.theme.mutedText
                                        font.pixelSize: 12
                                        font.weight: Font.DemiBold
                                    }

                                    Item { Layout.fillWidth: true }

                                    Text {
                                        text: String(itemEntry.modelData.fixtureLabel)
                                        color: itemEntry.fixtureTone === "lock"
                                               ? root.theme.statusWarningInk
                                               : root.theme.mutedText
                                        font.pixelSize: 11
                                    }
                                }

                                T.AbstractButton {
                                    id: navBtn
                                    objectName: "calibration-" + String(itemEntry.modelData.action)
                                    Layout.fillWidth: true
                                    implicitHeight: 38
                                    leftPadding: 10
                                    rightPadding: 10
                                    topPadding: 4
                                    bottomPadding: 4
                                    checkable: true
                                    checked: itemEntry.selected
                                    enabled: root.viewModel.itemsEnabled
                                    hoverEnabled: true
                                    Accessible.name: String(itemEntry.modelData.title)
                                    onClicked: root.viewModel.selectItem(itemEntry.itemIndex)

                                    background: Rectangle {
                                        radius: 6
                                        color: itemEntry.selected
                                               ? root.theme.selectionBackground
                                               : (navBtn.hovered ? root.theme.controlHover : "transparent")
                                        border.width: 0

                                        Rectangle {
                                            visible: itemEntry.selected
                                            x: 0
                                            width: 3
                                            height: parent.height - 12
                                            anchors.verticalCenter: parent.verticalCenter
                                            radius: 1.5
                                            color: root.theme.primary
                                        }
                                    }

                                    contentItem: RowLayout {
                                        spacing: 8

                                        Rectangle {
                                            implicitWidth: 20
                                            implicitHeight: 20
                                            radius: 10
                                            color: itemEntry.selected
                                                   ? root.theme.primary
                                                   : (itemEntry.dotTone === "done"
                                                      ? root.theme.statusSuccessBg
                                                      : ((itemEntry.dotTone === "partial" || itemEntry.dotTone === "stale")
                                                         ? root.theme.statusWarningBg
                                                         : (itemEntry.dotTone === "invalidated"
                                                            ? root.theme.statusDangerBg
                                                            : "transparent")))
                                            border.width: (!itemEntry.selected && (itemEntry.dotTone === "idle" || itemEntry.dotTone === "skipped")) ? 1 : 0
                                            border.color: root.theme.controlLine

                                            Text {
                                                anchors.centerIn: parent
                                                text: String(itemEntry.stepNum)
                                                color: itemEntry.selected
                                                       ? root.theme.onPrimary
                                                       : (itemEntry.dotTone === "done"
                                                          ? root.theme.statusSuccessInk
                                                          : ((itemEntry.dotTone === "partial" || itemEntry.dotTone === "stale")
                                                             ? root.theme.statusWarningInk
                                                             : (itemEntry.dotTone === "invalidated"
                                                                ? root.theme.statusDangerInk
                                                                : root.theme.mutedText)))
                                                font.family: "Consolas"
                                                font.pixelSize: 11
                                                font.weight: Font.Bold
                                            }
                                        }

                                        Text {
                                            text: String(itemEntry.modelData.title)
                                            color: itemEntry.selected ? root.theme.selectionText : root.theme.panelText
                                            font.pixelSize: 13
                                            font.weight: itemEntry.selected ? Font.DemiBold : Font.Normal
                                        }

                                        Item { Layout.fillWidth: true }

                                        Text {
                                            text: String(itemEntry.modelData.summary)
                                            color: itemEntry.selected ? root.theme.selectionText : root.theme.mutedText
                                            font.family: "Consolas"
                                            font.pixelSize: 11
                                            elide: Text.ElideRight
                                            Layout.maximumWidth: 120
                                        }
                                    }
                                }
                            }
                        }
                    ]
                }

                // 右侧详情卡
                PcCard {
                    theme: root.theme
                    headerVisible: false
                    padding: 20
                    contentSpacing: 12
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop

                    cardContent: [
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8

                            Rectangle {
                                implicitWidth: 22
                                implicitHeight: 22
                                radius: 11
                                color: root.theme.primary

                                Text {
                                    anchors.centerIn: parent
                                    text: String(root.viewModel.stepNumber)
                                    color: root.theme.onPrimary
                                    font.family: "Consolas"
                                    font.pixelSize: 12
                                    font.weight: Font.Bold
                                }
                            }

                            Text {
                                text: root.viewModel.itemTitle
                                color: root.theme.titleText
                                font.pixelSize: 17
                                font.weight: Font.Bold
                            }

                            Rectangle {
                                radius: 10
                                color: root.viewModel.ownerIsHost ? root.theme.selectionBackground : root.theme.subtleBackground
                                border.width: 1
                                border.color: root.theme.panelLine
                                implicitWidth: ownerTxt.implicitWidth + 12
                                implicitHeight: 20

                                Text {
                                    id: ownerTxt
                                    anchors.centerIn: parent
                                    text: root.viewModel.ownerLabel
                                    color: root.viewModel.ownerIsHost ? root.theme.selectionText : root.theme.mutedText
                                    font.pixelSize: 11
                                }
                            }

                            Item { Layout.fillWidth: true }

                            Text {
                                objectName: "calibrationReadyText"
                                text: root.viewModel.readyText
                                color: root.viewModel.readyTone === "ok"
                                       ? root.theme.statusSuccessInk
                                       : (root.viewModel.readyTone === "danger"
                                          ? root.theme.statusDangerInk
                                          : (root.viewModel.readyTone === "warn"
                                             ? root.theme.statusWarningInk
                                             : root.theme.mutedText))
                                font.pixelSize: 12
                                font.weight: Font.DemiBold
                            }
                        },

                        // 前置拦截 / 失效 / 复测提示横幅
                        Rectangle {
                            visible: root.viewModel.statusBannerText.length > 0
                            Layout.fillWidth: true
                            implicitHeight: bannerRow.implicitHeight + 16
                            radius: 8
                            color: root.viewModel.statusBannerTone === "danger"
                                   ? root.theme.statusDangerBg
                                   : (root.viewModel.statusBannerTone === "warn"
                                      ? root.theme.statusWarningBg
                                      : root.theme.subtleBackground)
                            border.width: 1
                            border.color: root.viewModel.statusBannerTone === "danger"
                                          ? root.theme.statusDangerBorder
                                          : (root.viewModel.statusBannerTone === "warn"
                                             ? root.theme.statusWarningBorder
                                             : root.theme.panelLine)

                            RowLayout {
                                id: bannerRow
                                anchors.fill: parent
                                anchors.leftMargin: 12
                                anchors.rightMargin: 8
                                anchors.topMargin: 8
                                anchors.bottomMargin: 8
                                spacing: 8

                                Text {
                                    Layout.fillWidth: true
                                    text: root.viewModel.statusBannerText
                                    color: root.viewModel.statusBannerTone === "danger"
                                           ? root.theme.statusDangerInk
                                           : (root.viewModel.statusBannerTone === "warn"
                                              ? root.theme.statusWarningInk
                                              : root.theme.panelText)
                                    font.pixelSize: 12
                                    wrapMode: Text.WordWrap
                                }

                                PcButton {
                                    objectName: "calibrationPrereqJump"
                                    theme: root.theme
                                    visible: root.viewModel.prereqJumpIndex >= 0
                                    text: root.viewModel.prereqJumpLabel
                                    onClicked: root.viewModel.jumpToStep(root.viewModel.prereqJumpIndex)
                                }
                            }
                        },

                        Text {
                            Layout.fillWidth: true
                            text: root.viewModel.descriptionText
                            color: root.theme.panelText
                            font.pixelSize: 13
                            lineHeight: 1.3
                            lineHeightMode: Text.ProportionalHeight
                            wrapMode: Text.WordWrap
                        },

                        // 防耦合双栏信息条
                        GridLayout {
                            Layout.fillWidth: true
                            columns: root.narrow ? 1 : 2
                            columnSpacing: 16
                            rowSpacing: 10

                            Rectangle {
                                Layout.fillWidth: true
                                Layout.preferredWidth: 1
                                implicitHeight: isoCol.implicitHeight + 4
                                color: "transparent"
                                border.width: 0

                                Rectangle {
                                    width: 3
                                    radius: 1.5
                                    anchors.left: parent.left
                                    anchors.top: parent.top
                                    anchors.bottom: parent.bottom
                                    color: root.theme.statusSuccessInk
                                }

                                ColumnLayout {
                                    id: isoCol
                                    anchors.fill: parent
                                    anchors.leftMargin: 12
                                    anchors.topMargin: 2
                                    anchors.bottomMargin: 2
                                    spacing: 3

                                    Text {
                                        text: "执行期隔离（防重复补偿）"
                                        color: root.theme.statusSuccessInk
                                        font.pixelSize: 12
                                        font.weight: Font.DemiBold
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        text: root.viewModel.isolationText
                                        color: root.theme.mutedText
                                        font.pixelSize: 12
                                        lineHeight: 1.25
                                        lineHeightMode: Text.ProportionalHeight
                                        wrapMode: Text.WordWrap
                                    }
                                }
                            }

                            Rectangle {
                                Layout.fillWidth: true
                                Layout.preferredWidth: 1
                                implicitHeight: invCol.implicitHeight + 4
                                color: "transparent"
                                border.width: 0

                                Rectangle {
                                    width: 3
                                    radius: 1.5
                                    anchors.left: parent.left
                                    anchors.top: parent.top
                                    anchors.bottom: parent.bottom
                                    color: root.theme.statusWarningInk
                                }

                                ColumnLayout {
                                    id: invCol
                                    anchors.fill: parent
                                    anchors.leftMargin: 12
                                    anchors.topMargin: 2
                                    anchors.bottomMargin: 2
                                    spacing: 3

                                    Text {
                                        text: "重跑下游影响"
                                        color: root.theme.statusWarningInk
                                        font.pixelSize: 12
                                        font.weight: Font.DemiBold
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        text: root.viewModel.invalidationText
                                        color: root.theme.mutedText
                                        font.pixelSize: 12
                                        lineHeight: 1.25
                                        lineHeightMode: Text.ProportionalHeight
                                        wrapMode: Text.WordWrap
                                    }
                                }
                            }
                        },

                        Text {
                            Layout.topMargin: 6
                            text: "当前 RAM"
                            color: root.theme.mutedText
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                        },

                        Rectangle {
                            Layout.fillWidth: true
                            implicitHeight: metricsRow.implicitHeight + 24
                            radius: 8
                            color: root.theme.subtleBackground
                            border.width: 0

                            RowLayout {
                                id: metricsRow
                                anchors.fill: parent
                                anchors.margins: 12
                                spacing: 16

                                Repeater {
                                    model: root.viewModel.metrics

                                    delegate: ColumnLayout {
                                        id: metricCol
                                        required property var modelData
                                        Layout.fillWidth: true
                                        spacing: 4

                                        Text {
                                            Layout.fillWidth: true
                                            text: String(metricCol.modelData.name)
                                            color: root.theme.mutedText
                                            font.pixelSize: 11
                                            elide: Text.ElideRight
                                        }

                                        Text {
                                            Layout.fillWidth: true
                                            text: String(metricCol.modelData.value)
                                            color: root.theme.panelText
                                            font.family: "Consolas"
                                            font.pixelSize: 15
                                            font.weight: Font.DemiBold
                                            elide: Text.ElideRight
                                        }
                                    }
                                }
                            }
                        },

                        Text {
                            visible: root.viewModel.diagNoteText.length > 0
                            Layout.fillWidth: true
                            text: root.viewModel.diagNoteText
                            color: root.theme.mutedText
                            font.family: "Consolas"
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                        },

                        // 256 点补偿表曲线（仅步骤 4/6/7 可见且启用）
                        ColumnLayout {
                            visible: root.viewModel.showCurve
                            Layout.fillWidth: true
                            spacing: 3

                            RowLayout {
                                Layout.fillWidth: true
                                Layout.topMargin: 6

                                Text {
                                    text: root.viewModel.curveEncoder ? "角度校正量 / °" : "补偿电流 / mA"
                                    color: root.theme.mutedText
                                    font.pixelSize: 12
                                    font.weight: Font.DemiBold
                                }

                                Item { Layout.fillWidth: true }

                                Text {
                                    objectName: "calibrationCurveReadout"
                                    text: curvePlot.hoverReadout
                                    color: curvePlot.hoverIndex >= 0
                                           ? root.viewModel.curveLineColor
                                           : root.theme.mutedText
                                    font.family: curvePlot.hoverIndex >= 0 ? "Consolas" : ""
                                    font.pixelSize: 12
                                }
                            }

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 6

                                ColumnLayout {
                                    Layout.preferredWidth: 46
                                    Layout.fillWidth: false
                                    Layout.fillHeight: true

                                    Text {
                                        Layout.fillWidth: true
                                        horizontalAlignment: Text.AlignRight
                                        text: root.viewModel.curveScaleMaxText
                                        color: root.theme.mutedText
                                        font.family: "Consolas"
                                        font.pixelSize: 11
                                    }
                                    Item { Layout.fillHeight: true }
                                    Text {
                                        Layout.fillWidth: true
                                        horizontalAlignment: Text.AlignRight
                                        text: "0"
                                        color: root.theme.mutedText
                                        font.family: "Consolas"
                                        font.pixelSize: 11
                                    }
                                    Item { Layout.fillHeight: true }
                                    Text {
                                        Layout.fillWidth: true
                                        horizontalAlignment: Text.AlignRight
                                        text: root.viewModel.curveScaleMinText
                                        color: root.theme.mutedText
                                        font.family: "Consolas"
                                        font.pixelSize: 11
                                    }
                                }

                                GpuTableCurveItem {
                                    id: curvePlot
                                    objectName: "calibrationCurve"
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 140
                                    nodes: root.viewModel.curveNodes
                                    scale: root.viewModel.curveScale
                                    encoder: root.viewModel.curveEncoder
                                    lineColor: root.viewModel.curveLineColor
                                    gridColor: root.theme.panelLine
                                    zeroLineColor: root.theme.controlLine
                                    canvasColor: root.theme.surface
                                }
                            }

                            RowLayout {
                                Layout.fillWidth: true
                                Layout.leftMargin: 52

                                Text { text: "0°"; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                                Item { Layout.fillWidth: true }
                                Text { text: "90°"; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                                Item { Layout.fillWidth: true }
                                Text { text: "180°"; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                                Item { Layout.fillWidth: true }
                                Text { text: "270°"; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                                Item { Layout.fillWidth: true }
                                Text { text: "360°"; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                            }
                        },

                        Rectangle {
                            objectName: "calibrationCurveEmpty"
                            visible: root.viewModel.showCurveEmpty
                            Layout.fillWidth: true
                            implicitHeight: emptyCurveText.implicitHeight + 16
                            radius: 8
                            color: root.theme.subtleBackground
                            border.width: 0

                            Text {
                                id: emptyCurveText
                                anchors.fill: parent
                                anchors.margins: 8
                                horizontalAlignment: Text.AlignHCenter
                                text: "256 点表尚未启用或读回 · 执行标定或读取 RAM 后显示曲线"
                                color: root.theme.mutedText
                                font.pixelSize: 12
                                wrapMode: Text.WordWrap
                            }
                        },

                        Text {
                            Layout.topMargin: 6
                            text: "执行条件"
                            color: root.theme.mutedText
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                        },

                        Text {
                            Layout.fillWidth: true
                            text: root.viewModel.setupText
                            color: root.theme.panelText
                            font.pixelSize: 13
                            lineHeight: 1.3
                            lineHeightMode: Text.ProportionalHeight
                            wrapMode: Text.WordWrap
                        },

                        PcCheckBox {
                            id: encoderTableCheck
                            objectName: "calibrationEncoderTable"
                            theme: root.theme
                            visible: root.viewModel.encoderTableVisible
                            enabled: root.viewModel.encoderTableEnabled
                            text: "生成并启用 1×–4× 编码器误差表"
                            checked: root.viewModel.encoderTableChecked
                            onToggled: root.viewModel.encoderTableChecked = checked

                            Connections {
                                target: root.viewModel
                                function onStateChanged(): void {
                                    if (encoderTableCheck.checked !== root.viewModel.encoderTableChecked)
                                        encoderTableCheck.checked = root.viewModel.encoderTableChecked
                                }
                            }
                        },

                        PcCheckBox {
                            id: applyLoopInitCheck
                            objectName: "calibrationApplyLoopInit"
                            theme: root.theme
                            visible: root.viewModel.applyLoopInitVisible
                            enabled: root.viewModel.itemsEnabled
                            text: "同步写入速度环初值（velocity_kp / ki）并启用反电势前馈"
                            checked: root.viewModel.applyLoopInitChecked
                            onToggled: root.viewModel.applyLoopInitChecked = checked

                            Connections {
                                target: root.viewModel
                                function onStateChanged(): void {
                                    if (applyLoopInitCheck.checked !== root.viewModel.applyLoopInitChecked)
                                        applyLoopInitCheck.checked = root.viewModel.applyLoopInitChecked
                                }
                            }
                        },

                        RowLayout {
                            visible: root.viewModel.applyLoopInitVisible
                            Layout.fillWidth: true
                            Layout.leftMargin: 22
                            spacing: 8

                            Text {
                                text: "目标速度环带宽"
                                color: root.viewModel.applyLoopInitChecked ? root.theme.panelText : root.theme.mutedText
                                font.pixelSize: 12
                            }

                            PcSpinField {
                                objectName: "calibrationTargetVelBw"
                                theme: root.theme
                                from: 3
                                to: 80
                                stepSize: 1
                                decimals: 1
                                suffix: "Hz"
                                implicitWidth: 112
                                enabled: root.viewModel.itemsEnabled && root.viewModel.applyLoopInitChecked
                                value: root.viewModel.targetVelocityBandwidthHz
                                onValueEdited: (nextValue) => root.viewModel.targetVelocityBandwidthHz = nextValue
                            }

                            Text {
                                text: "推荐 " + root.viewModel.recommendedVelocityBandwidthHz.toFixed(1).replace(/\.0$/, "") + " Hz（3–80 Hz）"
                                color: root.theme.mutedText
                                font.pixelSize: 11
                            }

                            Item { Layout.fillWidth: true }
                        },

                        Text {
                            objectName: "calibrationEffect"
                            visible: root.viewModel.effectVisible
                            Layout.fillWidth: true
                            text: root.viewModel.effectText
                            color: root.theme.mutedText
                            font.pixelSize: 12
                            wrapMode: Text.WordWrap
                        },

                        RowLayout {
                            Layout.fillWidth: true
                            Layout.topMargin: 8
                            spacing: 8

                            PcButton {
                                objectName: "calibrationStart"
                                theme: root.theme
                                variant: "primary"
                                text: root.viewModel.startButtonText
                                enabled: root.viewModel.canStartCalibration
                                tooltipText: root.viewModel.readyText
                                onClicked: root.viewModel.requestRunCalibration()
                            }

                            PcButton {
                                objectName: "calibrationSkipStep"
                                theme: root.theme
                                visible: root.viewModel.canSkipStep
                                text: "跳过此步"
                                onClicked: root.viewModel.skipCurrentStep()
                            }

                            PcButton {
                                objectName: "calibrationNextStep"
                                theme: root.theme
                                visible: root.viewModel.nextStepIndex >= 0
                                text: root.viewModel.nextStepLabel
                                onClicked: root.viewModel.jumpToStep(root.viewModel.nextStepIndex)
                            }

                            PcButton {
                                objectName: "calibrationCancel"
                                theme: root.theme
                                text: "取消动作"
                                visible: root.viewModel.cancelVisible
                                onClicked: root.viewModel.requestCancel()
                            }

                            Item { Layout.fillWidth: true }
                        },

                        Text {
                            objectName: "muted"
                            Layout.fillWidth: true
                            text: root.viewModel.feedbackText
                            color: root.theme.mutedText
                            font.pixelSize: 12
                            elide: Text.ElideRight
                            visible: text.length > 0
                        }
                    ]
                }
            }

            // 底部保存与核对栏
            PcCard {
                theme: root.theme
                headerVisible: false
                padding: 14
                Layout.fillWidth: true

                cardContent: [
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10

                        Text {
                            text: "配置保存"
                            color: root.theme.panelText
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
                        }

                        Text {
                            Layout.fillWidth: true
                            text: root.viewModel.storageText
                            color: root.theme.mutedText
                            font.pixelSize: 12
                            wrapMode: Text.WordWrap
                        }

                        PcButton {
                            objectName: "calibrationVerify"
                            theme: root.theme
                            text: "重启读回核对"
                            visible: root.viewModel.verifyVisible
                            enabled: root.viewModel.canVerifyFlash
                            onClicked: root.viewModel.requestVerifyFlash()
                        }

                        PcButton {
                            objectName: "calibrationSave"
                            theme: root.theme
                            text: "保存到 Flash"
                            enabled: root.viewModel.canSaveFlash
                            onClicked: root.viewModel.requestSaveToFlash()
                        }
                    }
                ]
            }
        }
    }
}
