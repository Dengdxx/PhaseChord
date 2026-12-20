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

    readonly property bool narrow: width > 0 && width < 740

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
        dialogWidth: 420
        title: root.viewModel.pendingConfirmTitle
        closePolicy: T.Popup.NoAutoClose
        bodyContent: [
            Text {
                Layout.fillWidth: true
                text: root.viewModel.pendingConfirmMessage
                color: root.theme.panelText
                font.pixelSize: 14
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
        contentHeight: mainCol.implicitHeight + 20
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        T.ScrollBar.vertical: T.ScrollBar {}

        ColumnLayout {
            id: mainCol
            x: 16
            y: 10
            width: Math.max(240, root.width - 32)
            spacing: 10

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
                implicitHeight: faultRow.implicitHeight + 12
                radius: 8
                color: root.theme.statusDangerBg
                border.width: 1
                border.color: root.theme.statusDangerInk

                RowLayout {
                    id: faultRow
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 10
                    anchors.topMargin: 6
                    anchors.bottomMargin: 6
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

            // 左侧 4 项标定目录 + 右侧详情区
            GridLayout {
                Layout.fillWidth: true
                columns: root.narrow ? 1 : 2
                columnSpacing: 12
                rowSpacing: 10

                // 左侧目录卡
                PcCard {
                    theme: root.theme
                    headerVisible: false
                    padding: 12
                    Layout.fillWidth: root.narrow
                    Layout.preferredWidth: root.narrow ? -1 : Math.max(250, Math.min(320, mainCol.width * 0.29))
                    Layout.alignment: Qt.AlignTop

                    cardContent: [
                        Repeater {
                            model: root.viewModel.itemsModel

                            delegate: ColumnLayout {
                                id: itemEntry
                                required property var modelData
                                readonly property int itemIndex: Number(modelData.index)
                                readonly property bool selected: itemIndex === root.viewModel.selectedIndex
                                readonly property string dotTone: String(modelData.dotTone)
                                Layout.fillWidth: true
                                Layout.topMargin: (modelData.showGroupHeader && itemIndex > 0) ? 6 : 0
                                spacing: 4

                                Text {
                                    visible: Boolean(itemEntry.modelData.showGroupHeader)
                                    Layout.fillWidth: true
                                    text: String(itemEntry.modelData.group)
                                    color: root.theme.mutedText
                                    font.pixelSize: 12
                                }

                                T.AbstractButton {
                                    id: navBtn
                                    objectName: "calibration-" + String(itemEntry.modelData.action)
                                    Layout.fillWidth: true
                                    implicitHeight: Math.max(36, navRow.implicitHeight + 10)
                                    leftPadding: 10
                                    rightPadding: 10
                                    topPadding: 5
                                    bottomPadding: 5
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
                                               : (navBtn.hovered ? root.theme.controlHover : root.theme.surface)
                                        border.width: 1
                                        border.color: itemEntry.selected ? root.theme.focusColor : root.theme.panelLine
                                    }

                                    contentItem: RowLayout {
                                        id: navRow
                                        spacing: 8

                                        Rectangle {
                                            objectName: "calibrationItemDot"
                                            implicitWidth: 7
                                            implicitHeight: 7
                                            radius: 4
                                            color: itemEntry.dotTone === "done"
                                                   ? root.theme.statusSuccessInk
                                                   : (itemEntry.dotTone === "partial"
                                                      ? root.theme.statusWarningInk
                                                      : root.theme.subtleBackground)
                                            border.width: itemEntry.dotTone === "idle" ? 1 : 0
                                            border.color: root.theme.controlLine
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
                                            font.pixelSize: 12
                                            elide: Text.ElideRight
                                            Layout.maximumWidth: 170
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
                    padding: 16
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop

                    cardContent: [
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 10

                            Text {
                                text: root.viewModel.itemTitle
                                color: root.theme.titleText
                                font.pixelSize: 17
                                font.weight: Font.Bold
                            }

                            Item { Layout.fillWidth: true }

                            Text {
                                objectName: "calibrationReadyText"
                                text: root.viewModel.readyText
                                color: root.theme.mutedText
                                font.pixelSize: 13
                            }
                        },

                        Text {
                            Layout.fillWidth: true
                            text: root.viewModel.descriptionText
                            color: root.theme.panelText
                            font.pixelSize: 13
                            wrapMode: Text.WordWrap
                        },

                        Text {
                            Layout.topMargin: 4
                            text: "当前 RAM"
                            color: root.theme.panelText
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                        },

                        Rectangle {
                            Layout.fillWidth: true
                            implicitHeight: metricsRow.implicitHeight + 16
                            radius: 6
                            color: root.theme.subtleBackground
                            border.width: 1
                            border.color: root.theme.panelLine

                            RowLayout {
                                id: metricsRow
                                anchors.fill: parent
                                anchors.margins: 8
                                spacing: 12

                                Repeater {
                                    model: root.viewModel.metrics

                                    delegate: ColumnLayout {
                                        id: metricCol
                                        required property var modelData
                                        Layout.fillWidth: true
                                        spacing: 2

                                        Text {
                                            Layout.fillWidth: true
                                            text: String(metricCol.modelData.name)
                                            color: root.theme.mutedText
                                            font.pixelSize: 12
                                            elide: Text.ElideRight
                                        }

                                        Text {
                                            Layout.fillWidth: true
                                            text: String(metricCol.modelData.value)
                                            color: root.theme.panelText
                                            font.family: "Consolas"
                                            font.pixelSize: 14
                                            font.weight: Font.DemiBold
                                            elide: Text.ElideRight
                                        }
                                    }
                                }
                            }
                        },

                        // 256 点补偿表曲线（仅换相/齿槽项可见且启用）
                        ColumnLayout {
                            visible: root.viewModel.showCurve
                            Layout.fillWidth: true
                            Layout.topMargin: 4
                            spacing: 4

                            RowLayout {
                                Layout.fillWidth: true

                                Text {
                                    text: root.viewModel.curveEncoder ? "角度校正量 / °" : "补偿电流 / mA"
                                    color: root.theme.panelText
                                    font.pixelSize: 12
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
                                    Layout.preferredHeight: 116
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

                                Text {
                                    text: "0°"
                                    color: root.theme.mutedText
                                    font.family: "Consolas"
                                    font.pixelSize: 11
                                }
                                Item { Layout.fillWidth: true }
                                Text {
                                    text: "90°"
                                    color: root.theme.mutedText
                                    font.family: "Consolas"
                                    font.pixelSize: 11
                                }
                                Item { Layout.fillWidth: true }
                                Text {
                                    text: "180°"
                                    color: root.theme.mutedText
                                    font.family: "Consolas"
                                    font.pixelSize: 11
                                }
                                Item { Layout.fillWidth: true }
                                Text {
                                    text: "270°"
                                    color: root.theme.mutedText
                                    font.family: "Consolas"
                                    font.pixelSize: 11
                                }
                                Item { Layout.fillWidth: true }
                                Text {
                                    text: "360°"
                                    color: root.theme.mutedText
                                    font.family: "Consolas"
                                    font.pixelSize: 11
                                }
                            }
                        },

                        Rectangle {
                            objectName: "calibrationCurveEmpty"
                            visible: root.viewModel.showCurveEmpty
                            Layout.fillWidth: true
                            implicitHeight: emptyCurveText.implicitHeight + 20
                            radius: 6
                            color: root.theme.subtleBackground
                            border.width: 1
                            border.color: root.theme.panelLine

                            Text {
                                id: emptyCurveText
                                anchors.fill: parent
                                anchors.leftMargin: 12
                                anchors.rightMargin: 12
                                anchors.topMargin: 10
                                anchors.bottomMargin: 10
                                text: "256 点表尚未启用或读回 · 执行标定或读取 RAM 后显示曲线"
                                color: root.theme.mutedText
                                font.pixelSize: 13
                                wrapMode: Text.WordWrap
                            }
                        },

                        Text {
                            Layout.topMargin: 6
                            text: "执行条件"
                            color: root.theme.panelText
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                        },

                        Text {
                            Layout.fillWidth: true
                            text: root.viewModel.setupText
                            color: root.theme.panelText
                            font.pixelSize: 13
                            wrapMode: Text.WordWrap
                        },

                        PcCheckBox {
                            id: encoderTableCheck
                            objectName: "calibrationEncoderTable"
                            theme: root.theme
                            visible: root.viewModel.encoderTableVisible
                            enabled: root.viewModel.encoderTableEnabled
                            text: "生成并启用编码器误差表"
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

                        Text {
                            objectName: "calibrationEffect"
                            visible: root.viewModel.effectVisible
                            Layout.fillWidth: true
                            text: root.viewModel.effectText
                            color: root.theme.mutedText
                            font.pixelSize: 13
                            wrapMode: Text.WordWrap
                        },

                        RowLayout {
                            Layout.fillWidth: true
                            Layout.topMargin: 4
                            spacing: 8

                            PcButton {
                                objectName: "calibrationStart"
                                theme: root.theme
                                variant: "primary"
                                text: "开始标定"
                                enabled: root.viewModel.canStartCalibration
                                tooltipText: root.viewModel.readyText
                                onClicked: root.viewModel.requestRunCalibration()
                            }

                            PcButton {
                                objectName: "calibrationEncoderRefine"
                                theme: root.theme
                                text: "高阶滑行精修"
                                visible: root.viewModel.encoderRefineVisible
                                enabled: root.viewModel.canStartEncoderRefine
                                tooltipText: root.viewModel.encoderRefineReadyText
                                onClicked: root.viewModel.requestRunEncoderRefine()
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
                padding: 12
                Layout.fillWidth: true

                cardContent: [
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10

                        Text {
                            text: "配置保存"
                            color: root.theme.panelText
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                        }

                        Text {
                            Layout.fillWidth: true
                            text: root.viewModel.storageText
                            color: root.theme.mutedText
                            font.pixelSize: 13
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
