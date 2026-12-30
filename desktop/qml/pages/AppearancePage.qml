pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

// 外观页：左边选一个颜色来调，右边马上看到整套界面的样子，点应用才生效。
Item {
    id: root
    objectName: "appearancePage"
    property ThemeManager theme: PcTheme
    required property AppearanceEditorModel model

    readonly property bool stacked: width > 0 && width < 860
    readonly property real hue: model.activeHue / 360
    readonly property real saturation: model.activeSaturation / 255
    readonly property real brightness: model.activeValue / 255

    // 沿一个分量走一遍，取七个等距颜色做滑块槽底。
    function sweep(colorAt: var): var {
        return [0, 1, 2, 3, 4, 5, 6].map(step => colorAt(step / 6))
    }

    Keys.onEscapePressed: function(event): void {
        if (root.model.canUndo) {
            root.model.undo()
            event.accepted = true
        }
    }

    component Channel: RowLayout {
        id: channel
        property string label: ""
        property int amount: 0
        property int readout: 0
        property alias to: slider.to
        property alias trackColors: slider.trackColors
        property alias sliderName: slider.objectName
        signal moved(int next)

        Layout.fillWidth: true
        spacing: 10
        Text {
            Layout.preferredWidth: 46
            text: channel.label
            color: root.theme.panelText
            font.pixelSize: 14
        }
        PcSlider {
            id: slider
            Layout.fillWidth: true
            Accessible.name: root.model.activeRoleLabel + channel.label
            from: 0
            to: 255
            stepSize: 1
            onMoved: channel.moved(Math.round(value))
            Binding on value {
                value: channel.amount
                when: !slider.pressed
                restoreMode: Binding.RestoreNone
            }
        }
        Text {
            Layout.preferredWidth: 32
            horizontalAlignment: Text.AlignRight
            text: channel.readout
            color: root.theme.panelText
            font.family: "Consolas"
            font.pixelSize: 14
        }
    }

    Flickable {
        id: scroll
        anchors.fill: parent
        contentWidth: width
        contentHeight: Math.max(height, page.implicitHeight + 24)
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        T.ScrollBar.vertical: T.ScrollBar {}

        GridLayout {
            id: page
            x: 12
            y: 12
            width: scroll.width - 24
            height: scroll.contentHeight - 24
            columns: root.stacked ? 1 : 2
            columnSpacing: 12
            rowSpacing: 12

            // ── 配色 ──────────────────────────────────────────────────────
            PcCard {
                objectName: "appearanceEditor"
                padding: 18
                contentSpacing: 14
                Layout.fillWidth: root.stacked
                Layout.preferredWidth: root.stacked ? -1 : 400
                Layout.fillHeight: !root.stacked

                cardContent: [
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Text {
                            Layout.fillWidth: true
                            text: "界面配色"
                            color: root.theme.titleText
                            font.pixelSize: 20
                            font.weight: Font.Bold
                        }
                        Text {
                            text: "和谐"
                            color: root.theme.mutedText
                            font.pixelSize: 14
                        }
                        PcComboBox {
                            objectName: "appearanceHarmony"
                            Accessible.name: "色彩和谐"
                            implicitWidth: 132
                            implicitHeight: 32
                            model: root.model.harmonyLabels
                            onActivated: function(index: int): void { root.model.setHarmonyMode(index) }
                            Binding on currentIndex { value: root.model.harmonyMode }
                        }
                        PcButton {
                            objectName: "appearanceRandom"
                            text: "随机"
                            Accessible.name: "随机配色"
                            onClicked: root.model.randomize()
                        }
                    },

                    RowLayout {
                        objectName: "appearanceColorPicker"
                        Layout.fillWidth: true
                        spacing: 16

                        ColorWheelItem {
                            objectName: "appearanceWheel"
                            Layout.preferredWidth: 204
                            Layout.preferredHeight: 204
                            colors: root.model.roleColors
                            activeIndex: root.model.activeRole
                            linkedHues: root.model.harmonyMode === AppearanceEditorModel.Custom && root.model.linkHues
                            hueAnchor: root.model.hueAnchor
                            borderColor: root.theme.panelLine
                            focusColor: root.theme.focusColor
                            onActiveIndexChanged: root.model.selectRole(activeIndex)
                            onColorsEdited: function(colors: var, harmonyRotation: bool): void {
                                root.model.applyWheelColors(colors, harmonyRotation)
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 4
                            Repeater {
                                model: 4
                                delegate: T.AbstractButton {
                                    id: roleButton
                                    required property int index
                                    readonly property bool active: root.model.activeRole === index
                                    objectName: "appearanceRole" + index
                                    Layout.fillWidth: true
                                    implicitHeight: 42
                                    leftPadding: 10
                                    rightPadding: 6
                                    focusPolicy: Qt.StrongFocus
                                    hoverEnabled: true
                                    Accessible.name: "调整" + root.model.roleLabels[index]
                                    onClicked: root.model.selectRole(index)

                                    background: Rectangle {
                                        radius: 6
                                        color: roleButton.active ? root.theme.selectionBackground
                                             : (roleButton.hovered ? root.theme.controlHover : "transparent")
                                        border.width: roleButton.visualFocus ? 2 : 0
                                        border.color: root.theme.focusColor
                                    }
                                    contentItem: RowLayout {
                                        spacing: 10
                                        Rectangle {
                                            objectName: "appearanceSwatch"
                                            implicitWidth: 24
                                            implicitHeight: 24
                                            radius: 5
                                            color: root.model.roleColors[roleButton.index]
                                            border.width: 1
                                            border.color: root.theme.controlLine
                                        }
                                        Column {
                                            Layout.fillWidth: true
                                            Text {
                                                text: (roleButton.index + 1) + ". " + root.model.roleLabels[roleButton.index]
                                                color: roleButton.active ? root.theme.selectionText : root.theme.panelText
                                                font.pixelSize: 14
                                                font.weight: roleButton.active ? Font.Bold : Font.Normal
                                            }
                                            Text {
                                                objectName: "appearanceRoleHex" + roleButton.index
                                                text: String(root.model.roleHexes[roleButton.index])
                                                color: roleButton.active ? root.theme.selectionText : root.theme.mutedText
                                                font.family: "Consolas"
                                                font.pixelSize: 12
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    },

                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: editColumn.implicitHeight + 24
                        radius: 6
                        color: root.theme.subtleBackground

                        ColumnLayout {
                            id: editColumn
                            anchors.fill: parent
                            anchors.margins: 12
                            anchors.leftMargin: 16
                            anchors.rightMargin: 16
                            spacing: 8

                            RowLayout {
                                Layout.fillWidth: true
                                Text {
                                    Layout.fillWidth: true
                                    text: root.model.activeRoleLabel
                                    color: root.theme.headingText
                                    font.pixelSize: 14
                                    font.weight: Font.DemiBold
                                }
                                PcTextField {
                                    objectName: "appearanceHex"
                                    implicitWidth: 100
                                    implicitHeight: 32
                                    fontFamily: "Consolas"
                                    maximumLength: 7
                                    accessibleName: root.model.activeRoleLabel + "色值"
                                    onTextEdited: function(text: string): void { root.model.setRoleHex(root.model.activeRole, text) }
                                    onEditingFinished: root.model.normalizeRoleHex(root.model.activeRole)
                                    Binding on text { value: String(root.model.roleHexes[root.model.activeRole]) }
                                }
                            }

                            Channel {
                                sliderName: "appearanceHue"
                                label: "色相"
                                to: 359
                                amount: root.model.activeHue
                                readout: root.model.activeHue
                                trackColors: root.sweep(part => Qt.hsva(part, 1, 1, 1))
                                onMoved: function(next: int): void { root.model.setActiveHue(next) }
                            }
                            Channel {
                                sliderName: "appearanceSaturation"
                                label: "饱和度"
                                amount: root.model.activeSaturation
                                readout: Math.round(root.saturation * 100)
                                trackColors: root.sweep(part => Qt.hsva(root.hue, part, root.brightness, 1))
                                onMoved: function(next: int): void { root.model.setActiveSaturation(next) }
                            }
                            Channel {
                                sliderName: "appearanceValue"
                                label: "明度"
                                amount: root.model.activeValue
                                readout: Math.round(root.brightness * 100)
                                trackColors: root.sweep(part => Qt.hsva(root.hue, root.saturation, part, 1))
                                onMoved: function(next: int): void { root.model.setActiveValue(next) }
                            }

                            RowLayout {
                                objectName: "appearanceTones"
                                Layout.fillWidth: true
                                Layout.topMargin: 2
                                spacing: 4
                                Repeater {
                                    model: 7
                                    delegate: T.AbstractButton {
                                        id: toneButton
                                        required property int index
                                        readonly property bool selected: root.model.selectedTone === index
                                        readonly property color tone: root.model.toneColors[index]
                                        objectName: "appearanceTone" + index
                                        Layout.fillWidth: true
                                        Layout.preferredWidth: 1
                                        implicitHeight: 24
                                        focusPolicy: Qt.StrongFocus
                                        Accessible.name: "同色深浅第 " + (index + 1) + " 级"
                                        onClicked: root.model.selectTone(index)
                                        background: Rectangle {
                                            radius: 4
                                            color: toneButton.tone
                                            border.width: toneButton.visualFocus ? 2 : 1
                                            border.color: toneButton.visualFocus ? root.theme.focusColor
                                                        : toneButton.selected ? root.theme.headingText : root.theme.controlLine
                                        }
                                        contentItem: Text {
                                            text: toneButton.selected ? "✓" : ""
                                            color: toneButton.tone.hslLightness > 0.55 ? "#000000" : "#ffffff"
                                            font.pixelSize: 13
                                            font.weight: Font.Bold
                                            horizontalAlignment: Text.AlignHCenter
                                            verticalAlignment: Text.AlignVCenter
                                        }
                                    }
                                }
                            }

                            PcCheckBox {
                                objectName: "appearanceLinkHues"
                                visible: root.model.harmonyMode === AppearanceEditorModel.Custom
                                text: "转动色轮时，四个颜色一起转"
                                onToggled: root.model.setLinkHues(checked)
                                Binding on checked { value: root.model.linkHues }
                            }
                        }
                    },

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4
                        Text {
                            objectName: "appearanceFeedback"
                            Layout.fillWidth: true
                            text: root.model.verdictText
                            color: root.model.verdictOk ? root.theme.statusSuccessInk : root.theme.statusDangerInk
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                            wrapMode: Text.WordWrap
                        }
                        Text {
                            Layout.fillWidth: true
                            text: root.model.verdictDetail
                            color: root.theme.mutedText
                            font.pixelSize: 13
                            wrapMode: Text.WordWrap
                        }
                    },

                    Item { Layout.fillHeight: true },

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        PcButton {
                            objectName: "appearanceReset"
                            text: "恢复默认"
                            enabled: root.model.canReset
                            onClicked: root.model.resetDefault()
                        }
                        PcButton {
                            objectName: "appearanceUndo"
                            text: "撤销更改"
                            enabled: root.model.canUndo
                            onClicked: root.model.undo()
                        }
                        Item { Layout.fillWidth: true }
                        PcButton {
                            objectName: "appearanceApply"
                            variant: "primary"
                            implicitWidth: 72
                            implicitHeight: 38
                            text: "应用"
                            enabled: root.model.canApply
                            onClicked: root.model.apply()
                        }
                    }
                ]
            }

            // ── 实时预览：只跟草稿走，不影响正在用的界面 ──────────────────
            PcCard {
                padding: 18
                contentSpacing: 12
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumHeight: 460

                cardContent: [
                    Text {
                        text: "实时预览"
                        color: root.theme.headingText
                        font.pixelSize: 15
                        font.weight: Font.Bold
                    },

                    Rectangle {
                        id: preview
                        objectName: "appearancePreviewRoot"
                        readonly property ThemeManager pTheme: root.model.previewTheme
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        radius: 8
                        color: pTheme.background
                        border.width: 1
                        border.color: pTheme.panelLine

                        ColumnLayout {
                            anchors.fill: parent
                            anchors.margins: 1
                            spacing: 0

                            Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: 44
                                topLeftRadius: 7
                                topRightRadius: 7
                                color: preview.pTheme.surface
                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: 16
                                    anchors.rightMargin: 16
                                    spacing: 18
                                    Text { text: "模拟板卡"; color: preview.pTheme.headingText; font.pixelSize: 14; font.weight: Font.DemiBold }
                                    Text { Layout.fillWidth: true; text: "输出 已关桥"; color: preview.pTheme.mutedText; font.pixelSize: 14; elide: Text.ElideRight }
                                    Text {
                                        text: "试转"
                                        color: preview.pTheme.activeTabText
                                        font.pixelSize: 14
                                        font.weight: Font.DemiBold
                                        Rectangle { anchors.top: parent.bottom; anchors.topMargin: 4; width: parent.width; height: 2; color: preview.pTheme.accent }
                                    }
                                    Text { text: "波形"; color: preview.pTheme.mutedText; font.pixelSize: 14 }
                                }
                                Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: preview.pTheme.panelLine }
                            }

                            PcCard {
                                theme: preview.pTheme
                                padding: 16
                                Layout.fillWidth: true
                                Layout.margins: 16
                                Layout.bottomMargin: 0
                                cardContent: RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 14
                                    uniformCellSizes: true
                                    Repeater {
                                        model: [["电流 Iq", "0.25 A"], ["转速", "2.00 rev/s"], ["位置", "3.82 rev"]]
                                        delegate: Column {
                                            id: sample
                                            required property var modelData
                                            Layout.fillWidth: true
                                            spacing: 2
                                            Text { text: String(sample.modelData[0]); color: preview.pTheme.mutedText; font.pixelSize: 14 }
                                            Text {
                                                width: parent.width
                                                text: String(sample.modelData[1])
                                                color: preview.pTheme.headingText
                                                font.family: "Consolas"
                                                font.pixelSize: 22
                                                font.weight: Font.DemiBold
                                                elide: Text.ElideRight
                                            }
                                        }
                                    }
                                }
                            }

                            PcCard {
                                objectName: "appearanceSamplePlot"
                                theme: preview.pTheme
                                padding: 14
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                Layout.minimumHeight: 168
                                Layout.margins: 16
                                Layout.bottomMargin: 0
                                cardContent: [
                                    Text { text: "Iq 电流，模型演示"; color: preview.pTheme.mutedText; font.pixelSize: 14 },
                                    PcWavePlot {
                                        Layout.fillWidth: true
                                        Layout.fillHeight: true
                                        theme: preview.pTheme
                                        controller: root.model.previewPlot
                                    }
                                ]
                            }

                            RowLayout {
                                Layout.fillWidth: true
                                Layout.margins: 16
                                spacing: 10
                                PcButton {
                                    objectName: "appearancePreviewPrimary"
                                    theme: preview.pTheme
                                    variant: "primary"
                                    text: "开始试转"
                                    hoverEnabled: false
                                    focusPolicy: Qt.NoFocus
                                }
                                PcButton {
                                    theme: preview.pTheme
                                    text: "写入 RAM"
                                    hoverEnabled: false
                                    focusPolicy: Qt.NoFocus
                                }
                                Text {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignRight
                                    text: "按 RAM 当前值运行"
                                    color: preview.pTheme.mutedText
                                    font.pixelSize: 14
                                    elide: Text.ElideRight
                                }
                            }
                        }

                        // 预览只用来看，里面的控件不响应操作。
                        MouseArea {
                            anchors.fill: parent
                            z: 10
                            acceptedButtons: Qt.AllButtons
                            hoverEnabled: true
                            onWheel: function(wheel): void { wheel.accepted = false }
                        }
                    }
                ]
            }
        }
    }
}
