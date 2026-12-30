pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

ColumnLayout {
    id: root
    property ThemeManager theme: PcTheme
    required property WavePlotController controller
    property int editCursorIndex: -1
    property string editCursorText: ""
    // 图表单独占满窗口时通道表收起，读数和“清除游标”改放图下。
    property bool showReadouts: false

    spacing: 6

    Connections {
        target: root.controller
        function onCursorContextRequested(cursorIndex: int, timeSec: real, sx: real, sy: real): void {
            root.editCursorIndex = cursorIndex
            root.editCursorText = Number(timeSec).toFixed(9)
            cursorPopup.x = Math.max(8, Math.min(root.width - cursorPopup.width - 8, sx - root.mapToItem(null, 0, 0).x))
            cursorPopup.y = Math.max(8, Math.min(root.height - cursorPopup.height - 8, sy - root.mapToItem(null, 0, 0).y))
            cursorPopup.open()
        }
    }

    // 分轨波形区
    ColumnLayout {
        id: tracksCol
        Layout.fillWidth: true
        Layout.fillHeight: true
        spacing: root.controller.compact ? 6 : 10
        visible: root.controller.trackCount > 0

        Repeater {
            model: root.controller.trackCount
            delegate: GridLayout {
                id: trackRow
                required property int index
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumHeight: root.controller.compact || root.controller.showLegend
                                      ? (root.controller.trackCount >= 4 ? 72 : 96) : 168
                columns: 2
                columnSpacing: 6
                rowSpacing: 4

                // 分轨标题：左边写物理量和单位，右边是这张图里的通道。
                RowLayout {
                    visible: root.controller.showLegend
                    Layout.columnSpan: 2
                    Layout.fillWidth: true
                    Layout.leftMargin: 64
                    spacing: 12

                    Text {
                        text: root.controller.layoutRevision >= 0 ? root.controller.trackHeading(trackRow.index) : ""
                        color: root.theme.headingText
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                    }
                    Item { Layout.fillWidth: true }
                    Repeater {
                        model: root.controller.layoutRevision >= 0 ? root.controller.trackLegend(trackRow.index) : []
                        delegate: Row {
                            id: legItem
                            required property var modelData
                            spacing: 5
                            Rectangle {
                                anchors.verticalCenter: parent.verticalCenter
                                width: 14
                                height: 3
                                radius: 1.5
                                color: legItem.modelData.color
                            }
                            Text {
                                text: String(legItem.modelData.name)
                                color: root.theme.panelText
                                font.pixelSize: 13
                            }
                        }
                    }
                }

                // 左侧 Y 轴刻度与单轴缩放区
                Item {
                    id: yAxisStrip
                    objectName: "wavePlotYAxis-" + trackRow.index
                    Layout.fillHeight: true
                    Layout.preferredWidth: 58

                    Repeater {
                        model: root.controller.viewRevision >= 0 ? root.controller.trackYTicks(trackRow.index) : []
                        delegate: Text {
                            id: yTickLbl
                            required property var modelData
                            x: 0
                            width: yAxisStrip.width - 4
                            y: Math.max(2, Math.min(yAxisStrip.height - height - 2, (1.0 - Number(modelData.ratio)) * yAxisStrip.height - height / 2))
                            text: String(modelData.label)
                            color: root.theme.mutedText
                            font.family: "Consolas"
                            font.pixelSize: 11
                            horizontalAlignment: Text.AlignRight
                        }
                    }

                    Text {
                        visible: !root.controller.compact && !root.controller.showLegend
                        anchors.left: parent.left
                        anchors.top: parent.top
                        text: root.controller.layoutRevision >= 0 ? root.controller.trackUnit(trackRow.index) : ""
                        color: root.theme.mutedText
                        font.pixelSize: 11
                    }

                    WheelHandler {
                        id: waveYWheel
                        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                        onWheel: function(event): void {
                            if (root.controller.liveRunning || event.angleDelta.y === 0) return
                            var factor = Math.pow(1.25, -event.angleDelta.y / 120.0)
                            var yr = Math.max(0.0, Math.min(1.0, 1.0 - waveYWheel.point.position.y / Math.max(1.0, yAxisStrip.height)))
                            root.controller.zoomTrack(trackRow.index, 0.5, yr, factor, false, true)
                        }
                    }
                }

                // GPU 画布与轨内覆盖角标
                Item {
                    id: canvasWrap
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    GpuWaveTrackItem {
                        id: gpuTrack
                        anchors.fill: parent
                        controller: root.controller
                        trackIndex: trackRow.index
                    }

                    // 游标名牌，跟着竖线走。
                    Repeater {
                        model: root.controller.cursorMarks.length
                        delegate: Rectangle {
                            id: cursorTag
                            required property int index
                            // 清掉多出来的游标时，名牌会比数据晚一拍才移除。
                            readonly property var mark: root.controller.cursorMarks[index]
                                                        ?? ({ name: "", color: "transparent", time: NaN })
                            readonly property real ratio: (Number(mark.time) - root.controller.timeMin)
                                                          / (root.controller.timeMax - root.controller.timeMin)
                            visible: root.controller.showLegend && ratio >= 0 && ratio <= 1
                            x: Math.min(canvasWrap.width - width, ratio * canvasWrap.width)
                            anchors.bottom: canvasWrap.bottom
                            width: tagName.implicitWidth + 10
                            height: 17
                            color: cursorTag.mark.color
                            Text {
                                id: tagName
                                anchors.centerIn: parent
                                text: String(cursorTag.mark.name)
                                color: root.theme.plotCanvas
                                font.pixelSize: 12
                                font.weight: Font.Bold
                            }
                        }
                    }

                    // 左上角轨道名称徽标（带 2.5 px 轨道色标条）
                    Rectangle {
                        id: overlayTitleBox
                        readonly property string tText: root.controller.overlayRevision >= 0 ? root.controller.trackOverlayTitle(trackRow.index) : ""
                        visible: tText.length > 0
                        x: 8
                        y: 5
                        width: titleRow.implicitWidth + 14
                        height: titleRow.implicitHeight + 4
                        radius: 4
                        color: Qt.rgba(root.theme.surface.r, root.theme.surface.g, root.theme.surface.b, 0.86)
                        border.width: 1
                        border.color: root.theme.panelLine

                        Row {
                            id: titleRow
                            anchors.centerIn: parent
                            spacing: 5
                            Rectangle {
                                width: 3
                                height: 12
                                radius: 1.5
                                anchors.verticalCenter: parent.verticalCenter
                                color: root.controller.overlayRevision >= 0 ? root.controller.trackOverlayColor(trackRow.index) : root.theme.headingText
                            }
                            Text {
                                text: overlayTitleBox.tText
                                color: root.theme.headingText
                                font.pixelSize: 12
                                font.weight: Font.DemiBold
                            }
                        }
                    }

                    // 右上角实时数值徽标
                    Rectangle {
                        id: overlayValBox
                        readonly property string rText: root.controller.overlayRevision >= 0 ? root.controller.trackOverlayReadout(trackRow.index) : ""
                        visible: rText.length > 0
                        anchors.right: parent.right
                        anchors.rightMargin: 8
                        y: 5
                        width: valLbl.implicitWidth + 12
                        height: valLbl.implicitHeight + 4
                        radius: 4
                        color: Qt.rgba(root.theme.surface.r, root.theme.surface.g, root.theme.surface.b, 0.86)
                        border.width: 1
                        border.color: root.theme.panelLine

                        Text {
                            id: valLbl
                            anchors.centerIn: parent
                            text: overlayValBox.rText
                            color: root.controller.overlayRevision >= 0 ? root.controller.trackOverlayColor(trackRow.index) : root.theme.headingText
                            font.family: "Consolas"
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                        }
                    }
                }
            }
        }

        // 底部共享时间轴栏
        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            Item {
                Layout.preferredWidth: 58
                implicitHeight: 20
                Text {
                    anchors.right: parent.right
                    anchors.rightMargin: 4
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.controller.xUnitTitle
                    color: root.theme.mutedText
                    font.pixelSize: 11
                }
            }

            Item {
                id: xAxisStrip
                objectName: "wavePlotXAxis"
                Layout.fillWidth: true
                implicitHeight: 20

                Repeater {
                    model: root.controller.xTicks
                    delegate: Text {
                        id: xTickLbl
                        required property var modelData
                        x: Math.max(2, Math.min(xAxisStrip.width - width - 2, Number(modelData.ratio) * xAxisStrip.width - width / 2))
                        anchors.verticalCenter: parent.verticalCenter
                        text: String(modelData.label)
                        color: root.theme.mutedText
                        font.family: "Consolas"
                        font.pixelSize: 11
                    }
                }

                MouseArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.LeftButton
                    onWheel: function(wheel: var): void {
                        if (root.controller.liveRunning || wheel.angleDelta.y === 0) return
                        var factor = Math.pow(1.25, -wheel.angleDelta.y / 120.0)
                        var xr = Math.max(0.0, Math.min(1.0, wheel.x / Math.max(1.0, xAxisStrip.width)))
                        root.controller.zoomTrack(0, xr, 0.5, factor, true, false)
                    }
                    onDoubleClicked: function(mouse: var): void {
                        root.controller.handleXAxisDoubleClick(mouse.x, xAxisStrip.width, (mouse.modifiers & Qt.ShiftModifier) !== 0)
                    }
                }
            }
        }
    }

    component ReadoutText: Text {
        Layout.fillWidth: true
        Layout.preferredWidth: 1
        color: root.theme.panelText
        font.pixelSize: 13
        elide: Text.ElideRight
    }

    component ReadoutNumber: ReadoutText { font.family: "Consolas" }

    ColumnLayout {
        objectName: "waveReadouts"
        visible: root.showReadouts && (root.controller.hasCursors || root.controller.measurementSummary.length > 0)
        Layout.fillWidth: true
        Layout.fillHeight: false
        spacing: 4

        RowLayout {
            Layout.fillWidth: true
            spacing: 12
            Text {
                Layout.fillWidth: true
                text: root.controller.measurementSummary.length > 0
                      ? root.controller.measurementSummary
                      : root.controller.cursorSummary
                color: root.theme.headingText
                font.pixelSize: 13
                elide: Text.ElideRight
            }
            PcLink {
                objectName: "waveReadoutsClear"
                fontSize: 13
                text: "清除游标"
                onClicked: root.controller.clearCursors()
            }
        }

        ListView {
            id: readoutList
            visible: root.controller.hasCursors && count > 0
            Layout.fillWidth: true
            Layout.preferredHeight: 24 * Math.min(5, count + 1)
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            headerPositioning: ListView.OverlayHeader
            T.ScrollBar.vertical: T.ScrollBar {}
            model: root.controller.readouts

            header: Rectangle {
                z: 2
                width: readoutList.width
                height: 24
                color: root.theme.surface
                RowLayout {
                    anchors.fill: parent
                    spacing: 8
                    ReadoutText { text: "通道"; color: root.theme.mutedText }
                    ReadoutText { text: "记录"; color: root.theme.mutedText }
                    ReadoutNumber { text: "A"; color: root.theme.mutedText }
                    ReadoutNumber { text: "B"; color: root.theme.mutedText }
                    ReadoutNumber { text: "B − A"; color: root.theme.mutedText }
                }
            }
            delegate: Item {
                id: readoutRow
                required property var modelData
                width: readoutList.width
                height: 24
                RowLayout {
                    anchors.fill: parent
                    spacing: 8
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        spacing: 6
                        Rectangle { implicitWidth: 7; implicitHeight: 7; radius: 3.5; color: readoutRow.modelData.color }
                        ReadoutText { text: String(readoutRow.modelData.channel) }
                    }
                    ReadoutText { text: String(readoutRow.modelData.run); color: root.theme.mutedText }
                    ReadoutNumber { text: String(readoutRow.modelData.valA) }
                    ReadoutNumber { text: String(readoutRow.modelData.valB) }
                    ReadoutNumber { text: String(readoutRow.modelData.delta) }
                }
                Rectangle { width: parent.width; height: 1; color: root.theme.rowLine }
            }
        }
    }

    // 游标右键精确编辑弹窗
    T.Popup {
        id: cursorPopup
        implicitWidth: 240
        padding: 10
        modal: false
        focus: true
        background: Rectangle {
            radius: 7
            color: root.theme.surface
            border.width: 1
            border.color: root.theme.panelLine
        }
        contentItem: ColumnLayout {
            spacing: 8
            Text {
                text: "编辑游标 " + root.controller.cursorNameAt(root.editCursorIndex) + " (s)"
                color: root.theme.headingText
                font.pixelSize: 13
                font.weight: Font.DemiBold
            }
            PcTextField {
                Layout.fillWidth: true
                text: root.editCursorText
                fontFamily: "Consolas"
                onTextEdited: function(t: string): void { root.editCursorText = t }
                onAccepted: {
                    var v = Number(root.editCursorText)
                    if (Number.isFinite(v)) {
                        root.controller.setCursorAt(root.editCursorIndex, v)
                        cursorPopup.close()
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                PcButton {
                    variant: "danger"
                    text: "移除"
                    onClicked: {
                        root.controller.removeCursor(root.editCursorIndex)
                        cursorPopup.close()
                    }
                }
                Item { Layout.fillWidth: true }
                PcButton {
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
