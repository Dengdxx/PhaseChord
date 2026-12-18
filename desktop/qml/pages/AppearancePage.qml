pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

Item {
    id: root
    objectName: "appearancePage"
    property ThemeManager theme: PcTheme
    required property AppearanceEditorModel model

    readonly property var roleFieldNames: [
        "appearanceBackground",
        "appearanceSurface",
        "appearanceText",
        "appearanceAccent"
    ]

    Keys.onEscapePressed: function(event): void {
        if (root.model.canUndo) {
            root.model.undo()
            event.accepted = true
        }
    }

    Flickable {
        id: scroll
        anchors.fill: parent
        contentWidth: width
        contentHeight: outerWrap.implicitHeight + 32
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        T.ScrollBar.vertical: T.ScrollBar {}

        readonly property real availWidth: Math.max(280, width - 48)
        readonly property bool stacked: availWidth < (356 + 16 + 250)
        readonly property real wheelDiam: Math.max(168, Math.min(264, (stacked ? availWidth : 356) - 32 - 36 - 10))

        Item {
            id: outerWrap
            x: 24
            y: 16
            width: scroll.availWidth
            implicitHeight: mainGrid.implicitHeight
            height: scroll.stacked
                    ? implicitHeight
                    : Math.max(implicitHeight, scroll.height - 32)

            GridLayout {
                id: mainGrid
                anchors.fill: parent
                columns: scroll.stacked ? 1 : 2
                columnSpacing: 16
                rowSpacing: 16

                // 左侧配色编辑器
                PcCard {
                    id: editorCard
                    objectName: "appearanceEditor"
                    theme: root.theme
                    padding: 16
                    Layout.fillWidth: scroll.stacked
                    Layout.preferredWidth: scroll.stacked ? scroll.availWidth : 356
                    Layout.maximumWidth: scroll.stacked ? scroll.availWidth : 356
                    Layout.fillHeight: !scroll.stacked

                    cardContent: [
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            Text {
                                text: "界面配色"
                                color: root.theme.headingText
                                font.pixelSize: 16
                                font.weight: Font.Bold
                            }
                            Item { Layout.fillWidth: true }
                            PcButton {
                                objectName: "appearanceRandom"
                                theme: root.theme
                                text: "随机"
                                tooltipText: "生成一套随机配色"
                                Accessible.name: "随机配色"
                                onClicked: root.model.randomize()
                            }
                            PcButton {
                                id: linkHuesBtn
                                objectName: "appearanceLinkHues"
                                theme: root.theme
                                text: "联动色相"
                                checkable: true
                                checked: root.model.linkHues
                                visible: root.model.harmonyMode === 0
                                tooltipText: "拖动色轮时，其余颜色跟着旋转色相。"
                                onToggled: root.model.setLinkHues(checked)
                                Connections {
                                    target: root.model
                                    function onStateChanged(): void {
                                        if (linkHuesBtn.checked !== root.model.linkHues)
                                            linkHuesBtn.checked = root.model.linkHues
                                    }
                                }
                            }
                        },

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            Text {
                                text: "色彩和谐"
                                color: root.theme.panelText
                                font.pixelSize: 14
                            }
                            PcComboBox {
                                id: harmonyCombo
                                objectName: "appearanceHarmony"
                                theme: root.theme
                                Layout.fillWidth: true
                                Accessible.name: "色彩和谐"
                                model: root.model.harmonyLabels
                                currentIndex: root.model.harmonyMode
                                onActivated: function(idx: int): void { root.model.setHarmonyMode(idx) }
                                Connections {
                                    target: root.model
                                    function onStateChanged(): void {
                                        if (harmonyCombo.currentIndex !== root.model.harmonyMode)
                                            harmonyCombo.currentIndex = root.model.harmonyMode
                                    }
                                }
                            }
                        },

                        // 四种颜色槽位
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2

                            Repeater {
                                model: 4
                                delegate: Rectangle {
                                    id: roleRow
                                    required property int index
                                    readonly property bool active: root.model.activeRole === roleRow.index
                                    readonly property color slotColor: root.model.roleColors[roleRow.index]
                                    readonly property string roleLabel: root.model.roleLabels[roleRow.index]

                                    objectName: "appearanceSlotRow"
                                    Layout.fillWidth: true
                                    implicitHeight: roleInner.implicitHeight + 4
                                    radius: 6
                                    color: roleRow.active ? root.theme.subtleBackground : "transparent"
                                    border.width: 1
                                    border.color: roleRow.active ? root.theme.focusColor : "transparent"

                                    MouseArea {
                                        anchors.fill: parent
                                        cursorShape: Qt.PointingHandCursor
                                        onPressed: function(mouse: var): void {
                                            root.model.selectRole(roleRow.index)
                                            mouse.accepted = false
                                        }
                                    }

                                    RowLayout {
                                        id: roleInner
                                        anchors.fill: parent
                                        anchors.leftMargin: 6; anchors.rightMargin: 6
                                        anchors.topMargin: 2; anchors.bottomMargin: 2
                                        spacing: 8

                                        Text {
                                            Layout.fillWidth: true
                                            text: (roleRow.index + 1) + "  " + roleRow.roleLabel
                                            color: root.theme.panelText
                                            font.pixelSize: 14
                                        }

                                        T.AbstractButton {
                                            id: swatchBtn
                                            objectName: "appearanceSwatch"
                                            implicitWidth: 44
                                            implicitHeight: 26
                                            checkable: true
                                            checked: roleRow.active
                                            Accessible.name: "选择" + roleRow.roleLabel
                                            T.ToolTip.visible: hovered
                                            T.ToolTip.text: "选择" + roleRow.roleLabel
                                            hoverEnabled: true
                                            onClicked: root.model.selectRole(roleRow.index)

                                            background: Rectangle {
                                                radius: 5
                                                color: swatchBtn.checked ? root.theme.selectionBackground : root.theme.surface
                                                border.width: swatchBtn.visualFocus || swatchBtn.checked ? 2 : 1
                                                border.color: (swatchBtn.visualFocus || swatchBtn.checked)
                                                              ? root.theme.focusColor
                                                              : (swatchBtn.hovered ? root.theme.controlHoverLine : root.theme.controlLine)
                                            }

                                            contentItem: Item {
                                                Rectangle {
                                                    anchors.centerIn: parent
                                                    width: 22
                                                    height: 14
                                                    radius: 3
                                                    color: roleRow.slotColor
                                                    border.width: 1
                                                    border.color: root.theme.panelLine
                                                }
                                            }
                                        }

                                        PcTextField {
                                            id: hexField
                                            objectName: root.roleFieldNames[roleRow.index]
                                            theme: root.theme
                                            Layout.preferredWidth: 104
                                            fontFamily: "Consolas"
                                            fontSize: 13
                                            accessibleName: roleRow.roleLabel
                                            text: root.model.roleHexes[roleRow.index]
                                            onTextEdited: function(t: string): void {
                                                root.model.selectRole(roleRow.index)
                                                root.model.setRoleHex(roleRow.index, t)
                                            }
                                            onEditingFinished: root.model.normalizeRoleHex(roleRow.index)
                                            Connections {
                                                target: root.model
                                                function onStateChanged(): void {
                                                    var expected = String(root.model.roleHexes[roleRow.index])
                                                    if (hexField.text !== expected)
                                                        hexField.text = expected
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        },

                        // 四色色轮与右侧 7 阶色阶条
                        RowLayout {
                            id: pickerRow
                            objectName: "appearanceColorPicker"
                            Layout.fillWidth: true
                            Layout.alignment: Qt.AlignHCenter
                            spacing: 10

                            Item { Layout.fillWidth: true }

                            ColorWheelItem {
                                id: colorWheel
                                objectName: "appearanceWheel"
                                Layout.preferredWidth: scroll.wheelDiam
                                Layout.preferredHeight: scroll.wheelDiam
                                colors: root.model.roleColors
                                activeIndex: root.model.activeRole
                                linkedHues: root.model.harmonyMode === 0 && root.model.linkHues
                                hueAnchor: root.model.hueAnchor
                                borderColor: root.theme.panelLine
                                focusColor: root.theme.focusColor
                                onActiveIndexChanged: root.model.selectRole(activeIndex)
                                onColorsEdited: function(colors: var, harmonyRotation: bool): void {
                                    root.model.applyWheelColors(colors, harmonyRotation)
                                }
                            }

                            // 7 阶明暗条
                            Column {
                                id: toneStrip
                                objectName: "appearanceTones"
                                Layout.preferredWidth: 32
                                spacing: 4
                                Layout.alignment: Qt.AlignVCenter

                                Repeater {
                                    model: 7
                                    delegate: T.AbstractButton {
                                        id: toneBtn
                                        required property int index
                                        readonly property bool selected: root.model.selectedTone === toneBtn.index
                                        readonly property color toneCol: root.model.toneColors[toneBtn.index]
                                        objectName: "appearanceTone" + toneBtn.index
                                        width: 32
                                        height: Math.max(18, Math.floor((scroll.wheelDiam - 6 * 4) / 7))
                                        checkable: true
                                        checked: selected
                                        onClicked: root.model.selectTone(toneBtn.index)

                                        background: Rectangle {
                                            radius: 4
                                            color: toneBtn.toneCol
                                            border.width: toneBtn.selected ? 2 : 1
                                            border.color: toneBtn.selected ? root.theme.focusColor : root.theme.panelLine
                                        }
                                        contentItem: Item {}
                                    }
                                }
                            }

                            Item { Layout.fillWidth: true }
                        },

                        // 明度头与对比度摘要
                        RowLayout {
                            Layout.fillWidth: true
                            Text {
                                text: root.model.activeRoleLabel + " 明度"
                                color: root.theme.headingText
                                font.pixelSize: 13
                                font.weight: Font.DemiBold
                            }
                            Item { Layout.fillWidth: true }
                            Text {
                                text: root.model.contrastSummary
                                color: root.theme.mutedText
                                font.family: "Consolas"
                                font.pixelSize: 12
                            }
                        },

                        PcSlider {
                            id: valueSlider
                            objectName: "appearanceValue"
                            theme: root.theme
                            Layout.fillWidth: true
                            from: 0
                            to: 255
                            stepSize: 1
                            valueGradient: true
                            gradientPeak: root.model.valuePeakColor
                            value: root.model.activeValue
                            onMoved: root.model.setActiveValue(Math.round(value))
                            Connections {
                                target: root.model
                                function onStateChanged(): void {
                                    if (!valueSlider.pressed && Math.round(valueSlider.value) !== root.model.activeValue)
                                        valueSlider.value = root.model.activeValue
                                }
                            }
                        },

                        // 校验反馈（始终保留一行高度以免操作按钮跳动）
                        Text {
                            id: feedbackTxt
                            objectName: "appearanceFeedback"
                            Layout.fillWidth: true
                            Layout.minimumHeight: 18
                            Layout.preferredHeight: Math.max(18, contentHeight)
                            text: root.model.feedback
                            color: root.theme.statusDangerInk
                            font.pixelSize: 13
                            elide: Text.ElideRight
                            opacity: root.model.feedback.length > 0 ? 1.0 : 0.0
                            T.ToolTip.visible: fbHover.hovered && root.model.feedback.length > 0
                            T.ToolTip.text: root.model.feedback
                            HoverHandler { id: fbHover }
                        },

                        // 四色条形预览
                        Rectangle {
                            id: paletteStrip
                            objectName: "appearancePaletteStrip"
                            Accessible.name: "整套配色预览"
                            Layout.fillWidth: true
                            implicitHeight: 34
                            radius: 5
                            color: root.theme.surface
                            border.width: 1
                            border.color: root.theme.panelLine

                            Row {
                                id: stripRow
                                anchors.fill: parent
                                anchors.margins: 1
                                Repeater {
                                    model: 4
                                    delegate: Rectangle {
                                        required property int index
                                        width: stripRow.width / 4
                                        height: stripRow.height
                                        color: root.model.roleColors[index]
                                        topLeftRadius: index === 0 ? 4 : 0
                                        bottomLeftRadius: index === 0 ? 4 : 0
                                        topRightRadius: index === 3 ? 4 : 0
                                        bottomRightRadius: index === 3 ? 4 : 0
                                    }
                                }
                            }
                        },

                        // 操作按钮区
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            PcButton {
                                objectName: "appearanceReset"
                                theme: root.theme
                                text: "恢复默认"
                                enabled: root.model.canReset
                                onClicked: root.model.resetDefault()
                            }
                            Item { Layout.fillWidth: true }
                            PcButton {
                                objectName: "appearanceUndo"
                                theme: root.theme
                                text: "撤销更改"
                                enabled: root.model.canUndo
                                onClicked: root.model.undo()
                            }
                            PcButton {
                                objectName: "appearanceApply"
                                theme: root.theme
                                variant: "primary"
                                text: "应用"
                                enabled: root.model.canApply
                                onClicked: root.model.apply()
                            }
                        },

                        Item { Layout.fillHeight: !scroll.stacked }
                    ]
                }

                // 右侧实时预览（全部绑定 previewTheme，零 QSS 重解析）
                Rectangle {
                    id: previewCard
                    objectName: "appearancePreviewRoot"
                    readonly property ThemeManager pTheme: root.model.previewTheme
                    Layout.fillWidth: true
                    Layout.minimumWidth: 250
                    Layout.fillHeight: !scroll.stacked
                    radius: 8
                    color: pTheme.background
                    border.width: 1
                    border.color: pTheme.panelLine

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 16
                        spacing: 12

                        RowLayout {
                            Layout.fillWidth: true
                            Text {
                                text: "实时预览"
                                color: previewCard.pTheme.headingText
                                font.pixelSize: 16
                                font.weight: Font.Bold
                            }
                            Item { Layout.fillWidth: true }
                            PcButton {
                                objectName: "appearancePreviewPrimary"
                                theme: previewCard.pTheme
                                variant: "primary"
                                text: "刷新状态"
                                hoverEnabled: false
                                focusPolicy: Qt.NoFocus
                            }
                        }

                        // 两行状态示例表
                        Rectangle {
                            Layout.fillWidth: true
                            implicitHeight: 90
                            radius: 6
                            color: previewCard.pTheme.surface
                            border.width: 1
                            border.color: previewCard.pTheme.panelLine
                            clip: true

                            Column {
                                anchors.fill: parent

                                Rectangle {
                                    width: parent.width
                                    height: 30
                                    color: previewCard.pTheme.headerSurface
                                    RowLayout {
                                        anchors.fill: parent
                                        anchors.leftMargin: 10; anchors.rightMargin: 10
                                        Text { Layout.fillWidth: true; text: "动作"; color: previewCard.pTheme.panelMuted; font.pixelSize: 13 }
                                        Text { Layout.preferredWidth: 110; text: "状态"; color: previewCard.pTheme.panelMuted; font.pixelSize: 13 }
                                    }
                                    Rectangle { anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom; height: 1; color: previewCard.pTheme.rowLine }
                                }

                                Rectangle {
                                    width: parent.width
                                    height: 30
                                    color: previewCard.pTheme.tableSelection
                                    RowLayout {
                                        anchors.fill: parent
                                        anchors.leftMargin: 10; anchors.rightMargin: 10
                                        Text { Layout.fillWidth: true; text: "电流闭环"; color: previewCard.pTheme.tableSelectionText; font.pixelSize: 13 }
                                        Text { Layout.preferredWidth: 110; text: "待处理"; color: previewCard.pTheme.statusWarningInk; font.pixelSize: 13 }
                                    }
                                    Rectangle { anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom; height: 1; color: previewCard.pTheme.rowLine }
                                }

                                Rectangle {
                                    width: parent.width
                                    height: 30
                                    color: previewCard.pTheme.surface
                                    RowLayout {
                                        anchors.fill: parent
                                        anchors.leftMargin: 10; anchors.rightMargin: 10
                                        Text { Layout.fillWidth: true; text: "相电阻标定"; color: previewCard.pTheme.panelText; font.pixelSize: 13 }
                                        Text { Layout.preferredWidth: 110; text: "已就绪"; color: previewCard.pTheme.statusSuccessInk; font.pixelSize: 13 }
                                    }
                                }
                            }
                        }

                        Text {
                            text: "Iq 电流 · 模型演示"
                            color: previewCard.pTheme.mutedText
                            font.pixelSize: 13
                        }

                        Rectangle {
                            objectName: "appearanceSamplePlot"
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.minimumHeight: 168
                            radius: 6
                            color: previewCard.pTheme.surface
                            border.width: 1
                            border.color: previewCard.pTheme.panelLine

                            PcWavePlot {
                                anchors.fill: parent
                                anchors.margins: 8
                                theme: previewCard.pTheme
                                controller: root.model.previewPlot
                            }
                        }
                    }

                    // 拦截交互以免预览控件被误触发，同时保持主按钮真实启用配色。
                    MouseArea {
                        anchors.fill: parent
                        z: 10
                        acceptedButtons: Qt.AllButtons
                        onWheel: function(wheel): void { wheel.accepted = false }
                    }
                }
            }
        }
    }
}
