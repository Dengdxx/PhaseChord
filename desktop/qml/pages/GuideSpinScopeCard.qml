pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

PcCard {
    id: root
    required property GuideSpinViewModel viewModel
    property bool narrow: false
    property real hintMaxWidth: width

    component SwatchLegendItem: RowLayout {
        id: legItem
        property string labelText: ""
        property color lineColor: root.theme.primary
        property bool dashed: false
        property bool errorStyle: false
        property string tooltipText: ""
        spacing: 4

        T.ToolTip.visible: legHover.hovered && legItem.tooltipText.length > 0
        T.ToolTip.text: legItem.tooltipText
        T.ToolTip.delay: 350

        HoverHandler { id: legHover }

        Canvas {
            id: swatchCanvas
            implicitWidth: 16
            implicitHeight: 10
            onPaint: {
                const ctx = getContext("2d")
                ctx.reset()
                ctx.strokeStyle = legItem.lineColor
                ctx.lineWidth = 1.8
                ctx.lineCap = "round"
                if (legItem.dashed) ctx.setLineDash([4, 3])
                ctx.beginPath()
                ctx.moveTo(1, 5)
                ctx.lineTo(15, 5)
                ctx.stroke()
            }
            Connections {
                target: legItem
                function onLineColorChanged(): void { swatchCanvas.requestPaint() }
            }
        }

        Text {
            objectName: legItem.errorStyle ? "spinLegendErrorText" : "spinLegendText"
            text: legItem.labelText
            color: legItem.errorStyle ? legItem.lineColor : root.theme.mutedText
            font.pixelSize: 11
        }
    }

    /** 三条波形还看得清的最小高度，窗口更矮时由所在页面滚动。 */
    readonly property real minimumHeight: implicitHeight - waveCanvas.Layout.preferredHeight + waveCanvas.Layout.minimumHeight

    objectName: "spinScopeCard"
    headerVisible: false
    padding: 0
    contentSpacing: 0
    Layout.fillWidth: true
    Layout.fillHeight: !root.narrow

    cardContent: [
        NativeFileDialog {
            id: scopeExportDialog
            title: "导出试转遥测 CSV"
            mode: NativeFileDialog.SaveFile
            defaultSuffix: "csv"
            nameFilters: ["波形 CSV (*.csv)", "所有文件 (*)"]
            onAccepted: root.viewModel.exportScopeCsvUrl(selectedFile)
        },

        // 示波器头栏
        GridLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 10
            Layout.rightMargin: 10
            Layout.topMargin: 6
            Layout.bottomMargin: 4
            columns: root.width < 650 ? 1 : 2
            columnSpacing: 8
            rowSpacing: 4

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Rectangle {
                    objectName: "spinLiveDot"
                    implicitWidth: 7
                    implicitHeight: 7
                    radius: 4
                    color: root.viewModel.liveDotActive
                           ? root.viewModel.liveDotColor
                           : root.theme.mutedText
                }

                Text {
                    text: root.viewModel.scopeTitle
                    color: root.theme.panelText
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                }

                Text {
                    Layout.fillWidth: true
                    text: root.viewModel.scopeSampleText
                    color: root.theme.mutedText
                    font.pixelSize: 11
                    elide: Text.ElideRight
                }
            }

            RowLayout {
                Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
                spacing: 4

                RowLayout {
                    spacing: 4

                    T.ToolTip.visible: streamRateHover.hovered
                    T.ToolTip.delay: 350
                    T.ToolTip.text: root.viewModel.streamRateTooltip

                    HoverHandler { id: streamRateHover }

                    Text {
                        text: "遥测"
                        color: root.theme.mutedText
                        font.pixelSize: 11
                    }

                    PcSpinField {
                        id: streamRateSpin
                        objectName: "spinStreamRateSpin"
                        implicitWidth: 78
                        Layout.preferredWidth: 78
                        Layout.minimumWidth: 78
                        implicitHeight: 26
                        from: 1
                        to: 500
                        stepSize: 50
                        decimals: 0
                        naturalDecimals: false
                        showButtons: false
                        suffix: "Hz"
                        accessibleName: "遥测推流频率"
                        enabled: root.viewModel.canEditStreamRate
                        onValueEdited: function(v: double): void {
                            root.viewModel.setStreamRateHz(Math.round(v))
                        }

                        Binding {
                            target: streamRateSpin
                            property: "value"
                            value: root.viewModel.streamRateHz
                            restoreMode: Binding.RestoreNone
                        }
                    }
                }

                PcButton { objectName: "spinRefWin5"; variant: "miniSeg"; text: "5s"; checkable: true; checked: root.viewModel.scopeWindowSec === 5; activeState: checked; onClicked: root.viewModel.setScopeWindowSec(5) }
                PcButton { objectName: "spinRefWin10"; variant: "miniSeg"; text: "10s"; checkable: true; checked: root.viewModel.scopeWindowSec === 10; activeState: checked; onClicked: root.viewModel.setScopeWindowSec(10) }
                PcButton { objectName: "spinRefWin30"; variant: "miniSeg"; text: "30s"; checkable: true; checked: root.viewModel.scopeWindowSec === 30; activeState: checked; onClicked: root.viewModel.setScopeWindowSec(30) }

                PcButton { objectName: "spinScopeRefBtn"; variant: "miniSeg"; text: "参考线"; checkable: true; checked: root.viewModel.showRefTraces; activeState: checked; onClicked: root.viewModel.setShowRefTraces(!root.viewModel.showRefTraces) }
                PcButton { objectName: "spinScopeFreezeBtn"; variant: "miniSeg"; text: root.viewModel.scopeFrozen ? "继续" : "定格"; checkable: true; checked: root.viewModel.scopeFrozen; activeState: checked; enabled: root.viewModel.canFreeze; onClicked: root.viewModel.setScopeFrozen(!root.viewModel.scopeFrozen) }
                PcButton { objectName: "spinScopeResetBtn"; variant: "miniSeg"; text: "复位"; enabled: root.viewModel.canResetScopeView; tooltipText: "一键复位全部波形的缩放和位置（保留已采集样点与游标）"; onClicked: root.viewModel.resetScopeView() }
                PcButton { objectName: "spinScopeExportBtn"; variant: "miniSeg"; text: "导出"; enabled: root.viewModel.canExportScope; tooltipText: "将内存中的遥测波形导出为 CSV（可在波形分析页直接打开）"; onClicked: scopeExportDialog.open() }
                PcButton { objectName: "spinScopeClearBtn"; variant: "miniSeg"; text: "清空"; enabled: root.viewModel.canClearScope; onClicked: root.viewModel.clearScopeTrace() }
            }
        },

        // 阻抗实时链路与力矩条
        Rectangle {
            objectName: "spinImpFeedbackBar"
            visible: root.viewModel.showImpFeedbackBar
            Layout.fillWidth: true
            implicitHeight: impFbFlow.implicitHeight + 8
            color: root.theme.subtleBackground

            Flow {
                id: impFbFlow
                anchors.fill: parent
                anchors.leftMargin: 12; anchors.rightMargin: 12
                anchors.topMargin: 4; anchors.bottomMargin: 4
                spacing: 6

                Text { text: root.viewModel.impFbTransport; color: root.theme.panelText; font.family: "Consolas"; font.pixelSize: 11 }
                PcBadge { text: root.viewModel.impFbAcceptText; tone: root.viewModel.impFbAcceptTone; fontSize: 11 }
                PcBadge { text: root.viewModel.impFbQText; tone: root.viewModel.impFbQTone; fontSize: 11 }
                PcBadge { text: root.viewModel.impFbWText; tone: root.viewModel.impFbWTone; fontSize: 11 }
                PcBadge { text: root.viewModel.impFbIqText; tone: root.viewModel.impFbIqTone; fontSize: 11 }
                Text { text: root.viewModel.impFbTorqueText; color: root.theme.panelText; font.family: "Consolas"; font.pixelSize: 11 }
            }
        },

        // 曲线跟踪误差指标栏
        Rectangle {
            objectName: "spinRefMetricsBar"
            visible: root.viewModel.showCurveMetricsBar
            Layout.fillWidth: true
            implicitHeight: refMetRow.implicitHeight + 6
            color: root.theme.subtleBackground

            RowLayout {
                id: refMetRow
                anchors.fill: parent
                anchors.leftMargin: 10; anchors.rightMargin: 10
                anchors.topMargin: 3; anchors.bottomMargin: 3
                spacing: 8

                Flow {
                    Layout.fillWidth: true
                    spacing: 6

                    Text { text: root.viewModel.refTagText; color: root.theme.panelText; font.pixelSize: 11; font.weight: Font.DemiBold }
                    PcBadge { text: "触及限幅"; tone: "warn"; visible: root.viewModel.refSatVisible; fontSize: 11 }
                    Text { text: root.viewModel.refPeakText; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                    Text { text: root.viewModel.refRmsText; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                    Text { visible: root.viewModel.refIsSine; text: root.viewModel.refLagText; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                    Text { visible: root.viewModel.refIsSine; text: root.viewModel.refAmpText; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                }

                PcButton {
                    objectName: "spinScopeErrBtn"
                    variant: "miniSeg"
                    text: "误差轨"
                    checkable: true
                    checked: root.viewModel.showErrorTrack
                    activeState: checked
                    onClicked: root.viewModel.setShowErrorTrack(!root.viewModel.showErrorTrack)
                }
            }
        },

        // GPU 示波画布 + 离线引导浮层
        Item {
            id: waveCanvas
            Layout.fillWidth: true
            Layout.fillHeight: !root.narrow
            Layout.minimumHeight: Math.max(328, wavePlot.implicitHeight)
            Layout.preferredHeight: root.viewModel.scopePlot.compact ? Math.max(wavePlot.implicitHeight, root.narrow ? 340 : ((root.viewModel.showCurveMetricsBar || root.viewModel.showImpFeedbackBar) ? 372 : 412)) : Math.max(420, wavePlot.implicitHeight)

            PcWavePlot {
                id: wavePlot
                objectName: "spinWavePlot"
                anchors.fill: parent
                controller: root.viewModel.scopePlot
            }

            Rectangle {
                objectName: "spinScopeOfflineHint"
                visible: root.viewModel.showOfflineHint
                anchors.centerIn: parent
                width: Math.min(parent.width - 32, offlineText.implicitWidth + 24)
                height: offlineText.implicitHeight + 16
                radius: 8
                color: root.theme.surface
                border.width: 1
                border.color: root.theme.panelLine
                opacity: 0.92

                Text {
                    id: offlineText
                    anchors.centerIn: parent
                    width: Math.min(360, root.hintMaxWidth - 64)
                    text: "未连接设备 · 请连接串口 / CAN 或切换到「模拟」显示波形与目标预览"
                    color: root.theme.mutedText
                    font.pixelSize: 13
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                }
            }
        },

        // 示波器底栏（进度文本、图例、限流标识）
        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 10
            Layout.rightMargin: 10
            Layout.topMargin: 4
            Layout.bottomMargin: 6
            spacing: 8

            Text {
                Layout.fillWidth: true
                text: root.viewModel.progressText
                color: root.theme.mutedText
                font.pixelSize: 11
                elide: Text.ElideRight
            }

            RowLayout {
                objectName: "spinScopeLegend"
                spacing: 6
                SwatchLegendItem { labelText: "电流"; lineColor: root.viewModel.legendColor0 }
                SwatchLegendItem { labelText: "转速"; lineColor: root.viewModel.legendColor1 }
                SwatchLegendItem { labelText: "位置"; lineColor: root.viewModel.legendColor2 }
                SwatchLegendItem { labelText: "参考"; lineColor: root.viewModel.legendColor3; dashed: true; tooltipText: "虚线表示设定参考或目标轨迹" }
                SwatchLegendItem { visible: root.viewModel.showErrLegend; labelText: "误差"; lineColor: root.viewModel.legendColor4; errorStyle: true }
            }

            Text {
                text: root.viewModel.limitMetaText
                color: root.theme.mutedText
                font.family: "Consolas"
                font.pixelSize: 11
            }
        }
    ]
}
