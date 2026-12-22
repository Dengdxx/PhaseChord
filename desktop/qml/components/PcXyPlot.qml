pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import PhaseChord

ColumnLayout {
    id: root
    property ThemeManager theme: PcTheme
    required property WaveXyController controller

    spacing: 8

    Repeater {
        model: root.controller.subplotCount
        delegate: PcCard {
            id: spCard
            required property int index
            padding: 10
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: root.controller.compact ? 176 : 250

            cardContent: [
                // 图例
                Flow {
                    Layout.fillWidth: true
                    spacing: 12
                    Repeater {
                        model: root.controller.layoutRevision >= 0 ? root.controller.subplotLegend(spCard.index) : []
                        delegate: RowLayout {
                            id: lg
                            required property var modelData
                            spacing: 5
                            Rectangle {
                                implicitWidth: 14; implicitHeight: 3; radius: 1.5
                                color: lg.modelData.color
                                opacity: lg.modelData.dashed ? 0.65 : 1.0
                            }
                            Text {
                                text: String(lg.modelData.name)
                                color: root.theme.panelText
                                font.pixelSize: 12
                            }
                        }
                    }
                },

                RowLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 6

                    Item {
                        id: yStrip
                        objectName: "xyPlotYAxis-" + spCard.index
                        Layout.fillHeight: true
                        Layout.preferredWidth: 56

                        Repeater {
                            model: root.controller.viewRevision >= 0 ? root.controller.subplotYTicks(spCard.index) : []
                            delegate: Text {
                                required property var modelData
                                x: 0; width: yStrip.width - 4
                                y: Math.max(0, Math.min(yStrip.height - height, (1.0 - Number(modelData.ratio)) * yStrip.height - height / 2))
                                text: String(modelData.label)
                                color: root.theme.mutedText
                                font.family: "Consolas"
                                font.pixelSize: 11
                                horizontalAlignment: Text.AlignRight
                            }
                        }

                        WheelHandler {
                            id: xyYWheel
                            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                            onWheel: function(event): void {
                                if (event.angleDelta.y === 0) return
                                var f = Math.pow(1.2, -event.angleDelta.y / 120.0)
                                var yr = Math.max(0.0, Math.min(1.0, 1.0 - xyYWheel.point.position.y / Math.max(1.0, yStrip.height)))
                                root.controller.zoomSubplot(spCard.index, 0.5, yr, f, false, true)
                            }
                        }
                    }

                    GpuXySubplotItem {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        controller: root.controller
                        subplotIndex: spCard.index
                    }
                },

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6
                    Text {
                        Layout.preferredWidth: 56
                        text: root.controller.layoutRevision >= 0 ? root.controller.subplotYTitle(spCard.index) : ""
                        color: root.theme.mutedText
                        font.pixelSize: 11
                        elide: Text.ElideRight
                        horizontalAlignment: Text.AlignRight
                    }
                    Item {
                        id: xStrip
                        objectName: "xyPlotXAxis-" + spCard.index
                        Layout.fillWidth: true
                        implicitHeight: 20

                        Repeater {
                            model: root.controller.viewRevision >= 0 ? root.controller.subplotXTicks(spCard.index) : []
                            delegate: Text {
                                required property var modelData
                                x: Math.max(0, Math.min(xStrip.width - width, Number(modelData.ratio) * xStrip.width - width / 2))
                                anchors.verticalCenter: parent.verticalCenter
                                text: String(modelData.label)
                                color: root.theme.mutedText
                                font.family: "Consolas"
                                font.pixelSize: 11
                            }
                        }

                        WheelHandler {
                            id: xyXWheel
                            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                            onWheel: function(event): void {
                                if (event.angleDelta.y === 0) return
                                var f = Math.pow(1.2, -event.angleDelta.y / 120.0)
                                var xr = Math.max(0.0, Math.min(1.0, xyXWheel.point.position.x / Math.max(1.0, xStrip.width)))
                                root.controller.zoomSubplot(spCard.index, xr, 0.5, f, true, false)
                            }
                        }
                    }
                    Text {
                        text: root.controller.layoutRevision >= 0 ? root.controller.subplotXTitle(spCard.index) : ""
                        color: root.theme.mutedText
                        font.pixelSize: 11
                    }
                }
            ]
        }
    }

    Text {
        Layout.fillWidth: true
        text: root.controller.measurementSummary
        color: root.theme.mutedText
        font.pixelSize: 13
        elide: Text.ElideRight
    }
}
