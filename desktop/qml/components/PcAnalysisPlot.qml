pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

PcCard {
    id: root
    required property WaveAnalysisController controller
    property int editCursorIndex: -1
    property string editCursorText: ""

    readonly property var fftOptions: [16, 32, 64, 128, 256, 512, 1024, 2048, 4096]

    padding: 10

    Connections {
        target: root.controller
        function onCursorContextRequested(cursorIndex: int, pos: real, sx: real, sy: real): void {
            root.editCursorIndex = cursorIndex
            root.editCursorText = Number(pos).toFixed(9)
            cursorPopup.x = Math.max(8, Math.min(root.width - cursorPopup.width - 8, sx - root.mapToItem(null, 0, 0).x))
            cursorPopup.y = Math.max(8, Math.min(root.height - cursorPopup.height - 8, sy - root.mapToItem(null, 0, 0).y))
            cursorPopup.open()
        }
    }

    cardContent: [
        // 分析工具栏
        Flow {
            Layout.fillWidth: true
            spacing: 8

            RowLayout {
                spacing: 5
                Text { text: "单位"; color: root.theme.mutedText; font.pixelSize: 13 }
                PcComboBox {
                    theme: root.theme
                    implicitWidth: 112
                    model: {
                        var arr = []
                        var raw = root.controller.units
                        for (var i = 0; i < raw.length; ++i) {
                            arr.push(raw[i].length === 0 ? "无量纲" : raw[i])
                        }
                        return arr
                    }
                    currentIndex: root.controller.selectedUnitIndex
                    onActivated: function(idx: int): void { root.controller.selectedUnitIndex = idx }
                }
            }

            // 模式 0：条形图基准线
            RowLayout {
                visible: root.controller.mode === 0
                spacing: 5
                Text { text: "基准线"; color: root.theme.mutedText; font.pixelSize: 13 }
                PcSpinField {
                    theme: root.theme
                    implicitWidth: 108
                    value: root.controller.baselineValue
                    decimals: 4
                    stepSize: 0.1
                    onValueEdited: function(v: real): void { root.controller.baselineValue = v }
                }
            }

            // 模式 1：直方图参数
            RowLayout {
                visible: root.controller.mode === 1
                spacing: 6
                Text { text: "分箱数"; color: root.theme.mutedText; font.pixelSize: 13 }
                PcSpinField {
                    theme: root.theme
                    implicitWidth: 88
                    from: 2; to: 512; stepSize: 1; decimals: 0
                    value: root.controller.histogramBins
                    onValueEdited: function(v: real): void { root.controller.histogramBins = Math.round(v) }
                }
                PcCheckBox {
                    theme: root.theme
                    text: "按样点取范围"
                    checked: root.controller.histogramAutoRange
                    onToggled: root.controller.histogramAutoRange = checked
                }
                PcSpinField {
                    visible: !root.controller.histogramAutoRange
                    theme: root.theme
                    implicitWidth: 96
                    decimals: 4
                    value: root.controller.histogramLower
                    onValueEdited: function(v: real): void { root.controller.histogramLower = v }
                }
                Text { visible: !root.controller.histogramAutoRange; text: "～"; color: root.theme.mutedText }
                PcSpinField {
                    visible: !root.controller.histogramAutoRange
                    theme: root.theme
                    implicitWidth: 96
                    decimals: 4
                    value: root.controller.histogramUpper
                    onValueEdited: function(v: real): void { root.controller.histogramUpper = v }
                }
            }

            // 模式 2：频谱 FFT 点数
            RowLayout {
                visible: root.controller.mode === 2
                spacing: 5
                Text { text: "FFT 点数"; color: root.theme.mutedText; font.pixelSize: 13 }
                PcComboBox {
                    theme: root.theme
                    implicitWidth: 96
                    model: root.fftOptions
                    currentIndex: Math.max(0, root.fftOptions.indexOf(root.controller.fftCount))
                    onActivated: function(idx: int): void { root.controller.fftCount = root.fftOptions[idx] }
                }
            }

            PcButton {
                theme: root.theme
                text: "分析自动量程"
                onClicked: root.controller.resetView()
            }
        },

        // 图例
        Flow {
            visible: root.controller.hasPlot
            Layout.fillWidth: true
            spacing: 12
            Repeater {
                model: root.controller.legendItems
                delegate: RowLayout {
                    id: alg
                    required property var modelData
                    spacing: 5
                    Rectangle {
                        implicitWidth: 12; implicitHeight: 3; radius: 1.5
                        color: alg.modelData.color
                        opacity: alg.modelData.dashed ? 0.65 : 1.0
                    }
                    Text { text: String(alg.modelData.name); color: root.theme.panelText; font.pixelSize: 12 }
                }
            }
        },

        // 分析图画布区
        RowLayout {
            visible: root.controller.hasPlot
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 148
            spacing: 6

            Item {
                id: ayStrip
                Layout.fillHeight: true
                Layout.preferredWidth: 56

                Repeater {
                    model: root.controller.yTicks
                    delegate: Text {
                        required property var modelData
                        x: 0; width: ayStrip.width - 4
                        y: Math.max(0, Math.min(ayStrip.height - height, (1.0 - Number(modelData.ratio)) * ayStrip.height - height / 2))
                        text: String(modelData.label)
                        color: root.theme.mutedText
                        font.family: "Consolas"
                        font.pixelSize: 11
                        horizontalAlignment: Text.AlignRight
                    }
                }

                WheelHandler {
                    id: analysisYWheel
                    acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                    onWheel: function(event): void {
                        if (event.angleDelta.y === 0) return
                        var f = Math.pow(1.2, -event.angleDelta.y / 120.0)
                        var yr = Math.max(0.0, Math.min(1.0, 1.0 - analysisYWheel.point.position.y / Math.max(1.0, ayStrip.height)))
                        root.controller.zoom(0.5, yr, f, false, true)
                    }
                }
            }

            GpuAnalysisItem {
                Layout.fillWidth: true
                Layout.fillHeight: true
                controller: root.controller
            }
        },

        // 底部 X 轴刻度（或条形图标签）
        RowLayout {
            visible: root.controller.hasPlot
            Layout.fillWidth: true
            spacing: 6

            Text {
                Layout.preferredWidth: 56
                text: root.controller.yTitle
                color: root.theme.mutedText
                font.pixelSize: 11
                horizontalAlignment: Text.AlignRight
                elide: Text.ElideRight
            }

            Item {
                id: axStrip
                Layout.fillWidth: true
                implicitHeight: 20

                Repeater {
                    model: root.controller.mode === 0 ? root.controller.barLabels : root.controller.xTicks
                    delegate: Text {
                        required property var modelData
                        x: Math.max(0, Math.min(axStrip.width - width, Number(modelData.ratio) * axStrip.width - width / 2))
                        anchors.verticalCenter: parent.verticalCenter
                        text: root.controller.mode === 0
                              ? (String(modelData.name) + ": " + String(modelData.valueText))
                              : String(modelData.label)
                        color: root.controller.mode === 0 ? modelData.color : root.theme.mutedText
                        font.family: root.controller.mode === 0 ? "Microsoft YaHei UI" : "Consolas"
                        font.pixelSize: 11
                    }
                }

                MouseArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.LeftButton
                    onWheel: function(wheel: var): void {
                        if (root.controller.mode === 0 || wheel.angleDelta.y === 0) return
                        var f = Math.pow(1.2, -wheel.angleDelta.y / 120.0)
                        var xr = Math.max(0.0, Math.min(1.0, wheel.x / Math.max(1.0, axStrip.width)))
                        root.controller.zoom(xr, 0.5, f, true, false)
                    }
                    onDoubleClicked: function(mouse: var): void {
                        root.controller.handleDoubleClickX(mouse.x, axStrip.width, (mouse.modifiers & Qt.ShiftModifier) !== 0)
                    }
                }
            }

            Text {
                visible: root.controller.xTitle.length > 0
                text: root.controller.xTitle
                color: root.theme.mutedText
                font.pixelSize: 11
            }
        },

        Text {
            Layout.fillWidth: true
            text: root.controller.readout
            color: root.theme.mutedText
            font.pixelSize: 12
            elide: Text.ElideRight
        }
    ]

    T.Popup {
        id: cursorPopup
        width: 220
        padding: 10
        background: Rectangle {
            radius: 7
            color: root.theme.surface
            border.width: 1
            border.color: root.theme.panelLine
        }
        contentItem: ColumnLayout {
            spacing: 8
            Text { text: "编辑分析游标位置"; color: root.theme.headingText; font.pixelSize: 13; font.weight: Font.DemiBold }
            PcTextField {
                theme: root.theme
                Layout.fillWidth: true
                text: root.editCursorText
                fontFamily: "Consolas"
                onTextEdited: function(t: string): void { root.editCursorText = t }
            }
            RowLayout {
                Layout.fillWidth: true
                PcButton {
                    theme: root.theme
                    variant: "danger"
                    text: "移除"
                    onClicked: { root.controller.removeCursor(root.editCursorIndex); cursorPopup.close() }
                }
                Item { Layout.fillWidth: true }
                PcButton {
                    theme: root.theme
                    variant: "primary"
                    text: "设置"
                    onClicked: {
                        var v = Number(root.editCursorText)
                        if (Number.isFinite(v)) {
                            root.controller.setCursorAt(root.editCursorIndex, v)
                            cursorPopup.close()
                        }
                    }
                }
            }
        }
    }
}
